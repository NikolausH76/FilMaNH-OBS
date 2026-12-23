// Shortening UTF-8 text without cutting a character in half (half a character makes the whole text unreadable for
// macOS, which then shows nothing).
#pragma once

#include <string>

namespace filmanh {

// At most max_bytes, only whole characters
inline std::string cut_utf8(std::string s, size_t max_bytes)
{
	if (s.size() <= max_bytes)
		return s;
	size_t n = max_bytes;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80)
		n--;
	s.resize(n);
	return s;
}

} // namespace filmanh
