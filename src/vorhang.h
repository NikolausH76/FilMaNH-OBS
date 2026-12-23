// "Vorhang": full-screen curtain in the look of the overlays (data/werbung/uebergang.html), drawn by a private
// browser source on a free output channel above all scenes. OBS's own transition list cannot be extended by a
// plugin, so this plays on top: as a wipe on automatic scene switches (the switch happens while the screen is
// covered, under whatever transition OBS uses), as an intro when the stream starts and as an outro before the
// automatic stop. Nothing is shown while the curtain is idle; the channel is only taken while it plays.
#pragma once

#include <string>

namespace filmanh_obs::vorhang {

void load();   // obs_module_load: registers the hidden source type
void start();  // UI thread, once OBS has finished loading (obs-browser is there): creates the page
void stop();   // obs_module_unload (the curtain is already gone after OBS_FRONTEND_EVENT_EXIT)

// UI thread. Wipes and switches to `scene` while the screen is covered. false: not possible now, the caller switches
// itself (also while the intro or outro covers the screen: then the switch happens unseen anyway).
bool wipe_to(const std::string &scene);
bool wipe_enabled();

// Any thread, never with a lock held that the UI or graphics thread takes before calling into this file.
// on: shows the outro (it stays until the stream ends, with_recording: also until the recording ends); false = not
// now (another curtain is playing), try again. off: takes it away again (countdown cancelled).
bool outro(bool on, bool with_recording = false);
bool outro_enabled();

// Settings buttons: plays the wipe or the intro without switching (not while streaming or recording)
void preview_wipe();
void preview_intro();

} // namespace filmanh_obs::vorhang
