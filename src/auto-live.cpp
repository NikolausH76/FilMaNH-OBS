#include "auto-live.h"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/config-file.h>
#include <util/platform.h>

#include "filmanh-client.h"
#include "kapitel.h"
#include "live-thumbnail.h"
#include "notice-window.h"
#include "print-key.h"
#include "source-common.h"
#include "spot-common.h"
#include "stream-state.h"
#include "youtube-client.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace filmanh_obs {
namespace {

constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kSettleMs = 15 * 1000;        // let OBS finish loading scenes and sources first
constexpr int64_t kKeyWaitMs = 60 * 1000;       // how long to wait for FilMaNH's print job ID
constexpr int64_t kStartTimeoutMs = 90 * 1000;  // how long OBS may take to start streaming
constexpr int64_t kRetryMs = 60 * 1000;         // after a transient error
constexpr int64_t kRetryLaterMs = 5 * 60 * 1000; // after an error that needs fixing first
constexpr int64_t kPrepareTimeoutMs = 5 * 60 * 1000; // how long the YouTube setup may take
constexpr int64_t kCheckTimeoutMs = 60 * 1000;       // manual start: how long to wait for the stream key check
constexpr int64_t kTestingValidMs = 7LL * 24 * 3600 * 1000;
constexpr int64_t kExpiryWarnMs = 24LL * 3600 * 1000;

int64_t steady_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

enum class Phase { Idle, Checking, Preparing, Starting, Live, Waiting };

// What the properties show (guarded by mutex)
struct Shown {
	Phase phase = Phase::Idle;
	std::string title, error, printer;
	bool short_print = false, handled = false;
	std::string key_result;
	int key_level = 0;
};

std::mutex mutex;
std::vector<std::pair<const void *, AutoLiveSettings>> configs;
Shown shown;
std::atomic<uint64_t> generation{1};

std::atomic<bool> loaded{false};
std::atomic<int64_t> loaded_at{0};
std::atomic<bool> account{false}; // OBS connected to an account (checked on the UI thread)
std::atomic<bool> registered{false};
// Manual start: does OBS stream with the "FilMaNH" key? 0 pending, 1 yes, 2 no (UI thread -> graphics thread)
std::atomic<int> key_matches{0};

// Graphics thread (tick callback) only
struct Run {
	Phase phase = Phase::Idle;
	std::string key;      // print in question (YouTube reuses the same broadcast after a restart)
	std::string seen_key; // last observed print
	bool was_printing = false;
	uint64_t print_run = 0;   // counts observed prints
	uint64_t request_run = 0; // print the request belongs to
	uint64_t handled_run = 0; // already handled for this print (started, too short, stopped manually)
	std::string handled_key;  // same, by print job ID (survives e.g. a printer change in the properties)
	std::string stopped_key;  // stream stopped during this print (persisted across OBS restarts)
	bool retrying = false;    // retry after an error: keep the error shown instead of "setting up"
	int64_t check_started = 0; // manual start: key check running since
	int64_t printing_since = 0;
	uint64_t ticket = 0;
	bool manual = false;
	std::string nudge; // video to switch live once the stream runs: YouTube may not do it by itself
	int64_t since = 0, retry_at = 0;
	int64_t failed_signed_in = 0; // sign-in time at the failure; a new sign-in retries immediately
	bool was_streaming = false;
	std::string noticed;         // notice already shown for this error
	int64_t expiry_noticed = 0;  // expiry notice already shown for this sign-in
	uint64_t key_ticket = 0;     // "Set up stream key" button
	uint64_t discard_ticket = 0; // cancelled while YouTube was still setting up: delete the broadcast afterwards
	float timer = 0;
	float thumb_elapsed = 0; // for the thumbnail (runs as a graphics task, not in the tick callback)
	int64_t account_checked = 0;
	int64_t expiry_checked = 0;
	std::string serial;
	std::string auto_serial; // automatic printer: the one followed (last seen printing)
	int64_t job_id = 0;
	bool thumbnail = false;
	std::string logo;
} run;

LiveThumbnail thumb;

void bump()
{
	generation++;
}

AutoLiveSettings effective()
{
	std::lock_guard<std::mutex> lock(mutex);
	for (const auto &[owner, st] : configs)
		if (st.enabled)
			return st;
	return configs.empty() ? AutoLiveSettings{} : configs.front().second;
}

void show(Phase phase, const std::string &error = {}, const std::string &title = {})
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		const std::string new_title = !title.empty() || phase == Phase::Idle ? title : shown.title;
		if (shown.phase == phase && shown.error == error && shown.title == new_title)
			return;
		shown.phase = phase;
		shown.error = error;
		shown.title = new_title;
	}
	bump();
}

std::string strip_brand(const std::string &model)
{
	return split_model(model).model;
}

std::string print_key(const filmanh::Printer &p)
{
	if (const filmanh::PrintInfo *pr = p.current_print(); pr && pr->job_id > 0)
		return p.serial + "#" + std::to_string(pr->job_id) +
		       (pr->started_ms > 0 ? "@" + std::to_string(pr->started_ms) : std::string());
	return p.serial + ":" + p.job;
}

