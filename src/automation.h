// Automatic stop, scene switching and go-live, run by the plugin itself from the common settings (until 0.9.x they
// lived in the printer status and chat sources). They act only while the current scene collection contains a
// FilMaNH source.
#pragma once

#include <cstdint>
#include <optional>

namespace filmanh_obs::automation {

void start(); // module load
void stop();  // module unload

// The current scene collection contains a FilMaNH source (checked every 2 s)
bool sources_present();

// Time left until the stream stops after a print; empty = no countdown.
std::optional<int64_t> countdown_ms();

} // namespace filmanh_obs::automation
