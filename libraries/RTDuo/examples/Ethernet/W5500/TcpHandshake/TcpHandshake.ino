// SPDX-License-Identifier: MPL-2.0
// NUCLEO-WBA65RI to idle W5500: D10 CS, D11 MOSI, D12 MISO, D13 SCK.
// Remove the loopback jumper. Connect common GND and power the module.
// Dedicated W5500, socket 0. Check the local IP and MAC before connecting.
// FINS/TCP node negotiation only. No PLC memory commands.
#include <SPI.h>

int setupError;
static const char *failure;

static int setCS(int level) {
    digitalWrite(SS, level);
    int err = arduinoLastError();
    if (!err) {
        int actual = digitalRead(SS);
        err = arduinoLastError();
        if (!err && actual != level) err = -1;
    }
    if (err) failure = level == LOW ? "CS LOW" : "CS HIGH";
    return err;
}

void setup() {
    Serial.begin(115200);
    failure = "CS pinMode";
    pinMode(SS, OUTPUT);
    setupError = arduinoLastError();
    if (!setupError) {
        setupError = setCS(HIGH);
    }
    if (!setupError) {
        failure = "SPI.begin";
        SPI.begin();
        setupError = SPI.lastError();
    }
}

// W5500 variable-length mode. Keep CS low across the header and payload.
static int exchangeVDM(uint32_t hz, uint8_t block, uint16_t address,
                       const uint8_t *tx, uint8_t *rx, size_t count) {
    uint8_t frame[3 + 24] = {
        uint8_t(address >> 8), uint8_t(address),
        uint8_t((block << 3) | (tx ? 0x04 : 0x00))
    };
    if (count > sizeof(frame) - 3) {
        failure = "register length";
        return -RTBUS_EINVAL;
    }
    if (tx) for (size_t i = 0; i < count; ++i) frame[i + 3] = tx[i];
    failure = "SPI.beginTransaction";
    SPI.beginTransaction(SPISettings(hz, MSBFIRST, SPI_MODE0));
    int err = SPI.lastError();
    if (!err) {
        err = setCS(LOW);
    }
    if (!err) {
        failure = "SPI.transfer";
        SPI.transfer(frame, count + 3);
        err = SPI.lastError();
    }
    int releaseError = setCS(HIGH);
    SPI.endTransaction();
    if (releaseError || err) return releaseError ? releaseError : err;
    if (rx) for (size_t i = 0; i < count; ++i) rx[i] = frame[i + 3];
    return 0;
}

static int readCommon(uint32_t hz, uint16_t address, uint8_t *data, size_t count) {
    return exchangeVDM(hz, 0, address, nullptr, data, count);
}

static void hexByte(uint8_t value) {
    if (value < 16) Serial.print('0');
    Serial.print(value, 16);
}

static void printIP(const uint8_t *ip) {
    for (unsigned i = 0; i < 4; ++i) {
        if (i) Serial.print('.');
        Serial.print(ip[i], 10);
    }
    Serial.println();
}

static void deviceInfo() {
    const uint32_t hz = 1000000;
    uint8_t net[19], phy, retry[3];
    // MR, GAR, SUBR, SHAR and SIPR occupy 0x0000 through 0x0012.
    int err = readCommon(hz, 0x0000, net, sizeof(net));
    if (!err) err = readCommon(hz, 0x0019, retry, sizeof(retry));
    if (!err) err = readCommon(hz, 0x002E, &phy, 1);
    if (err) {
        Serial.print(failure);
        Serial.print(" register read error ");
        Serial.println(err);
        return;
    }
    Serial.print("W5500 MR=0x");
    hexByte(net[0]);
    Serial.print(" PHYCFGR=0x");
    hexByte(phy);
    if (phy & 0x01) {
        Serial.print(phy & 0x02 ? " LINK UP 100 Mbps" : " LINK UP 10 Mbps");
        Serial.println(phy & 0x04 ? " full duplex" : " half duplex");
    } else {
        Serial.println(" LINK DOWN");
    }
    Serial.print("SHAR MAC: ");
    for (unsigned i = 9; i < 15; ++i) {
        if (i != 9) Serial.print(':');
        hexByte(net[i]);
    }
    Serial.println();
    Serial.print("SIPR IP: ");
    printIP(net + 15);
    Serial.print("SUBR mask: ");
    printIP(net + 5);
    Serial.print("GAR gateway: ");
    printIP(net + 1);
    Serial.print("RTR (100 us units): ");
    Serial.print((uint16_t(retry[0]) << 8) | retry[1]);
    Serial.print(" RCR: ");
    Serial.println(retry[2], 10);
}