// printing: fill in the print details (otherwise only printer and model, for a manual stream without a print)
std::string fill_from(const std::string &tpl, const filmanh::Snapshot &snap, const filmanh::Printer &p, bool printing,
		      bool lines)
{
	std::string job, material, remaining;
	if (printing) {
		const spot::PrintFacts f = spot::basic_facts(snap, p, nullptr);
		job = p.job;
		if (job.empty())
			if (const filmanh::PrintInfo *pr = p.current_print())
				job = pr->name;
		job = auto_live_job_name(job);
		material = f.material;
		remaining = spot::duration_text(p.remaining_min);
	}
	const ModelName m = split_model(p.model);
	return auto_live_fill(tpl, m.brand, m.model, p.name.empty() ? m.model : p.name, job, material, remaining, lines);
}

bool numbered(const std::string &key)
{
	return key.find('#') != std::string::npos;
}

// State file (no secrets): the print during which the stream was stopped
std::string state_file()
{
	if (const char *f = getenv("FILMANH_YOUTUBE_FILE"))
		return std::string(f) + ".autolive";
	char *path = obs_module_config_path("auto-live.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

void load_stopped_key()
{
	const std::string file = state_file();
	FILE *f = file.empty() ? nullptr : fopen(file.c_str(), "rb");
	if (!f)
		return;
	char buf[512] = {};
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	obs_data_t *d = obs_data_create_from_json(std::string(buf, n).c_str());
	if (d) {
		run.stopped_key = obs_data_get_string(d, "stopped_key");
		obs_data_release(d);
	}
}

void save_stopped_key(const std::string &key)
{
	if (run.stopped_key == key)
		return;
	run.stopped_key = key;
	const std::string file = state_file();
	if (file.empty())
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "stopped_key", key.c_str());
	if (const size_t slash = file.rfind('/'); slash != std::string::npos)
		os_mkdirs(file.substr(0, slash).c_str());
	obs_data_save_json_safe(d, file.c_str(), "tmp", "bak");
	obs_data_release(d);
}

void mark_handled(const std::string &key)
{
	run.handled_run = run.print_run;
	if (numbered(key))
		run.handled_key = key;
}

bool test_account()
{
	static const bool on = getenv("FILMANH_TEST_OBS_ACCOUNT") != nullptr;
	return on;
}

void refresh_account(void *)
{
	account = obs_account_connected();
}

// ---------- Stream key in OBS (UI thread) ----------

enum class Apply { Ok, NoService, NotYouTube };

// YouTube via RTMP(S): the built-in YouTube service or a custom server at youtube.com
bool youtube_service(const char *id, obs_data_t *s)
{
	if (!id)
		return false;
	if (strcmp(id, "rtmp_common") == 0) {
		const std::string service = obs_data_get_string(s, "service");
		return service == "YouTube - RTMPS" || service == "YouTube - RTMP";
	}
	if (strcmp(id, "rtmp_custom") == 0) {
		const std::string server = obs_data_get_string(s, "server");
		return server.find(".youtube.com/") != std::string::npos || server.find(".youtube.com:") != std::string::npos;
	}
	return false;
}

// Manual start (UI thread): does OBS stream with our own key? Only then does a broadcast belong to it.
void check_key_task(void *param)
{
	const std::unique_ptr<youtube::StreamTarget> t(static_cast<youtube::StreamTarget *>(param));
	obs_service_t *svc = obs_frontend_get_streaming_service();
	bool match = false;
	if (svc) {
		obs_data_t *s = obs_service_get_settings(svc);
		match = youtube_service(obs_service_get_id(svc), s) && t->key == obs_data_get_string(s, "key");
		obs_data_release(s);
	}
	key_matches = match ? 1 : 2;
}

Apply apply_target(const youtube::StreamTarget &t)
{
	obs_service_t *svc = obs_frontend_get_streaming_service();
	if (!svc)
		return Apply::NoService;
	const char *id = obs_service_get_id(svc);
	obs_data_t *s = obs_service_get_settings(svc);
	Apply result = Apply::Ok;
	const std::string old_key = obs_data_get_string(s, "key");
	bool changed = false;
	if (!youtube_service(id, s)) {
		// Other service (Twitch, Restream, custom server, YouTube HLS): never switch
		result = Apply::NotYouTube;
	} else if (old_key != t.key) {
		obs_data_set_string(s, "key", t.key.c_str());
		changed = true;
	}
	if (changed) {
		obs_service_update(svc, s);
		obs_frontend_save_streaming_service();
		blog(LOG_INFO, "[filmanh] Stream-Schlüssel „FilMaNH“ in OBS eingetragen");
	}
	obs_data_release(s);
	return result;
}

void key_result(const std::string &text, int level)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		shown.key_result = text;
		shown.key_level = level;
	}
	bump();
}

struct StartJob {
	youtube::StreamTarget target;
	bool start = true;
};

