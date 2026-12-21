// The pages of the FilMaNH window that belong to no single source: common look and printer, stream automation,
// YouTube. Built like OBS properties; a name "section.key" says where the value is stored.
#pragma once

#include <obs-module.h>

namespace filmanh_obs::pages {

obs_properties_t *common();  // printer, accent, theme
obs_properties_t *stream();  // automatic start, stop, scene switching
obs_properties_t *youtube(); // quota, fixed broadcast, test project (sign-in is part of the page itself)

} // namespace filmanh_obs::pages
