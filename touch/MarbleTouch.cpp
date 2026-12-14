/* SPDX-License-Identifier: MIT
 * MARBLE Goodix 9916R touch for the legacy XNU 8796 kernel: GPIO bit-banged
 * SPI on GPIO16..19 (the GENI SE4 FIFO is disabled and no GPI provider
 * exists), touch rails voted through RPMh, reset on GPIO20, report polling on
 * GPIO21, contacts delivered to marble_hid_touch().
 *
 * Disabled unless boot-arg marbletouch=1. Sequence (rails, reset, BERLIN
 * framing, dynamic report address, single-byte event clear) follows the
 * device-proven FoXLinne/UniXNU_marble 8385ca0b and jebbranch/ios-port-marble
 * 1d64f50d paths; this file is an independent implementation.
 * No GENI, GPI, SMMU, clock or firmware-upload operations are performed.
 */
#include <pexpert/arm64/board_config.h>
#if defined(ARM64_BOARD_CONFIG_MARBLE)
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/thread_policy.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>

#include "marble_gpio_spi.h"
#include "marble_gpio_spi_tlmm.h"
#include "marble_gpio_version.h"
#include "marble_goodix_touch.h"
#include "marble_rpmh_vreg.h"
extern "C" {
#include "goodix9916r_spi_read.h"
#include "goodix9916r_report_decoder.h"
}

extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" void marble_hid_touch(int finger, int down, int x, int y);
extern "C" void marble_touch_start(void);
extern "C" kern_return_t thread_terminate(thread_t);
extern "C" kern_return_t thread_policy_set(thread_t, thread_policy_flavor_t, thread_policy_t, mach_msg_type_number_t);

