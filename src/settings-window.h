// The FilMaNH window (Tools › FilMaNH): every setting of the plugin on a few pages, plus the overview (connection,
// YouTube, which printer is shown, which elements are missing in the scenes) and the scene setup.
#pragma once

namespace filmanh_obs::settings_window {

void install(); // module load: adds the menu item
void open(const char *page = nullptr); // UI thread; page: "overview", "stream", a section …
void close(); // module unload

} // namespace filmanh_obs::settings_window
