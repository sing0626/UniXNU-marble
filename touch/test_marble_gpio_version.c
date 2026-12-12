/* SPDX-License-Identifier: MIT */
#include "marble_gpio_version.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t input[36], wire[36];
    unsigned bits, begins, ends, clk, mosi;
    int fail;
} fixture;
static int begin(void *p) { ++((fixture *)p)->begins; return 0; }
static int output(void *p, marble_gpio_spi_pin pin, int v) {
    fixture *f = p;
    if (pin == MARBLE_GPIO_SPI_MOSI) f->mosi = (unsigned)v;
    if (pin == MARBLE_GPIO_SPI_CLK) f->clk = (unsigned)v;
    return 0;
}
static int sample(void *p, unsigned *v) {
    fixture *f = p;
    if (f->fail) return -1;
    assert(f->bits < 288u && f->clk == 1u);
    unsigned byte = f->bits / 8u, shift = 7u - f->bits % 8u;
    *v = (f->input[byte] >> shift) & 1u;
    f->wire[byte] |= (uint8_t)(f->mosi << shift);
    ++f->bits;
    return 0;
}
static int delay(void *p, unsigned us) { (void)p; assert(us == 1u); return 0; }
static int end(void *p) { ++((fixture *)p)->ends; return 0; }
static const marble_gpio_spi_ops ops = {begin, output, sample, delay, end};
static void prepare(fixture *f) {
    memset(f, 0, sizeof(*f));
    /* Deliberately synthetic record, not a captured hardware version. */
    memcpy(f->input + 8, "BERLIN", 6);
    f->input[8 + 25] = 9;
    unsigned sum = 0;
    for (unsigned i = 8; i < 34; ++i) sum += f->input[i];
    f->input[34] = (uint8_t)sum;
    f->input[35] = (uint8_t)(sum >> 8);
}
int main(void) {
    fixture f; uint8_t out[28];
    marble_gpio_spi_bus bus = {&ops, &f};
    prepare(&f); memset(out, 0xa5, sizeof(out));
    assert(marble_gpio_version_read(&bus, out) == MARBLE_GPIO_VERSION_OK);
    assert(memcmp(out, f.input + 8, sizeof(out)) == 0);
    assert(f.begins == 1 && f.ends == 1 && f.bits == 288);
    const uint8_t head[8] = {0xf1, 0, 1, 0, 0x14, 0xff, 0xff, 0xff};
    assert(memcmp(f.wire, head, sizeof(head)) == 0);
    for (unsigned i = 8; i < 36; ++i) assert(f.wire[i] == 0xff);
    prepare(&f); f.input[8] ^= 1; memset(out, 0xa5, sizeof(out));
    assert(marble_gpio_version_read(&bus, out) == MARBLE_GPIO_VERSION_CHECKSUM);
    for (unsigned i = 0; i < 28; ++i) assert(out[i] == 0xa5);
    memset(&f, 0, sizeof(f));
    assert(marble_gpio_version_read(&bus, out) == MARBLE_GPIO_VERSION_EMPTY);
    memset(&f, 0, sizeof(f)); memset(f.input, 0xff, sizeof(f.input));
    assert(marble_gpio_version_read(&bus, out) == MARBLE_GPIO_VERSION_EMPTY);
    prepare(&f); f.fail = 1;
    assert(marble_gpio_version_read(&bus, out) == MARBLE_GPIO_VERSION_TRANSPORT);
    assert(f.ends == 1);
    prepare(&f);
    assert(marble_gpio_version_read(&bus, NULL) == MARBLE_GPIO_VERSION_BAD_ARGUMENT);
    assert(f.begins == 0);
    puts("marble GPIO version tests passed (synthetic)");
    return 0;
}
