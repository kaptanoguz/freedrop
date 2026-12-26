// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstdint>

namespace vfio_ctx {
/* Active VFIO container fd owned by RegProxy; -1 when closed. */
void set_container_fd(int fd);
int container_fd();
} // namespace vfio_ctx
