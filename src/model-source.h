#pragma once

#include <obs.h>

#include <cstdint>
#include <vector>

void register_model_source();

// Graphics thread only (tick callback). Captures the loaded model as RGBA (premultiplied, rows top-down) at the
// source size times the supersampling factor; false while no model is loaded.
bool model_capture(obs_source_t *source, std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height);
