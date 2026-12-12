/* SPDX-License-Identifier: MIT
 * Independent orchestration of the existing BERLIN_D framing helper.
 * Address/28-byte U8_LE checksum: local recovered-module branch audit;
 * peer register reads independently corroborate this framing, not our hardware.
 */
#include "marble_gpio_version.h"

marble_gpio_version_status
marble_gpio_version_read(marble_gpio_spi_bus *bus,
    uint8_t version[MARBLE_GOODIX_VERSION_BYTES])
{
    uint8_t tx[36], rx[36], data[MARBLE_GOODIX_VERSION_BYTES];
    unsigned sum = 0, nonzero = 0, nonff = 0;
    if (bus == NULL || version == NULL) return MARBLE_GPIO_VERSION_BAD_ARGUMENT;
    if (goodix9916r_spi_read(marble_gpio_spi_transfer, bus,
            MARBLE_GOODIX_VERSION_ADDRESS, sizeof(data), tx, sizeof(tx),
            rx, sizeof(rx), data, sizeof(data)) != GOODIX9916R_SPI_READ_OK)
        return MARBLE_GPIO_VERSION_TRANSPORT;
    for (size_t i = 0; i < sizeof(data); ++i) {
        nonzero |= data[i];
        nonff |= data[i] ^ 0xffu;
        if (i < sizeof(data) - 2u) sum += data[i];
    }
    if (!nonzero || !nonff) return MARBLE_GPIO_VERSION_EMPTY;
    if ((sum & 0xffffu) != ((unsigned)data[26] | ((unsigned)data[27] << 8)))
        return MARBLE_GPIO_VERSION_CHECKSUM;
    for (size_t i = 0; i < sizeof(data); ++i) version[i] = data[i];
    return MARBLE_GPIO_VERSION_OK;
}
