// Which print is it? FilMaNH reuses the number of a deleted last print, so the number alone is not enough: the start
// belongs to it. FilMaNH may correct the start by a little (e.g. after a restart), hence the tolerance.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

namespace filmanh_obs {

constexpr int64_t kSameStartMs = 5 * 60 * 1000;

// 0 = unknown: counts as the same
inline bool same_start(int64_t a, int64_t b)
{
	return a <= 0 || b <= 0 || std::llabs((long long)(a - b)) <= kSameStartMs;
}

// "<serial>#<number>@<start>"; "@<start>" is missing in keys stored by older versions
inline bool same_print_key(const std::string &a, const std::string &b)
{
	const size_t at_a = a.rfind('@'), at_b = b.rfind('@');
	if (a.find('#') == std::string::npos || b.find('#') == std::string::npos)
		return a == b;
	if (a.substr(0, at_a) != b.substr(0, at_b))
		return false;
	const int64_t start_a = at_a == std::string::npos ? 0 : std::atoll(a.c_str() + at_a + 1);
	const int64_t start_b = at_b == std::string::npos ? 0 : std::atoll(b.c_str() + at_b + 1);
	return same_start(start_a, start_b);
}

} // namespace filmanh_obs
