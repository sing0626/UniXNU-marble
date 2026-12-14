/*
 * marble unattended test support; see marble_autotest.h. Off unless
 * boot-arg marbleautotest=1. Optional boot-args:
 *   marbleautotest_timeout=<seconds>  reset after this long (0: panic only)
 *   marbleautotest_reason=<1|2>       SDAM restart reason, 1 recovery, 2 bootloader (default)
 *
 * SPMI v7 access follows FoXLinne/UniXNU_marble package/MarbleButtons.cpp
 * (8385ca0b, BSD-2-Clause-Patent): core 0xc400000, APID map at core+0x2000,
 * owner table 0xc42d000, write channels 0xc500000 + 0x1000*apid, observer
 * channels 0xc440000 + 0x20*apid. SDAM restart cell: live DTS sdam@7100,
 * restart@48 bits <1 7> on PMK8350 (SID 0), so PPID 0x071.
 */
#include <pexpert/arm64/board_config.h>
#if defined(ARM64_BOARD_CONFIG_MARBLE)
#include <arm64/marble_autotest.h>
#include <arm64/marble_smp.h>
#include <arm/machine_routines.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <kern/misc_protos.h>
#include <kern/debug.h>
#include <machine/atomic.h>

static uint32_t enabled, armed, irqstat;
static volatile uint32_t *spmi_write, *spmi_observe;
static uint32_t reason = MARBLE_REASON_BOOTLOADER;
static thread_call_t flush_call;

/* Kept from boot; marble_autotest_init stops collecting if the feature is off. */
static char logbuf[MARBLE_LOG_MAX];
static uint32_t loglen;
void (*marble_autotest_flush_hook)(const char *text, uint32_t length, int mode);

static void
barrier(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

void
marble_autotest_putc(char c)
{
	if (!(enabled || !armed) || c == '\r') {
		return;
	}
	/* Console and kprintf paths hold different locks, so CPUs can race here once SMP is on. */
	uint32_t i = os_atomic_load(&loglen, relaxed);
	do {
		if (i >= sizeof(logbuf)) {
			return;
		}
	} while (!os_atomic_cmpxchgv(&loglen, i, i + 1, &i, relaxed));
	logbuf[i] = c;
}

static int
spmi_wait(volatile uint32_t *channel)
{
	for (unsigned i = 0; i < 100000; i++) {
		uint32_t status = channel[2];
		if (status & 1) {
			return (status & 14) ? (int)status : 0;
		}
	}
	return -1;
}

static void
spmi_setup(void)
{
	volatile uint32_t *core = (volatile uint32_t *)ml_io_map(0xc400000, 0x3000);
	if (!core || core[0] < 0x70000000 || core[0] >= 0x80000000) {
		printf("MARBLE AUTOTEST: SPMI version %x unsupported\n", core ? core[0] : 0);
		return;
	}
	uint32_t apids = core[1] & 0x7ff, apid = UINT32_MAX;
	for (uint32_t i = 0; i < apids && i < 1024; i++) {
		uint32_t m = core[(0x2000 + 4 * i) / 4];
		if ((m & (1u << 24)) && ((m >> 8) & 0xfff) == 0x071) {
			apid = i;
		}
	}
	if (apid == UINT32_MAX) {
		printf("MARBLE AUTOTEST: SDAM PPID 0x071 not mapped\n");
		return;
	}
	volatile uint32_t *owner = (volatile uint32_t *)ml_io_map(0xc42d000, 0x4000);
	if (!owner || (owner[apid] & 7)) {
		printf("MARBLE AUTOTEST: SDAM APID %u not owned by apps\n", apid);
		return;
	}
	spmi_write = (volatile uint32_t *)ml_io_map(0xc500000 + 0x1000ULL * apid, 0x1000);
	vm_offset_t obs = ml_io_map((0xc440000 + 0x20ULL * apid) & ~0xfffULL, 0x1000);
	spmi_observe = obs ? (volatile uint32_t *)(obs + ((0xc440000 + 0x20ULL * apid) & 0xfff)) : NULL;
	printf("MARBLE AUTOTEST: SDAM APID %u ready\n", apid);
}

static void
set_reason(void)
{
	if (!spmi_write) {
		return;
	}
	uint8_t old = 0;
	if (spmi_observe) {
		barrier();
		spmi_observe[0] = (1u << 27) | (0x48u << 4);
		barrier();
		if (spmi_wait(spmi_observe) == 0) {
			old = (uint8_t)spmi_observe[6];
		}
	}
	spmi_write[4] = marble_reason_byte(old, (uint8_t)reason);
	barrier();
	spmi_write[0] = 0x48u << 4;
	barrier();
	int status = spmi_wait(spmi_write);
	printf("MARBLE AUTOTEST: restart reason %u old=%02x status=%d\n", reason, old, status);
}

static uint64_t
smc(uint64_t fn, uint64_t a1, uint64_t a2)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = 0;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
	return x0;
}

