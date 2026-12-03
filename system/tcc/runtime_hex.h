/* SPDX-License-Identifier: MPL-2.0 */
#ifndef RTBUS_RUNTIME_HEX_H
#define RTBUS_RUNTIME_HEX_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int runtime_hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

typedef int (*runtime_hex_record_fn)(uint32_t address, const uint8_t *data,
                                     size_t size);

static int read_runtime_hex(const char *path, uint64_t limit,
                            runtime_hex_record_fn record)
{
    FILE *fp = fopen(path, "r");
    char line[1024];
    uint32_t base = 0;
    int eof = 0, data_seen = 0, valid = fp != NULL;
    if (!fp) { fprintf(stderr, "Cannot open runtime HEX: %s\n", path); return -1; }
    while (valid && fgets(line, sizeof(line), fp)) {
        uint8_t row[260];
        size_t length = strcspn(line, "\r\n");
        size_t i, bytes;
        unsigned sum = 0, count, type, address;
        if (!length) continue;
        if (eof || line[0] != ':' || length < 11 || !(length & 1) ||
            length > 1 + 2 * sizeof(row)) { valid = 0; break; }
        bytes = (length - 1) / 2;
        for (i = 0; i < bytes; ++i) {
            int hi = runtime_hex_digit(line[1 + 2 * i]);
            int lo = runtime_hex_digit(line[2 + 2 * i]);
            if (hi < 0 || lo < 0) { valid = 0; break; }
            row[i] = (uint8_t)((hi << 4) | lo);
            sum += row[i];
        }
        if (!valid || (sum & 255) || bytes != (size_t)row[0] + 5) {
            valid = 0; break;
        }
        count = row[0]; type = row[3]; address = (row[1] << 8) | row[2];
        if (type == 0) {
            if (count) data_seen = 1;
            if (count && ((uint64_t)base + address + count > limit ||
                          (record && record(base + address, row + 4, count) != 0)))
                valid = 0;
        } else if (type == 2 || type == 4) {
            if (count != 2 || address) { valid = 0; break; }
            base = ((uint32_t)row[4] << 8 | row[5]) << (type == 2 ? 4 : 16);
        } else if (type == 1) {
            if (count || address) valid = 0;
            eof = 1;
            continue;
        } else if ((type != 3 && type != 5) || count != 4 || address) valid = 0;
    }
    if (ferror(fp)) valid = 0;
    fclose(fp);
    if (!valid || !eof || !data_seen) {
        fprintf(stderr, "Invalid runtime HEX or data outside permitted runtime/key range: %s\n", path);
        return -1;
    }
    return 0;
}

#endif
