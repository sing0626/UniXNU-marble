/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "marble_gpio_spi_tlmm.h"

#include <stddef.h>
#include <string.h>

/*
 * Field positions cross-checked against MiCode Xiaomi marble-s-oss
 * pinctrl-cape.h at HEAD 48952ed36228217531482b39d5bef13e7fd808ec:
 * mux_bit=2, pull_bit=0, drv_bit=6, oe_bit=9, in_bit=0, out_bit=1.
 * This records board register layout only; no Linux implementation is copied.
 */
enum {
	TLMM_GPIO_COUNT = 6,
	TLMM_OUTPUT_COUNT = 4,
	TLMM_CFG_MUX_MASK = 0x0000003cu, /* Cape mux field: bits 5:2. */
	TLMM_CFG_OE_MASK = 0x00000200u,  /* Cape output-enable bit 9. */
	TLMM_CFG_PULL_MASK = 0x00000003u,/* Cape pull field: bits 1:0. */
	TLMM_IO_INPUT_MASK = 0x00000001u,
	TLMM_IO_OUTPUT_MASK = 0x00000002u,
	TLMM_CFG_OWNED_MASK = TLMM_CFG_MUX_MASK | TLMM_CFG_OE_MASK
};

static int
read_word(marble_gpio_spi_tlmm *tlmm, uint32_t offset, uint32_t *value)
{
	if (tlmm->callbacks->read32(tlmm->context, offset, value) != 0 ||
	    *value == UINT32_MAX) {
		return -1;
	}
	return 0;
}

static int
write_verify_mask(marble_gpio_spi_tlmm *tlmm, uint32_t offset,
	uint32_t wanted, uint32_t mask)
{
	uint32_t observed;
	if (tlmm->callbacks->write32(tlmm->context, offset, wanted) != 0 ||
	    read_word(tlmm, offset, &observed) != 0 ||
	    (observed & mask) != (wanted & mask))
		return -1;
	return 0;
}

static int
write_cfg_owned(marble_gpio_spi_tlmm *tlmm, unsigned pin, uint32_t mux,
	int output)
{
	uint32_t offset = MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin);
	uint32_t cfg, wanted;
	if (read_word(tlmm, offset, &cfg) != 0)
		return -1;
	wanted = (cfg & ~TLMM_CFG_OWNED_MASK) |
	    ((mux << 2) & TLMM_CFG_MUX_MASK) |
	    (output ? TLMM_CFG_OE_MASK : 0u);
	return wanted == cfg ? 0 :
	    write_verify_mask(tlmm, offset, wanted, TLMM_CFG_OWNED_MASK);
}

static int
write_output_latch(marble_gpio_spi_tlmm *tlmm, unsigned pin, int high)
{
	uint32_t offset = MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin);
	uint32_t io, wanted;
	if (read_word(tlmm, offset, &io) != 0)
		return -1;
	wanted = high ? (io | TLMM_IO_OUTPUT_MASK) :
	    (io & ~TLMM_IO_OUTPUT_MASK);
	return wanted == io ? 0 :
	    write_verify_mask(tlmm, offset, wanted, TLMM_IO_OUTPUT_MASK);
}

/* Best-effort restore. Every word is reread before its owned bits are merged. */
static int
restore_pins(marble_gpio_spi_tlmm *tlmm)
{
	int failed = 0;
	if (!tlmm->snapshot_valid)
		return 0;
	for (unsigned i = 0; i < TLMM_OUTPUT_COUNT; ++i) {
		unsigned pin = MARBLE_GPIO_SPI_TLMM_FIRST_PIN + i;
		uint32_t offset = MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin);
		uint32_t io;
		if (read_word(tlmm, offset, &io) != 0) {
			failed = 1;
		} else {
			uint32_t wanted = (io & ~TLMM_IO_OUTPUT_MASK) |
			    tlmm->saved_output_latch[i];
			if (wanted != io && write_verify_mask(tlmm, offset, wanted,
			    TLMM_IO_OUTPUT_MASK) != 0)
				failed = 1;
		}
		offset = MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin);
		uint32_t cfg;
		if (read_word(tlmm, offset, &cfg) != 0) {
			failed = 1;
		} else {
			uint32_t wanted = (cfg & ~TLMM_CFG_OWNED_MASK) |
			    (tlmm->saved_cfg[i] & TLMM_CFG_OWNED_MASK);
			if (wanted != cfg && write_verify_mask(tlmm, offset, wanted,
			    TLMM_CFG_OWNED_MASK) != 0)
				failed = 1;
		}
	}
	if (!failed)
		tlmm->snapshot_valid = 0;
	return failed ? -1 : 0;
}

static int
release_ownership(marble_gpio_spi_tlmm *tlmm)
{
	if (!tlmm->acquired)
		return 0;
	if (tlmm->callbacks->release(tlmm->context) != 0)
		return -1;
	tlmm->acquired = 0;
	return 0;
}

