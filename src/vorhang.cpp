#include "vorhang.h"

#include "automation.h"
#include "filmanh-client.h"
#include "settings-store.h"
#include "source-common.h"
#include "spot-common.h"
#include "stream-state.h"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <algorithm>
#include <memory>
#include <mutex>

namespace filmanh_obs::vorhang {

namespace {

constexpr const char *kSourceId = "filmanh_vorhang";
// The page wakes up when the source is shown; give it a moment before the command
constexpr double kLead = 0.15;
// Durations in uebergang.js
constexpr double kIn = 0.95, kOut = 0.95; // uebergang.js REIN_MS/RAUS_MS
constexpr int kIntroHoldMs = 6500;
constexpr double kIntroCovered = 0.6; // the intro fades in over 500 ms (uebergang.js)
// If the stream does not end under the outro (stop failed), the curtain goes away after this time
constexpr double kOutroMax = 40.0;

enum class Phase { Idle, Lead, Playing };

struct Curtain {
	std::mutex m;
	obs_source_t *source = nullptr; // hidden parent of the browser source, private
	spot::Browser page;
	uint32_t channel = 0; // output channel in use, 0 = none
	bool attaching = false;
	Phase phase = Phase::Idle;
	std::string kind;        // wischer, start, ende
	double t = 0;            // seconds in the phase
	std::string command;     // sent after the lead
	std::string scene;       // wipe: scene to switch to while covered
	uintptr_t run = 0;       // counts the runs; a late detach must not end a newer one
	bool cleared = false;    // the page was told to go (weg) or to clear (aus)
	double lead_from = -1;   // Lead: time the channel was there
	bool outro_recording = false; // the outro also waits for the recording to end (auto-stop ends both)
	double switch_at = -1;   // seconds after the command
	double detach_at = -1;   // seconds after the command, -1 = stays
};

Curtain c;

bool live_now()
{
	return obs_frontend_streaming_active() || obs_frontend_recording_active();
}

bool setting(const char *key)
{
	obs_data_t *s = settings::effective(settings::kScenes);
	const bool on = obs_data_get_bool(s, key);
	obs_data_release(s);
	return on;
}

std::string accent_json(spot::Json &j)
{
	obs_data_t *g = settings::effective(settings::kGeneral);
	const uint32_t accent = spot::rgb_from_obs(obs_data_get_int(g, "accent"));
	obs_data_release(g);
	j.str("akzent", spot::hex(accent)).str("akzentTief", spot::hex(spot::deeper(accent)));
	return j.done();
}

// Printer and job for the intro and outro texts: the chosen printer, else the one printing
spot::PrintFacts facts()
{
	spot::PrintFacts f;
	const auto snap = filmanh::Client::shared().snapshot();
	if (!snap)
		return f;
	const std::string serial = settings::printer();
	const filmanh::Printer *pick = nullptr;
	for (const auto &p : snap->printers) {
		if (!serial.empty() ? p.serial == serial : (p.connected && p.printing())) {
			pick = &p;
			break;
		}
	}
	if (!pick && serial.empty() && snap->printers.size() == 1)
		pick = &snap->printers.front();
	if (pick)
		f = spot::basic_facts(*snap, *pick, nullptr);
	return f;
}

// Highest free output channel (drawn above everything else); 0 = none
uint32_t free_channel()
{
	for (uint32_t ch = MAX_CHANNELS - 1; ch >= 8; ch--) {
		obs_source_t *used = obs_get_output_source(ch);
		if (!used)
			return ch;
		obs_source_release(used);
	}
	return 0;
}

// UI thread: frees the channel, but only if our curtain is still on it (switching the scene collection clears all
// channels, and another plugin may have taken it since)
void clear_channel(uint32_t ch, obs_source_t *ours)
{
	obs_source_t *on = obs_get_output_source(ch);
	if (on && on == ours)
		obs_set_output_source(ch, nullptr);
	obs_source_release(on);
}

void switch_task(void *param)
{
	const std::unique_ptr<std::string> name(static_cast<std::string *>(param));
	obs_source_t *target = obs_get_source_by_name(name->c_str());
	if (target && obs_scene_from_source(target)) {
		blog(LOG_INFO, "[filmanh] Szenenwechsel unter dem Vorhang: „%s“", name->c_str());
		obs_frontend_set_current_scene(target);
	} else {
		blog(LOG_WARNING, "[filmanh] Szenenwechsel: Szene „%s“ nicht gefunden", name->c_str());
	}
	obs_source_release(target);
}

// UI thread, queued from the graphics thread. OBS is never called while the lock is held: a task queued to the UI
// thread from the UI thread itself runs at once, and the output channels have locks of their own.
void attach_task(void *)
{
	obs_source_t *source = nullptr;
	uintptr_t run = 0;
	{
		std::lock_guard<std::mutex> lock(c.m);
		c.attaching = false;
		if (!c.source || c.channel || c.phase == Phase::Idle)
			return;
		source = obs_source_get_ref(c.source);
		run = c.run;
	}
	const uint32_t ch = free_channel();
	if (ch)
		obs_set_output_source(ch, source);
	bool undo = false;
	std::string pending; // a wipe without a channel still switches the scene
	{
		std::lock_guard<std::mutex> lock(c.m);
		if (!ch) {
			if (c.run == run && c.phase != Phase::Idle) { // not given up or replaced meanwhile
				blog(LOG_WARNING, "[filmanh] Vorhang: kein freier Ausgabekanal");
				if (c.switch_at >= 0)
					pending = c.scene;
				c.phase = Phase::Idle;
			}
		} else if (c.phase == Phase::Idle || c.channel) {
			undo = true; // given up meanwhile
		} else {
			c.channel = ch;
		}
	}
	if (undo)
		clear_channel(ch, source);
	obs_source_release(source);
	if (!pending.empty())
		switch_task(new std::string(pending));
}

// Lock held: forgets the run and hands back the channel to free (outside the lock)
uint32_t reset_locked()
{
	const uint32_t ch = c.channel;
	c.channel = 0;
	c.phase = Phase::Idle;
	c.kind.clear();
	c.scene.clear();
	return ch;
}

void detach_task(void *param)
{
	uint32_t ch = 0;
	obs_source_t *ours = nullptr;
	{
		std::lock_guard<std::mutex> lock(c.m);
		if (c.run == reinterpret_cast<uintptr_t>(param) && c.phase == Phase::Idle) {
			ch = reset_locked();
			ours = c.source;
		}
	}
	if (ch)
		clear_channel(ch, ours);
}

// Starts a run (lock held). detach_at/switch_at count from the command.
bool begin_locked(const std::string &kind, const std::string &command, double switch_at, double detach_at)
{
	if (!c.source || !c.page.ready() || c.page.missing() != spot::Browser::Missing::None)
		return false;
	c.kind = kind;
	c.command = command;
	c.switch_at = switch_at;
	c.detach_at = detach_at;
	c.t = 0;
	c.lead_from = -1;
	c.phase = Phase::Lead;
	c.run++;
	c.cleared = false;
	return true; // the next tick takes the channel
}

void tick(void *, float seconds)
{
	std::lock_guard<std::mutex> lock(c.m);
	if (!c.source)
		return;
	c.page.tick(seconds);
	if (c.phase == Phase::Idle)
		return;
	c.t += seconds;
	if (c.phase == Phase::Lead) {
		// Take the channel (queued from this thread, so it runs later on the UI thread), then give the page its moment
		if (!c.channel) {
			if (!c.attaching && c.t < 2.0) {
				c.attaching = true;
				obs_queue_task(OBS_TASK_UI, attach_task, nullptr, false);
			} else if (c.t >= 2.0) {
				// No channel: give up, but a wipe still switches the scene
				blog(LOG_WARNING, "[filmanh] Vorhang: kein Ausgabekanal bekommen");
				if (c.switch_at >= 0 && !c.scene.empty())
					obs_queue_task(OBS_TASK_UI, switch_task, new std::string(c.scene), false);
				c.phase = Phase::Idle;
			}
			return;
		}
		if (c.lead_from < 0)
			c.lead_from = c.t;
		if (c.t - c.lead_from < kLead)
			return;
		c.page.send("filmanhUebergang", c.command);
		c.phase = Phase::Playing;
		c.t = 0;
		return;
	}
	if (c.switch_at >= 0 && c.t >= c.switch_at) {
		c.switch_at = -1;
		if (!c.scene.empty())
			obs_queue_task(OBS_TASK_UI, switch_task, new std::string(c.scene), false);
	}
	if (c.detach_at >= 0 && c.t >= c.detach_at && !c.cleared) {
		// Clear the page before it is hidden, the hidden browser source would keep its last picture. An outro still
		// standing here (the stream did not end) leaves with its motion.
		const bool outro = c.kind == "ende";
		c.page.send("filmanhUebergang", outro ? "{\"art\":\"weg\"}" : "{\"art\":\"aus\"}");
		c.cleared = true;
		c.detach_at = c.t + (outro ? kOut + 0.2 : 0.3);
	}
	if (c.detach_at >= 0 && c.t >= c.detach_at) {
		c.detach_at = -1;
		c.phase = Phase::Idle;
		obs_queue_task(OBS_TASK_UI, detach_task, reinterpret_cast<void *>(c.run), false);
	}
}

void teardown();

// UI thread
void frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED) {
		// Only for streams of the FilMaNH scenes (like the automation), not for every stream from this OBS
		if (!setting("fx_intro") || !automation::sources_present())
			return;
		const spot::PrintFacts f = facts();
		spot::Json j;
		j.str("art", "start").num("haltMs", kIntroHoldMs).str("kicker", T("Curtain.Live"));
		j.str("titel", !f.job.empty() ? f.job : std::string("FilMaNH")).str("zeile", f.printer);
		const std::string cmd = accent_json(j);
		bool started = false;
		{
			std::lock_guard<std::mutex> lock(c.m);
			if (c.kind == "ende" && c.phase != Phase::Idle)
				return; // the outro of the previous stream is still being cleared
			// A wipe that hasn't switched yet: the intro takes its switch over, once it covers the screen
			const std::string waiting = c.kind == "wischer" && c.phase != Phase::Idle && c.switch_at >= 0 ? c.scene
															   : std::string();
			started = begin_locked("start", cmd, waiting.empty() ? -1 : kIntroCovered,
					       kIntroHoldMs / 1000.0 + kOut + 0.3);
			if (started)
				c.scene = waiting;
		}
		if (started)
			blog(LOG_INFO, "[filmanh] Vorhang: Vorspann");
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPED || event == OBS_FRONTEND_EVENT_RECORDING_STOPPED) {
		// The outro has done its job. Clear the page first: the browser source keeps its last picture while hidden,
		// and the outro must not flash up when the curtain is shown the next time.
		const bool streaming = obs_frontend_streaming_active(), recording = obs_frontend_recording_active();
		std::lock_guard<std::mutex> lock(c.m);
		if (c.kind != "ende" || c.phase == Phase::Idle || c.cleared)
			return;
		if (c.phase == Phase::Lead) {
			if (streaming)
				return;
			c.detach_at = 0; // nothing shown yet
			c.cleared = true;
			c.phase = Phase::Playing;
		} else if (!streaming && !recording) {
			c.page.send("filmanhUebergang", "{\"art\":\"aus\"}");
			c.cleared = true;
			c.detach_at = c.t + 0.3;
		} else if (!streaming && !c.outro_recording) {
			// Only the stream ended, the recording goes on: the outro leaves with its motion
			c.page.send("filmanhUebergang", "{\"art\":\"weg\"}");
			c.cleared = true;
			c.detach_at = c.t + kOut + 0.2;
		}
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		// Before OBS clears the scenes and obs-browser shuts down
		teardown();
	}
}