void start_task(void *param)
{
	const std::unique_ptr<StartJob> job(static_cast<StartJob *>(param));
	if (obs_frontend_streaming_active()) {
		// Already running (manually): never touch a running stream's settings
		if (!job->start)
			key_result(T("AutoLive.Key.Streaming"), 1);
		return;
	}
	if (job->start && obs_account_connected()) {
		blog(LOG_WARNING, "[filmanh] Automatisch live: OBS ist mit einem Konto verbunden – nicht gestartet");
		return;
	}
	const Apply a = apply_target(job->target);
	if (a != Apply::Ok) {
		blog(LOG_WARNING, "[filmanh] Automatisch live: Stream-Dienst in OBS ist nicht YouTube – nicht gestartet");
		key_result(T("AutoLive.Key.Service"), 2);
		return;
	}
	if (!job->start) {
		if (obs_account_connected())
			key_result(std::string(T("AutoLive.Key.Done")) + " " + T("AutoLive.Key.Restart"), 1);
		else
			key_result(T("AutoLive.Key.Done"), 0);
		return;
	}
	blog(LOG_INFO, "[filmanh] Automatisch live: Stream startet");
	obs_frontend_streaming_start();
}

void queue_start(const youtube::StreamTarget &target, bool start)
{
	if (test_golive()) {
		// Headless test: don't touch OBS, and never log the key
		blog(LOG_INFO, "[filmanh] TEST: Stream-Schlüssel würde eingetragen (Server %s, Schlüssel %zu Zeichen)%s",
		     target.server.c_str(), target.key.size(), start ? ", Stream startet" : "");
		if (start)
			set_simulated_streaming(true);
		else if (test_account())
			key_result(std::string(T("AutoLive.Key.Done")) + " " + T("AutoLive.Key.Restart"), 1);
		else
			key_result(T("AutoLive.Key.Done"), 0);
		return;
	}
	obs_queue_task(OBS_TASK_UI, start_task, new StartJob{target, start}, false);
}

std::string date_text(int64_t ms)
{
	const time_t t = time_t(ms / 1000);
	tm local = {};
	localtime_r(&t, &local);
	char buf[32];
	strftime(buf, sizeof(buf), "%d.%m. %H:%M", &local);
	return buf;
}

void notice_once(const std::string &id, const std::string &title, const std::string &text)
{
	// Never while streaming (the window could end up in a screen capture)
	if (run.noticed == id || streaming_active())
		return;
	run.noticed = id;
	show_notice(title, text);
}

// ---------- Tick (graphics thread) ----------

// Deletes the job's unneeded broadcast so it can't go live with a stale title on the next stream. Adopted broadcasts
// (prepared in YouTube Studio) are kept; if the setup is still running, deletion happens afterwards.
void discard_unused(uint64_t ticket)
{
	const youtube::LiveStatus ls = youtube::Client::shared().live_status();
	if (ls.ticket != ticket)
		return;
	if (ls.job == youtube::LiveJob::Working) {
		run.discard_ticket = ticket;
		return;
	}
	if (ls.job == youtube::LiveJob::Ready && !ls.adopted)
		youtube::Client::shared().discard_broadcast(ls.video_id);
}

void request(const AutoLiveSettings &cfg, const filmanh::Snapshot *snap, const filmanh::Printer *p, bool printing,
	     const std::string &key, bool manual)
{
	youtube::BroadcastRequest req;
	req.key = key;
	req.privacy = cfg.privacy;
	if (snap && p) {
		req.title = fill_from(cfg.title, *snap, *p, printing, false);
		req.description = fill_from(cfg.description, *snap, *p, printing, true);
	} else {
		req.title = auto_live_fill(cfg.title, "", "", "", "", "", "", false);
		req.description = auto_live_fill(cfg.description, "", "", "", "", "", "", true);
	}
	run.ticket = youtube::Client::shared().prepare_broadcast(req);
	run.key = key;
	run.manual = manual;
	run.phase = Phase::Preparing;
	run.since = steady_ms();
	run.serial = p && printing ? p->serial : std::string();
	run.job_id = 0;
	if (p && printing)
		if (const filmanh::PrintInfo *pr = p->current_print())
			run.job_id = pr->job_id;
	run.thumbnail = cfg.thumbnail && p && printing;
	run.logo = cfg.logo;
	blog(LOG_INFO, "[filmanh] Automatisch live: richte Übertragung ein (%s)%s", req.title.c_str(),
	     manual ? " – Stream von Hand gestartet" : "");
	// Retry after an error: keep the error shown (no property refresh every minute)
	if (!run.retrying)
		show(Phase::Preparing);
}

// ---------- Thumbnail (graphics tasks, see live-thumbnail.h) ----------

struct ThumbBegin {
	std::string serial, video_id;
	int64_t job_id = 0;
	std::string logo;
};

void thumb_begin_task(void *param)
{
	const std::unique_ptr<ThumbBegin> b(static_cast<ThumbBegin *>(param));
	thumb.begin(b->serial, b->video_id, b->job_id, b->logo);
}

void thumb_tick_task(void *param)
{
	thumb.tick(float(reinterpret_cast<uintptr_t>(param)) / 1000.0f);
}

void thumb_cancel_task(void *)
{
	thumb.cancel();
}

