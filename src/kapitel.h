// YouTube chapters: notes the moments of a print while OBS streams (start, first layer, 25/50/75 %, pause,
// finished, result) and after the stream writes them into the video's description ("0:00 Start" lines), which
// YouTube turns into chapters. Optional (YouTube › Kapitel), needs the sign-in with write access.
#pragma once

#include "filmanh-model.h"

namespace filmanh_obs::kapitel {

// Graphics thread (go-live tick): the printer followed and whether OBS streams
void tick(const filmanh::Printer *p, bool streaming);

} // namespace filmanh_obs::kapitel
