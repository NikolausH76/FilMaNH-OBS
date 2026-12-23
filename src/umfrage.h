// Color poll in the YouTube chat: shortly before a filament change (FilMaNH knows which filament comes next) it asks
// "Which color comes next?" with up to 4 colors of the print and closes the poll at the change. The chat page shows
// the open poll and then the votes with the right answer. Optional (Chat › Join in), off by default.
#pragma once

#include "filmanh-model.h"

#include <string>

namespace filmanh_obs::umfrage {

// Chat tick: opens and closes the poll (once, also with several chat sources)
void tick(const filmanh::Snapshot *snap, const filmanh::Printer *p);

// JSON for a chat page that has seen the state `seen` ("" = nothing new); updates it. 0 = everything again (new page)
std::string news(uint64_t &seen);

} // namespace filmanh_obs::umfrage
