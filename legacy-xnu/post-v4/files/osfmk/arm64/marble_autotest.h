/*
 * marble unattended test support (boot-arg marbleautotest=1, off by default).
 *
 * Console text is kept in a 2 MiB buffer and written by the UFS block driver
 * to the userdata partition behind the 16 GiB HFS root, every 2 s and before
 * reset, so a recovery can dd it back (DRAM does not survive this device's
 * reset path: an empty pstore was measured after a plain Linux reboot). On
 * panic or after marbleautotest_timeout seconds the PMK8350 SDAM restart
 * reason is set (default bootloader) and PSCI resets the SoC.
 *
 * Log layout at MARBLE_LOG_OFFSET (bytes into userdata):
 *   4096-byte header: "MARBLELOG1" (10 bytes), pad to 16, u32 length, u32 sequence (LE)
 *   then `length` bytes of text.
 */
#ifndef _ARM64_MARBLE_AUTOTEST_H_
#define _ARM64_MARBLE_AUTOTEST_H_

#include <stdint.h>

#define MARBLE_LOG_OFFSET       (0x400000000ULL + 0x4000000ULL)  /* 16 GiB root + 64 MiB gap */
#define MARBLE_LOG_HEADER       4096U
#define MARBLE_LOG_MAX          0x200000U
#define MARBLE_LOG_MAGIC        "MARBLELOG1"

/* PMK8350 SDAM restart reason byte (bits 7:1, as qcom,reboot-reason writes it). */
#define MARBLE_REASON_RECOVERY          0x01
#define MARBLE_REASON_BOOTLOADER        0x02

static inline uint8_t
marble_reason_byte(uint8_t old, uint8_t reason)
{
	return (uint8_t)((old & 1) | (uint8_t)(reason << 1));
}

#if defined(KERNEL)
#ifdef __cplusplus
extern "C" {
#endif
#define MARBLE_FLUSH_PERIODIC   0
#define MARBLE_FLUSH_FINAL      1       /* may block */
#define MARBLE_FLUSH_HALT       2       /* panic/halt: never block */
void marble_autotest_init(void);
void marble_autotest_putc(char c);
void marble_autotest_halt(int reboot);
/* Set by the UFS block driver once userdata writes are enabled. */
extern void (*marble_autotest_flush_hook)(const char *text, uint32_t length, int mode);
#ifdef __cplusplus
}
#endif
#endif

#endif