obs_source_info source_info()
{
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "FilMaNH Vorhang"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * { return &c; };
	info.destroy = [](void *) {};
	info.get_width = [](void *) -> uint32_t { return c.page.width(); };
	info.get_height = [](void *) -> uint32_t { return c.page.height(); };
	info.video_render = [](void *, gs_effect_t *) { c.page.render(); };
	info.enum_active_sources = [](void *, obs_source_enum_proc_t cb, void *param) { c.page.enumerate(cb, param); };
	info.enum_all_sources = [](void *, obs_source_enum_proc_t cb, void *param) { c.page.enumerate(cb, param); };
	return info;
}

} // namespace

void load()
{
	obs_source_info info = source_info();
	obs_register_source(&info);
	obs_frontend_add_event_callback(frontend_event, nullptr);
}

void start()
{
	{
		std::lock_guard<std::mutex> lock(c.m);
		if (c.source)
			return;
	}
	// Nobody touches the page before c.source is set (begin_locked checks it), and OBS is not called under the lock
	obs_source_t *source = obs_source_create_private(kSourceId, "FilMaNH Vorhang", nullptr);
	if (!source)
		return;
	c.page.create(source, "FilMaNH Vorhang", "werbung/uebergang.html");
	{
		std::lock_guard<std::mutex> lock(c.m);
		c.source = source;
	}
	obs_add_tick_callback(tick, nullptr);
}