namespace {
/* Cape TLMM base 0x0f000000 + 0x100000 + GPIO16 * 0x1000; window covers GPIO16..21. */
const vm_offset_t kTlmmPhysical = 0x0f110000;
const vm_offset_t kCmdDbPhysical = 0x80860000;      /* marble DT aop_cmd_db_region */
const vm_offset_t kRscDrv2Physical = 0x17a20000;    /* marble DT apps_rsc drv-2 */
const uint32_t kReset = 0x4000;                     /* GPIO20 CFG; IO at +4 */
const uint32_t kIrq = 0x5000;                       /* GPIO21 CFG; IO at +4 */
const unsigned kTransportFailures = 20;

volatile uint32_t *gPins;
volatile uint32_t *gRsc;
marble_gpio_spi_tlmm gTlmm;
bool gSession;
volatile UInt32 gStarted;

uint32_t pin(uint32_t offset) { uint32_t v = gPins[offset / 4]; OSSynchronizeIO(); return v; }
void set_pin(uint32_t offset, uint32_t value) { gPins[offset / 4] = value; OSSynchronizeIO(); }

/* TLMM adapter callbacks: writes are limited to GPIO16..19 CFG/IO words. */
int tlmm_read(void *, uint32_t offset, uint32_t *value)
{
    if ((offset & 3) || offset > MARBLE_GPIO_SPI_TLMM_MAP_SIZE - 4 || value == NULL) return -1;
    *value = pin(offset);
    return 0;
}
int tlmm_write(void *, uint32_t offset, uint32_t value)
{
    if ((offset & 3) || offset / 0x1000 >= 4 || (offset % 0x1000 != 0 && offset % 0x1000 != 4)) return -1;
    set_pin(offset, value);
    return 0;
}
int tlmm_delay(void *, unsigned usec) { IODelay(usec); return 0; }
/* This driver is the only XNU user of these pins; rails and reset were set just before. */
int tlmm_acquire(void *) { return 0; }
int tlmm_release(void *) { return 0; }
const marble_gpio_spi_tlmm_callbacks kTlmmCallbacks = {
    tlmm_read, tlmm_write, tlmm_delay, tlmm_acquire, tlmm_release
};

/* Keep GPIO16..19 in GPIO mode for the reader's lifetime instead of switching
 * the pads for every frame; stop() restores them. */
int session_begin(void *)
{
    if (!gSession && marble_gpio_spi_tlmm_ops.begin(&gTlmm) != 0) return -1;
    gSession = true;
    return 0;
}
int session_end(void *) { return 0; }
int session_output(void *, marble_gpio_spi_pin p, int high) { return marble_gpio_spi_tlmm_ops.set_output(&gTlmm, p, high); }
int session_sample(void *, unsigned *bit) { return marble_gpio_spi_tlmm_ops.sample_miso(&gTlmm, bit); }
int session_delay(void *, unsigned usec) { return marble_gpio_spi_tlmm_ops.delay_us(&gTlmm, usec); }
const marble_gpio_spi_ops kSessionOps = {
    session_begin, session_output, session_sample, session_delay, session_end
};
marble_gpio_spi_bus gBus = {&kSessionOps, NULL};

uint32_t rsc_read(void *, uint32_t offset) { uint32_t v = gRsc[offset / 4]; OSSynchronizeIO(); return v; }
void rsc_write(void *, uint32_t offset, uint32_t value) { gRsc[offset / 4] = value; OSSynchronizeIO(); }
void rsc_sleep(void *, unsigned ms) { IOSleep(ms); }

bool power_on(void)
{
    const volatile uint32_t *window = reinterpret_cast<const volatile uint32_t *>(ml_io_map(kCmdDbPhysical, MARBLE_CMD_DB_SIZE));
    gRsc = reinterpret_cast<volatile uint32_t *>(ml_io_map(kRscDrv2Physical, MARBLE_RPMH_DRV2_SIZE));
    uint8_t *db = static_cast<uint8_t *>(IOMalloc(MARBLE_CMD_DB_SIZE));
    if (window == NULL || gRsc == NULL || db == NULL) {
        if (db != NULL) IOFree(db, MARBLE_CMD_DB_SIZE);
        IOLog("MARBLE TOUCH: cmd-db/RSC mapping failed\n");
        return false;
    }
    for (uint32_t i = 0; i < MARBLE_CMD_DB_SIZE / 4; ++i) {   /* aligned word copy from device memory */
        uint32_t word = window[i];
        db[i * 4] = (uint8_t)word; db[i * 4 + 1] = (uint8_t)(word >> 8);
        db[i * 4 + 2] = (uint8_t)(word >> 16); db[i * 4 + 3] = (uint8_t)(word >> 24);
    }
    const uint32_t iovdd = marble_cmd_db_address(db, MARBLE_CMD_DB_SIZE, "ldoc2");
    const uint32_t avdd = marble_cmd_db_address(db, MARBLE_CMD_DB_SIZE, "ldoc9");
    IOFree(db, MARBLE_CMD_DB_SIZE);
    IOLog("MARBLE TOUCH: RPMh ldoc2=%#x ldoc9=%#x\n", iovdd, avdd);
    if (iovdd == 0 || avdd == 0) return false;
    const marble_rpmh_io io = {NULL, rsc_read, rsc_write, rsc_sleep};
    uint32_t status[3];
    int rc = marble_rpmh_vrm_enable(&io, iovdd, 1800, status);
    IOLog("MARBLE TOUCH: iovdd 1800 mV rc=%d status=%#x/%#x/%#x\n", rc, status[0], status[1], status[2]);
    if (rc != MARBLE_RPMH_OK) return false;
    IOSleep(3);
    rc = marble_rpmh_vrm_enable(&io, avdd, 3224, status);
    IOLog("MARBLE TOUCH: avdd 3224 mV rc=%d status=%#x/%#x/%#x\n", rc, status[0], status[1], status[2]);
    IOSleep(15);
    return rc == MARBLE_RPMH_OK;
}

bool read_block(uint32_t address, uint8_t *out, size_t length)
{
    uint8_t tx[GOODIX9916R_SPI_READ_MAX_BYTES + GOODIX9916R_SPI_READ_PREFIX_BYTES];
    uint8_t rx[sizeof(tx)];
    return goodix9916r_spi_read(marble_gpio_spi_transfer, &gBus, address, length, tx, sizeof(tx),
        rx, sizeof(rx), out, length) == GOODIX9916R_SPI_READ_OK;
}

void hid_sink(void *, int finger, int down, int x, int y) { marble_hid_touch(finger, down, x, y); }

/* marbletouch_stage=N stops before step N+1, so a hard hang can be bisected
 * from the userdata log; each step is logged and given time to reach the disk. */
unsigned gStage = 99;
bool step(unsigned n, const char *what)
{
    if (n > gStage) {
        IOLog("MARBLE TOUCH: stage %u (%s) skipped by marbletouch_stage=%u\n", n, what, gStage);
        return false;
    }
    IOLog("MARBLE TOUCH: stage %u %s\n", n, what);
    IOSleep(2500);
    return true;
}

int run(void)
{
    if (!step(1, "map TLMM")) return 0;
    gPins = reinterpret_cast<volatile uint32_t *>(ml_io_map(kTlmmPhysical, MARBLE_GPIO_SPI_TLMM_MAP_SIZE));
    if (gPins == NULL) return -1;
    marble_gpio_spi_tlmm_init(&gTlmm, &kTlmmCallbacks, NULL);

    /* Active pin states from the marble DT: GPIO21 input pull-up, GPIO20 output
     * (8 mA, pull-up) held low while the rails come up. */
    if (!step(2, "configure GPIO20/21")) return 0;
    set_pin(kIrq, (3u << 6) | 3u);
    set_pin(kReset + 4, 0);
    set_pin(kReset, (1u << 9) | (3u << 6) | 3u);
    IOSleep(10);
    if (!step(3, "RPMh power on")) return 0;
    if (!power_on()) return -2;
    set_pin(kReset + 4, 2);
    IOSleep(100);
    if (!step(4, "GPIO SPI version read")) return 0;

    uint8_t version[MARBLE_GOODIX_VERSION_BYTES];
    const marble_gpio_version_status vs = marble_gpio_version_read(&gBus, version);
    IOLog("MARBLE TOUCH: version read=%d\n", (int)vs);
    if (vs != MARBLE_GPIO_VERSION_OK) return -3;
    IOLog("MARBLE TOUCH: version");
    for (unsigned i = 0; i < sizeof(version); ++i) IOLog(" %02x", version[i]);
    IOLog("\n");

    if (!step(5, "IC info and report polling")) return 0;
    uint8_t info[MARBLE_GOODIX_IC_INFO_MAX];
    uint32_t events = 0;
    if (!read_block(MARBLE_GOODIX_IC_INFO_ADDRESS, info, 2)) return -4;
    const size_t length = (size_t)info[0] | ((size_t)info[1] << 8);
    if (length < 34 || length > sizeof(info) || !read_block(MARBLE_GOODIX_IC_INFO_ADDRESS, info, length) ||
        marble_goodix_event_address(info, length, &events) != 0) {
        IOLog("MARBLE TOUCH: IC info rejected length=%u\n", (unsigned)length);
        return -5;
    }
    IOLog("MARBLE TOUCH: IC info length=%u report=%#x; polling GPIO21\n", (unsigned)length, events);

    unsigned rt = 0;
    if (PE_parse_boot_argn("marbletouch_rt", &rt, sizeof(rt)) && rt == 1) {
        /* Opt-in test: keep the reader running while the UI saturates the CPUs. */
        uint64_t ms;
        nanoseconds_to_absolutetime(1000000ull, &ms);
        thread_time_constraint_policy_data_t policy = { 0, (uint32_t)(2 * ms), (uint32_t)(5 * ms), TRUE };
        IOLog("MARBLE TOUCH: real-time policy kr=%d\n", thread_policy_set(current_thread(), THREAD_TIME_CONSTRAINT_POLICY,
            (thread_policy_t)&policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT));
    }

    marble_goodix_tracker tracker = {};
    unsigned failures = 0, frames = 0, invalid = 0;
    /* Per contact: polls and reports while a finger is down and the longest gap between polls. */
    uint64_t contact_start = 0, last_poll = 0, max_gap = 0;
    unsigned polls = 0, reports = 0;
    uint8_t frame[GOODIX9916R_HEADER_BYTES + GOODIX9916R_MAX_CONTACTS * GOODIX9916R_POINT_BYTES + 2];
    while (failures < kTransportFailures) {
        /* The IRQ pulse is shorter than this poll, so while a finger is down the move
         * reports are found by their new-data flag instead (only first/last were seen). */
        const bool polling = tracker.active != 0;
        const uint64_t now = mach_absolute_time();
        if (polling) {
            ++polls;
            if (now - last_poll > max_gap) max_gap = now - last_poll;
        }
        last_poll = now;
        if (!polling && (pin(kIrq + 4) & 1u)) {   /* IRQ idles high; falling edge means a report */
            IOSleep(2);
            continue;
        }
        if (!read_block(events, frame, 26)) { ++failures; IOSleep(1); continue; }
        if (!goodix9916r_checksum_valid(frame, GOODIX9916R_HEADER_BYTES)) {
            ++invalid;                      /* head still being written: retry without clearing */
            IOSleep(1);
            continue;
        }
        if (polling && !(frame[0] & 0x80u)) {     /* no new report yet */
            failures = 0;
            IOSleep(3);
            continue;
        }
        const unsigned count = frame[2] & 0x0fu;
        if ((frame[0] & 0x80u) && count > 2 && count <= GOODIX9916R_MAX_CONTACTS &&
            !read_block(events + 26, frame + 26, (count - 2) * GOODIX9916R_POINT_BYTES)) {
            ++failures;
            IOSleep(1);
            continue;
        }
        if (marble_gpio_spi_ack(&gBus, events) != 0) { ++failures; IOSleep(1); continue; }
        failures = 0;
        goodix9916r_report report;
        const size_t used = count <= 2 ? 26 : GOODIX9916R_HEADER_BYTES + count * GOODIX9916R_POINT_BYTES + 2;
        const goodix9916r_status status = goodix9916r_decode_report(frame, used, &report);
        if (status == GOODIX9916R_OK) {
            if (frames++ < 8) IOLog("MARBLE TOUCH: report contacts=%u\n", report.touch_count);
            const bool was_active = tracker.active != 0;
            marble_goodix_tracker_apply(&tracker, &report, hid_sink, NULL);
            if (!was_active && tracker.active) {
                contact_start = now;
                polls = reports = 0;
                max_gap = 0;
            }
            ++reports;
            if (was_active && !tracker.active) {
                uint64_t total, gap;
                absolutetime_to_nanoseconds(now - contact_start, &total);
                absolutetime_to_nanoseconds(max_gap, &gap);
                IOLog("MARBLE TOUCH: contact ms=%llu polls=%u reports=%u max_gap_ms=%llu\n",
                    total / 1000000ull, polls, reports, gap / 1000000ull);
            }
        } else if (status != GOODIX9916R_NOT_TOUCH_EVENT && invalid++ < 8) {
            IOLog("MARBLE TOUCH: report rejected status=%d\n", (int)status);
        }
    }
    marble_goodix_tracker_release(&tracker, hid_sink, NULL);
    IOLog("MARBLE TOUCH: stopping after %u transport failures; frames=%u invalid=%u\n", failures, frames, invalid);
    return -6;
}

void worker(void *, wait_result_t)
{
    const int result = run();
    const int restored = gSession ? marble_gpio_spi_tlmm_ops.end(&gTlmm) : 0;
    gSession = false;
    IOLog("MARBLE TOUCH: stopped result=%d pins_restored=%d\n", result, restored == 0);
    thread_terminate(current_thread());
}
} // namespace

extern "C" void
marble_touch_start(void)
{
    int enabled = 0;
    if (!PE_parse_boot_argn("marbletouch", &enabled, sizeof(enabled)) || enabled != 1) {
        return;
    }
    PE_parse_boot_argn("marbletouch_stage", &gStage, sizeof(gStage));
    if (!OSCompareAndSwap(0, 1, &gStarted)) {
        return;
    }
    thread_t thread;
    const kern_return_t kr = kernel_thread_start(worker, NULL, &thread);
    IOLog("MARBLE TOUCH: reader thread start=%d\n", kr);
    if (kr == KERN_SUCCESS) {
        thread_deallocate(thread);
    }
}
#endif