static int
preflight_pins(marble_gpio_spi_tlmm *tlmm)
{
	uint32_t cfg[TLMM_GPIO_COUNT];
	uint32_t io[TLMM_GPIO_COUNT];
	for (unsigned i = 0; i < TLMM_GPIO_COUNT; ++i) {
		unsigned pin = MARBLE_GPIO_SPI_TLMM_FIRST_PIN + i;
		if (read_word(tlmm, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin), &cfg[i]) != 0 ||
		    read_word(tlmm, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin), &io[i]) != 0)
			return -1;
	}

	/* Reset GPIO20 must already be released: GPIO, output, latch and pin high. */
	if (((cfg[4] & TLMM_CFG_MUX_MASK) != 0u) ||
	    ((cfg[4] & TLMM_CFG_OE_MASK) == 0u) ||
	    ((io[4] & (TLMM_IO_INPUT_MASK | TLMM_IO_OUTPUT_MASK)) !=
	     (TLMM_IO_INPUT_MASK | TLMM_IO_OUTPUT_MASK)))
		return -1;

	/* Active DTS sets GPIO21 to GPIO input with pull-up; no IRQ writes here. */
	if (((cfg[5] & TLMM_CFG_MUX_MASK) != 0u) ||
	    ((cfg[5] & TLMM_CFG_OE_MASK) != 0u) ||
	    ((cfg[5] & TLMM_CFG_PULL_MASK) != TLMM_CFG_PULL_MASK))
		return -1;

	for (unsigned i = 0; i < TLMM_OUTPUT_COUNT; ++i) {
		tlmm->saved_cfg[i] = cfg[i];
		tlmm->saved_output_latch[i] = io[i] & TLMM_IO_OUTPUT_MASK;
	}
	tlmm->snapshot_valid = 1;
	return 0;
}

static int
tlmm_begin(void *context)
{
	marble_gpio_spi_tlmm *tlmm = (marble_gpio_spi_tlmm *)context;
	if (tlmm == NULL || tlmm->callbacks == NULL || tlmm->active ||
	    tlmm->acquired || tlmm->snapshot_valid ||
	    tlmm->callbacks->read32 == NULL || tlmm->callbacks->write32 == NULL ||
	    tlmm->callbacks->delay_us == NULL || tlmm->callbacks->acquire == NULL ||
	    tlmm->callbacks->release == NULL)
		return -1;

	/* This callback owns exclusivity and independently verifies board readiness. */
	if (tlmm->callbacks->acquire(tlmm->context) != 0)
		return -1;
	tlmm->acquired = 1;
	if (preflight_pins(tlmm) != 0)
		goto fail;

	/* Set the inactive CS latch before routing the pad to GPIO. */
	if (write_output_latch(tlmm, 19u, 1) != 0 ||
	    write_cfg_owned(tlmm, 19u, 0u, 1) != 0)
		goto fail;
	/* Hold CLK/MOSI low before making them GPIO outputs. */
	if (write_output_latch(tlmm, 18u, 0) != 0 ||
	    write_cfg_owned(tlmm, 18u, 0u, 1) != 0 ||
	    write_output_latch(tlmm, 17u, 0) != 0 ||
	    write_cfg_owned(tlmm, 17u, 0u, 1) != 0 ||
	    write_cfg_owned(tlmm, 16u, 0u, 0) != 0)
		goto fail;
	tlmm->active = 1;
	return 0;

fail:
	tlmm->active = 0;
	/* Keep ownership if restoration is incomplete; caller may retry end(). */
	if (restore_pins(tlmm) == 0)
		(void)release_ownership(tlmm);
	return -1;
}

static int
tlmm_set_output(void *context, marble_gpio_spi_pin pin, int high)
{
	marble_gpio_spi_tlmm *tlmm = (marble_gpio_spi_tlmm *)context;
	static const unsigned gpio[3] = { 19u, 18u, 17u };
	if (tlmm == NULL || !tlmm->active || pin < MARBLE_GPIO_SPI_CS ||
	    pin > MARBLE_GPIO_SPI_MOSI || (high != 0 && high != 1))
		return -1;
	return write_output_latch(tlmm, gpio[pin], high);
}

static int
tlmm_sample_miso(void *context, unsigned *bit)
{
	marble_gpio_spi_tlmm *tlmm = (marble_gpio_spi_tlmm *)context;
	uint32_t io;
	if (tlmm == NULL || bit == NULL || !tlmm->active ||
	    read_word(tlmm, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(16u), &io) != 0)
		return -1;
	*bit = (io & TLMM_IO_INPUT_MASK) != 0u;
	return 0;
}

static int
tlmm_delay(void *context, unsigned microseconds)
{
	marble_gpio_spi_tlmm *tlmm = (marble_gpio_spi_tlmm *)context;
	if (tlmm == NULL || !tlmm->active)
		return -1;
	return tlmm->callbacks->delay_us(tlmm->context, microseconds);
}

static int
tlmm_end(void *context)
{
	marble_gpio_spi_tlmm *tlmm = (marble_gpio_spi_tlmm *)context;
	if (tlmm == NULL || tlmm->callbacks == NULL)
		return -1;
	tlmm->active = 0;
	if (restore_pins(tlmm) != 0)
		return -1;
	return release_ownership(tlmm);
}

void
marble_gpio_spi_tlmm_init(marble_gpio_spi_tlmm *tlmm,
	const marble_gpio_spi_tlmm_callbacks *callbacks, void *context)
{
	if (tlmm == NULL)
		return;
	memset(tlmm, 0, sizeof(*tlmm));
	tlmm->callbacks = callbacks;
	tlmm->context = context;
}

const marble_gpio_spi_ops marble_gpio_spi_tlmm_ops = {
	.begin = tlmm_begin,
	.set_output = tlmm_set_output,
	.sample_miso = tlmm_sample_miso,
	.delay_us = tlmm_delay,
	.end = tlmm_end
};
