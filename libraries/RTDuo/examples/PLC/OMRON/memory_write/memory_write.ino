// SPDX-License-Identifier: MPL-2.0
// NUCLEO-WBA65RI to idle W5500: D10 CS, D11 MOSI, D12 MISO, D13 SCK.
// Remove the loopback jumper. Connect common GND and power the module.
// Dedicated W5500, socket 0. Check the local IP and MAC before connecting.
// OMRON CJ2M: equivalent to testbench/fins_memory_write_test.py.
// Use only with D10000 and D10001 reserved for testing. No automatic writes.
// Send WRITE with a newline to write, then y to restore or n to retain.
// The original values are held in RAM only. Record them before confirming.
// Open Serial at 115200. Adjust networkConfig and plcIP for your network.
#include <Arduino.h>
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
    // Static storage keeps the SPI frame off the native thread stack.
    static uint8_t frame[3 + 90];
    frame[0] = uint8_t(address >> 8);
    frame[1] = uint8_t(address);
    frame[2] = uint8_t((block << 3) | (tx ? 0x04 : 0x00));
    if (count > sizeof(frame) - 3) {
        failure = "register length";
        return -RTBUS_EINVAL;
    }
    for (size_t i = 0; i < count; ++i) frame[i + 3] = tx ? tx[i] : 0;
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

static constexpr uint16_t startAddress = 10000;
static const uint16_t testValues[2] = {0x1234, 0x5678};
static uint8_t reply[34]; // 30-byte response header plus two DM words
static size_t replySize;

// TCP may deliver a frame in segments. Peek at the length, then acknowledge
// only the complete frame, leaving any subsequent bytes in the W5500.
static bool transact(const uint8_t *request, uint16_t size, uint32_t command) {
    uint16_t ptr;
    if (!waitBytes(txFree, size, millis()) || !readWord(txWrite, ptr) ||
        !writeBlock(socketTX, ptr, request, size) ||
        !writeWord(txWrite, ptr + size) || !socketCommand(0x20)) return false;

    unsigned long start = millis();
    if (!waitBytes(rxSize, 8, start) || !readWord(rxRead, ptr) ||
        exchangeVDM(1000000, socketRX, ptr, nullptr, reply, 8)) return false;
    uint32_t length = big32(reply + 4);
    if (big32(reply) != 0x46494E53UL || length < 8 || length > sizeof(reply) - 8) {
        failure = "invalid FINS/TCP header or length";
        return false;
    }
    replySize = 8 + length;
    if (!waitBytes(rxSize, replySize, start) ||
        exchangeVDM(1000000, socketRX, ptr + 8, nullptr, reply + 8, length) ||
        !writeWord(rxRead, ptr + replySize) || !socketCommand(0x40)) return false;
    if (big32(reply + 8) != command || big32(reply + 12) != 0) {
        Serial.print("TCP command=0x");
        Serial.print(big32(reply + 8), 16);
        Serial.print(" error=0x");
        Serial.println(big32(reply + 12), 16);
        failure = "FINS/TCP response";
        return false;
    }
    return true;
}

static uint8_t clientNode, serverNode;

static bool negotiateNodes() {
    static const uint8_t handshake[20] = {'F','I','N','S', 0,0,0,12};
    if (!transact(handshake, sizeof(handshake), 1)) return false;
    if (replySize != 24) {
        failure = "node response length";
        return false;
    }
    uint32_t client = big32(reply + 16), server = big32(reply + 20);
    if (!client || client > 254 || !server || server > 254) {
        failure = "invalid node address";
        return false;
    }
    Serial.print("FINS handshake PASS  Client Node=");
    Serial.print(client);
    Serial.print(" Server Node=");
    Serial.println(server);

    clientNode = client;
    serverNode = server;
    return true;
}

// Exactly two DM words. A null source selects Memory Area Read.
static bool exchangeDM(uint8_t sid, const uint16_t *source, uint16_t *result) {
    const uint8_t command = source ? 0x02 : 0x01;
    uint8_t request[38] = {
        'F','I','N','S', 0,0,0,uint8_t(source ? 30 : 26), 0,0,0,2, 0,0,0,0,
        0x80,0,2, 0,serverNode,0, 0,clientNode,0, sid,
        0x01,command,0x82, uint8_t(startAddress >> 8),uint8_t(startAddress),0,0,2
    };
    if (source) {
        for (unsigned i = 0; i < 2; ++i) {
            request[34 + 2*i] = uint8_t(source[i] >> 8);
            request[35 + 2*i] = uint8_t(source[i]);
        }
    }
    if (!transact(request, source ? 38 : 34, 2)) return false;
    const uint8_t *fins = reply + 16;
    if (replySize < 30 || !(fins[0] & 0x40) || fins[4] != clientNode ||
        fins[7] != serverNode || fins[9] != sid || fins[10] != 1 || fins[11] != command) {
        failure = "FINS response header mismatch";
        return false;
    }
    if (fins[12] || fins[13]) {
        Serial.print("FINS End Code=0x");
        hexByte(fins[12]);
        hexByte(fins[13]);
        Serial.println();
        failure = "PLC rejected command";
        return false;
    }
    if (replySize != (source ? 30U : 34U)) {
        failure = "unexpected DM response length";
        return false;
    }
    if (!source) {
        result[0] = (uint16_t(fins[14]) << 8) | fins[15];
        result[1] = (uint16_t(fins[16]) << 8) | fins[17];
    }
    return true;
}

