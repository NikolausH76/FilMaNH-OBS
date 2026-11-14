#pragma once

#include "filmanh-model.h"

#include <cstddef>
#include <string>

namespace filmanh {

// Parses a GET /v1/state response; unknown fields are ignored, missing ones stay empty.
bool parse_state(const void *json, size_t length, Snapshot &out, std::string *error = nullptr);

} // namespace filmanh
