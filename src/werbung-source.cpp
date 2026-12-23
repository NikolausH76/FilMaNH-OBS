// "FilMaNH Werbung" source: animated FilMaNH spots on a timer, drawn by a private browser source
// (data/werbung/plugin.html). The plugin owns timing and data; each spot is sent to the page as a "filmanhSpot" event.

#include <obs-frontend-api.h>
#include <obs-module.h>

#include "auto-stop.h"
#include "filmanh-client.h"
#include "job-files.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"
#include "spot-common.h"
#include "werbung-source.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace filmanh_obs;
using namespace filmanh_obs::spot;
using filmanh::Client;
using filmanh::Link;

constexpr const char *kSourceId = "filmanh_ads";
constexpr const char *kDefaultLink = "https://github.com/NikolausH76/FilMaNH";
constexpr const char *kDefaultLinkText = "github.com/NikolausH76/FilMaNH";
constexpr int kFeatures = 6;
constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kStartMarginMs = 2 * 60 * 1000;          // margin before the observed print start
constexpr int64_t kUnknownStartMs = 7LL * 24 * 3600 * 1000; // print start not observed: search this far back
constexpr double kScanSeconds = 30;                         // rescan for the print file regularly
constexpr double kAnimationSeconds = 3.0; // fade in/out on top of the display time (animations take up to 2.4 s)
constexpr int64_t kFinishGapMs = 3 * 60 * 1000; // not seen for longer: "finished" is no longer a fresh print end
constexpr double kEndCardWaitSeconds = 90; // the end card may wait this long for a free slot
constexpr double kBookingWaitSeconds = 15; // after the print ends, wait this long for FilMaNH's booking (the scene switch follows after 30 s)
constexpr const char *kSymbols[kFeatures] = {"scan", "waage", "euro", "ams", "handy", "lokal"};
constexpr const char *kPositions[] = {"unten-rechts", "unten-mitte", "unten-links",
				      "oben-rechts",  "oben-mitte",  "oben-links"};
constexpr const char *kCardPositions[] = {"rechts-mitte", "links-mitte", "unten-rechts",
					  "unten-links",  "oben-rechts", "oben-links"};

enum class Kind { Brand, Feature, Card, Live, End };
// Rotation order; unavailable spots (disabled, no print) are skipped
constexpr Kind kRotation[] = {Kind::Brand, Kind::Feature, Kind::Live, Kind::Card, Kind::Feature, Kind::Live};

// Status shown in the properties
enum class State { NoBrowser, NoPage, Paused, OffAir, WaitingLive, Countdown, Running };

struct Feature {
	bool on = true;
	std::string symbol, title, text;
};

struct Settings {
	int interval_s = 180, duration_s = 12, first_s = 20;
	bool only_live = true, pause_countdown = true;
	bool brand = true, features = true, card = true, live = true, end = true;
	std::string serial;
	std::string position = "unten-rechts", card_position = "rechts-mitte";
	int scale = 100;
	uint32_t accent = 0x7C9CFF;
	std::string link, link_text, brand_title, brand_slogan, brand_line, card_title, card_text, card_line;
	Feature feature[kFeatures];
	std::string live_kicker, live_title, live_line, end_title, end_text, end_line;
};

// Last state seen while connected, with the time of the FilMaNH snapshot
struct Seen {
	std::string state;
	int64_t at_ms = 0;
};

struct Ads {
	obs_source_t *source = nullptr;
	Browser page;
	obs_hotkey_id hotkey_show = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id hotkey_pause = OBS_INVALID_HOTKEY_ID;

	// update() and the properties run on the UI thread, tick() on the graphics thread
	std::mutex mutex;
	Settings settings;
	bool settings_changed = true;
	std::string live_info; // live spot preview shown in the properties

	std::atomic<bool> show_now{false}; // button or hotkey
	std::atomic<bool> paused{false};
	std::atomic<bool> stop_now{false}; // hide the running spot (pause)
	std::atomic<int> state{int(State::Running)};
	std::atomic<int> next_s{0};