static void __attribute__((noreturn))
reset(const char *why, int final)
{
	/* PSCI_FEATURES(SYSTEM_RESET2 64-bit): warm reset keeps DRAM when supported. */
	int32_t warm = (int32_t)smc(0x8400000a, 0xc4000012, 0);
	printf("MARBLE AUTOTEST: reset (%s) warm=%d\n", why, warm);
	set_reason();
	/* In a panic the periodic flush (<= 2 s old) has to do: never touch locks there. */
	if (marble_autotest_flush_hook && (final || !panic_active())) {
		marble_autotest_flush_hook(logbuf, loglen, final ? MARBLE_FLUSH_FINAL : MARBLE_FLUSH_HALT);
	}
	barrier();
	if (warm >= 0) {
		smc(0xc4000012, 0, 0);
	}
	smc(0x84000009, 0, 0);
	for (;;) {
		__asm__ volatile ("wfi");
	}
}

/* Callers about to do something that may panic flush first: a panic skips the flush. */
int
marble_autotest_sync(void)
{
	if (!enabled || marble_autotest_flush_hook == NULL || panic_active()) {
		return 0;
	}
	marble_autotest_flush_hook(logbuf, os_atomic_load(&loglen, relaxed), MARBLE_FLUSH_FINAL);
	return 1;
}

void
marble_autotest_halt(int reboot)
{
	if (enabled) {
		reset(reboot ? "halt-reboot" : "halt", 0);
	}
}

/* bsd/kern/kern_shutdown.c: syncs and unmounts, then halt_all_cpus -> marble_autotest_halt. */
extern int reboot_kernel(int howto, char *message);

static void
fallback_fired(thread_call_param_t a, thread_call_param_t b)
{
	(void)a;
	(void)b;
	reset("timeout-fallback", 1);
}

static void
timeout_fired(thread_call_param_t a, thread_call_param_t b)
{
	uint64_t deadline;
	(void)a;
	(void)b;
	if (marble_autotest_flush_hook) {
		marble_autotest_flush_hook(logbuf, loglen, MARBLE_FLUSH_FINAL);
	}
	/* A clean reboot keeps the unified logs; reset anyway if it hangs. */
	thread_call_t fallback = thread_call_allocate(fallback_fired, NULL);
	if (!fallback) {
		reset("timeout", 1);
	}
	clock_interval_to_deadline(30, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(fallback, deadline);
	printf("MARBLE AUTOTEST: timeout, clean reboot\n");
	reboot_kernel(0 /* RB_AUTOBOOT */, (char *)"marbleautotest timeout");
	reset("timeout-returned", 1);
}

static void
flush_fired(thread_call_param_t a, thread_call_param_t b)
{
	uint64_t deadline;
	(void)a;
	(void)b;
	static uint32_t flushes;
	if (irqstat && ++flushes % 5 == 0) {
		marble_irqstat_log();
	}
	if (marble_autotest_flush_hook) {
		marble_autotest_flush_hook(logbuf, loglen, MARBLE_FLUSH_PERIODIC);
	}
	clock_interval_to_deadline(2, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(flush_call, deadline);
}

void
marble_autotest_init(void)
{
	uint32_t value = 0, seconds = 0;
	if (armed) {
		return;
	}
	armed = 1;      /* PE_init_iokit runs once, on the boot CPU */
	if (!PE_parse_boot_argn("marbleautotest", &value, sizeof(value)) || value != 1) {
		return;
	}
	enabled = 1;
	PE_parse_boot_argn("marble_irqstat", &irqstat, sizeof(irqstat));
	uint32_t r = 0;
	if (PE_parse_boot_argn("marbleautotest_reason", &r, sizeof(r)) &&
	    (r == MARBLE_REASON_RECOVERY || r == MARBLE_REASON_BOOTLOADER)) {
		reason = r;
	}
	spmi_setup();
	printf("MARBLE AUTOTEST: log to userdata+%llx, reason %u\n", MARBLE_LOG_OFFSET, reason);
	flush_call = thread_call_allocate(flush_fired, NULL);
	if (flush_call) {
		uint64_t first;
		clock_interval_to_deadline(2, NSEC_PER_SEC, &first);
		thread_call_enter_delayed(flush_call, first);
	}
	if (PE_parse_boot_argn("marbleautotest_timeout", &seconds, sizeof(seconds)) && seconds) {
		uint64_t deadline;
		thread_call_t call = thread_call_allocate(timeout_fired, NULL);
		clock_interval_to_deadline(seconds, NSEC_PER_SEC, &deadline);
		if (call) {
			thread_call_enter_delayed(call, deadline);
		}
		printf("MARBLE AUTOTEST: reset in %u s\n", seconds);
	}
}
#endif