static void showWords(const char *label, const uint16_t *words) {
    Serial.println(label);
    for (unsigned i = 0; i < 2; ++i) {
        Serial.print('D');
        Serial.print(startAddress + i);
        Serial.print(" = 0x");
        hexByte(words[i] >> 8);
        hexByte(uint8_t(words[i]));
        Serial.print(" (");
        Serial.print(words[i]);
        Serial.println(')');
    }
}

static bool sameWords(const uint16_t *a, const uint16_t *b) {
    return a[0] == b[0] && a[1] == b[1];
}

// Accept only an exact, complete line. Never reuse buffered input for a prompt.
static bool confirmLine(const char *prompt, const char *expected) {
    while (Serial.available() > 0) Serial.read();
    Serial.println(prompt);
    unsigned pos = 0;
    unsigned long start = millis();
    while (millis() - start < 60000) {
        int c = Serial.read();
        if (c < 0) {
            delay(10);
            continue;
        }
        if (c == '\r' || c == '\n') return pos && !expected[pos];
        if (!expected[pos] || c != expected[pos]) return false;
        ++pos;
    }
    return false;
}

static bool writeAndVerify(uint8_t sid, const uint16_t *before, const uint16_t *after) {
    uint16_t current[2];
    // Recheck after operator input. This is not an atomic PLC interlock.
    if (!exchangeDM(sid, nullptr, current)) return false;
    if (!sameWords(current, before)) {
        showWords("Changed during confirmation", current);
        failure = "DM changed, skipping write";
        return false;
    }
    if (!exchangeDM(sid + 1, after, nullptr) ||
        !exchangeDM(sid + 2, nullptr, current)) return false;
    showWords("Readback", current);
    if (!sameWords(current, after)) {
        failure = "DM readback mismatch";
        return false;
    }
    return true;
}

static bool runWriteTest() {
    uint16_t original[2];
    if (!negotiateNodes() || !exchangeDM(1, nullptr, original)) return false;
    showWords("Original values (record before writing)", original);
    showWords("Proposed test values", testValues);
    if (sameWords(original, testValues)) {
        Serial.println("Already matches test data. No write.");
        return true;
    }
    Serial.println("Confirm D10000 and D10001 are reserved for this test.");
    if (!confirmLine("Send WRITE + newline within 60 s to modify PLC memory.", "WRITE")) {
        Serial.println("Cancelled. No write.");
        return true;
    }
    if (!writeAndVerify(2, original, testValues)) {
        showWords("Check PLC manually. Original values", original);
        return false;
    }
    Serial.println("Memory write and readback PASS");
    if (!confirmLine("Restore originals? Send y + newline within 60 s. Default: keep test values.", "y")) {
        Serial.println("Test values retained.");
        return true;
    }
    if (!writeAndVerify(5, testValues, original)) {
        showWords("Check PLC manually. Original values", original);
        return false;
    }
    Serial.println("Restore and readback PASS");
    return true;
}

void loop() {
    static bool finished;
    if (finished) {
        delay(1000);
        return;
    }
    if (setupError) {
        Serial.print(failure);
        Serial.print(" setup error ");
        Serial.println(setupError);
        delay(3000);
        return;
    }
    if (!probe(1000000)) {
        delay(2000);
        return;
    }
    uint8_t phy;
    if (readCommon(1000000, 0x2E, &phy, 1) || !(phy & 1)) {
        Serial.println("Waiting for Ethernet link");
        delay(2000);
        return;
    }
    finished = true;
    if (configureNetwork() && connectPLC()) {
        Serial.println("TCP connected");
        if (!runWriteTest()) {
            Serial.print("FAIL: ");
            Serial.println(failure);
        }
        socketCommand(0x08);
        delay(100);
    } else {
        Serial.print("FAIL: ");
        Serial.println(failure);
    }
    if (!socketCommand(0x10)) Serial.println("Socket close failed");
    Serial.println("Reset to repeat.");
}
