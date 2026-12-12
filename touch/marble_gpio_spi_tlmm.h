/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MARBLE_GPIO_SPI_TLMM_H
#define MARBLE_GPIO_SPI_TLMM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "marble_gpio_spi.h"

/* Cape TLMM register offsets within the GPIO16..21 mapping window. */
#define MARBLE_GPIO_SPI_TLMM_FIRST_PIN 16u
#define MARBLE_GPIO_SPI_TLMM_LAST_PIN 21u
#define MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin) \
	(((uint32_t)(pin) - MARBLE_GPIO_SPI_TLMM_FIRST_PIN) * 0x1000u)
#define MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin) \
	(MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin) + 4u)
#define MARBLE_GPIO_SPI_TLMM_MAP_SIZE 0x6000u

/*
 * Platform callbacks are deliberately narrow. acquire() must establish
 * exclusive pin ownership and independently confirm that the board rails
 * are already on and reset is already released. On acquire failure the
 * provider must retain no lease; on release failure it must retain the lease
 * so an explicit cleanup retry can release it. This adapter never controls
 * reset, IRQ, regulators, clocks, or SPI controller state.
 */
typedef struct {
	int (*read32)(void *context, uint32_t offset, uint32_t *value);
	int (*write32)(void *context, uint32_t offset, uint32_t value);
	int (*delay_us)(void *context, unsigned microseconds);
	int (*acquire)(void *context);
	int (*release)(void *context);
} marble_gpio_spi_tlmm_callbacks;

typedef struct {
	const marble_gpio_spi_tlmm_callbacks *callbacks;
	void *context;
	uint32_t saved_cfg[4];
	uint32_t saved_output_latch[4];
	int acquired;
	int snapshot_valid;
	int active;
} marble_gpio_spi_tlmm;

/*
 * Initialize caller-owned, zero-initialized or otherwise unused context.
 * Keep this object and its callback context alive until both acquired and
 * snapshot_valid are clear. A begin/end failure may intentionally retain the
 * ownership lease and saved state; there is no hidden restore or retry.
 * With active cleared, end() may be called explicitly to retry restoration
 * and/or release. Do not discard or reinitialize a context while either state
 * flag remains set.
 */
void marble_gpio_spi_tlmm_init(marble_gpio_spi_tlmm *tlmm,
	const marble_gpio_spi_tlmm_callbacks *callbacks, void *context);

/* Pass this ops table and the initialized context to marble_gpio_spi_bus. */
extern const marble_gpio_spi_ops marble_gpio_spi_tlmm_ops;

#ifdef __cplusplus
}
#endif

#endif