static bool probe(uint32_t hz) {
    unsigned matches = 0;
    Serial.print(hz);
    Serial.print(" Hz VERSIONR:");
    for (unsigned i = 0; i < 10; ++i) {
        uint8_t version;
        int err = readCommon(hz, 0x0039, &version, 1);
        if (err) {
            Serial.print(" ");
            Serial.print(failure);
            Serial.print(" error ");
            Serial.println(err);
            return false;
        }
        if (version == 0x04) ++matches;
        Serial.print(' ');
        hexByte(version);
    }
    Serial.print("  matches=");
    Serial.print(matches);
    Serial.println(matches == 10 ? "/10 PASS" : "/10 FAIL");
    return matches == 10;
}

// Common registers GAR, SUBR, SHAR and SIPR in wire order.
static const uint8_t networkConfig[] = {
    0, 0, 0, 0,                    // No gateway needed on this subnet
    255, 255, 255, 0,
    0x02, 0x52, 0x54, 0x42, 0x00, 0x03,
    192, 168, 1, 3
};
static const uint8_t plcIP[] = {192, 168, 1, 10};
static const uint16_t plcPort = 9600;
static const uint8_t socketRegs = 1, socketTX = 2, socketRX = 3;
static const uint16_t snCR = 1, snIR = 2, snSR = 3;
static const uint16_t txFree = 0x20, txWrite = 0x24, rxSize = 0x26, rxRead = 0x28;
static uint16_t sourcePort = 49152;

static bool writeBlock(uint8_t block, uint16_t addr, const uint8_t *bytes, size_t n) {
    return exchangeVDM(1000000, block, addr, bytes, nullptr, n) == 0;
}

static bool readSocket(uint16_t addr, uint8_t &value) {
    return exchangeVDM(1000000, socketRegs, addr, nullptr, &value, 1) == 0;
}

static bool writeSocket(uint16_t addr, uint8_t value) {
    return writeBlock(socketRegs, addr, &value, 1);
}

static bool readWord(uint16_t addr, uint16_t &value) {
    uint8_t bytes[2];
    if (exchangeVDM(1000000, socketRegs, addr, nullptr, bytes, 2)) return false;
    value = (uint16_t(bytes[0]) << 8) | bytes[1];
    return true;
}

static bool writeWord(uint16_t addr, uint16_t value) {
    uint8_t bytes[] = {uint8_t(value >> 8), uint8_t(value)};
    return writeBlock(socketRegs, addr, bytes, 2);
}

static bool socketCommand(uint8_t cmd) {
    if (!writeSocket(snCR, cmd)) return false;
    unsigned long start = millis();
    do {
        uint8_t pending;
        if (!readSocket(snCR, pending)) return false;
        if (!pending) return true;
        delay(1);
    } while (millis() - start < 250);
    failure = "socket command timeout";
    return false;
}

static bool configureNetwork() {
    uint8_t actual[sizeof(networkConfig)];
    if (!socketCommand(0x10) || !writeSocket(snIR, 0x1F) ||
        !writeBlock(0, 1, networkConfig, sizeof(networkConfig)) ||
        readCommon(1000000, 1, actual, sizeof(actual))) return false;
    for (size_t i = 0; i < sizeof(actual); ++i) {
        if (actual[i] != networkConfig[i]) {
            failure = "network register readback";
            return false;
        }
    }
    return true;
}

static bool connectPLC() {
    uint8_t status, flags;
    if (++sourcePort < 49152) sourcePort = 49152;
    if (!writeSocket(0, 1) || !writeWord(4, sourcePort) ||
        !socketCommand(0x01) || !readSocket(snSR, status)) return false;
    if (status != 0x13) {
        failure = "socket OPEN";
        return false;
    }
    if (!writeBlock(socketRegs, 0x0C, plcIP, 4) || !writeWord(0x10, plcPort) ||
        !socketCommand(0x04)) return false;
    unsigned long start = millis();
    do {
        if (!readSocket(snSR, status) || !readSocket(snIR, flags)) return false;
        if (status == 0x17) return true;
        if (status == 0 || (flags & 0x08)) break;
        delay(5);
    } while (millis() - start < 5000);
    failure = "TCP CONNECT";
    return false;
}

