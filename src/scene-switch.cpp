#include "scene-switch.h"
#include "stream-state.h"

#include <obs-frontend-api.h>
#include <obs.h>

#include "finale.h"
#include "spot-common.h"
#include "vorhang.h"

#include <atomic>
#include <cstdlib>
#include <memory>

namespace filmanh_obs {
namespace {

std::atomic<uint64_t> scene_changes{0}; // program scene changes from any origin

void on_frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED)
		scene_changes++;
}

bool test_mode()
{
	// Headless tests: log only, never really switch
	return test_streaming_env() || test_golive();
}

// UI thread
void switch_task(void *param)
{
	const std::unique_ptr<std::string> name(static_cast<std::string *>(param));
	obs_source_t *target = obs_get_source_by_name(name->c_str());
	if (!target || !obs_scene_from_source(target)) {
		blog(LOG_WARNING, "[filmanh] Szenenwechsel: Szene „%s“ nicht gefunden", name->c_str());
	} else {
		obs_source_t *current = obs_frontend_get_current_scene();
		if (current != target) {
			// With the curtain the switch happens while it covers the screen (see vorhang.cpp)
			if (vorhang::wipe_enabled() && vorhang::wipe_to(*name)) {
				blog(LOG_INFO, "[filmanh] Szenenwechsel mit Vorhang: „%s“", name->c_str());
			} else {
				blog(LOG_INFO, "[filmanh] Szenenwechsel: „%s“", name->c_str());
				obs_frontend_set_current_scene(target); // in studio mode this transitions to program
			}
		}
		obs_source_release(current);
	}
	obs_source_release(target);
}

void switch_to(const std::string &scene, const char *why)
{
	if (scene.empty())
		return;
	if (test_mode()) {
		blog(LOG_INFO, "[filmanh] TEST: Szene würde wechseln zu „%s“ (%s)", scene.c_str(), why);
		return;
	}
	obs_queue_task(OBS_TASK_UI, switch_task, new std::string(scene), false);
}

} // namespace

void scene_switch_watch()
{
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
}

void scene_switch_unwatch()
{
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
}

void SceneSwitch::update(const filmanh::Snapshot *snap, const SceneSwitchSettings &st)
{
	const auto now = Clock::now();
	const bool live = spot::live_output();
	if (!st.enabled || (st.only_live && !live))
		finished_at_.reset();

	// Fires even without FilMaNH data (the end is already decided), otherwise it would come late after an outage. A
	// scene change during the delay (e.g. manual) cancels it.
	if (finished_at_ && now >= *finished_at_) {
		finished_at_.reset();
		if (scene_changes.load() == scene_changes_at_finish_)
			switch_to(st.finished, "Druck fertig");
		else
			blog(LOG_INFO, "[filmanh] Szenenwechsel nach Druckende entfällt – die Szene wurde inzwischen gewechselt");
	}
	if (!snap)
		return;

	bool started = false, problem = false, finished = false, any_printing = false, any_running = false;
	for (const auto &p : snap->printers) {
		// Track all printers, even out of scope; otherwise a selection change would see stale states.
		const bool in_scope = st.serial.empty() || p.serial == st.serial;
		std::string &prev = last_state_[p.serial];
		if (!in_scope) {
			if (p.connected)
				prev = p.state;
			continue;
		}
		if (!p.connected) {
			any_printing = any_printing || spot::printing_state(prev);
			any_running = any_running || prev == "RUNNING" || prev == "PREPARE";
			continue;
		}
		const bool was = spot::printing_state(prev), is = spot::printing_state(p.state);
		if (!prev.empty()) {
			if ((!was && is && p.state != "PAUSE") || (prev == "PAUSE" && (p.state == "RUNNING" || p.state == "PREPARE")))
				started = true;
			if ((prev == "RUNNING" || prev == "PREPARE") && p.state == "PAUSE")
				problem = true;
			if (was && p.state == "FAILED")
				problem = true;
			if (was && p.state == "FINISH")
				finished = true;
		}
		any_printing = any_printing || is;
		any_running = any_running || p.state == "RUNNING" || p.state == "PREPARE";
		prev = p.state;
	}

	if (!st.enabled || (st.only_live && !live))
		return;
	// Priority: problem, then start, then end. Problem only if nothing in scope is still running (a second printer
	// that keeps printing stays on screen).
	if (problem && !any_running) {
		finished_at_.reset();
		switch_to(st.problem, "Pause oder Abbruch");
	} else if (started) {
		finished_at_.reset();
		switch_to(st.printing, "Druck läuft");
	} else if (finished && !any_printing) {
		// The finale (3D rebuild, result card) plays in the printing scene
		finished_wait_ms_ = finale::enabled() ? std::max<int64_t>(st.finished_delay_ms, finale::kTotalMs)
						      : st.finished_delay_ms;
		finished_at_ = now + std::chrono::milliseconds(finished_wait_ms_);
		scene_changes_at_finish_ = scene_changes.load();
	}
	if (finished_at_ && any_printing)
		finished_at_.reset(); // new print during the delay
	if (finished_at_ && finished_wait_ms_ == 0) {
		finished_at_.reset();
		switch_to(st.finished, "Druck fertig");
	}
}

} // namespace filmanh_obs
