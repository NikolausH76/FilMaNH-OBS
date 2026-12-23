// Stops the stream (and optionally the recording) after a print finishes. Triggered only by an observed
// printing -> finished transition, so a stream started after the print ended is never stopped.
#pragma once

#include "filmanh-model.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace filmanh_obs {

struct AutoStopSettings {
	bool enabled = false;
	std::string serial; // empty = all printers
	int64_t delay_ms = 2 * 60 * 1000;
	bool on_failed = false; // also on cancelled prints
	bool recording = false; // also stop the recording
	bool outro = false;     // show the outro (vorhang.cpp) during the last seconds
};

// The outro starts this long before the stream ends (and the countdown lasts at least this long)
constexpr int64_t kOutroMs = 6000;

// True while any printer status source is counting down to stop; the ads pause meanwhile.
bool countdown_running();

class AutoStop {
public:
	// Call every tick; snapshot == nullptr means no current data from FilMaNH.
	void update(const filmanh::Snapshot *snapshot, const AutoStopSettings &settings);

	// empty = no countdown
	std::optional<int64_t> remaining_ms() const;

private:
	using Clock = std::chrono::steady_clock;
	std::map<std::string, std::string> last_state_; // serial -> last state seen while connected
	bool pending_ = false;                          // a print in scope has finished, others are still printing
	std::optional<Clock::time_point> deadline_;
	std::optional<Clock::time_point> outage_since_; // no data since then; the countdown is paused
	bool outro_ = false;                            // the outro shows for the running countdown
};

} // namespace filmanh_obs