	// Graphics thread only
	Settings tick_settings;
	double until_next = 0; // seconds until the next spot; only counts down while the rotation runs
	double busy = 0;       // a spot is still visible this long
	size_t rotation = 0;
	int next_feature = 0;
	std::optional<double> end_card_wait; // seconds the end card has been waiting
	PrintFacts end_facts;
	// Print just ended: the end card waits for FilMaNH's booking (booked usage and cost instead of the plan)
	struct EndPending {
		std::string serial;
		PrintFacts facts; // last live facts
		double waited = 0;
	};
	std::optional<EndPending> end_pending;
	std::string recent; // last printer that was printing (for "automatic" after the print ends)
	std::string seen_serial, seen_state, seen_job;
	std::optional<int64_t> print_start_ms;
	filmanh::CancelFlag cancel = filmanh::make_cancel();
	std::future<JobInfo> pending;
	JobInfo job;
	bool request_now = true;
	double scan_timer = 0;
	std::map<std::string, Seen> seen_states;            // all printers in scope (for the print end)
	std::map<std::string, PrintFacts> facts_by_serial;  // running prints in scope
	std::string live_serial;                            // printer of the live spot (selected and printing)
	uint64_t facts_generation = 0; // FilMaNH snapshot the facts come from
	bool facts_dirty = true;       // recompute (print file found, new print)
	bool live_available = false;
	double info_timer = 0;
	bool was_on_air = false; // on program output in the last tick
};

// New print or different printer: drop old data and search the print file again
void reset_print(Ads *a, std::optional<int64_t> start_ms)
{
	a->job = {};
	a->facts_dirty = true;
	a->print_start_ms = start_ms;
	a->request_now = true;
}

// Print start and print file refer to the selected printer p (live spot); the end is detected for every printer in
// scope (empty = all), since with "automatic" p switches to another printer right after a print ends. Returns the
// serial of the printer that just finished (empty = none); its facts are then in a->end_facts.
std::string track_print(Ads *a, const filmanh::Snapshot *snap, const filmanh::Printer *p, const std::string &scope,
			uint64_t generation, float seconds, bool wanted)
{
	const int64_t now = now_ms();
	a->live_available = false;
	if (!snap)
		return {};

	// Selected printer: track the print start (for the print file search)
	if (p && p->serial != a->seen_serial) {
		a->seen_serial = p->serial;
		a->seen_state.clear();
		a->seen_job.clear();
		reset_print(a, std::nullopt);
	}
	if (p && p->connected) {
		const bool was = printing_state(a->seen_state), is = p->printing();
		const bool job_changed = is && !p->job.empty() && !a->seen_job.empty() && p->job != a->seen_job;
		if ((is && !was && !a->seen_state.empty()) || job_changed)
			reset_print(a, now - kStartMarginMs);
		a->seen_state = p->state;
		if (is && !p->job.empty())
			a->seen_job = p->job;
	}

	if (a->pending.valid() && a->pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		try {
			JobInfo got = a->pending.get();
			if (got.found) {
				a->job = std::move(got);
				a->facts_dirty = true;
			}
		} catch (...) {
		}
	}

	const bool printing = p && p->connected && p->printing();
	const int total = p && p->total_layers ? *p->total_layers : 0;
	a->scan_timer += seconds;
	if (wanted && printing && total > 0 && !a->pending.valid() && (a->request_now || a->scan_timer >= kScanSeconds)) {
		a->scan_timer = 0;
		a->request_now = false;
		filmanh::JobQuery q;
		q.total_layers = total;
		q.earliest_ms = a->print_start_ms ? *a->print_start_ms : now - kUnknownStartMs;
		q.job_id = p->current_print() ? p->current_print()->job_id : 0;
		try {
			a->pending = std::async(std::launch::async, lookup_job, q, a->cancel);
		} catch (...) {
		}
	}

	// Print end for every printer in scope, only if it was seen printing and was not gone for long since
	// (otherwise "finished" could appear hours later after a long outage)
	std::string finished;
	for (const auto &pr : snap->printers) {
		if ((!scope.empty() && pr.serial != scope) || !pr.connected)
			continue;
		Seen &seen = a->seen_states[pr.serial];
		const bool was = printing_state(seen.state) && snap->received_ms - seen.at_ms <= kFinishGapMs;
		if (was && pr.state == "FINISH" && !a->end_pending) {
			const auto it = a->facts_by_serial.find(pr.serial);
			PrintFacts f = it != a->facts_by_serial.end() ? it->second : basic_facts(*snap, pr, nullptr);
			// At the end show 100 %, not "99 %, 1 min left"
			f.percent = 100;
			f.remaining_min = 0;
			f.preparing = false;
			if (f.total_layers)
				f.layer = f.total_layers;
			a->end_pending = Ads::EndPending{pr.serial, std::move(f), 0};
		}
		seen.state = pr.state;
		seen.at_ms = snap->received_ms;
	}
	if (a->end_pending) {
		a->end_pending->waited += seconds;
		const filmanh::Printer *pr = snap->find(a->end_pending->serial);
		const filmanh::PrintInfo *info = pr ? pr->current_print() : nullptr;
		const bool done = info && !info->running();
		if ((done && info->booked) || !pr || a->end_pending->waited >= kBookingWaitSeconds) {
			finished = a->end_pending->serial;
			a->end_facts = std::move(a->end_pending->facts);
			a->end_pending.reset();
			// Usage and cost as FilMaNH has them now: booked, or at least printed instead of planned
			if (done && info->analyzed && !info->filaments.empty()) {
				static const JobInfo none;
				describe_material(*snap, *pr, none, a->end_facts);
			}
		}
	}

	// Recompute only on a new snapshot (macOS number formatting is too costly 30 times per second)
	if (a->facts_dirty || generation != a->facts_generation) {
		a->facts_dirty = false;
		a->facts_generation = generation;
		std::map<std::string, PrintFacts> next;
		for (const auto &pr : snap->printers) {
			if ((!scope.empty() && pr.serial != scope) || !pr.connected || !pr.printing())
				continue;
			const auto old = a->facts_by_serial.find(pr.serial);
			PrintFacts f = basic_facts(*snap, pr, old != a->facts_by_serial.end() ? &old->second : nullptr);
			// Usage and cost from the print file only for the selected printer (only its file is searched)
			static const JobInfo none;
			describe_material(*snap, pr, p && pr.serial == p->serial ? a->job : none, f);
			next[pr.serial] = std::move(f);
		}
		a->facts_by_serial = std::move(next);
	}
	a->live_serial = printing ? p->serial : std::string();
	a->live_available = printing && a->facts_by_serial.count(p->serial);
	return finished;
}

