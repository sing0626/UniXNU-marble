/* Host check: restart-reason byte and userdata log layout constants. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "marble_autotest.h"

int
main(void)
{
	/* Restart reason keeps bit 0 and stores the reason in bits 7:1. */
	assert(marble_reason_byte(0x00, MARBLE_REASON_BOOTLOADER) == 0x04);
	assert(marble_reason_byte(0x01, MARBLE_REASON_BOOTLOADER) == 0x05);
	assert(marble_reason_byte(0xff, MARBLE_REASON_RECOVERY) == 0x03);
	/* The log must sit behind the 16 GiB HFS root and stay 4 KiB aligned. */
	assert(MARBLE_LOG_OFFSET >= 0x400000000ULL && MARBLE_LOG_OFFSET % 4096 == 0);
	assert(MARBLE_LOG_HEADER % 4096 == 0 && MARBLE_LOG_MAX % 4096 == 0);
	assert(strlen(MARBLE_LOG_MAGIC) == 10);
	puts("marble_autotest: PASS");
	return 0;
}