void tick(void *, float seconds)
{
	run.thumb_elapsed += seconds;
	run.timer += seconds;
	if (run.timer < 0.5f)
		return;
	run.timer = 0;
	obs_queue_task(OBS_TASK_GRAPHICS, thumb_tick_task,
		       reinterpret_cast<void *>(uintptr_t(std::lround(run.thumb_elapsed * 1000.0f))), false);
	run.thumb_elapsed = 0;
	if (!loaded)
		return;
	const int64_t now = steady_ms();
	if (now - loaded_at < (test_golive() ? 1000 : kSettleMs))
		return;
	const AutoLiveSettings cfg = effective();
	youtube::Client &yt = youtube::Client::shared();

	if (!test_golive() && now - run.account_checked > 5000) {
		run.account_checked = now;
		obs_queue_task(OBS_TASK_UI, refresh_account, nullptr, false);
	}
	const bool account_connected = test_golive() ? test_account() : account.load();

	// Cancelled job that was still running: wait for its result, then discard the broadcast
	if (run.discard_ticket) {
		const youtube::LiveStatus ls = yt.live_status();
		if (ls.ticket != run.discard_ticket || ls.job != youtube::LiveJob::Working) {
			const uint64_t ticket = run.discard_ticket;
			run.discard_ticket = 0;
			discard_unused(ticket);
		}
	}

	// "Set up stream key" button
	if (run.key_ticket) {
		const youtube::LiveStatus ls = yt.live_status();
		if (ls.ticket != run.key_ticket) {
			run.key_ticket = 0;
		} else if (ls.job == youtube::LiveJob::Ready && ls.target) {
			run.key_ticket = 0;
			queue_start(*ls.target, false);
		} else if (ls.job == youtube::LiveJob::Failed) {
			run.key_ticket = 0;
			key_result(fill(T("AutoLive.Key.Failed"), {{"detail", ls.error}}), 2);
		}
	}

	// FilMaNH data, selected printer only. Briefly disconnected: the last known state applies.
	const auto snap = filmanh::Client::shared().snapshot();
	const bool fresh = snap && (filmanh::Client::shared().status().link == filmanh::Link::Online ||
				    now_ms() - snap->received_ms < kStaleMs);
	// Automatic (empty): the printing printer, staying with the one already followed while it prints
	const filmanh::Printer *p = nullptr;
	if (fresh)
		p = cfg.serial.empty() ? snap->pick("", run.auto_serial) : snap->find(cfg.serial);
	if (cfg.serial.empty() && p && p->connected && p->printing())
		run.auto_serial = p->serial;
	kapitel::tick(p && p->connected ? p : nullptr, streaming_active());
	bool printing = run.was_printing;
	std::string key = run.seen_key;
	if (p && p->connected) {
		printing = p->printing();
		if (printing) {
			key = print_key(*p);
			// New print: start observed or a different job ID (not the switch from file name to job ID)
			const bool both_numbered = numbered(key) && numbered(run.seen_key);
			if (!run.was_printing || (both_numbered && !same_print_key(key, run.seen_key))) {
				run.print_run++;
				run.printing_since = now;
			}
			run.seen_key = key;
		}
		run.was_printing = printing;
	} else if (!p) {
		printing = false; // no data or a different printer selected
	}
	const bool streaming = streaming_active();
	const bool started_streaming = streaming && !run.was_streaming;
	const bool stopped_streaming = !streaming && run.was_streaming;
	run.was_streaming = streaming;

	// A stream during this print, however started, marks the print handled. If it ends while still printing
	// (stopped manually or given up, not an OBS crash), it stays off for this print, even after an OBS restart.
	if (streaming && printing && run.phase != Phase::Starting)
		mark_handled(key);
	if (stopped_streaming && printing && run.phase != Phase::Starting) {
		mark_handled(key);
		if (numbered(key)) {
			save_stopped_key(key);
			blog(LOG_INFO, "[filmanh] Automatisch live: Stream im laufenden Druck beendet – für diesen Druck aus");
		}
	}

	// Warn before the sign-in expires (Google project in testing mode: 7 days)
	if (cfg.enabled && cfg.testing_project && !streaming && now - run.expiry_checked > 60000) {
		run.expiry_checked = now;
		const int64_t signed_in = yt.status().signed_in_ms;
		const int64_t expires = signed_in + kTestingValidMs;
		if (signed_in > 0 && run.expiry_noticed != signed_in && now_ms() > expires - kExpiryWarnMs) {
			run.expiry_noticed = signed_in;
			show_notice(T("AutoLive.Notice.Expiry.Title"),
				    fill(T("AutoLive.Expiry.Soon"), {{"date", date_text(expires)}}));
		}
	}

	const std::string printer_name = p ? (p->name.empty() ? strip_brand(p->model) : p->name) : cfg.serial;
	const bool same_print = printing && run.print_run == run.request_run;
	if (!cfg.enabled && (run.phase == Phase::Preparing || run.phase == Phase::Waiting || run.phase == Phase::Checking)) {
		run.phase = Phase::Idle;
		run.retrying = false;
		show(Phase::Idle);
	}

	switch (run.phase) {
	case Phase::Idle: {
		if (streaming) {
			// Started manually: first check whether OBS streams with our own key; otherwise no broadcast
			// belongs to it (other service or key)
			if (started_streaming && cfg.enabled && cfg.manual && !account_connected) {
				run.ticket = yt.prepare_stream();
				run.phase = Phase::Checking;
				run.check_started = now;
				run.request_run = run.print_run;
				key_matches = 0;
			}
			return;
		}
		const bool handled = printing && (run.handled_run == run.print_run ||
						  (numbered(key) && (same_print_key(key, run.handled_key) || same_print_key(key, run.stopped_key))));
		{
			bool changed;
			{
				std::lock_guard<std::mutex> lock(mutex);
				const bool short_print = printing && shown.short_print;
				changed = shown.handled != handled || shown.short_print != short_print;
				shown.handled = handled;
				shown.short_print = short_print;
			}
			if (changed)
				bump();
		}
		if (!cfg.enabled || !printing || handled || !p || !p->connected) {
			run.retrying = false;
			return;
		}
		// Wait for the print job ID (it survives an OBS restart), at most one minute
		if (!numbered(key) && now - run.printing_since < kKeyWaitMs)
			return;
		if (!p->remaining_min || *p->remaining_min <= 0)
			return; // remaining time still unknown (preparing): wait
		if (*p->remaining_min < cfg.min_minutes) {
			mark_handled(key);
			blog(LOG_INFO, "[filmanh] Automatisch live: Druck zu kurz (%d min) – kein Stream", *p->remaining_min);
			{
				std::lock_guard<std::mutex> lock(mutex);
				shown.short_print = true;
			}
			bump();
			return;
		}
		if (account_connected) {
			const std::string text = T("AutoLive.State.Account");
			show(Phase::Idle, text);
			notice_once("account:" + key, T("AutoLive.Notice.Title"),
				    fill(T("AutoLive.Notice.Text"), {{"printer", printer_name}, {"detail", text}}));
			return;
		}
		request(cfg, snap.get(), p, true, key, false);
		run.request_run = run.print_run;
		return;
	}
	case Phase::Checking: {
		const youtube::LiveStatus ls = yt.live_status();
		if (!streaming || ls.ticket != run.ticket || now - run.check_started > kCheckTimeoutMs) {
			run.phase = Phase::Idle;
			return;
		}
		if (ls.job == youtube::LiveJob::Failed) {
			run.phase = Phase::Idle;
			show(Phase::Idle, ls.error);
			return;
		}
		if (ls.job != youtube::LiveJob::Ready || !ls.target)
			return;
		if (key_matches == 0) {
			key_matches = 3; // check in progress
			if (test_golive())
				key_matches = getenv("FILMANH_TEST_OTHER_KEY") ? 2 : 1;
			else
				obs_queue_task(OBS_TASK_UI, check_key_task, new youtube::StreamTarget(*ls.target), false);
			return;
		}
		if (key_matches == 3)
			return;
		if (key_matches == 2) {
			blog(LOG_INFO, "[filmanh] Automatisch live: Stream von Hand läuft nicht über den Schlüssel „FilMaNH“ – "
				       "keine Übertragung eingerichtet");
			discard_unused(run.ticket); // prepared before the stream was started by hand
			run.phase = Phase::Idle;
			return;
		}
		request(cfg, p ? snap.get() : nullptr, p, printing, printing ? key : "manual:" + std::to_string(now_ms()),
			true);
		run.request_run = run.print_run;
		return;
	}
	case Phase::Preparing: {
		const youtube::LiveStatus ls = yt.live_status();
		if (ls.ticket != run.ticket) {
			run.phase = Phase::Idle; // superseded: start over
			return;
		}
		if (!run.manual && !same_print) {
			// Print ended before the start: the broadcast isn't needed
			discard_unused(run.ticket);
			run.phase = Phase::Idle;
			run.retrying = false;
			show(Phase::Idle);
			return;
		}
		const bool timed_out = ls.job == youtube::LiveJob::Working && now - run.since > kPrepareTimeoutMs;
		if (ls.job == youtube::LiveJob::Failed || timed_out) {
			const std::string error = timed_out ? std::string(T("AutoLive.State.NoAnswer")) : ls.error;
			if (timed_out)
				discard_unused(run.ticket); // if the result still arrives, the broadcast is discarded
			if (run.manual) {
				// Manual start: no retry, the stream is already running
				run.phase = Phase::Idle;
				show(Phase::Idle, error);
				return;
			}
			show(Phase::Waiting, error);
			run.phase = Phase::Waiting;
			run.retry_at = now + (timed_out || ls.retry ? kRetryMs : kRetryLaterMs);
			run.failed_signed_in = yt.status().signed_in_ms;
			notice_once("error:" + run.key + ":" + error, T("AutoLive.Notice.Title"),
				    fill(T("AutoLive.Notice.Text"), {{"printer", printer_name}, {"detail", error}}));
			return;
		}
		if (ls.job != youtube::LiveJob::Ready || !ls.target)
			return;
		run.retrying = false;
		run.nudge = ls.adopted && ls.due ? ls.video_id : std::string();
		if (run.manual) {
			// The stream was already running when the broadcast was bound: YouTube won't start it by itself
			yt.go_live(ls.video_id);
			run.phase = Phase::Live;
			show(Phase::Live, {}, ls.title);
		} else if (streaming) {
			// Started by hand while YouTube was still setting up: from here on like any stream started by hand
			// (own key? then switch the broadcast live, YouTube doesn't do it for a stream already running)
			run.phase = Phase::Checking;
			run.check_started = now;
			key_matches = 0;
		} else {
			queue_start(*ls.target, true);
			run.phase = Phase::Starting;
			run.since = now;
			show(Phase::Starting, {}, ls.title);
		}
		if (run.thumbnail && ls.created && !run.serial.empty())
			obs_queue_task(OBS_TASK_GRAPHICS, thumb_begin_task, new ThumbBegin{run.serial, ls.video_id, run.job_id, run.logo},
				       false);
		return;
	}
	case Phase::Starting:
		if (streaming) {
			mark_handled(key);
			run.phase = Phase::Live;
			show(Phase::Live, {}, yt.live_status().title);
			blog(LOG_INFO, "[filmanh] Automatisch live: Stream läuft");
			if (!run.nudge.empty())
				yt.go_live(run.nudge); // prepared in Studio, perhaps without auto-start
			run.nudge.clear();
		} else if (now - run.since > kStartTimeoutMs) {
			// OBS didn't start (it shows the reason itself); don't retry for this print
			discard_unused(run.ticket);
			if (printing && run.print_run == run.request_run)
				mark_handled(key);
			run.phase = Phase::Idle;
			show(Phase::Idle, T("AutoLive.State.NotStarted"));
		}
		return;
	case Phase::Live:
		if (!streaming) {
			run.phase = Phase::Idle;
			run.manual = false;
			show(Phase::Idle);
		}
		return;
	case Phase::Waiting:
		if (streaming) {
			run.phase = Phase::Idle;
			run.retrying = false;
			run.was_streaming = false; // the stream was started manually: treat it as new on the next tick
		} else if (!same_print) {
			run.noticed.clear();
			run.phase = Phase::Idle;
			run.retrying = false;
			show(Phase::Idle);
		} else if (now >= run.retry_at || yt.status().signed_in_ms != run.failed_signed_in) {
			run.phase = Phase::Idle; // retry on the next tick (the error stays visible until then)
			run.retrying = true;
		}
		return;
	}
}

