#pragma once

#include <cstdint>
#include <string>

void register_camera_source();

namespace filmanh_obs::camera {
// A camera picture on air has stalled (no data for a few seconds): since when (ms since 1970), 0 = fine
int64_t stalled_since_ms();
} // namespace filmanh_obs::camera
