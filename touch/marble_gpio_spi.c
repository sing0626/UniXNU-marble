/* SPDX-License-Identifier: MIT
 * Original transport implementation based on reviewed BERLIN_D framing facts;
 * no peer implementation code is copied. See the provenance note in the
 * public header.
 */
#include "marble_gpio_spi.h"

#include <stdint.h>

enum {
    MARBLE_GPIO_SPI_ERROR = -1,
    MARBLE_GPIO_SPI_BAD_ARGUMENT = -2,
    MARBLE_GPIO_SPI_BAD_FRAME = -3,
    MARBLE_GPIO_SPI_ALIAS = -4
};

static int
ranges_overlap(const void *a, size_t a_len, const void *b, size_t b_len)
{
    uintptr_t a_start = (uintptr_t)a;
    uintptr_t b_start = (uintptr_t)b;

    if (a_len > UINTPTR_MAX - a_start || b_len > UINTPTR_MAX - b_start) {
        return 1;
    }
    return a_start < b_start + b_len && b_start < a_start + a_len;
}

static int
valid_read_frame(const uint8_t *tx, size_t length)
{
    uint32_t address;
    size_t payload_length;

    if (length < 9u || length > MARBLE_GPIO_SPI_MAX_TRANSFER || tx[0] != 0xf1u) {
        return 0;
    }
    if (tx[5] != 0xffu || tx[6] != 0xffu || tx[7] != 0xffu) {
        return 0;
    }
    for (size_t i = 8u; i < length; ++i) {
        if (tx[i] != 0xffu) {
            return 0;
        }
    }
    address = ((uint32_t)tx[1] << 24) | ((uint32_t)tx[2] << 16) |
        ((uint32_t)tx[3] << 8) | (uint32_t)tx[4];
    payload_length = length - 8u;
    return (uint64_t)address + (uint64_t)payload_length - 1u <= UINT32_MAX;
}

/* Cleanup always attempts both safe GPIO levels and end(), even if one
 * callback fails. A cleanup failure makes the whole transfer fail. */
static int
cleanup(const marble_gpio_spi_ops *ops, void *context)
{
    int failed = 0;

    if (ops->set_output(context, MARBLE_GPIO_SPI_CS, 1) != 0) {
        failed = 1;
    }
    if (ops->set_output(context, MARBLE_GPIO_SPI_CLK, 0) != 0) {
        failed = 1;
    }
    if (ops->end(context) != 0) {
        failed = 1;
    }
    return failed ? MARBLE_GPIO_SPI_ERROR : 0;
}

static int
valid_ops(const marble_gpio_spi_bus *bus)
{
    const marble_gpio_spi_ops *ops = bus != NULL ? bus->ops : NULL;

    return ops != NULL && ops->begin != NULL && ops->set_output != NULL &&
        ops->sample_miso != NULL && ops->delay_us != NULL && ops->end != NULL;
}

/* Clocks one mode-0 frame between begin() and end(). received may be NULL. */
static int
run_frame(const marble_gpio_spi_bus *bus, const uint8_t *tx, uint8_t *received,
          size_t length)
{
    const marble_gpio_spi_ops *ops = bus->ops;
    int failed = 0;

    if (ops->begin(bus->context) != 0) {
        return MARBLE_GPIO_SPI_ERROR;
    }

    /* Establish inactive mode-0 levels before asserting chip select. */
    if (ops->set_output(bus->context, MARBLE_GPIO_SPI_CS, 1) != 0 ||
        ops->set_output(bus->context, MARBLE_GPIO_SPI_CLK, 0) != 0 ||
        ops->set_output(bus->context, MARBLE_GPIO_SPI_MOSI, 0) != 0 ||
        ops->set_output(bus->context, MARBLE_GPIO_SPI_CS, 0) != 0) {
        failed = 1;
        goto done;
    }
    /* Minimum 1 us CS setup before the first active clock edge. */
    if (ops->delay_us(bus->context, MARBLE_GPIO_SPI_HALF_PERIOD_US) != 0) {
        failed = 1;
        goto done;
    }

    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = 0;

        for (unsigned bit_index = 0; bit_index < 8u; ++bit_index) {
            unsigned bit = (unsigned)((tx[i] >> (7u - bit_index)) & 1u);
            unsigned sampled = 0;

            if (ops->set_output(bus->context, MARBLE_GPIO_SPI_CLK, 0) != 0 ||
                ops->set_output(bus->context, MARBLE_GPIO_SPI_MOSI,
                                (int)bit) != 0 ||
                ops->delay_us(bus->context,
                              MARBLE_GPIO_SPI_HALF_PERIOD_US) != 0 ||
                ops->set_output(bus->context, MARBLE_GPIO_SPI_CLK, 1) != 0 ||
                ops->delay_us(bus->context,
                              MARBLE_GPIO_SPI_HALF_PERIOD_US) != 0 ||
                ops->sample_miso(bus->context, &sampled) != 0 || sampled > 1u) {
                failed = 1;
                goto done;
            }
            byte = (uint8_t)((byte << 1) | sampled);
        }
        if (received != NULL) {
            received[i] = byte;
        }
    }

    /* End mode 0 explicitly and hold CLK low for at least 1 us before CS rises. */
    if (ops->set_output(bus->context, MARBLE_GPIO_SPI_CLK, 0) != 0 ||
        ops->delay_us(bus->context, MARBLE_GPIO_SPI_HALF_PERIOD_US) != 0) {
        failed = 1;
        goto done;
    }

done:
    if (cleanup(ops, bus->context) != 0) {
        failed = 1;
    }
    return failed ? MARBLE_GPIO_SPI_ERROR : 0;
}

int
marble_gpio_spi_transfer(void *context, const uint8_t *tx, uint8_t *rx,
                         size_t length)
{
    marble_gpio_spi_bus *bus = (marble_gpio_spi_bus *)context;
    uint8_t received_bytes[MARBLE_GPIO_SPI_MAX_TRANSFER];

    if (tx == NULL || rx == NULL || !valid_ops(bus)) {
        return MARBLE_GPIO_SPI_BAD_ARGUMENT;
    }
    if (!valid_read_frame(tx, length)) {
        return MARBLE_GPIO_SPI_BAD_FRAME;
    }
    if (ranges_overlap(tx, length, rx, length)) {
        return MARBLE_GPIO_SPI_ALIAS;
    }
    if (run_frame(bus, tx, received_bytes, length) != 0) {
        return MARBLE_GPIO_SPI_ERROR;
    }
    for (size_t i = 0; i < length; ++i) {
        rx[i] = received_bytes[i];
    }
    return (int)length;
}

int
marble_gpio_spi_ack(void *context, uint32_t address)
{
    marble_gpio_spi_bus *bus = (marble_gpio_spi_bus *)context;
    const uint8_t frame[6] = {
        0xf0u, (uint8_t)(address >> 24), (uint8_t)(address >> 16),
        (uint8_t)(address >> 8), (uint8_t)address, 0x00u
    };

    if (!valid_ops(bus)) {
        return MARBLE_GPIO_SPI_BAD_ARGUMENT;
    }
    return run_frame(bus, frame, NULL, sizeof(frame));
}