// Unregister the tick (waits for a running tick), then release the thumbnail's private source before OBS's teardown,
// which would otherwise destroy all remaining sources itself.
void stop_ticking(bool video_running)
{
	if (registered.exchange(false))
		obs_remove_tick_callback(tick, nullptr);
	// The thumbnail belongs to the graphics thread: release it there (after already queued tasks). Without a
	// graphics thread (plugin unloading), release it directly.
	if (video_running)
		obs_queue_task(OBS_TASK_GRAPHICS, thumb_cancel_task, nullptr, true);
	else
		thumb.cancel();
}

void frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		loaded_at = steady_ms();
		loaded = true;
		account = obs_account_connected();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		loaded = false;
		stop_ticking(true);
	} else if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGED) {
		account = obs_account_connected();
	}
}

} // namespace

// For hashtags: only letters (incl. accented Latin), digits and underscore; spaces, dashes or emoji would break the
// hashtag.
std::string hashtag_text(const std::string &value)
{
	std::string tag;
	const auto *s = reinterpret_cast<const unsigned char *>(value.data());
	for (size_t i = 0; i < value.size();) {
		const unsigned char c = s[i];
		if (c < 0x80) {
			if (std::isalnum(c) || c == '_')
				tag += char(c);
			i++;
			continue;
		}
		const size_t len = (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
		if (len == 2 && i + 1 < value.size()) {
			const unsigned cp = (c & 0x1F) << 6 | (s[i + 1] & 0x3F);
			// Latin letters U+00C0-U+024F except × and ÷
			if (cp >= 0xC0 && cp <= 0x24F && cp != 0xD7 && cp != 0xF7 && (s[i + 1] & 0xC0) == 0x80)
				tag.append(value, i, 2);
		}
		i += std::min(len, value.size() - i);
	}
	return tag;
}

ModelName split_model(const std::string &full)
{
	static const char *brands[] = {"Bambu Lab", "Snapmaker", "Creality", "Original Prusa", "Prusa", "Anycubic",
				       "Elegoo", "Flashforge", "FlashForge", "QIDI", "Qidi", "Sovol", "Voron"};
	for (const char *b : brands) {
		const size_t n = strlen(b);
		if (full.size() > n + 1 && full.compare(0, n, b) == 0 && full[n] == ' ')
			return {b, full.substr(n + 1)};
	}
	return {"", full};
}

std::string auto_live_fill(const std::string &template_text, const std::string &brand, const std::string &model,
			   const std::string &printer, const std::string &job, const std::string &material,
			   const std::string &remaining, bool lines)
{
	// Older texts (and own ones) name Bambu Lab outright: follow the printer's brand instead
	std::string tpl = template_text;
	if (brand != "Bambu Lab") {
		auto replace_all = [&tpl](const std::string &from, const std::string &to) {
			for (size_t at = tpl.find(from); at != std::string::npos; at = tpl.find(from, at + to.size()))
				tpl.replace(at, from.size(), to);
		};
		replace_all("Bambu Lab {modell}", brand.empty() ? "{modell}" : "{marke} {modell}");
		replace_all("Bambu Lab {model}", brand.empty() ? "{model}" : "{brand} {model}");
		replace_all("#BambuLab", "#{marke}");
		if (brand.empty())
			for (const char *gone : {"#{marke} ", "#{brand} ", "{marke} ", "{brand} "})
				replace_all(gone, "");
	}
	const std::pair<const char *, const std::string *> values[] = {
		{"marke", &brand},	{"brand", &brand},
		{"modell", &model},	{"model", &model},	 {"drucker", &printer}, {"printer", &printer},
		{"auftrag", &job},	{"job", &job},		 {"material", &material}, {"restzeit", &remaining},
		{"time", &remaining}};
	// If a value is missing, don't leave a trailing separator ("... printer -")
	auto trailing = [](const std::string &s) {
		static const char *seps[] = {" ", "-", "\xE2\x80\x93", "\xE2\x80\x94", "\xC2\xB7", "|", ":", "\t"};
		for (const char *sep : seps) {
			const size_t n = strlen(sep);
			if (s.size() >= n && s.compare(s.size() - n, n, sep) == 0)
				return n;
		}
		return size_t(0);
	};
	std::string result;
	bool blank_before = true; // no leading or double blank lines
	size_t start = 0;
	while (start <= tpl.size()) {
		size_t end = tpl.find('\n', start);
		if (end == std::string::npos)
			end = tpl.size();
		std::string raw = tpl.substr(start, end - start);
		start = end + 1;
		// Description: strip leading indentation (e.g. pasted from a terminal)
		if (lines)
			raw.erase(0, std::min(raw.find_first_not_of(" \t"), raw.size()));
		std::string line;
		bool missing = false;
		for (size_t i = 0; i < raw.size();) {
			bool replaced = false;
			if (raw[i] == '{')
				for (const auto &[key, value] : values) {
					const size_t n = strlen(key);
					if (raw.compare(i + 1, n, key) == 0 && i + 1 + n < raw.size() && raw[i + 1 + n] == '}') {
						if (!line.empty() && line.back() == '#') {
							// Hashtag: no spaces/punctuation; empty value drops the '#'
							const std::string tag = hashtag_text(*value);
							if (tag.empty())
								line.pop_back();
							else
								line += tag;
						} else {
							line += *value;
							missing = missing || value->empty();
						}
						i += n + 2;
						replaced = true;
						break;
					}
				}
			if (!replaced)
				line += raw[i++];
		}
		// Description: a sentence with a missing value is dropped entirely
		if (lines && missing)
			continue;
		for (size_t pos; (pos = line.find("  ")) != std::string::npos;) // empty value mid-sentence
			line.erase(pos, 1);
		// Title: no trailing separator; description: only trailing whitespace (a ":" there is intentional)
		if (lines)
			while (!line.empty() && (line.back() == ' ' || line.back() == '\t'))
				line.pop_back();
		else
			for (size_t n; (n = trailing(line)) > 0;)
				line.erase(line.size() - n);
		if (line.empty() && blank_before)
			continue;
		blank_before = line.empty();
		result += (result.empty() ? "" : "\n") + line;
	}
	while (!result.empty() && result.back() == '\n')
		result.pop_back();
	return result;
}

std::string auto_live_job_name(std::string job)
{
	// Bambu Studio appends the plate ("Name_plate_2"), meaningless to viewers
	auto ends_with_ci = [](const std::string &s, const std::string &suffix) {
		if (s.size() < suffix.size())
			return false;
		for (size_t i = 0; i < suffix.size(); i++)
			if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) != suffix[i])
				return false;
		return true;
	};
	for (const char *ext : {".gcode.3mf", ".3mf", ".gcode"})
		if (ends_with_ci(job, ext))
			job.erase(job.size() - strlen(ext));
	size_t end = job.size();
	while (end > 0 && std::isdigit(static_cast<unsigned char>(job[end - 1])))
		end--;
	const std::string plate = "_plate_";
	if (end < job.size() && end >= plate.size() &&
	    ends_with_ci(job.substr(0, end), plate))
		job.erase(end - plate.size());
	while (!job.empty() && (job.back() == ' ' || job.back() == '_'))
		job.pop_back();
	return job;
}