const PrintFacts &live_facts(const Ads *a)
{
	static const PrintFacts none;
	const auto it = a->facts_by_serial.find(a->live_serial);
	return it == a->facts_by_serial.end() ? none : it->second;
}

const char *kind_name(Kind k)
{
	switch (k) {
	case Kind::Brand: return "marke";
	case Kind::Feature: return "funktion";
	case Kind::Card: return "karte";
	case Kind::Live: return "live";
	case Kind::End: return "ende";
	}
	return "marke";
}

int pick_feature(const Settings &st, int from)
{
	for (int k = 0; k < kFeatures; k++) {
		const int i = (from + k) % kFeatures;
		if (st.feature[i].on && !trim(st.feature[i].title).empty())
			return i;
	}
	return -1;
}

std::string payload(Kind kind, const Settings &st, const PrintFacts &facts, int feature)
{
	Json o;
	o.str("art", kind_name(kind));
	o.num("dauerMs", (kind == Kind::End ? st.duration_s * 1500LL : st.duration_s * 1000LL));
	o.str("position", st.position).str("kartePosition", st.card_position);
	o.num("skalaProzent", st.scale);
	o.str("akzent", hex(st.accent)).str("akzentTief", hex(deeper(st.accent)));
	o.str("link", st.link).str("linkText", st.link_text);
	o.raw("marke", Json().str("titel", st.brand_title)
			       .str("slogan", st.brand_slogan)
			       .str("zeile", st.brand_line)
			       .done());
	o.raw("karte", Json().str("titel", st.card_title).str("text", st.card_text).str("zeile", st.card_line).done());
	if (kind == Kind::Feature && feature >= 0) {
		const Feature &f = st.feature[feature];
		o.raw("funktion", Json().str("symbol", f.symbol).str("titel", f.title).str("text", f.text).done());
	}
	if (kind == Kind::Live) {
		std::string title = fill_facts(st.live_title, facts);
		if (title.empty())
			title = T("Ads.Live.Fallback");
		Json live;
		live.str("kicker", st.live_kicker).str("titel", title).str("zeile", fill_facts(st.live_line, facts));
		if (facts.percent && !facts.preparing)
			live.num("prozent", std::clamp(*facts.percent, 0, 100));
		live.str("prozentFormat", T("Ads.PercentFormat"));
		o.raw("live", live.done());
	}
	if (kind == Kind::End) {
		std::string title = fill_facts(st.end_title, facts);
		if (title.empty())
			title = T("Ads.End.Fallback");
		// One line per entry on the card, so a "·" in the job name splits nothing
		o.raw("ende", Json().str("titel", title)
				      .list("zeilen", fill_facts_parts(st.end_text, facts))
				      .str("text", fill_facts(st.end_text, facts))
				      // The default line says "booked": only once FilMaNH has booked the print
				      .str("zeile", !facts.booked && st.end_line == T("Ads.Default.EndLine")
							    ? std::string()
							    : fill_facts(st.end_line, facts))
				      .done());
	}
	return o.done();
}

