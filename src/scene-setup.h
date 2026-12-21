// Which FilMaNH elements are in the scenes, adding a missing one, and "Set up scenes": the three scenes for print
// running / finished / paused with the camera and all elements, plus the scene switching set to them. UI thread.
#pragma once

#include <string>
#include <vector>

namespace filmanh_obs::scene_setup {

struct Element {
	std::string section, name; // name: as OBS lists the source type
	int sources = 0;            // sources of this type
	bool in_scene = false;      // at least one of them is in a scene
	int own_printer = 0;        // of them with a printer of their own
};
std::vector<Element> elements();

// Adds the element to the current scene (an existing source of the type if there is one); returns a message.
std::string add_to_current_scene(const std::string &section);
// Creates or completes the three scenes; returns a message.
std::string setup_scenes();
// All sources follow the common printer again.
void clear_own_printers();

} // namespace filmanh_obs::scene_setup