namespace {

// UI thread (EXIT) or module unload; can run twice
void teardown()
{
	obs_remove_tick_callback(tick, nullptr); // waits for a running tick; afterwards nobody sends to the page
	uint32_t ch = 0;
	obs_source_t *source = nullptr;
	{
		std::lock_guard<std::mutex> lock(c.m);
		ch = reset_locked(); // Idle: outro()/events leave the page alone from now on
		source = c.source;
		c.source = nullptr; // begin_locked refuses from now on
	}
	if (ch && source)
		clear_channel(ch, source);
	c.page.destroy();
	if (source)
		obs_source_release(source);
}

} // namespace

void stop()
{
	obs_frontend_remove_event_callback(frontend_event, nullptr);
	teardown();
}

bool wipe_enabled()
{
	return setting("fx_wipe");
}

bool outro_enabled()
{
	return setting("fx_outro");
}

bool wipe_to(const std::string &scene)
{
	const double hold = std::clamp(obs_frontend_get_transition_duration() + 150, 450, 1800) / 1000.0;
	spot::Json j;
	j.str("art", "wischer").num("haltMs", (long long)(hold * 1000)).str("titel", "FilMaNH");
	const std::string cmd = accent_json(j);
	std::lock_guard<std::mutex> lock(c.m);
	if (c.phase != Phase::Idle) {
		// A switch still waiting (wipe, or intro that took one over) takes the newer target; otherwise (intro or
		// outro covering the screen) the caller switches itself
		if (c.switch_at >= 0) {
			c.scene = scene;
			return true;
		}
		return false;
	}
	// Switch a little after the curtain is in: the page may lag behind the plugin by a frame or an IPC hop
	if (!begin_locked("wischer", cmd, kIn + 0.08, kIn + hold + kOut + 0.2))
		return false;
	c.scene = scene;
	return true;
}