void dispatch(Ads *a, const char *event, const std::string &json)
{
	a->page.send(event, json);
}

void show(Ads *a, Kind kind, const Settings &st, const PrintFacts &facts, int feature = -1)
{
	dispatch(a, "filmanhSpot", payload(kind, st, facts, feature));
	blog(LOG_INFO, "[filmanh] Werbung: Spot „%s“", kind_name(kind));
	a->busy = (kind == Kind::End ? st.duration_s * 1.5 : st.duration_s) + kAnimationSeconds;
	a->until_next = std::max(a->until_next, a->busy); // no rotation spot while this one is showing
}

// false if no spot is available
bool show_next(Ads *a, const Settings &st)
{
	constexpr size_t n = sizeof(kRotation) / sizeof(kRotation[0]);
	for (size_t k = 0; k < n; k++) {
		const Kind kind = kRotation[(a->rotation + k) % n];
		int feature = -1;
		bool ok = false;
		switch (kind) {
		case Kind::Brand: ok = st.brand; break;
		case Kind::Card: ok = st.card; break;
		case Kind::Live: ok = st.live && a->live_available; break;
		case Kind::Feature:
			feature = st.features ? pick_feature(st, a->next_feature) : -1;
			ok = feature >= 0;
			break;
		case Kind::End: break;
		}
		if (!ok)
			continue;
		a->rotation = (a->rotation + k + 1) % n;
		if (feature >= 0)
			a->next_feature = (feature + 1) % kFeatures;
		show(a, kind, st, live_facts(a), feature);
		return true;
	}
	return false;
}

std::string one_of(const char *value, const char *const *list, size_t count)
{
	for (size_t i = 0; i < count; i++)
		if (std::string(value) == list[i])
			return list[i];
	return list[0];
}

void ads_apply(void *data, obs_data_t *s)
{
	auto *a = static_cast<Ads *>(data);
	Settings st;
	st.interval_s = int(std::clamp<long long>(obs_data_get_int(s, "interval_min"), 1, 60)) * 60;
	st.duration_s = int(std::clamp<long long>(obs_data_get_int(s, "duration_s"), 5, 60));
	st.first_s = int(std::clamp<long long>(obs_data_get_int(s, "first_s"), 0, 600));
	st.only_live = obs_data_get_bool(s, "only_live");
	st.pause_countdown = obs_data_get_bool(s, "pause_countdown");
	st.brand = obs_data_get_bool(s, "spot_brand");
	st.features = obs_data_get_bool(s, "spot_features");
	st.card = obs_data_get_bool(s, "spot_card");
	st.live = obs_data_get_bool(s, "spot_live");
	st.end = obs_data_get_bool(s, "spot_end");
	st.serial = obs_data_get_string(s, "printer");
	st.position = one_of(obs_data_get_string(s, "position"), kPositions, std::size(kPositions));
	st.card_position = one_of(obs_data_get_string(s, "card_position"), kCardPositions, std::size(kCardPositions));
	st.scale = int(std::clamp<long long>(obs_data_get_int(s, "scale"), 50, 150));
	st.accent = rgb_from_obs(obs_data_get_int(s, "accent"));
	st.link = trim(obs_data_get_string(s, "link"));
	if (st.link.empty())
		st.link = kDefaultLink;
	st.link_text = trim(obs_data_get_string(s, "link_text"));
	st.brand_title = trim(obs_data_get_string(s, "brand_title"));
	if (st.brand_title.empty())
		st.brand_title = "FilMaNH";
	st.brand_slogan = trim(obs_data_get_string(s, "brand_slogan"));
	st.brand_line = trim(obs_data_get_string(s, "brand_line"));
	st.card_title = trim(obs_data_get_string(s, "card_title"));
	st.card_text = trim(obs_data_get_string(s, "card_text"));
	st.card_line = trim(obs_data_get_string(s, "card_line"));
	for (int i = 0; i < kFeatures; i++) {
		const std::string k = "f" + std::to_string(i + 1);
		Feature &f = st.feature[i];
		f.on = obs_data_get_bool(s, k.c_str());
		f.symbol = one_of(obs_data_get_string(s, (k + "_symbol").c_str()), kSymbols, kFeatures);
		f.title = trim(obs_data_get_string(s, (k + "_title").c_str()));
		f.text = trim(obs_data_get_string(s, (k + "_text").c_str()));
	}
	st.live_kicker = trim(obs_data_get_string(s, "live_kicker"));
	st.live_title = trim(obs_data_get_string(s, "live_title"));
	st.live_line = trim(obs_data_get_string(s, "live_line"));
	st.end_title = trim(obs_data_get_string(s, "end_title"));
	st.end_text = trim(obs_data_get_string(s, "end_text"));
	st.end_line = trim(obs_data_get_string(s, "end_line"));

	std::lock_guard<std::mutex> lock(a->mutex);
	a->settings = std::move(st);
	a->settings_changed = true;
}

