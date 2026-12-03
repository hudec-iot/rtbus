/* SPDX-License-Identifier: MPL-2.0 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_process.h"
#include "host_serial.h"
#include "key_store/key_store.h"
#include "runtime_hex.h"
#define RTBUS_KEY_DERIVE_ONLY
#include "crypto/signing.c"

#define FLASH_BASE 0x08000000U
#define KEY_ADDRESS 0x08100000U
#define RUNTIME_SIZE (KEY_ADDRESS - FLASH_BASE)
#define PAGE_SIZE 8192U
#define ALIGNED_SIZE(n) (((n) + 15U) & ~15U)
#define OPTION_ADDRESS 0x40022040U
#define OPTION_SIZE 48U
#define DFU_ID "0483:df11"
#define SERIAL_SIZE 128U

static uint8_t runtime[RUNTIME_SIZE];
static size_t page_end[RUNTIME_SIZE / PAGE_SIZE];

static uint32_t read_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int load_record(uint32_t address, const uint8_t *data, size_t size)
{
    size_t offset;
    size_t end;

    if (address < FLASH_BASE) return -1;
    /* Replace the embedded reference key with the selected Arduino signing key. */
    if (address >= KEY_ADDRESS) return 0;
    offset = address - FLASH_BASE;
    if (size > RUNTIME_SIZE - offset) size = RUNTIME_SIZE - offset;
    memcpy(runtime + offset, data, size);
    end = offset + size;
    for (size_t page = offset / PAGE_SIZE; page <= (end - 1U) / PAGE_SIZE; ++page) {
        size_t limit = (page + 1U) * PAGE_SIZE;
        size_t touched_end = end < limit ? end : limit;
        if (page_end[page] < touched_end) page_end[page] = touched_end;
    }
    return 0;
}

static int prepare_image(const char *hex, const char *private_path, uint8_t *key)
{
    uint8_t private_key[32];
    uint32_t stack, entry;
    const char *override = getenv("RTBUS_SIGNING_KEY");

    memset(runtime, 0xff, sizeof(runtime));
    memset(key, 0xff, ALIGNED_SIZE(RTBUS_KEY_PUBLIC_SIZE));
    if (read_runtime_hex(hex, KEY_ADDRESS + RTBUS_KEY_PUBLIC_SIZE, load_record) != 0)
        return -1;

    stack = read_le32(runtime);
    entry = read_le32(runtime + 4);
    if (stack <= 0x20000000U || stack > 0x20080000U || (stack & 7U) ||
        !(entry & 1U) || entry < FLASH_BASE || entry >= KEY_ADDRESS ||
        !page_end[(entry - FLASH_BASE) / PAGE_SIZE]) {
        fprintf(stderr, "Invalid WBA65 runtime vectors in %s\n", hex);
        return -1;
    }

    if (override && *override) private_path = override;
    if (rtbus_read_private_key(private_path, private_key) != 0) return -1;
    return rtbus_public_key(private_key, key);
}

static int make_temp(char *path)
{
#ifdef _WIN32
    char directory[MAX_PATH];
    DWORD size = GetTempPathA(sizeof(directory), directory);

    if (!size || size >= sizeof(directory)) return -1;
    return GetTempFileNameA(directory, "rtb", 0, path) ? 0 : -1;
#else
    int fd;

    strcpy(path, "/tmp/rtbus-dfu-XXXXXX");
    fd = mkstemp(path);
    if (fd < 0) return -1;
    close(fd);
    return 0;
#endif
}