bool outro(bool on, bool with_recording)
{
	if (on) {
		{
			std::lock_guard<std::mutex> lock(c.m);
			if (c.phase != Phase::Idle || !c.source || !c.page.ready() ||
			    c.page.missing() != spot::Browser::Missing::None)
				return false; // a wipe is still running (or the page isn't there): the caller tries again
		}
		const spot::PrintFacts f = facts();
		spot::Json j;
		j.str("art", "ende").str("titel", T("Curtain.Thanks"));
		j.str("zeile", f.job.empty() ? std::string() : fill(T("Curtain.Done"), {{"job", f.job}}));
		const std::string cmd = accent_json(j);
		std::lock_guard<std::mutex> lock(c.m);
		if (c.phase != Phase::Idle || !begin_locked("ende", cmd, -1, kOutroMax))
			return false;
		c.outro_recording = with_recording;
		blog(LOG_INFO, "[filmanh] Vorhang: Abspann");
		return true;
	}
	std::lock_guard<std::mutex> lock(c.m);
	if (c.kind != "ende" || c.phase == Phase::Idle || c.cleared)
		return true;
	if (c.phase == Phase::Lead) {
		c.detach_at = 0;
		c.cleared = true;
		c.phase = Phase::Playing; // nothing was sent yet: just go
		return true;
	}
	c.page.send("filmanhUebergang", "{\"art\":\"weg\"}");
	c.cleared = true;
	c.detach_at = c.t + kOut + 0.2;
	blog(LOG_INFO, "[filmanh] Vorhang: Abspann zurückgenommen");
	return true;
}

void preview_wipe()
{
	if (live_now())
		return;
	spot::Json j;
	j.str("art", "wischer").num("haltMs", 450).str("titel", "FilMaNH");
	const std::string cmd = accent_json(j);
	std::lock_guard<std::mutex> lock(c.m);
	if (c.phase == Phase::Idle)
		begin_locked("wischer", cmd, -1, kIn + 0.45 + kOut + 0.2);
}

void preview_intro()
{
	if (live_now())
		return;
	const spot::PrintFacts f = facts();
	spot::Json j;
	j.str("art", "start").num("haltMs", 4000).str("kicker", T("Curtain.Live"));
	j.str("titel", !f.job.empty() ? f.job : std::string("FilMaNH")).str("zeile", f.printer);
	const std::string cmd = accent_json(j);
	std::lock_guard<std::mutex> lock(c.m);
	if (c.phase == Phase::Idle)
		begin_locked("start", cmd, -1, 4.0 + kOut + 0.3);
}

} // namespace filmanh_obs::vorhang
