/*
 * marble unattended test support (boot-arg marbleautotest=1, off by default).
 *
 * Console text goes into the Android ramoops console zone (live DTS:
 * ramoops@0xa7000000, console-size 0x200000, no dmesg records, no ECC) in the
 * Linux persistent_ram layout, so a temporarily booted recovery can read the
 * previous XNU run from /sys/fs/pstore/console-ramoops-0. On panic or after
 * marbleautotest_timeout seconds the PMK8350 SDAM restart reason is set
 * (default bootloader) and PSCI resets the SoC.
 */
#ifndef _ARM64_MARBLE_AUTOTEST_H_
#define _ARM64_MARBLE_AUTOTEST_H_

#include <stdint.h>

#define MARBLE_PSTORE_PHYS      0xa7000000ULL
#define MARBLE_PSTORE_ZONE      0x200000U
#define MARBLE_PSTORE_SIG       0x43474244U     /* Linux PERSISTENT_RAM_SIG ^ 0 */

struct marble_pstore {
	uint32_t sig;
	uint32_t start;         /* next write offset */
	uint32_t size;          /* valid bytes, saturates at capacity */
	uint8_t data[];
};

#define MARBLE_PSTORE_CAPACITY  (MARBLE_PSTORE_ZONE - (uint32_t)sizeof(struct marble_pstore))

static inline void
marble_pstore_reset(volatile struct marble_pstore *z)
{
	z->start = 0;
	z->size = 0;
	z->sig = MARBLE_PSTORE_SIG;
}

/* Linux requires start <= size; non-wrapped start == size, wrapped size == cap. */
static inline void
marble_pstore_putc(volatile struct marble_pstore *z, uint32_t capacity, char c)
{
	uint32_t s = z->start;
	if (s >= capacity) {
		s = 0;
	}
	z->data[s] = (uint8_t)c;
	z->start = (s + 1 == capacity) ? 0 : s + 1;
	if (z->size < capacity) {
		z->size = z->size + 1;
	}
}

/* PMK8350 SDAM restart reason byte (bits 7:1, as qcom,reboot-reason writes it). */
#define MARBLE_REASON_RECOVERY          0x01
#define MARBLE_REASON_BOOTLOADER        0x02

static inline uint8_t
marble_reason_byte(uint8_t old, uint8_t reason)
{
	return (uint8_t)((old & 1) | (uint8_t)(reason << 1));
}

#if defined(KERNEL)
void marble_autotest_init(void);
void marble_autotest_putc(char c);
void marble_autotest_halt(int reboot);
#endif

#endif