static int list_target(char *tool, const char *scratch, char *serial)
{
    char *args[] = { tool, "-d", DFU_ID, "-l", NULL };
    char line[1024];
    int count = 0;
    FILE *file;

    if (rtbus_run_process(args, scratch) != 0) return -1;
    file = fopen(scratch, "r");
    if (!file) return -1;
    while (fgets(line, sizeof(line), file)) {
        const char *start, *end;

        if (!strstr(line, "Found DFU: [" DFU_ID "]") ||
            !strstr(line, ", alt=0,")) continue;
        start = strstr(line, "serial=\"");
        if (!start || !strstr(line, "/0x08000000/256*8Kg")) {
            count = -1;
            break;
        }
        start += sizeof("serial=\"") - 1U;
        end = strchr(start, '"');
        if (!end || end == start || (size_t)(end - start) >= SERIAL_SIZE ||
            (end - start == 7 && !memcmp(start, "UNKNOWN", 7)) || count != 0) {
            count = -1;
            break;
        }
        memcpy(serial, start, (size_t)(end - start));
        serial[end - start] = '\0';
        count++;
    }
    if (ferror(file)) count = -1;
    fclose(file);
    return count;
}

static int has_serial_port(const char *port)
{
    return *port && *port != '{' && strcmp(port, "-") != 0;
}

static int serial_port_present(const char *port)
{
    if (!has_serial_port(port)) return 0;
#ifdef _WIN32
    char device[256];
    if (!strncmp(port, "\\\\.\\", 4)) port += 4;
    return QueryDosDeviceA(port, device, sizeof(device)) != 0 ||
           GetLastError() == ERROR_INSUFFICIENT_BUFFER;
#else
    return access(port, F_OK) == 0;
#endif
}

static int enter_dfu(const char *port)
{
    static const uint8_t command[] = "\r\n@RTBUS:BOOT=UPGRADE\r\n";
    struct serial_port serial;
    int result;

    if (!has_serial_port(port)) {
        fprintf(stderr, "Select the RTBus Application serial port or connect the target in ROM DFU.\n");
        return -1;
    }
    if (serial_open(&serial, port, 115200) != 0) return -1;
    sleep_ms(300);
    result = serial_write_all(&serial, command, sizeof(command) - 1U);
#ifndef _WIN32
    if (result == 0) (void)tcdrain(serial.fd);
#endif
    serial_close(&serial);
    return result;
}

static int receive(char *tool, char *serial, char *alt, uint32_t address,
                   uint8_t *data, size_t size, char *scratch)
{
    char location[48];
    char *args[] = { tool, "-d", DFU_ID, "-S", serial, "-a", alt,
                     "-s", location, "-U", scratch, NULL };
    FILE *file;
    int result;

    snprintf(location, sizeof(location), "0x%08lx:%lu",
             (unsigned long)address, (unsigned long)size);
    (void)remove(scratch);
    if (rtbus_run_process(args, NULL) != 0) return -1;
    file = fopen(scratch, "rb");
    if (!file) return -1;
    result = fread(data, 1, size, file) == size && fgetc(file) == EOF &&
             !ferror(file) ? 0 : -1;
    fclose(file);
    return result;
}

static int download(char *tool, char *serial, char *alt, uint32_t address,
                    const uint8_t *data, size_t size, char *scratch, int resets)
{
    char location[48];
    char *args[] = { tool, "-d", DFU_ID, "-S", serial, "-a", alt,
                     "-s", location, "-D", scratch, NULL };
    FILE *file = fopen(scratch, "wb");
    int result;

    if (!file) return -1;
    result = fwrite(data, 1, size, file) == size ? 0 : -1;
    if (fclose(file) != 0 || result != 0) return -1;
    snprintf(location, sizeof(location), "0x%08lx%s", (unsigned long)address,
             resets ? ":will-reset" : "");
    return rtbus_run_process(args, NULL);
}

static int verify_download(char *tool, char *serial, uint32_t address,
                           const uint8_t *data, size_t size, char *scratch)
{
    uint8_t *readback = malloc(size);
    int result = -1;

    if (readback &&
        download(tool, serial, "0", address, data, size, scratch, 0) == 0 &&
        receive(tool, serial, "0", address, readback, size, scratch) == 0 &&
        memcmp(data, readback, size) == 0) result = 0;
    if (result) fprintf(stderr, "Flash write or verification failed at 0x%08lx\n",
                        (unsigned long)address);
    free(readback);
    return result;
}

