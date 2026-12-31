/* SPDX-License-Identifier: MPL-2.0 */
#include "SPI.h"

SPIClass SPI;

void SPIClass::begin()
{
    settings = SPISettings();
    error = runtime_spi_transfer(settings.hz, 0, nullptr, 0);
    started = error == 0;
}

void SPIClass::end()
{
    started = false;
    settings = SPISettings();
}

void SPIClass::beginTransaction(SPISettings config)
{
    settings = config;
    error = !started || !config.hz || config.order > MSBFIRST ||
            config.mode > SPI_MODE3 ? -RTBUS_EINVAL : 0;
}

void SPIClass::endTransaction()
{
    settings = SPISettings();
}

void SPIClass::transfer(void *buffer, size_t count)
{
    if (!started || !settings.hz || settings.order > MSBFIRST ||
        settings.mode > SPI_MODE3 || (!buffer && count)) {
        error = -RTBUS_EINVAL;
        return;
    }
    uint32_t flags = settings.mode;
    if (settings.order == LSBFIRST) {
        flags |= RTBUS_SPI_LSB_FIRST;
    }
    error = runtime_spi_transfer(settings.hz, flags, static_cast<uint8_t *>(buffer), count);
}

uint8_t SPIClass::transfer(uint8_t value)
{
    transfer(&value, 1);
    return error ? 0 : value;
}

uint16_t SPIClass::transfer16(uint16_t value)
{
    const unsigned high = settings.order == MSBFIRST ? 0 : 1;
    uint8_t bytes[2];
    bytes[high] = value >> 8;
    bytes[1 - high] = value & 0xff;
    transfer(bytes, sizeof(bytes));
    return error ? 0 : (uint16_t(bytes[high]) << 8) | bytes[1 - high];
}
