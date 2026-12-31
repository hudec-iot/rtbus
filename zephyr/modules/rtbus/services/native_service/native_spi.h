/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include "runtime_abi.h"

/* Runtime-only envelope. The application cannot supply its generation. */
struct native_spi_post {
    struct application_spi_transfer_req req;
    uint32_t generation;
};

bool native_spi_acquire(uint32_t generation);
void native_spi_release(void);