bool obs_account_connected()
{
	config_t *cfg = obs_frontend_get_profile_config();
	const char *type = cfg ? config_get_string(cfg, "Auth", "Type") : nullptr;
	return type && *type;
}

void auto_live_configure(const void *owner, const AutoLiveSettings &settings)
{
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(mutex);
		bool found = false;
		for (auto &[o, st] : configs)
			if (o == owner) {
				// Refresh only on enable/printer/minimum-time changes, not on every keystroke in the
				// title (a refresh steals the field's focus).
				changed = st.enabled != settings.enabled || st.serial != settings.serial ||
					  st.min_minutes != settings.min_minutes;
				st = settings;
				found = true;
			}
		if (!found)
			configs.emplace_back(owner, settings);
	}
	if (changed)
		bump();
}

void auto_live_forget(const void *owner)
{
	std::lock_guard<std::mutex> lock(mutex);
	for (auto it = configs.begin(); it != configs.end();)
		it = it->first == owner ? configs.erase(it) : it + 1;
}

void auto_live_load()
{
	obs_frontend_add_event_callback(frontend_event, nullptr);
	load_stopped_key();
	obs_add_tick_callback(tick, nullptr);
	registered = true;
	if (test_golive()) {
		// Headless test: OBS never sends "finished loading"
		loaded_at = steady_ms();
		loaded = true;
	}
}

