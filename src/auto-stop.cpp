#include "finale.h"
#include "auto-stop.h"
#include "vorhang.h"
#include "stream-state.h"

#include <obs-frontend-api.h>
#include <obs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>

namespace filmanh_obs {
namespace {

// Last time any source had a countdown running (steady clock, ms)
std::atomic<int64_t> last_countdown_ms{INT64_MIN / 2};

int64_t steady_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

bool printing_state(const std::string &s)
{
	return s == "RUNNING" || s == "PAUSE" || s == "PREPARE";
}

// Headless tests: never really stop anything (see stream-state.h)
bool test_mode()
{
	return test_streaming_env() || test_golive();
}

bool streaming()
{
	return streaming_active();
}

bool recording()
{
	return !test_mode() && obs_frontend_recording_active();
}

void stop_outputs(void *param)
{
	const bool with_recording = param != nullptr;
	if (obs_frontend_streaming_active()) {
		blog(LOG_INFO, "[filmanh] Druck fertig – Stream wird beendet");
		obs_frontend_streaming_stop();
	}
	if (with_recording && obs_frontend_recording_active()) {
		blog(LOG_INFO, "[filmanh] Druck fertig – Aufnahme wird beendet");
		obs_frontend_recording_stop();
	}
}

} // namespace

void AutoStop::update(const filmanh::Snapshot *snap, const AutoStopSettings &st)
{
	const auto now = Clock::now();
	// The outro belongs to a running countdown: whenever there is none (anymore), or it is paused, it goes away
	const auto withdraw_outro = [this] {
		if (outro_) {
			outro_ = false;
			vorhang::outro(false);
		}
	};
	if (!st.enabled) {
		if (deadline_)
			blog(LOG_INFO, "[filmanh] Automatisches Beenden abgeschaltet");
		pending_ = false;
		deadline_.reset();
		outage_since_.reset();
		withdraw_outro();
	}

	// Without data nobody knows whether printing continues: decide nothing and pause the countdown.
	if (!snap) {
		withdraw_outro();
		if (deadline_ && !outage_since_)
			outage_since_ = now;
		if (deadline_) // the countdown is only paused, so the ads stay paused too
			last_countdown_ms = steady_ms();
		return;
	}
	if (outage_since_) {
		if (deadline_)
			*deadline_ += now - *outage_since_;
		outage_since_.reset();
	}

	bool started = false, finished = false, any_printing = false;
	for (const auto &p : snap->printers) {
		std::string &prev = last_state_[p.serial];
		// Track all printers, even out of scope; otherwise a selection change would see stale states.
		if (!st.serial.empty() && p.serial != st.serial) {
			if (p.connected)
				prev = p.state;
			continue;
		}
		if (!p.connected) {
			// Briefly disconnected (Wi-Fi, reboot): the last known state counts.
			any_printing = any_printing || printing_state(prev);
			continue;
		}
		const bool was = printing_state(prev), is = printing_state(p.state);
		if (!was && is && !prev.empty())
			started = true;
		if (was && (p.state == "FINISH" || (st.on_failed && p.state == "FAILED")))
			finished = true;
		any_printing = any_printing || is;
		prev = p.state;
	}
	if (!st.enabled)
		return;

	// The countdown belongs to this stream: if the stream ends (manually or otherwise), drop it.
	const bool live = streaming() || (st.recording && recording());
	if (deadline_ && !live) {
		blog(LOG_INFO, "[filmanh] Stream beendet – Countdown verworfen");
		deadline_.reset();
	}
	if (started || any_printing) {
		if (deadline_)
			blog(LOG_INFO, "[filmanh] Neuer Druck – der Stream läuft weiter");
		deadline_.reset();
		if (started)
			pending_ = false;
	}
	if (finished)
		pending_ = true;
	if (pending_ && !any_printing) {
		pending_ = false;
		if (live) {
			int64_t delay = st.outro ? std::max(st.delay_ms, kOutroMs) : st.delay_ms;
			// The finale (3D rebuild, result card) plays before the outro
			if (finale::enabled())
				delay = std::max<int64_t>(delay, finale::kTotalMs + (st.outro ? kOutroMs : 0));
			deadline_ = now + std::chrono::milliseconds(delay);
			blog(LOG_INFO, "[filmanh] Druck fertig – Stream endet in %lld s", (long long)(delay / 1000));
		}
	}
	if (deadline_)
		last_countdown_ms = steady_ms();
	// Outro over the last seconds; taken away again if the countdown is dropped (new print, stream ended by hand)
	// (another curtain still playing, e.g. the wipe to the "finished" scene: try again on the next update)
	if (deadline_ && st.outro && !outro_ && !test_mode() && *deadline_ - now <= std::chrono::milliseconds(kOutroMs))
		outro_ = vorhang::outro(true, st.recording);
	else if (!deadline_ || !st.outro)
		withdraw_outro();
	if (deadline_ && now >= *deadline_) {
		deadline_.reset();
		outro_ = false; // stays until the stream has ended (vorhang.cpp)
		if (test_mode()) {
			blog(LOG_INFO, "[filmanh] TEST: Stream würde jetzt beendet");
			set_simulated_streaming(false);
		}
		else
			obs_queue_task(OBS_TASK_UI, stop_outputs,
				       st.recording ? reinterpret_cast<void *>(uintptr_t(1)) : nullptr, false);
	}
}

bool countdown_running()
{
	return steady_ms() - last_countdown_ms.load() < 1500;
}

std::optional<int64_t> AutoStop::remaining_ms() const
{
	if (!deadline_)
		return std::nullopt;
	const auto ref = outage_since_ ? *outage_since_ : Clock::now();
	const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline_ - ref).count();
	return left > 0 ? left : 0;
}

} // namespace filmanh_obs