void ads_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	ads_apply(data, s);
	obs_data_release(s);
}

void ads_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "interval_min", 3);
	obs_data_set_default_int(s, "duration_s", 12);
	obs_data_set_default_int(s, "first_s", 20);
	obs_data_set_default_bool(s, "only_live", true);
	obs_data_set_default_bool(s, "pause_countdown", true);
	for (const char *k : {"spot_brand", "spot_features", "spot_card", "spot_live", "spot_end"})
		obs_data_set_default_bool(s, k, true);
	obs_data_set_default_string(s, "printer", "@");
	obs_data_set_default_string(s, "position", kPositions[0]);
	obs_data_set_default_string(s, "card_position", kCardPositions[0]);
	obs_data_set_default_int(s, "scale", 100);
	obs_data_set_default_int(s, "accent", 0xFFFF9C7C); // #7C9CFF
	obs_data_set_default_string(s, "link", kDefaultLink);
	obs_data_set_default_string(s, "link_text", kDefaultLinkText);
	obs_data_set_default_string(s, "brand_title", "FilMaNH");
	obs_data_set_default_string(s, "brand_slogan", T("Ads.Default.Slogan"));
	obs_data_set_default_string(s, "brand_line", T("Ads.Default.BrandLine"));
	obs_data_set_default_string(s, "card_title", T("Ads.Default.CardTitle"));
	obs_data_set_default_string(s, "card_text", T("Ads.Default.CardText"));
	obs_data_set_default_string(s, "card_line", T("Ads.Default.CardLine"));
	for (int i = 0; i < kFeatures; i++) {
		const std::string k = "f" + std::to_string(i + 1);
		const std::string d = "Ads.Default.F" + std::to_string(i + 1);
		obs_data_set_default_bool(s, k.c_str(), true);
		obs_data_set_default_string(s, (k + "_symbol").c_str(), kSymbols[i]);
		obs_data_set_default_string(s, (k + "_title").c_str(), T((d + ".Title").c_str()));
		obs_data_set_default_string(s, (k + "_text").c_str(), T((d + ".Text").c_str()));
	}
	obs_data_set_default_string(s, "live_kicker", T("Ads.Default.LiveKicker"));
	obs_data_set_default_string(s, "live_title", T("Ads.Default.LiveTitle"));
	obs_data_set_default_string(s, "live_line", T("Ads.Default.LiveLine"));
	obs_data_set_default_string(s, "end_title", T("Ads.Default.EndTitle"));
	obs_data_set_default_string(s, "end_text", T("Ads.Default.EndText"));
	obs_data_set_default_string(s, "end_line", T("Ads.Default.EndLine"));
}

bool show_now_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	static_cast<Ads *>(data)->show_now = true;
	return false;
}

void toggle_pause(Ads *a)
{
	const bool now_paused = !a->paused.load();
	a->paused = now_paused;
	if (now_paused)
		a->stop_now = true;
	blog(LOG_INFO, "[filmanh] Werbung %s", now_paused ? "pausiert" : "fortgesetzt");
}

bool pause_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *a = static_cast<Ads *>(data);
	toggle_pause(a);
	obs_source_update_properties(a->source);
	return false;
}

std::string clock_text(int s)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
	return buf;
}

void add_text(obs_properties_t *props, const char *key, const char *label)
{
	obs_properties_add_text(props, key, label, OBS_TEXT_DEFAULT);
}

void add_info(obs_properties_t *props, const char *key, const std::string &text,
	      obs_text_info_type type = OBS_TEXT_INFO_NORMAL)
{
	obs_property_t *p = obs_properties_add_text(props, key, text.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, type);
	obs_property_text_set_info_word_wrap(p, true);
}

