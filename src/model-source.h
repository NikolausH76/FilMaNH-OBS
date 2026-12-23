#pragma once

#include <obs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace filmanh {
struct Toolpath;
}

void register_model_source();

// Graphics thread only (tick callback). Captures the loaded model as RGBA (premultiplied, rows top-down) at the
// source size times the supersampling factor; false while no model is loaded.
bool model_capture(obs_source_t *source, std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height);

// Graphics thread only: the loaded print and the color per filament as drawn (#RRGGBB, empty = unknown).
bool model_print(obs_source_t *source, std::shared_ptr<const filmanh::Toolpath> &toolpath,
		 std::vector<std::string> &colors);

// Any thread: every 3D model source plays its finale once (preview button)
void model_preview_finale();