// The counters can change between the two bytes of a register read.
static bool waitBytes(uint16_t reg, uint16_t needed, unsigned long start) {
    do {
        uint16_t a, b;
        uint8_t flags, status;
        if (!readWord(reg, a) || !readWord(reg, b)) return false;
        if (a == b && a >= needed) return true;
        if (!readSocket(snIR, flags) || !readSocket(snSR, status)) return false;
        if ((flags & 0x08) || status != 0x17) break;
        delay(2);
    } while (millis() - start < 5000);
    failure = reg == txFree ? "TCP TX space" : "FINS response timeout or disconnect";
    return false;
}

static uint32_t big32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | p[3];
}

static bool negotiateNodes() {
    // Python struct.pack(">4sIIII", b"FINS", 12, 0, 0, 0): automatic client node.
    static const uint8_t request[20] = {'F','I','N','S', 0,0,0,12};
    uint16_t ptr;
    if (!waitBytes(txFree, sizeof(request), millis()) || !readWord(txWrite, ptr) ||
        !writeBlock(socketTX, ptr, request, sizeof(request)) ||
        !writeWord(txWrite, ptr + sizeof(request)) || !socketCommand(0x20)) return false;

    // Peek at the TCP header first. A rejection may have no node fields.
    unsigned long start = millis();
    uint8_t reply[24];
    if (!waitBytes(rxSize, 8, start) || !readWord(rxRead, ptr) ||
        exchangeVDM(1000000, socketRX, ptr, nullptr, reply, 8)) return false;
    uint32_t length = big32(reply + 4);
    if (big32(reply) != 0x46494E53UL || (length != 8 && length != 16)) {
        failure = "invalid FINS header";
        return false;
    }
    if (!waitBytes(rxSize, 8 + length, start) ||
        exchangeVDM(1000000, socketRX, ptr + 8, nullptr, reply + 8, length) ||
        !writeWord(rxRead, ptr + 8 + length) || !socketCommand(0x40)) return false;
    uint32_t error = big32(reply + 12);
    if (big32(reply + 8) != 1 || error || length != 16) {
        Serial.print("FINS error=0x");
        Serial.println(error, 16);
        failure = "FINS node response";
        return false;
    }
    uint32_t client = big32(reply + 16), server = big32(reply + 20);
    if (!client || client > 254 || !server || server > 254) {
        failure = "invalid FINS node";
        return false;
    }
    Serial.print("FINS handshake PASS  Client Node=");
    Serial.print(client);
    Serial.print(" Server Node=");
    Serial.println(server);
    return true;
}

void loop() {
    static bool passed;
    if (passed) {
        Serial.println("FINS handshake passed. Socket closed. Reset to repeat.");
        delay(5000);
        return;
    }
    if (setupError) {
        Serial.print(failure);
        Serial.print(" setup error ");
        Serial.println(setupError);
        delay(5000);
        return;
    }
    if (!probe(500000) || !probe(1000000)) {
        delay(3000);
        return;
    }
    uint8_t phy;
    int phyError = readCommon(1000000, 0x2E, &phy, 1);
    if (phyError) {
        Serial.print("PHYCFGR read failed: ");
        Serial.print(failure);
        Serial.print(" error ");
        Serial.println(phyError);
        delay(2000);
        return;
    }
    Serial.print("PHYCFGR=0x");
    hexByte(phy);
    if (!(phy & 1)) {
        Serial.println(" LINK DOWN");
        delay(2000);
        return;
    }
    Serial.println(" LINK UP");
    if (configureNetwork()) {
        deviceInfo();
        Serial.println("Connecting to PLC 192.168.1.10:9600");
        if (connectPLC()) {
            Serial.println("TCP connected");
            passed = negotiateNodes();
        }
    }
    if (!passed) {
        Serial.print("FAIL: ");
        Serial.println(failure);
        uint8_t status, flags;
        if (readSocket(snSR, status) && readSocket(snIR, flags)) {
            Serial.print("Sn_SR=0x");
            hexByte(status);
            Serial.print(" Sn_IR=0x");
            hexByte(flags);
            Serial.println();
        }
    }
    if (passed) {
        socketCommand(0x08); // DISCON
        delay(100);
    }
    if (!socketCommand(0x10)) {
        Serial.println("Socket close failed");
        passed = false;
    }
    delay(5000);
}
