/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <Arduino.h>

#define SPI_HAS_TRANSACTION 1
#define SPI_MODE0 0
#define SPI_MODE1 RTBUS_SPI_CPHA
#define SPI_MODE2 RTBUS_SPI_CPOL
#define SPI_MODE3 (RTBUS_SPI_CPOL | RTBUS_SPI_CPHA)

class SPISettings {
    friend class SPIClass;
    uint32_t hz;
    uint8_t order;
    uint8_t mode;

public:
    constexpr SPISettings(uint32_t clock = 4000000U, uint8_t bitOrder = MSBFIRST,
                          uint8_t dataMode = SPI_MODE0)
        : hz(clock), order(bitOrder), mode(dataMode) {}
};

class SPIClass {
public:
    void begin();
    void end();
    void beginTransaction(SPISettings settings);
    void endTransaction();
    uint8_t transfer(uint8_t value);
    uint16_t transfer16(uint16_t value);
    void transfer(void *buffer, size_t count);
    int lastError() const { return error; }

private:
    SPISettings settings;
    bool started = false;
    int error = 0;
};

extern SPIClass SPI;
