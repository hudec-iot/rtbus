/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "runtime_api_core.h"

/* One synchronous in-place transfer. Zero length probes controller readiness. */
static inline int runtime_spi_transfer(uint32_t hz, uint32_t flags,
                                       uint8_t *data, size_t size)
{
    static volatile int32_t result;
    struct application_spi_transfer_req req = {
        (uint32_t)(uintptr_t)&result, hz, flags, (uint32_t)(uintptr_t)data, size
    };

    return rtbus_post_wait_result(RTBUS_TASK_RUNTIME_SPI,
                                  APPLICATION_RUNTIME_SPI_TRANSFER,
                                  &req, sizeof(req), &result);
}
