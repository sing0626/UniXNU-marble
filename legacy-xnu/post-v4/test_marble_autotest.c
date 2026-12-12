/* Host check: the pstore zone reads back the way Linux persistent_ram_save_old does. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "marble_autotest.h"

/* Linux: valid if sig matches, size <= cap, start <= size; old = data[start..size) + data[0..start). */
static size_t
linux_old(const struct marble_pstore *z, uint32_t cap, char *out)
{
	if (z->sig != MARBLE_PSTORE_SIG || z->size > cap || z->start > z->size) {
		return (size_t)-1;
	}
	memcpy(out, z->data + z->start, z->size - z->start);
	memcpy(out + z->size - z->start, z->data, z->start);
	return z->size;
}

int
main(void)
{
	const uint32_t cap = 64;
	struct marble_pstore *z = malloc(sizeof(*z) + cap);
	char out[128], want[256];
	memset(z, 0xa5, sizeof(*z) + cap);
	marble_pstore_reset(z);
	assert(linux_old(z, cap, out) == 0);

	const char *a = "MARBLE AUTOTEST: hello\n";
	for (const char *p = a; *p; p++) {
		marble_pstore_putc(z, cap, *p);
	}
	assert(linux_old(z, cap, out) == strlen(a) && !memcmp(out, a, strlen(a)));

	/* Wrap: only the newest cap bytes survive, in order. */
	size_t n = 0;
	for (int i = 0; i < 200; i++) {
		char c = (char)('a' + i % 26);
		want[n++] = c;
		marble_pstore_putc(z, cap, c);
	}
	char all[512];
	memcpy(all, a, strlen(a));
	memcpy(all + strlen(a), want, n);
	size_t total = strlen(a) + n;
	assert(linux_old(z, cap, out) == cap);
	assert(!memcmp(out, all + total - cap, cap));
	assert(z->start <= z->size && z->size == cap);

	/* Exactly at capacity: start wraps to 0 and Linux still accepts it. */
	marble_pstore_reset(z);
	for (uint32_t i = 0; i < cap; i++) {
		marble_pstore_putc(z, cap, 'x');
	}
	assert(z->start == 0 && z->size == cap && linux_old(z, cap, out) == cap);

	/* Restart reason keeps bit 0 and stores the reason in bits 7:1. */
	assert(marble_reason_byte(0x00, MARBLE_REASON_BOOTLOADER) == 0x04);
	assert(marble_reason_byte(0x01, MARBLE_REASON_BOOTLOADER) == 0x05);
	assert(marble_reason_byte(0xff, MARBLE_REASON_RECOVERY) == 0x03);
	assert(sizeof(struct marble_pstore) == 12);
	free(z);
	puts("marble_autotest: PASS");
	return 0;
}
