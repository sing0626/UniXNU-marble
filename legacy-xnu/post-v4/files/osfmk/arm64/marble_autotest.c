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
#include <arm/machine_routines.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <kern/misc_protos.h>

extern uint64_t vm_first_phys, vm_last_phys;

static uint32_t enabled, armed;
static volatile struct marble_pstore *zone;
static volatile uint32_t *spmi_core, *spmi_owner, *spmi_write, *spmi_observe;
static uint32_t reason = MARBLE_REASON_BOOTLOADER;

/* Text before the zone is mapped (PE_init_iokit) is kept here and copied in. */
static char early[32768];
static uint32_t early_len;

static void
barrier(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

void
marble_autotest_putc(char c)
{
	if (zone) {
		marble_pstore_putc(zone, MARBLE_PSTORE_CAPACITY, c);
	} else if (!armed && early_len < sizeof(early)) {
		/* Kept until marble_autotest_init decides; dropped if it stays off. */
		early[early_len++] = c;
	}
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
	spmi_core = core;
	spmi_owner = owner;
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
reset(const char *why)
{
	/* PSCI_FEATURES(SYSTEM_RESET2 64-bit): warm reset keeps DRAM when supported. */
	int32_t warm = (int32_t)smc(0x8400000a, 0xc4000012, 0);
	printf("MARBLE AUTOTEST: reset (%s) warm=%d\n", why, warm);
	set_reason();
	barrier();
	if (warm >= 0) {
		smc(0xc4000012, 0, 0);
	}
	smc(0x84000009, 0, 0);
	for (;;) {
		__asm__ volatile ("wfi");
	}
}

void
marble_autotest_halt(int reboot)
{
	if (enabled && zone) {
		reset(reboot ? "halt-reboot" : "halt");
	}
}

static void
timeout_fired(thread_call_param_t a, thread_call_param_t b)
{
	(void)a;
	(void)b;
	reset("timeout");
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
	if (MARBLE_PSTORE_PHYS + MARBLE_PSTORE_ZONE > vm_first_phys && MARBLE_PSTORE_PHYS < vm_last_phys) {
		/* Never write into RAM that XNU manages. */
		enabled = 0;
		printf("MARBLE AUTOTEST: pstore overlaps managed RAM %llx-%llx, off\n",
		    vm_first_phys, vm_last_phys);
		return;
	}
	volatile struct marble_pstore *z =
	    (volatile struct marble_pstore *)ml_io_map(MARBLE_PSTORE_PHYS, MARBLE_PSTORE_ZONE);
	if (!z) {
		enabled = 0;
		return;
	}
	marble_pstore_reset(z);
	for (uint32_t i = 0; i < early_len; i++) {
		marble_pstore_putc(z, MARBLE_PSTORE_CAPACITY, early[i]);
	}
	zone = z;
	uint32_t r = 0;
	if (PE_parse_boot_argn("marbleautotest_reason", &r, sizeof(r)) &&
	    (r == MARBLE_REASON_RECOVERY || r == MARBLE_REASON_BOOTLOADER)) {
		reason = r;
	}
	spmi_setup();
	printf("MARBLE AUTOTEST: pstore at %llx, early bytes %u, reason %u\n",
	    MARBLE_PSTORE_PHYS, early_len, reason);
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
