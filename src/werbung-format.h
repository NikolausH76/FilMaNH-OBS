// Number formatting for the spot sources, following the macOS region settings
#pragma once

#include <cstdint>
#include <string>

namespace filmanh_obs {

// Amount in minor units with currency symbol; unknown currency: number followed by the code
std::string format_money(int64_t minor, const std::string &currency);

// Below 10 g with one decimal place
std::string format_grams(double grams);

} // namespace filmanh_obs
