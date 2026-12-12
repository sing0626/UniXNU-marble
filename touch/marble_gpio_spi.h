/* SPDX-License-Identifier: MIT
 *
 * Bounded GPIO bit-banged SPI mode 0 transport for Goodix BERLIN_D reads.
 * This layer owns no MMIO, power, reset, or board policy; the adapter provides
 * exclusive pins and an already powered, reset-ready controller in begin().
 * Protocol and peer pin facts were independently reviewed in
 * research/reference-jebbranch-marble-20261027/xnu/patches/0089-marble-touch-bitbang.patch
 * and 0091-marble-touch-events.patch; this implementation is original.
 */
#ifndef MARBLE_GPIO_SPI_H
#define MARBLE_GPIO_SPI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "goodix9916r_spi_read.h"

#define MARBLE_GPIO_SPI_MAX_TRANSFER 264u
#define MARBLE_GPIO_SPI_HALF_PERIOD_US 1u

typedef enum {
    MARBLE_GPIO_SPI_CS = 0,
    MARBLE_GPIO_SPI_CLK,
    MARBLE_GPIO_SPI_MOSI
} marble_gpio_spi_pin;

/* begin() acquires exclusive control of the three outputs and MISO, and
 * confirms the board rails/reset are ready. On failure it best-effort restores
 * any state already changed and returns failure; end() is not called after a
 * failed begin. */
typedef struct {
    int (*begin)(void *context);
    int (*set_output)(void *context, marble_gpio_spi_pin pin, int high);
    int (*sample_miso)(void *context, unsigned *bit);
    int (*delay_us)(void *context, unsigned microseconds);
    int (*end)(void *context);
} marble_gpio_spi_ops;

typedef struct {
    const marble_gpio_spi_ops *ops;
    void *context;
} marble_gpio_spi_bus;

/* Compatible with goodix9916r_spi_transfer_fn. The only accepted frame is
 * F1 + BE32(address) + FF FF FF + FF dummy bytes, total 9..264 bytes. Other
 * commands, including writes, are rejected before begin(); the only write is
 * marble_gpio_spi_ack(). Each half-cycle requests a
 * fixed 1 us delay; this is a timing parameter, not a measured bus-rate claim.
 * Returns length on success, otherwise a negative value. TX and RX ranges
 * must not overlap. */
int marble_gpio_spi_transfer(void *context, const uint8_t *tx, uint8_t *rx,
                             size_t length);

/* The only write: clears a consumed BERLIN event by sending exactly
 * F0 + BE32(address) + 00 (one zero data byte, as the controller's event
 * handler does after each report). Returns 0, otherwise a negative value. */
int marble_gpio_spi_ack(void *context, uint32_t address);

#ifdef __cplusplus
}
#endif
#endif
