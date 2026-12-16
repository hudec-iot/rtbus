/*
 * SPDX-License-Identifier: MPL-2.0
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host_serial.h"

#define YMODEM_SOH 0x01
#define YMODEM_STX 0x02
#define YMODEM_EOT 0x04
#define YMODEM_ACK 0x06
#define YMODEM_NAK 0x15
#define YMODEM_CAN 0x18
#define YMODEM_CRC 'C'

#define YMODEM_BLOCK_128 128U
#define YMODEM_BLOCK_1024 1024U
#define READY_TIMEOUT_MS 15000
#define PACKET_TIMEOUT_MS 10000
#define RESPONSE_WAIT_ATTEMPTS 3
#define PACKET_SEND_ATTEMPTS 3
#define FINAL_TIMEOUT_MS 1500

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *last = slash;

    if (backslash != NULL && (last == NULL || backslash > last)) {
        last = backslash;
    }
    return last == NULL ? path : last + 1;
}

static uint16_t crc16_xmodem(const uint8_t *data, size_t len)
{
    uint16_t crc = 0;

    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc <<= 1;
            }
        }
    }

    return crc;
}

static void serial_drain(struct serial_port *serial)
{
    uint8_t byte;

    while (serial_read_byte(serial, &byte, 20) == 0) {
    }
}

static int wait_response(struct serial_port *serial, uint8_t expected,
                         int timeout_ms, int retry_on_nak)
{
    uint8_t byte;

    for (int attempt = 1; attempt <= RESPONSE_WAIT_ATTEMPTS; attempt++) {
        int64_t deadline = now_ms() + timeout_ms;

        while (now_ms() < deadline) {
            if (serial_read_byte(serial, &byte, SERIAL_READ_SLICE_MS) != 0) {
                continue;
            }
            if (byte == expected) {
                return 0;
            }
            if (byte == YMODEM_CAN) {
                fprintf(stderr, "remote canceled transfer\n");
                return -1;
            }
            if (retry_on_nak && byte == YMODEM_NAK) {
                return 1;
            }
        }
        if (attempt < RESPONSE_WAIT_ATTEMPTS) {
            fprintf(stderr, "still waiting for 0x%02x (%d/%d)\n",
                    expected, attempt, RESPONSE_WAIT_ATTEMPTS);
        }
    }

    fprintf(stderr, "timeout waiting for 0x%02x\n", expected);
    return -1;
}

static int wait_byte(struct serial_port *serial, uint8_t expected,
                     int timeout_ms)
{
    return wait_response(serial, expected, timeout_ms, 0);
}

static int wait_ready_and_crc(struct serial_port *serial, int timeout_ms)
{
    static const char ready[] = "READY\r\n";
    char window[96];
    size_t used = 0;
    uint8_t byte;
    int saw_ready = 0;
    int64_t deadline = now_ms() + timeout_ms;

    memset(window, 0, sizeof(window));
    while (now_ms() < deadline) {
        if (serial_read_byte(serial, &byte, SERIAL_READ_SLICE_MS) != 0) {
            continue;
        }

        fputc(byte, stdout);
        fflush(stdout);

        if (saw_ready && byte == YMODEM_CRC) {
            printf("\nYMODEM receiver ready\n");
            return 0;
        }

        if (used < sizeof(window) - 1U) {
            window[used++] = (char)byte;
            window[used] = '\0';
        } else {
            memmove(window, window + 1, sizeof(window) - 2U);
            window[sizeof(window) - 2U] = (char)byte;
            window[sizeof(window) - 1U] = '\0';
        }

        if (strstr(window, ready) != NULL) {
            saw_ready = 1;
        }
        if (strstr(window, "ERROR") != NULL) {
            fprintf(stderr, "\nremote returned ERROR before YMODEM\n");
            return -1;
        }
    }

    fprintf(stderr, "timeout waiting for %s\n",
            saw_ready ? "YMODEM CRC request" : "DFU READY");
    return -1;
}

static int wait_final_status(struct serial_port *serial, int timeout_ms)
{
    char window[160];
    size_t used = 0;
    uint8_t byte;
    int64_t deadline = now_ms() + timeout_ms;

    memset(window, 0, sizeof(window));
    while (now_ms() < deadline) {
        if (serial_read_byte(serial, &byte, SERIAL_READ_SLICE_MS) != 0) {
            continue;
        }

        fputc(byte, stdout);
        fflush(stdout);

        if (used < sizeof(window) - 1U) {
            window[used++] = (char)byte;
            window[used] = '\0';
        } else {
            memmove(window, window + 1, sizeof(window) - 2U);
            window[sizeof(window) - 2U] = (char)byte;
            window[sizeof(window) - 1U] = '\0';
        }

        if (strstr(window, "MODULE STAGED") != NULL ||
            strstr(window, "IMAGE ACCEPTED") != NULL ||
            strstr(window, "PATCH STAGED") != NULL) {
            return 0;
        }
        if (strstr(window, "ERROR") != NULL) {
            fprintf(stderr, "\nremote returned ERROR after YMODEM\n");
            return -1;
        }
    }

    printf("\nfinal DFU status not reported; assuming YMODEM completion is success\n");
    return 0;
}

static int send_packet(struct serial_port *serial, uint8_t start,
                       uint8_t block_no, const uint8_t *data, size_t len)
{
    uint8_t packet[3U + YMODEM_BLOCK_1024 + 2U];
    uint16_t crc = crc16_xmodem(data, len);

    packet[0] = start;
    packet[1] = block_no;
    packet[2] = (uint8_t)~block_no;
    memcpy(&packet[3], data, len);
    packet[3U + len] = (uint8_t)(crc >> 8);
    packet[4U + len] = (uint8_t)crc;

    if (serial_write_all(serial, packet, len + 5U) != 0) {
        fprintf(stderr, "serial write failed for YMODEM block %u\n",
                (unsigned int)block_no);
        return -1;
    }

    return 0;
}

static int send_packet_with_retry(struct serial_port *serial, uint8_t start,
                                  uint8_t block_no, const uint8_t *data,
                                  size_t len)
{
    for (int attempt = 1; attempt <= PACKET_SEND_ATTEMPTS; attempt++) {
        if (send_packet(serial, start, block_no, data, len) != 0) {
            return -1;
        }

        int ret = wait_response(serial, YMODEM_ACK, PACKET_TIMEOUT_MS, 1);
        if (ret <= 0) {
            return ret;
        }
        fprintf(stderr, "YMODEM block %u received NAK (%d/%d)\n",
                (unsigned int)block_no, attempt, PACKET_SEND_ATTEMPTS);
    }

    return -1;
}

static int send_ymodem(struct serial_port *serial, const char *path,
                       const uint8_t *data, size_t size)
{
    uint8_t packet[YMODEM_BLOCK_1024];
    uint8_t eot = YMODEM_EOT;
    uint8_t block_no = 1;
    size_t offset = 0;
    int percent_last = -1;

    memset(packet, 0, YMODEM_BLOCK_128);
    snprintf((char *)packet, YMODEM_BLOCK_128, "%s%c%lu",
             base_name(path), '\0', (unsigned long)size);
    if (send_packet_with_retry(serial, YMODEM_SOH, 0, packet,
                               YMODEM_BLOCK_128) != 0 ||
        wait_byte(serial, YMODEM_CRC, PACKET_TIMEOUT_MS) != 0) {
        return -1;
    }

    while (offset < size) {
        size_t chunk = size - offset;
        int percent;

        if (chunk > YMODEM_BLOCK_1024) {
            chunk = YMODEM_BLOCK_1024;
        }
        memset(packet, 0x1a, sizeof(packet));
        memcpy(packet, data + offset, chunk);

        if (send_packet_with_retry(serial, YMODEM_STX, block_no, packet,
                                   YMODEM_BLOCK_1024) != 0) {
            return -1;
        }

        offset += chunk;
        block_no++;
        percent = (int)((offset * 100U) / size);
        if (percent != percent_last) {
            printf("\rYMODEM: %d%%", percent);
            fflush(stdout);
            percent_last = percent;
        }
    }
    printf("\n");

    if (serial_write_all(serial, &eot, 1) != 0 ||
        wait_byte(serial, YMODEM_NAK, PACKET_TIMEOUT_MS) != 0 ||
        serial_write_all(serial, &eot, 1) != 0 ||
        wait_byte(serial, YMODEM_ACK, PACKET_TIMEOUT_MS) != 0 ||
        wait_byte(serial, YMODEM_CRC, PACKET_TIMEOUT_MS) != 0) {
        return -1;
    }

    memset(packet, 0, YMODEM_BLOCK_128);
    if (send_packet_with_retry(serial, YMODEM_SOH, 0, packet,
                               YMODEM_BLOCK_128) != 0) {
        return -1;
    }

    return 0;
}

static uint8_t *read_file(const char *path, size_t *size_out)
{
    FILE *fp;
    uint8_t *data;
    long size;

    fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "open failed: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    size = ftell(fp);
    if (size <= 0) {
        fclose(fp);
        return NULL;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    data = malloc((size_t)size);
    if (data == NULL) {
        fclose(fp);
        return NULL;
    }
    if (fread(data, 1, (size_t)size, fp) != (size_t)size) {
        free(data);
        fclose(fp);
        return NULL;
    }

    fclose(fp);
    *size_out = (size_t)size;
    return data;
}

int main(int argc, char **argv)
{
    const char *port;
    const char *image_path;
    const char *command = "@RTBUS:DFU=APP\r\n";
    struct serial_port serial;
    uint8_t *image;
    size_t image_size;
    int baud;
    int rc = 1;

    if (argc < 4 || argc > 5) {
        fprintf(stderr, "usage: %s <serial-port> <baud> <image.bin> [DFU command]\n",
                argv[0]);
        return 2;
    }

    port = argv[1];
    baud = atoi(argv[2]);
    image_path = argv[3];
    if (argc == 5) {
        command = argv[4];
    }

    image = read_file(image_path, &image_size);
    if (image == NULL) {
        return 1;
    }

    printf("RTDuo YMODEM upload\n");
    printf("Port: %s\n", port);
    printf("Image: %s (%lu bytes)\n", image_path, (unsigned long)image_size);

    if (serial_open(&serial, port, baud) != 0) {
        free(image);
        return 1;
    }

    serial_drain(&serial);
    if (serial_write_all(&serial, (const uint8_t *)"\r\n", 2) != 0) {
        fprintf(stderr, "failed to write wake line\n");
        goto out;
    }
    sleep_ms(100);
    serial_drain(&serial);

    printf("Command: %s", command);
    if (serial_write_all(&serial, (const uint8_t *)command, strlen(command)) != 0) {
        fprintf(stderr, "failed to write DFU command\n");
        goto out;
    }

    if (wait_ready_and_crc(&serial, READY_TIMEOUT_MS) != 0) {
        goto out;
    }
    if (send_ymodem(&serial, image_path, image, image_size) != 0) {
        goto out;
    }
    if (wait_final_status(&serial, FINAL_TIMEOUT_MS) != 0) {
        goto out;
    }

    printf("\nYMODEM upload done\n");
    rc = 0;

out:
    serial_close(&serial);
    free(image);
    return rc;
}