// Settings in the FilMaNH window
obs_properties_t *ads_settings(void *data)
{
	auto *a = static_cast<Ads *>(data);
	Client::shared().poke();
	const auto snap = Client::shared().snapshot();
	std::string serial, live_info;
	{
		std::lock_guard<std::mutex> lock(a->mutex);
		serial = a->settings.serial;
		live_info = a->live_info;
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *timing = obs_properties_create();
	std::string state;
	obs_text_info_type type = OBS_TEXT_INFO_NORMAL;
	State shown = State(a->state.load());
	if (shown != State::NoBrowser && shown != State::NoPage) // show the pause right away, not after the next tick
		shown = a->paused ? State::Paused : shown == State::Paused ? State::Running : shown;
	switch (shown) {
	case State::NoBrowser:
		state = T("Ads.State.NoBrowser");
		type = OBS_TEXT_INFO_ERROR;
		break;
	case State::NoPage:
		state = T("Ads.State.NoPage");
		type = OBS_TEXT_INFO_ERROR;
		break;
	case State::Paused:
		state = T("Ads.State.Paused");
		type = OBS_TEXT_INFO_WARNING;
		break;
	case State::OffAir: state = T("Ads.State.OffAir"); break;
	case State::WaitingLive: state = T("Ads.State.WaitingLive"); break;
	case State::Countdown: state = T("Ads.State.Countdown"); break;
	case State::Running:
		state = fill(T("Ads.State.Running"), {{"time", clock_text(std::max(0, a->next_s.load()))}});
		break;
	}
	add_info(timing, "ads_state", state, type);
	obs_properties_add_button2(timing, "show_now", T("Ads.ShowNow"), show_now_clicked, a);
	obs_properties_add_button2(timing, "pause", a->paused ? T("Ads.Resume") : T("Ads.Pause"), pause_clicked, a);
	p = obs_properties_add_int_slider(timing, "interval_min", T("Ads.Interval"), 1, 60, 1);
	obs_property_int_set_suffix(p, " min");
	p = obs_properties_add_int_slider(timing, "duration_s", T("Ads.Duration"), 5, 60, 1);
	obs_property_int_set_suffix(p, " s");
	p = obs_properties_add_int_slider(timing, "first_s", T("Ads.First"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(timing, "only_live", T("Ads.OnlyLive"));
	obs_properties_add_bool(timing, "pause_countdown", T("Ads.PauseCountdown"));
	add_info(timing, "timing_help", T("Ads.TimingHelp"));
	obs_properties_add_group(props, "group_timing", T("Ads.Group.Timing"), OBS_GROUP_NORMAL, timing);

	obs_properties_t *spots = obs_properties_create();
	obs_properties_add_bool(spots, "spot_brand", T("Ads.Spot.Brand"));
	obs_properties_add_bool(spots, "spot_features", T("Ads.Spot.Features"));
	obs_properties_add_bool(spots, "spot_card", T("Ads.Spot.Card"));
	obs_properties_add_bool(spots, "spot_live", T("Ads.Spot.Live"));
	obs_properties_add_bool(spots, "spot_end", T("Ads.Spot.End"));
	add_info(spots, "live_info", live_info.empty() ? T("Ads.LiveInfo.None") : live_info);
	obs_properties_add_group(props, "group_spots", T("Ads.Group.Spots"), OBS_GROUP_NORMAL, spots);

	obs_properties_t *look = obs_properties_create();
	p = obs_properties_add_list(look, "position", T("Ads.Position"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (const char *pos : kPositions)
		obs_property_list_add_string(p, T(("Ads.Pos." + std::string(pos)).c_str()), pos);
	p = obs_properties_add_list(look, "card_position", T("Ads.CardPosition"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	for (const char *pos : kCardPositions)
		obs_property_list_add_string(p, T(("Ads.Pos." + std::string(pos)).c_str()), pos);
	p = obs_properties_add_int_slider(look, "scale", T("Ads.Scale"), 50, 150, 5);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_group(props, "group_ads_look", T("Group.Look"), OBS_GROUP_NORMAL, look);

	obs_properties_t *brand = obs_properties_create();
	add_text(brand, "brand_title", T("Ads.Brand.Title"));
	add_text(brand, "brand_slogan", T("Ads.Brand.Slogan"));
	add_text(brand, "brand_line", T("Ads.Brand.Line"));
	add_text(brand, "link", T("Ads.Link"));
	add_text(brand, "link_text", T("Ads.LinkText"));
	obs_properties_add_group(props, "group_brand", T("Ads.Group.Brand"), OBS_GROUP_NORMAL, brand);

	obs_properties_t *card = obs_properties_create();
	add_text(card, "card_title", T("Ads.Text.Title"));
	add_text(card, "card_text", T("Ads.Text.Text"));
	add_text(card, "card_line", T("Ads.Text.Line"));
	obs_properties_add_group(props, "group_card", T("Ads.Group.Card"), OBS_GROUP_NORMAL, card);

	for (int i = 0; i < kFeatures; i++) {
		const std::string k = "f" + std::to_string(i + 1);
		obs_properties_t *f = obs_properties_create();
		p = obs_properties_add_list(f, (k + "_symbol").c_str(), T("Ads.Feature.Symbol"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		for (const char *sym : kSymbols)
			obs_property_list_add_string(p, T(("Ads.Symbol." + std::string(sym)).c_str()), sym);
		add_text(f, (k + "_title").c_str(), T("Ads.Text.Title"));
		add_text(f, (k + "_text").c_str(), T("Ads.Text.Text"));
		obs_properties_add_group(props, k.c_str(), fill(T("Ads.Group.Feature"), {{"n", std::to_string(i + 1)}}).c_str(),
					 OBS_GROUP_CHECKABLE, f);
	}

	obs_properties_t *live = obs_properties_create();
	add_text(live, "live_kicker", T("Ads.Text.Kicker"));
	add_text(live, "live_title", T("Ads.Text.Title"));
	add_text(live, "live_line", T("Ads.Text.Line"));
	add_info(live, "live_help", T("Ads.PlaceholderHelp"));
	obs_properties_add_group(props, "group_live", T("Ads.Group.Live"), OBS_GROUP_NORMAL, live);

	obs_properties_t *end = obs_properties_create();
	add_text(end, "end_title", T("Ads.Text.Title"));
	add_text(end, "end_text", T("Ads.Text.Text"));
	add_text(end, "end_line", T("Ads.Text.Line"));
	add_info(end, "end_help", T("Ads.EndHelp"));
	obs_properties_add_group(props, "group_end", T("Ads.Group.End"), OBS_GROUP_NORMAL, end);

	return props;
}

obs_properties_t *ads_properties(void *data)
{
	return source_properties(static_cast<Ads *>(data)->source, settings::kAds);
}

void ads_tick(void *data, float seconds)
{
	auto *a = static_cast<Ads *>(data);
	bool changed;
	{
		std::lock_guard<std::mutex> lock(a->mutex);
		changed = a->settings_changed;
		a->settings_changed = false;
		if (changed)
			a->tick_settings = a->settings; // copy only on change
	}
	const Settings &s = a->tick_settings;
	if (changed) // a shorter interval applies immediately
		a->until_next = std::min(a->until_next, double(s.interval_s));

	// Track prints even while hidden so the print start is not missed
	Client &client = Client::shared();
	const uint64_t generation = client.generation(); // read before the snapshot; a newer one arriving in between
							 // is handled in the next tick
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	const filmanh::Printer *p = fresh ? snap->pick(s.serial, a->recent) : nullptr;
	if (p && p->connected && p->printing())
		a->recent = p->serial;
	const bool finished =
		!track_print(a, fresh ? snap.get() : nullptr, p, s.serial, generation, seconds, s.live || s.end).empty();

	if (a->page.tick(seconds))
		a->busy = 0; // page reloads; a running spot is gone
	const bool page_ready = a->page.ready();

	a->info_timer += seconds;
	if (a->info_timer >= 1.0) {
		a->info_timer = 0;
		std::string info;
		if (a->live_available) {
			const PrintFacts &facts = live_facts(a);
			std::string title = fill_facts(s.live_title, facts);
			info = fill(T("Ads.LiveInfo"), {{"title", title.empty() ? T("Ads.Live.Fallback") : title},
							 {"line", fill_facts(s.live_line, facts)}});
		}
		std::lock_guard<std::mutex> lock(a->mutex);
		a->live_info = std::move(info);
	}

	const bool on_air = obs_source_active(a->source);
	const bool live = live_output();
	const bool allowed = on_air && (live || !s.only_live);
	const bool paused = a->paused;
	const bool countdown = s.pause_countdown && countdown_running();
	a->busy = std::max(0.0, a->busy - seconds);

	if (a->stop_now.exchange(false)) {
		dispatch(a, "filmanhStopp", "{}");
		a->busy = std::min(a->busy, 1.0);
	}
	// Leaving program output removes a running spot at once; the hidden page would otherwise keep the animation and
	// show it with stale data when switching back
	if (a->was_on_air && !on_air && a->busy > 0) {
		dispatch(a, "filmanhStopp", "{\"sofort\":true}");
		a->busy = std::min(a->busy, 0.5);
	}
	a->was_on_air = on_air;

	// End card as soon as the print is finished, even during the auto-stop countdown
	if (finished && s.end && allowed && !paused)
		a->end_card_wait = 0;
	if (a->end_card_wait) {
		*a->end_card_wait += seconds;
		if (!allowed || paused || *a->end_card_wait > kEndCardWaitSeconds) {
			a->end_card_wait.reset();
		} else if (a->busy <= 0 && page_ready) {
			a->end_card_wait.reset();
			show(a, Kind::End, s, a->end_facts);
			a->until_next = std::max(a->until_next, double(s.interval_s));
		}
	}

	const bool running = allowed && !paused && !countdown;
	if (!allowed)
		a->until_next = s.first_s; // restarts as soon as it is allowed again
	else if (running)
		a->until_next -= seconds;
	if (a->show_now && a->busy <= 0 && page_ready) {
		// Button or hotkey: works while paused and off air (for testing), but only if the source is visible
		// in program or preview. A running spot is followed right away.
		a->show_now = false;
		if (!obs_source_showing(a->source))
			blog(LOG_INFO, "[filmanh] Werbung: Quelle ist nirgends zu sehen – kein Spot");
		else if (show_next(a, s))
			a->until_next = s.interval_s;
	} else if (running && a->until_next <= 0 && a->busy <= 0 && page_ready) {
		show_next(a, s);
		a->until_next = s.interval_s;
	}

	State state = State::Running;
	if (a->page.missing() == Browser::Missing::Page)
		state = State::NoPage;
	else if (a->page.missing() == Browser::Missing::Browser)
		state = State::NoBrowser;
	else if (paused)
		state = State::Paused;
	else if (!on_air)
		state = State::OffAir;
	else if (!allowed)
		state = State::WaitingLive;
	else if (countdown)
		state = State::Countdown;
	a->state = int(state);
	a->next_s = int(std::ceil(std::max(0.0, a->until_next)));
}

void hotkey_show(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		static_cast<Ads *>(data)->show_now = true;
}

void hotkey_pause(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		toggle_pause(static_cast<Ads *>(data));
}

void *ads_create(obs_data_t *settings, obs_source_t *source)
{
	auto *a = new Ads();
	a->source = source;
	ads_update(a, settings);
	a->until_next = a->settings.first_s;
	a->page.create(source, "FilMaNH Werbung");
	a->hotkey_show = obs_hotkey_register_source(source, "FilmanhAds.ShowNow", T("Ads.Hotkey.ShowNow"), hotkey_show, a);
	a->hotkey_pause = obs_hotkey_register_source(source, "FilmanhAds.Pause", T("Ads.Hotkey.Pause"), hotkey_pause, a);
	return a;
}

void ads_destroy(void *data)
{
	auto *a = static_cast<Ads *>(data);
	a->page.destroy();
	a->cancel->store(true);
	if (a->pending.valid())
		a->pending.wait();
	delete a;
}

void ads_enum_sources(void *data, obs_source_enum_proc_t cb, void *param)
{
	auto *a = static_cast<Ads *>(data);
	a->page.enumerate(cb, param);
}

void ads_render(void *data, gs_effect_t *)
{
	auto *a = static_cast<Ads *>(data);
	a->page.render();
}

} // namespace

void register_werbung_source()
{
	settings::register_kind({kSourceId, settings::kAds, ads_defaults, ads_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_BROWSER;
	info.get_name = [](void *) { return T("Ads.SourceName"); };
	info.create = ads_create;
	info.destroy = ads_destroy;
	info.update = ads_update;
	info.get_defaults = ads_defaults;
	info.get_properties = ads_properties;
	info.get_width = [](void *data) -> uint32_t {
		auto *a = static_cast<Ads *>(data);
		return a->page.width();
	};
	info.get_height = [](void *data) -> uint32_t {
		auto *a = static_cast<Ads *>(data);
		return a->page.height();
	};
	info.video_tick = ads_tick;
	info.video_render = ads_render;
	info.enum_active_sources = ads_enum_sources;
	info.enum_all_sources = ads_enum_sources;
	obs_register_source(&info);
}
