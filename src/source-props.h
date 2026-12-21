// Properties of every FilMaNH source: everything is set in the FilMaNH window (Tools › FilMaNH); a source only has
// a button to it and, as an exception, a printer of its own.
#pragma once

#include <obs-module.h>

namespace filmanh_obs {

// page: the window page to open (settings section of the source)
obs_properties_t *source_properties(obs_source_t *source, const char *page);

} // namespace filmanh_obs
