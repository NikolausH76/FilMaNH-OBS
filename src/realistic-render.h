// The print as plastic strands, rendered offscreen with SceneKit (for the YouTube thumbnail).
#pragma once

#include "toolpath.h"

#include <cstdint>
#include <string>
#include <vector>

namespace filmanh_obs {

// Any thread. RGBA, premultiplied, rows top-down, transparent background. colors: per filament (#RRGGBB; empty =
// grey). False with a reason in error (too large, no Metal device, rendering failed).
bool render_realistic(const filmanh::Toolpath &t, const std::vector<std::string> &colors, uint32_t width,
		      uint32_t height, std::vector<uint8_t> &rgba, std::string &error);

} // namespace filmanh_obs
