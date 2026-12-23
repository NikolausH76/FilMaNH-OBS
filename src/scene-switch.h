// Switches scenes when the print state changes. Triggered only by observed transitions (never on OBS start, never
// continuously), so a manual scene change sticks.
#pragma once

#include "filmanh-model.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace filmanh_obs {

struct SceneSwitchSettings {
	bool enabled = false;
	bool only_live = true; // only while streaming or recording
	std::string serial;    // empty = all printers
	std::string printing, problem, finished; // scene names, empty = don't switch
	int64_t finished_delay_ms = 30 * 1000;
};

// Counts scene changes via frontend events; a change during the delay after a print finishes cancels the pending
// switch.
void scene_switch_watch();
void scene_switch_unwatch();

class SceneSwitch {
public:
	// Call every tick (graphics thread); snapshot == nullptr means no current data from FilMaNH.
	void update(const filmanh::Snapshot *snapshot, const SceneSwitchSettings &settings);

private:
	using Clock = std::chrono::steady_clock;
	std::map<std::string, std::string> last_state_; // serial -> last state seen while connected, all printers
	std::optional<Clock::time_point> finished_at_;  // pending switch to the "finished" scene
	int64_t finished_wait_ms_ = 0;                  // its delay (at least the finale's length)
	uint64_t scene_changes_at_finish_ = 0;           // scene change count when the switch was scheduled
};

} // namespace filmanh_obs