void auto_live_unload()
{
	obs_frontend_remove_event_callback(frontend_event, nullptr);
	stop_ticking(false);
}

uint64_t auto_live_generation()
{
	return generation.load();
}

void auto_live_setup_key()
{
	{
		// While a broadcast is being set up, the two jobs would supersede each other
		std::lock_guard<std::mutex> lock(mutex);
		if (shown.phase == Phase::Preparing || shown.phase == Phase::Starting) {
			shown.key_result = T("AutoLive.Key.Busy");
			shown.key_level = 1;
			generation++;
			return;
		}
	}
	// No abort when an account is connected: the profile entry may be stale (OBS only removes it on exit after
	// "Disconnect Account"), and setting the key does no harm. The tick (graphics thread) picks up the result.
	const uint64_t ticket = youtube::Client::shared().prepare_stream();
	obs_queue_task(
		OBS_TASK_GRAPHICS, [](void *param) { run.key_ticket = reinterpret_cast<uintptr_t>(param); },
		reinterpret_cast<void *>(uintptr_t(ticket)), false);
	key_result(T("AutoLive.Key.Working"), 0);
}

AutoLiveInfo auto_live_info(const AutoLiveSettings &st)
{
	AutoLiveInfo out;
	Shown s;
	{
		std::lock_guard<std::mutex> lock(mutex);
		s = shown;
	}
	const youtube::Status yst = youtube::Client::shared().status();
	auto line = [&](const std::string &text, int level) {
		out.text += (out.text.empty() ? "" : "\n") + text;
		out.level = std::max(out.level, level);
	};
	if (!st.enabled) {
		line(T("AutoLive.State.Off"), 0);
	} else if (!test_golive() && obs_account_connected()) {
		line(T("AutoLive.State.Account"), 2);
	} else if (yst.state == youtube::State::NotConfigured) {
		line(T("AutoLive.State.NotSignedIn"), 1);
	} else if (yst.state == youtube::State::Revoked) {
		line(T("AutoLive.State.Revoked"), 2);
	} else if (!yst.can_write) {
		line(T("AutoLive.State.NoWrite"), 1);
	} else {
		switch (s.phase) {
		case Phase::Checking:
		case Phase::Preparing: line(T("AutoLive.State.Preparing"), 0); break;
		case Phase::Starting: line(T("AutoLive.State.Starting"), 0); break;
		case Phase::Live: {
			line(fill(T("AutoLive.State.Live"), {{"title", s.title}}), 0);
			const youtube::LiveStatus ls = youtube::Client::shared().live_status();
			if (ls.go_live_failed)
				line(T("AutoLive.State.NotLive"), 2);
			if (ls.thumbnail == "ok")
				line(T("AutoLive.Thumbnail.Ok"), 0);
			else if (!ls.thumbnail.empty())
				line(fill(T("AutoLive.Thumbnail.Error"), {{"detail", ls.thumbnail}}), 1);
			break;
		}
		case Phase::Waiting: line(fill(T("AutoLive.State.Failed"), {{"detail", s.error}}), 2); break;
		case Phase::Idle:
			if (!s.error.empty())
				line(fill(T("AutoLive.State.Failed"), {{"detail", s.error}}), 1);
			else if (s.short_print)
				line(fill(T("AutoLive.State.Short"), {{"min", std::to_string(st.min_minutes)}}), 0);
			else if (s.handled)
				line(T("AutoLive.State.Done"), 0);
			else
				line(fill(T("AutoLive.State.Ready"), {{"min", std::to_string(st.min_minutes)}}), 0);
			break;
		}
	}
	if (st.enabled && st.testing_project && yst.signed_in_ms > 0) {
		const int64_t expires = yst.signed_in_ms + kTestingValidMs;
		if (now_ms() > expires - kExpiryWarnMs)
			line(fill(T("AutoLive.Expiry.Soon"), {{"date", date_text(expires)}}), 1);
		else
			line(fill(T("AutoLive.Expiry"), {{"date", date_text(expires)}}), 0);
	}
	if (!s.key_result.empty())
		line(s.key_result, s.key_level);
	return out;
}

} // namespace filmanh_obs
