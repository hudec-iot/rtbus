/* SPDX-License-Identifier: MPL-2.0 */
/* Shared host public-key HEX writer; included by the packer and J-Link helper. */
#include "key_store.h"

static int write_ihex_record(FILE *fp, uint8_t type, uint16_t address,
                             const uint8_t *data, uint8_t len)
{
    uint8_t sum = len + (uint8_t)(address >> 8) + (uint8_t)address + type;

    if (fprintf(fp, ":%02X%04X%02X", len, address, type) < 0) {
        return -1;
    }

    for (uint8_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + data[i]);
        if (fprintf(fp, "%02X", data[i]) < 0) {
            return -1;
        }
    }

    if (fprintf(fp, "%02X\n", (uint8_t)(0U - sum)) < 0) {
        return -1;
    }

    return 0;
}

static int key_hex_contents(FILE *fp, uint32_t address, const uint8_t public_key[65])
{
    uint32_t upper = UINT32_MAX;
    unsigned offset;
    int failed = 0;
    for (offset = 0; offset < RTBUS_KEY_PUBLIC_SIZE && !failed; offset += 16) {
        uint8_t bank[2];
        unsigned size = RTBUS_KEY_PUBLIC_SIZE - offset;
        uint32_t current = address + offset;
        if (size > 16) size = 16;
        if ((current >> 16) != upper) {
            upper = current >> 16;
            bank[0] = (uint8_t)(upper >> 8); bank[1] = (uint8_t)upper;
            failed = write_ihex_record(fp, 4, 0, bank, 2);
        }
        if (!failed) failed = write_ihex_record(fp, 0, current & 65535, public_key + offset, size);
    }
    if (!failed) failed = write_ihex_record(fp, 1, 0, NULL, 0);
    return failed;
}

static int write_key_hex(const char *path, uint32_t address, const uint8_t public_key[65])
{
    int failed;
    FILE *fp = fopen(path, "w");
    if (!fp) { fprintf(stderr, "Cannot write key HEX: %s\n", path); return -1; }
    failed = key_hex_contents(fp, address, public_key);
    if (fclose(fp)) failed = -1;
    return failed;
}

#ifdef RTBUS_KEY_DERIVE_ONLY
#include "../runtime_hex.h"

/* J-Link permits runtime/default-key HEX data, but never application writes. */
static int validate_runtime_hex(const char *path, uint64_t limit)
{
    return read_runtime_hex(path, limit, NULL);
}

#endif /* RTBUS_KEY_DERIVE_ONLY */
