/* SPDX-License-Identifier: MIT */
#ifndef MARBLE_GPIO_VERSION_H
#define MARBLE_GPIO_VERSION_H
#ifdef __cplusplus
extern "C" {
#endif
#include "marble_gpio_spi.h"

#define MARBLE_GOODIX_VERSION_ADDRESS 0x10014u
#define MARBLE_GOODIX_VERSION_BYTES 28u

typedef enum {
    MARBLE_GPIO_VERSION_OK = 0,
    MARBLE_GPIO_VERSION_BAD_ARGUMENT,
    MARBLE_GPIO_VERSION_TRANSPORT,
    MARBLE_GPIO_VERSION_EMPTY,
    MARBLE_GPIO_VERSION_CHECKSUM
} marble_gpio_version_status;

/* Exactly one read; no confirmation-register write, reset or firmware upload.
 * Version output is unchanged on failure. No PID string is treated as proof of
 * panel compatibility, and this does not enable report polling or HID input. */
marble_gpio_version_status marble_gpio_version_read(marble_gpio_spi_bus *bus,
    uint8_t version[MARBLE_GOODIX_VERSION_BYTES]);
#ifdef __cplusplus
}
#endif
#endif
