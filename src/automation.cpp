#include "automation.h"

#include "auto-live.h"
#include "auto-stop.h"
#include "filmanh-client.h"
#include "scene-switch.h"
#include "settings-store.h"
#include "source-common.h"
#include "vorhang.h"
#include "youtube-client.h"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace filmanh_obs::automation {

namespace {

constexpr int64_t kStaleMs = 60 * 1000;

std::mutex m;
AutoStop auto_stop;     // guarded by m
SceneSwitch scene_switch; // graphics thread
AutoStopSettings stop_settings;
SceneSwitchSettings scene_settings;
uint64_t seen_generation = 0;
const int owner = 0; // auto_live_configure owner
// A FilMaNH source exists in the current scene collection: only then the automation acts (a stream of another
// scene collection, e.g. a game, is never stopped or started by a print)
std::atomic<bool> present{false};
bool configured_present = false;
int64_t present_checked = 0;

bool find_present()
{
	bool found = false;
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			if (settings::kind_of_source(obs_source_get_unversioned_id(src))) {
				*static_cast<bool *>(param) = true;
				return false;
			}
			return true;
		},
		&found);
	return found;
}

std::string trim(const std::string &s)
{
	const char *ws = " \t\r\n";
	const auto a = s.find_first_not_of(ws);
	return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(ws) - a + 1);
}

// Reads the common settings again (graphics thread)
void configure()
{
	const std::string printer = settings::printer();

	obs_data_t *e = settings::effective(settings::kStop);
	const bool here = present.load();
	configured_present = here;
	stop_settings.enabled = here && obs_data_get_bool(e, "auto_stop");
	stop_settings.serial = printer;
	stop_settings.delay_ms = std::clamp<long long>(obs_data_get_int(e, "auto_stop_delay"), 0, 60) * 60 * 1000;
	stop_settings.on_failed = obs_data_get_bool(e, "auto_stop_failed");
	stop_settings.recording = obs_data_get_bool(e, "auto_stop_recording");
	obs_data_release(e);
	stop_settings.outro = vorhang::outro_enabled();

	obs_data_t *s = settings::effective(settings::kScenes);
	scene_settings.enabled = here && obs_data_get_bool(s, "scene_switch");
	scene_settings.only_live = obs_data_get_bool(s, "scene_only_live");
	scene_settings.serial = printer;
	scene_settings.printing = obs_data_get_string(s, "scene_printing");
	scene_settings.problem = obs_data_get_string(s, "scene_problem");
	scene_settings.finished = obs_data_get_string(s, "scene_finished");
	scene_settings.finished_delay_ms =
		std::clamp<long long>(obs_data_get_int(s, "scene_finished_delay"), 0, 600) * 1000;
	obs_data_release(s);

	obs_data_t *y = settings::effective(settings::kYouTube);
	youtube::Config yt;
	yt.budget_units = int(std::clamp<long long>(obs_data_get_int(y, "yt_budget"), 500, 10000));
	yt.expected_hours = double(std::clamp<long long>(obs_data_get_int(y, "yt_hours"), 1, 24));
	yt.video_id = trim(obs_data_get_string(y, "yt_video_id"));
	yt.write_access = obs_data_get_bool(y, "yt_write");
	const bool testing = obs_data_get_bool(y, "yt_testing");
	obs_data_release(y);
	youtube::Client::shared().configure(yt);

	obs_data_t *l = settings::effective(settings::kLive);
	AutoLiveSettings live;
	live.enabled = here && obs_data_get_bool(l, "auto_live");
	live.serial = printer;
	live.min_minutes = int(std::clamp<long long>(obs_data_get_int(l, "live_min"), 0, 600));
	live.privacy = obs_data_get_string(l, "live_privacy");
	// Empty field = default text
	live.title = trim(obs_data_get_string(l, "live_title"));
	if (live.title.empty())
		live.title = T("AutoLive.Default.Title");
	live.description = obs_data_get_string(l, "live_description");
	if (trim(live.description).empty())
		live.description = T("AutoLive.Default.Description");
	live.thumbnail = obs_data_get_bool(l, "live_thumbnail");
	live.logo = trim(obs_data_get_string(l, "live_logo"));
	live.manual = obs_data_get_bool(l, "live_manual");
	live.testing_project = testing;
	obs_data_release(l);
	auto_live_configure(&owner, live);
}

void tick(void *, float)
{
	if (!settings::active())
		return;
	if (now_ms() - present_checked > 2000) {
		present_checked = now_ms();
		present = find_present();
	}
	const uint64_t generation = settings::generation();
	if (generation != seen_generation || present.load() != configured_present) {
		seen_generation = generation;
		configure();
	}
	filmanh::Client &client = filmanh::Client::shared();
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == filmanh::Link::Online || now_ms() - snap->received_ms < kStaleMs);
	{
		std::lock_guard<std::mutex> lock(m);
		auto_stop.update(fresh ? snap.get() : nullptr, stop_settings);
	}
	scene_switch.update(fresh ? snap.get() : nullptr, scene_settings);
}

} // namespace

void start()
{
	obs_add_tick_callback(tick, nullptr);
}

void stop()
{
	obs_remove_tick_callback(tick, nullptr);
	auto_live_forget(&owner);
}

bool sources_present()
{
	return present.load();
}

std::optional<int64_t> countdown_ms()
{
	std::lock_guard<std::mutex> lock(m);
	return auto_stop.remaining_ms();
}

} // namespace filmanh_obs::automation
