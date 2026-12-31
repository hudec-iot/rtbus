/* SPDX-License-Identifier: MPL-2.0 */
#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <string.h>
#include <rtbus.h>
#include <rtbus/native_service.h>
#include "native_service/native_spi.h"

#if defined(CONFIG_SPI) && DT_HAS_CHOSEN(rtbus_application_spi)
static int spi_transfer_request(uint32_t hz, uint32_t flags, uint8_t *data, size_t size)
{
    const struct device *bus = DEVICE_DT_GET(DT_CHOSEN(rtbus_application_spi));
    if (!device_is_ready(bus)) {
        return -ENODEV;
    }
    if (!hz || (flags & ~(RTBUS_SPI_CPHA | RTBUS_SPI_CPOL | RTBUS_SPI_LSB_FIRST))) {
        return -EINVAL;
    }
    if (!size) {
        return 0;
    }
    /* Serialized by this task. Zephyr drivers may cache the config pointer. */
    static struct spi_config configs[2];
    static unsigned int current;
    spi_operation_t op = SPI_OP_MODE_MASTER | SPI_WORD_SET(8);
    if (flags & RTBUS_SPI_CPHA) { op |= SPI_MODE_CPHA; }
    if (flags & RTBUS_SPI_CPOL) { op |= SPI_MODE_CPOL; }
    if (flags & RTBUS_SPI_LSB_FIRST) { op |= SPI_TRANSFER_LSB; }

    if (configs[current].frequency != hz || configs[current].operation != op) {
        current ^= 1U;
        configs[current] = (struct spi_config){ .frequency = hz, .operation = op };
    }
    struct spi_buf buf = { .buf = data, .len = size };
    const struct spi_buf_set buffers = { .buffers = &buf, .count = 1 };
    return spi_transceive(bus, &configs[current], &buffers, &buffers);
}

static uint8_t rtbus_spi_process(rtbus_ctx_t *ctx)
{
    switch (ctx->id) {
    case APPLICATION_RUNTIME_SPI_TRANSFER: {
        struct native_spi_post post;
        if (ctx->payload_len != sizeof(post)) {
            break;
        }
        memcpy(&post, ctx->payload, sizeof(post));
        if (!native_spi_acquire(post.generation)) {
            break;
        }
        const struct application_spi_transfer_req *req = &post.req;
        int ret = spi_transfer_request(req->hz, req->flags,
                                       (uint8_t *)(uintptr_t)req->data_addr, req->size);
        native_service_complete_result(req->result_addr, ret);
        native_spi_release();
        break;
    }
    default:
        break;
    }
    return 0;
}

RTBUS_TASK_REGISTER(rtbus_spi_task, RTBUS_TASK_RUNTIME_SPI,
                    RTBUS_TASK_PRIORITY_MID, rtbus_spi_process);
#endif
