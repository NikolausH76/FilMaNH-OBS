// Background pairing: reads the QR code from the FilMaNH window without blocking the OBS UI. A link from the
// clipboard is only used after the user has confirmed the target computer.
#pragma once

#include <obs-properties.h>

#include <cstdint>
#include <string>

namespace filmanh_obs {

enum class PairStage {
	Idle,
	Running,
	NeedsConfirm, // clipboard link found, waiting for confirmation
};

struct PairTaskState {
	PairStage stage = PairStage::Idle;
	std::string message; // last result, shown in the properties
	obs_text_info_type type = OBS_TEXT_INFO_NORMAL;
	int64_t message_ms = 0;
	std::string confirm_text; // NeedsConfirm: "name (addresses)"
	uint64_t seq = 0;         // incremented on every change (refreshes the properties)
};

// Uses direct_link (test mode only), else the QR code in the FilMaNH window, else clipboard_link after confirmation.
// Returns false if pairing is already running.
bool start_pairing(const std::string &clipboard_link, const std::string &direct_link);
bool confirm_pairing();
void cancel_confirmation();
void set_pairing_message(const std::string &text, obs_text_info_type type);
PairTaskState pairing_state();
// Cheap enough to call on every tick
uint64_t pairing_seq();
// On unload: call after Client::stop() (which cancels the network requests) to join the thread
void stop_pairing();

} // namespace filmanh_obs
