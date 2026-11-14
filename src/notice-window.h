// Small non-modal notice window. Never show it while streaming: it could end up in a screen capture.
#pragma once

#include <string>

namespace filmanh_obs {

void show_notice(const std::string &title, const std::string &text);

} // namespace filmanh_obs