static int upgrade(char *tool, const char *port, const uint8_t *key, char *scratch)
{
    char serial[SERIAL_SIZE];
    uint8_t options[OPTION_SIZE];
    int found = list_target(tool, scratch, serial);
    size_t page = 0;

    if (found < 0) {
        fprintf(stderr, "Cannot identify a unique WBA65 ROM DFU device. Check the USB driver and disconnect other STM32 DFU boards.\n");
        return -1;
    }
    if (found && serial_port_present(port)) {
        fprintf(stderr, "A DFU device is already connected while the selected serial port is still present. Disconnect the other device or omit the port to recover the DFU target.\n");
        return -1;
    }
    if (!found) {
        if (enter_dfu(port) != 0) return -1;
        for (unsigned attempt = 0; attempt < 25 && !found; ++attempt) {
            sleep_ms(1000);
            found = list_target(tool, scratch, serial);
        }
        if (found != 1) {
            fprintf(stderr, "Expected one WBA65 ROM DFU device after BOOT=UPGRADE.\n");
            return -1;
        }
    }

    if (receive(tool, serial, "1", OPTION_ADDRESS, options, sizeof(options), scratch) != 0 ||
        options[0] != 0xaa || (options[3] & 0x8cU) ||
        (read_le32(options + 4) & 0xffffff80U) != FLASH_BASE ||
        (read_le32(options + 8) & 0xffffff80U) != 0x0bf90000U) {
        fprintf(stderr, "The device must boot directly to ROM. Send @RTBUS:BOOT=UPGRADE from compatible runtime firmware.\n");
        return -1;
    }

    while (page < sizeof(page_end) / sizeof(page_end[0])) {
        size_t start, end;

        if (!page_end[page]) { ++page; continue; }
        start = page * PAGE_SIZE;
        do {
            end = page_end[page++];
        } while (page < sizeof(page_end) / sizeof(page_end[0]) && page_end[page]);
        if (verify_download(tool, serial, FLASH_BASE + (uint32_t)start,
                            runtime + start, ALIGNED_SIZE(end) - start, scratch) != 0)
            return -1;
    }
    if (verify_download(tool, serial, KEY_ADDRESS, key,
                        ALIGNED_SIZE(RTBUS_KEY_PUBLIC_SIZE), scratch) != 0) return -1;

    options[3] |= 0x08U;
    if (download(tool, serial, "1", OPTION_ADDRESS, options, sizeof(options), scratch, 1) != 0)
        fprintf(stderr, "Option-byte write lost its reply; checking exit from ROM DFU.\n");
    for (unsigned attempt = 0, absent = 0; attempt < 10; ++attempt) {
        char attached[SERIAL_SIZE];

        sleep_ms(1000);
        found = list_target(tool, scratch, attached);
        if (!found || (found == 1 && strcmp(serial, attached))) {
            if (++absent == 3) {
                puts("Runtime and public key verified; target left ROM DFU.");
                return 0;
            }
        } else {
            absent = 0;
        }
    }
    fprintf(stderr, "Runtime verified, but the target did not leave ROM DFU.\n");
    return -1;
}

int main(int argc, char **argv)
{
    uint8_t key[ALIGNED_SIZE(RTBUS_KEY_PUBLIC_SIZE)];
    char scratch[4096];
    int result;

    if (argc != 6 || (strcmp(argv[1], "check") && strcmp(argv[1], "write"))) {
        fprintf(stderr, "Usage: stm32wba_dfu <check|write> <dfu-util> <serial-port> <runtime.hex> <private.key>\n");
        return 1;
    }
    if (prepare_image(argv[4], argv[5], key) != 0) return 1;
    if (!strcmp(argv[1], "check")) {
        char *args[] = { argv[2], "--version", NULL };
        return rtbus_run_process(args, NULL) != 0;
    }
    if (make_temp(scratch) != 0) return 1;
    result = upgrade(argv[2], argv[3], key, scratch);
    (void)remove(scratch);
    if (result != 0) fprintf(stderr, "Upgrade did not finish. If still in ROM DFU, retry with Burn Bootloader.\n");
    return result != 0;
}
