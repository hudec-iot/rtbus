// SPDX-License-Identifier: MPL-2.0
// NUCLEO-WBA65RI: disconnect peripherals, jumper D11 (PC3) to D12 (PA9).
#include <Arduino.h>
#include <SPI.h>

static int setupError;

void setup() {
    Serial.begin(115200);
    SPI.begin();
    setupError = SPI.lastError();
}

static void printHexByte(uint8_t value) {
    if (value < 16) Serial.print('0');
    Serial.print(value, 16);
}

static void runLoopback(uint32_t hz) {
    const uint8_t pattern[] = {0x00, 0xFF, 0x55, 0xAA, 0xA5, 0x5A, 0x01, 0x80};
    uint8_t data[sizeof(pattern)];
    unsigned passed = 0;
    SPI.beginTransaction(SPISettings(hz, MSBFIRST, SPI_MODE0));
    int err = SPI.lastError();
    for (unsigned n = 0; n < 100 && !err; ++n) {
        // Start with different bytes so a failed transfer cannot reuse a prior frame.
        for (unsigned i = 0; i < sizeof(data); ++i) {
            data[i] = pattern[(i + n) % sizeof(pattern)];
        }
        SPI.transfer(data, sizeof(data));
        err = SPI.lastError();
        if (err) break;
        unsigned i = 0;
        while (i < sizeof(data) && data[i] == pattern[(i + n) % sizeof(pattern)]) ++i;
        if (i == sizeof(data)) {
            ++passed;
        } else if (passed == n) {
            Serial.print("First mismatch TX=0x");
            printHexByte(pattern[(i + n) % sizeof(pattern)]);
            Serial.print(" RX=0x");
            printHexByte(data[i]);
            Serial.println();
        }
    }
    SPI.endTransaction();
    Serial.print(hz);
    Serial.print(" Hz ");
    if (err) {
        Serial.print("SPI error ");
        Serial.println(err);
    } else {
        Serial.print(passed);
        Serial.println(passed == 100 ? "/100 PASS" : "/100 FAIL");
    }
}

void loop() {
    if (setupError) {
        Serial.print("SPI setup error ");
        Serial.println(setupError);
    } else {
        runLoopback(500000);
        runLoopback(1000000);
    }
    delay(1000);
}
