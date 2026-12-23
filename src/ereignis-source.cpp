// "FilMaNH Ereignisse" source: short animated overlays for print and chat events, drawn by the same private browser
// source as the spots. Print events come only from observed state transitions, never from the state at OBS start.

#include <obs-module.h>

#include "ereignis-source.h"
#include "camera-source.h"
#include "filmanh-client.h"
#include "finale.h"
#include "tippspiel.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"
#include "spot-common.h"
#include "youtube-client.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <strings.h>
#include <deque>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace filmanh_obs;
using namespace filmanh_obs::spot;
using filmanh::Client;
using filmanh::Link;

constexpr const char *kSourceId = "filmanh_events";
constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kGapMs = 3 * 60 * 1000;     // not seen for longer: no fresh transition anymore
constexpr double kAnimationSeconds = 3.0;     // fade in/out on top of the display time
constexpr double kQueueMinSeconds = 30;       // minimum time an event may wait in the queue
constexpr size_t kQueueMax = 4;
constexpr double kFinaleFiles = 2.0; // the result card waits this much longer for the files (flushing, tower)
constexpr double kFinaleLate = 4.0;  // later than this, the card would be cut off by the scene switch
constexpr int kSoonMinutes = 5;      // "almost done" this long before the end
// Super Chats and memberships: someone gave something for it, so they wait their turn instead of dropping out
constexpr size_t kYoutubeMax = 20;
constexpr double kYoutubeSeconds = 5 * 60;
constexpr const char *kPositions[] = {"oben-links",  "oben-mitte",   "oben-rechts", "unten-links",
				      "unten-mitte", "unten-rechts", "links-mitte", "rechts-mitte"};

enum Type { Start, Milestone, LastLayer, Soon, Color, Low, Pause, Resume, Failed, Finish, SuperChat, Member, Jubilee,
	    Gift, TypeCount };
struct TypeInfo {
	const char *key;    // settings: ev_<key>, ev_<key>_title, ev_<key>_line; texts: Events.<Key>
	const char *symbol; // symbol on the page
	bool on;            // enabled by default
};
constexpr TypeInfo kTypes[TypeCount] = {
	{"start", "start", true},     {"milestone", "ring", true}, {"last", "schicht", true},
	{"soon", "uhr", true},        {"color", "farbe", true},     {"low", "warnung", true},    {"pause", "pause", true},
	{"resume", "start", true},    {"failed", "abbruch", true}, {"finish", "fertig", false},
	// From the YouTube live chat (signed in via the "FilMaNH Chat" source)
	{"superchat", "herz", true},  {"member", "stern", true},   {"jubilee", "stern", true},
	{"gift", "geschenk", true},
};

struct TypeSettings {
	bool on = true;
	std::string title, line;
};

struct Settings {
	TypeSettings type[TypeCount];
	std::string serial;
	std::string position = "oben-links";
	int duration_s = 6, scale = 100, color_gap_min = 2;
	uint32_t accent = 0x7C9CFF;
	bool only_live = true;
};

struct Event {
	Type type;
	std::string serial; // state events are checked again before they are shown
	PrintFacts facts;
	std::string color; // "#RRGGBB" for color change and low spool
	double age = 0;    // seconds in the queue
	std::string tile;  // tile color (Super Chat: tier color)
	std::string color_before; // color change: the color printed before
};

// Last seen state of one printer
struct Track {
	std::string state;
	int64_t at_ms = 0; // FilMaNH snapshot time
	std::optional<int> percent, layer;
	std::string slot_key;     // slot printed from last (per print)
	std::string color;        // its color; a backup spool of the same color is no color change
	int64_t color_shown_ms = 0;
	unsigned milestones = 0; // 25/50/75 % already shown (bits 0-2)
	bool last_layer = false;
	bool soon = false;        // "almost done" shown
	std::set<int64_t> warned; // spools already reported as low (per print)
	PrintFacts facts;         // for job names that are briefly missing
	int64_t problem_since = 0; // paused or cancelled since (ms since 1970), 0 = neither
};

struct Events {
	obs_source_t *source = nullptr;
	Browser page;

	std::mutex mutex;
	Settings settings;
	bool settings_changed = true;
	std::atomic<bool> sample{false}; // "show example" button

	// Graphics thread only
	Settings st;
	std::map<std::string, Track> tracks;
	std::deque<Event> queue;
	double busy = 0;
	bool was_on_air = false;
	int sample_type = 0;
	std::string recent;
	uint64_t yt_seq = 0; // last message read from the YouTube chat
	bool yt_ready = false;
	uint64_t generation = 0; // last evaluated FilMaNH snapshot
	bool evaluated = false;
	// Result card of a print that just finished
	struct Finale {
		std::string serial;
		int64_t finished_ms = 0;
		std::future<std::optional<double>> waste;
		double waited = 0;
	};
	filmanh::CancelFlag cancel = filmanh::make_cancel();
	std::optional<Finale> finale;
	std::vector<std::future<std::optional<double>>> leftover; // file reads no longer needed (not waited for here)
	int seen_preview = 0;
	double preview_in = -1; // preview button: card after the model's rebuild
	std::string notice;     // notice that stays, as last sent ("" = none)
};

void drop_finale(Events *e)
{
	if (e->finale && e->finale->waste.valid())
		e->leftover.push_back(std::move(e->finale->waste));
	e->finale.reset();
}

std::string type_label(int i, const char *suffix)
{
	std::string key = kTypes[i].key;
	key[0] = char(toupper(key[0]));
	return "Events." + key + suffix;
}

std::string slot_key(const filmanh::Printer &p, const filmanh::Slot *slot)
{
	if (!slot)
		return {};
	for (const auto &u : p.units)
		for (const auto &s : u.slots)
			if (&s == slot)
				return std::to_string(u.ams_id) + ":" + std::to_string(s.slot_id);
	return {};
}

std::string slot_color(const filmanh::Snapshot &snap, const filmanh::Slot *slot)
{
	if (!slot)
		return {};
	if (const filmanh::Spool *sp = snap.slot_spool(*slot); sp && !sp->colors.empty())
		return sp->colors.front();
	return slot->color;
}

// Queued ahead of milestones, last layer and color changes
bool urgent(Type t)
{
	return t != Milestone && t != LastLayer && t != Soon && t != Color;
}

bool from_youtube(Type t)
{
	return t == SuperChat || t == Member || t == Jubilee || t == Gift;
}

// Order: urgent printer events, YouTube, the rest. Each kind has its own limit, so neither pushes the other out.
int rank(Type t)
{
	return from_youtube(t) ? 1 : urgent(t) ? 0 : 2;
}

void enqueue(Events *e, Event ev)
{
	const int r = rank(ev.type);
	const auto pos = std::find_if(e->queue.begin(), e->queue.end(), [&](const Event &q) { return rank(q.type) > r; });
	e->queue.insert(pos, std::move(ev));
	const auto count = [&](bool youtube) {
		return size_t(std::count_if(e->queue.begin(), e->queue.end(),
					    [&](const Event &q) { return from_youtube(q.type) == youtube; }));
	};
	while (count(false) > kQueueMax) {
		// drop a milestone or color change first, else the oldest
		auto drop = std::find_if(e->queue.rbegin(), e->queue.rend(), [](const Event &q) { return rank(q.type) == 2; });
		if (drop != e->queue.rend())
			e->queue.erase(std::next(drop).base());
		else
			e->queue.erase(std::find_if(e->queue.begin(), e->queue.end(), [](const Event &q) { return !from_youtube(q.type); }));
	}
	while (count(true) > kYoutubeMax) {
		// a membership first, else the oldest Super Chat
		auto drop = std::find_if(e->queue.begin(), e->queue.end(),
					 [](const Event &q) { return from_youtube(q.type) && q.type != SuperChat; });
		if (drop == e->queue.end())
			drop = std::find_if(e->queue.begin(), e->queue.end(), [](const Event &q) { return from_youtube(q.type); });
		e->queue.erase(drop);
	}
}

void push(Events *e, Type type, const std::string &serial, const PrintFacts &facts, const std::string &color = {},
	  const std::string &color_before = {})
{
	if (!e->st.type[type].on)
		return;
	// Finished or failed: drop pending progress events of this print
	if (type == Finish || type == Failed)
		std::erase_if(e->queue, [&](const Event &q) { return !urgent(q.type) && q.serial == serial; });
	enqueue(e, Event{type, serial, facts, color, 0, {}, color_before});
}

// Skip a pause that is already over, or "75 %" after the print has ended
bool still_true(const Event &ev, const filmanh::Snapshot *snap)
{
	if (!snap)
		return true;
	const filmanh::Printer *p = snap->find(ev.serial);
	if (!p || !p->connected)
		return true;
	switch (ev.type) {
	case Pause: return p->state == "PAUSE";
	case Resume:
	case Start: return p->state == "RUNNING" || p->state == "PREPARE";
	case Soon: return p->state == "RUNNING";
	case Milestone:
	case LastLayer:
	case Color: return printing_state(p->state);
	default: return true;
	}
}

// At least 30 s; with a long display time, as long as the queue needs
double queue_max_seconds(const Settings &st)
{
	return std::max(kQueueMinSeconds, (st.duration_s + kAnimationSeconds) * double(kQueueMax) + 5);
}

void new_print(Track &t)
{
	t.milestones = 0;
	t.last_layer = false;
	t.soon = false;
	t.warned.clear();
	t.slot_key.clear();
	t.color.clear();
	t.facts = {};
}

// Detects state transitions and queues events; with queue == false the state is only recorded (e.g. off air)
void detect(Events *e, const filmanh::Snapshot &snap, bool queue)
{
	const Settings &st = e->st;
	const int64_t now = snap.received_ms;
	finale::observe(snap);
	for (const auto &p : snap.printers) {
		if (!p.connected)
			continue;
		// Track all printers, also unselected ones, so a changed selection does not start from an old state
		const bool in_scope = st.serial.empty() || p.serial == st.serial;
		Track &t = e->tracks[p.serial];
		const bool first = t.state.empty();
		const bool seen = !first && now - t.at_ms <= kGapMs;
		const bool was = printing_state(t.state), is = printing_state(p.state);
		// New job without an observed end (RUNNING -> RUNNING with another name) is also a new print
		const bool job_changed = was && is && !p.job.empty() && !t.facts.job.empty() && p.job != t.facts.job;
		const bool started = seen && ((!was && is && p.state != "PAUSE") || job_changed);
		if ((!was && is) || job_changed)
			new_print(t);
		const PrintFacts f = basic_facts(snap, p, was && !job_changed ? &t.facts : nullptr);
		const filmanh::Slot *slot = p.printing_slot();
		const std::string key = slot_key(p, slot);
		const std::string color = slot_color(snap, slot);
		const bool running_before = t.state == "RUNNING"; // progress only within a running print
		const bool go = queue && seen && in_scope;

		if (go) {
			if (started)
				push(e, Start, p.serial, f);
			if (t.state == "PAUSE" && (p.state == "RUNNING" || p.state == "PREPARE"))
				push(e, Resume, p.serial, f);
			// Pause and cancelled print: the notice that stays (see notice()) instead of a short card
			if (was && p.state == "FINISH") {
				PrintFacts done = f;
				done.percent = 100;
				done.remaining_min = 0;
				done.layer = done.total_layers;
				push(e, Finish, p.serial, done);
				if (finale::enabled()) {
					Events::Finale fin;
					fin.serial = p.serial;
					fin.finished_ms = now;
					const int64_t job = p.print ? p.print->job_id : 0;
					try {
						fin.waste = std::async(std::launch::async, [job, cancel = e->cancel] {
							filmanh::CancelScope scope(cancel);
							return finale::waste_share(job);
						});
					} catch (...) {
					}
					drop_finale(e);
					e->finale = std::move(fin);
				}
			}
			// When jumping over several milestones (e.g. 20 -> 55 %) only the highest
			if (p.state == "RUNNING" && running_before && !job_changed && t.percent && p.percent) {
				const int marks[] = {25, 50, 75};
				for (int i = 2; i >= 0; i--)
					if (*t.percent < marks[i] && *p.percent >= marks[i] && !(t.milestones & (1u << i))) {
						PrintFacts m = f;
						m.percent = marks[i];
						push(e, Milestone, p.serial, m);
						break;
					}
			}
			// A few minutes before the end: stay for the finale
			const auto left = p.remaining_min_corrected ? p.remaining_min_corrected : p.remaining_min;
			if (p.state == "RUNNING" && running_before && !job_changed && !t.soon && left && *left > 0 &&
			    *left <= kSoonMinutes && p.percent && *p.percent >= 80) {
				t.soon = true;
				push(e, Soon, p.serial, f);
			}
			if (p.state == "RUNNING" && running_before && p.layer && p.total_layers && *p.total_layers > 1 &&
			    t.layer && *t.layer < *p.total_layers && *p.layer >= *p.total_layers && !t.last_layer)
				push(e, LastLayer, p.serial, f);
			// Color change only within a running print and to another color (not the first slot after the
			// start, not a backup spool of the same color)
			if (p.state == "RUNNING" && running_before && !key.empty() && !t.slot_key.empty() && key != t.slot_key &&
			    !color.empty() && !t.color.empty() && strcasecmp(color.c_str(), t.color.c_str()) != 0 &&
			    now - t.color_shown_ms >= int64_t(st.color_gap_min) * 60 * 1000) {
				push(e, Color, p.serial, f, color, t.color);
				t.color_shown_ms = now;
			}
		}
		// Low spool: FilMaNH deducts usage only at the print end, so this is a spool low before the print.
		// Reported once per spool and print, on print start or slot change while RUNNING (PREPARE may still
		// have the previous print's slot loaded); never on OBS start, never for spools at 1 g or less.
		if (p.state == "RUNNING" && slot && snap.low_threshold_g > 0) {
			const filmanh::Spool *sp = snap.slot_spool(*slot);
			if (sp && sp->remaining_g > 1 && sp->remaining_g < snap.low_threshold_g && !t.warned.count(sp->id)) {
				t.warned.insert(sp->id);
				if (go)
					push(e, Low, p.serial, f, color);
			}
		}
		// Record what this print has already reached, even without an event (off air, OBS started mid-print)
		if (p.percent && p.state == "RUNNING")
			for (int i = 0; i < 3; i++)
				if (*p.percent >= (i + 1) * 25)
					t.milestones |= 1u << i;
		if (p.layer && p.total_layers && *p.layer >= *p.total_layers)
			t.last_layer = true;
		if (p.state == "PAUSE" || p.state == "FAILED") {
			if (t.state != p.state || !t.problem_since)
				t.problem_since = now;
		} else {
			t.problem_since = 0;
		}
		t.state = p.state;
		t.at_ms = now;
		t.percent = p.percent;
		t.layer = p.layer;
		if (!key.empty()) {
			t.slot_key = key;
			t.color = color;
		}
		t.facts = f;
	}
}

// Notice that stays while the printer shown is paused or its print was cancelled, or while the camera picture
// reconnects; "" = none
std::string notice(Events *e, const filmanh::Snapshot *snap)
{
	const Settings &st = e->st;
	if (const filmanh::Printer *p = snap ? snap->pick(st.serial, e->recent) : nullptr;
	    p && p->connected && (p->state == "PAUSE" || p->state == "FAILED")) {
		const Type type = p->state == "PAUSE" ? Pause : Failed;
		const auto t = e->tracks.find(p->serial);
		if (st.type[type].on && t != e->tracks.end() && t->second.problem_since) {
			const TypeSettings &ts = st.type[type];
			std::string title = fill_facts(ts.title, t->second.facts);
			if (title.empty())
				title = T(type_label(type, ".Fallback").c_str());
			// The printer's own message says why (filament ran out, door open …)
			std::string line = p->alerts.empty() ? fill_facts(ts.line, t->second.facts) : p->alerts.front().text;
			Json j;
			j.str("art", type == Pause ? "pause" : "abbruch").str("titel", title).str("zeile", line);
			j.num("seitMs", t->second.problem_since).str("seitText", T("Events.Notice.Since"));
			return j.done();
		}
	}
	const int64_t stalled = camera::stalled_since_ms();
	if (stalled && now_ms() - stalled > 1500) {
		Json j;
		j.str("art", "kamera").str("titel", T("Events.Notice.Camera")).str("zeile", T("Events.Notice.CameraLine"));
		return j.done();
	}
	return {};
}

std::vector<std::pair<std::string, std::string>> youtube_vars(const std::string &name, const std::string &amount,
							       const std::string &message, const std::string &level,
							       int months, int count)
{
	const std::string m = months > 0 ? std::to_string(months) : "", n = count > 0 ? std::to_string(count) : "";
	return {{"name", name},       {"betrag", amount}, {"amount", amount}, {"nachricht", message},
		{"message", message}, {"stufe", level},  {"level", level},   {"monate", m},
		{"months", m},        {"anzahl", n},      {"count", n}};
}

// New YouTube chat messages (Super Chat, members); with queue == false they are only consumed
void detect_youtube(Events *e, bool queue)
{
	youtube::Client &yt = youtube::Client::shared();
	if (!e->yt_ready) { // do not replay messages from before the source was created
		e->yt_seq = yt.last_seq();
		e->yt_ready = true;
		return;
	}
	for (const auto &m : yt.messages_since(e->yt_seq)) {
		e->yt_seq = std::max(e->yt_seq, m.seq);
		Type type;
		if (m.type == "superchat" || m.type == "supersticker")
			type = SuperChat;
		else if (m.type == "member")
			type = Member;
		else if (m.type == "milestone")
			type = Jubilee;
		else if (m.type == "gifting")
			type = Gift;
		else
			continue;
		if (!queue || !e->st.type[type].on)
			continue;
		PrintFacts f;
		f.extra = youtube_vars(m.author, m.amount, m.text, m.level, m.months, m.count);
		enqueue(e, Event{type, {}, f, {}, 0, type == SuperChat ? youtube::tier_color(m.tier) : std::string(), {}});
	}
}

std::string payload(const Settings &st, const Event &ev)
{
	const TypeSettings &ts = st.type[ev.type];
	std::string title = fill_facts(ts.title, ev.facts);
	if (title.empty())
		title = T(type_label(ev.type, ".Fallback").c_str());
	Json e;
	e.str("typ", kTypes[ev.type].key).str("symbol", kTypes[ev.type].symbol);
	e.str("titel", title).str("zeile", fill_facts(ts.line, ev.facts));
	if (!ev.color.empty())
		e.str("farbe", ev.color);
	if (!ev.tile.empty())
		e.str("kachelfarbe", ev.tile);
	if (!ev.color_before.empty())
		e.str("farbeVorher", ev.color_before);
	if (ev.type == Milestone && ev.facts.percent)
		e.num("prozent", std::clamp(*ev.facts.percent, 0, 100)).str("prozentFormat", T("Ads.PercentFormat"));
	Json o;
	o.str("art", "ereignis");
	o.num("dauerMs", st.duration_s * 1000LL);
	o.str("position", st.position);
	o.num("skalaProzent", st.scale);
	o.str("akzent", hex(st.accent)).str("akzentTief", hex(deeper(st.accent)));
	o.raw("ereignis", e.done());
	return o.done();
}

void show(Events *e, const Event &ev)
{
	e->page.send("filmanhSpot", payload(e->st, ev));
	blog(LOG_INFO, "[filmanh] Ereignis: %s", kTypes[ev.type].key);
	e->busy = e->st.duration_s + kAnimationSeconds;
}

// Real printer data if one is printing, else sample texts
std::optional<Event> sample_event(Events *e, const filmanh::Snapshot *snap, const filmanh::Printer *p)
{
	Event ev{Start, {}, {}, {}, 0, {}, {}};
	bool any = false;
	for (int k = 0; k < TypeCount && !any; k++) {
		const int i = (e->sample_type + k) % TypeCount;
		if (e->st.type[i].on) {
			ev.type = Type(i);
			e->sample_type = i + 1;
			any = true;
		}
	}
	if (!any)
		return std::nullopt;
	if (snap && p && p->connected && printing_state(p->state)) {
		ev.facts = basic_facts(*snap, *p, nullptr);
		ev.color = slot_color(*snap, p->printing_slot());
		if (ev.color.empty())
			ev.color = "#FF6A13";
	} else {
		ev.facts.job = T("Events.Sample.Job");
		ev.facts.printer = "Bambu Lab";
		ev.facts.material = "PLA";
		ev.facts.color_name = T("Events.Sample.Color");
		ev.facts.slot = fill(T("Spot.Slot.Unit"), {{"unit", "AMS 1"}, {"slot", "3"}});
		ev.facts.remaining = "120 g";
		ev.facts.percent = 50;
		ev.facts.remaining_min = 47;
		ev.facts.layer = ev.facts.total_layers = 240;
		ev.color = "#FF6A13";
	}
	if (ev.type == Milestone)
		ev.facts.percent = 50;
	// Sample color change: from blue (or orange, if blue is printing now)
	if (ev.type == Color)
		ev.color_before = strcasecmp(ev.color.c_str(), "#2F5BE0") != 0 ? "#2F5BE0" : "#FF6A13";
	if (ev.type == Soon)
		ev.facts.remaining_min = 4;
	if (ev.type == LastLayer && ev.facts.total_layers)
		ev.facts.layer = ev.facts.total_layers;
	if (ev.type == Finish) {
		ev.facts.percent = 100;
		ev.facts.remaining_min = 0;
	}
	if (ev.type != Color && ev.type != Low)
		ev.color.clear(); // color dot only for color change and low spool
	if (ev.type >= SuperChat) {
		ev.facts.extra = youtube_vars("Clara", "5,00 €", T("Chat.Sample.SuperChat"), T("Chat.Sample.Level"), 12, 5);
		if (ev.type == SuperChat)
			ev.tile = youtube::tier_color(2);
	}
	return ev;
}

std::string one_of(const char *value, const char *const *list, size_t count)
{
	for (size_t i = 0; i < count; i++)
		if (std::string(value) == list[i])
			return list[i];
	return list[0];
}


void ev_apply(void *data, obs_data_t *s)
{
	auto *e = static_cast<Events *>(data);
	Settings st;
	for (int i = 0; i < TypeCount; i++) {
		const std::string k = std::string("ev_") + kTypes[i].key;
		st.type[i].on = obs_data_get_bool(s, k.c_str());
		st.type[i].title = trim(obs_data_get_string(s, (k + "_title").c_str()));
		st.type[i].line = trim(obs_data_get_string(s, (k + "_line").c_str()));
	}
	st.serial = obs_data_get_string(s, "printer");
	st.position = one_of(obs_data_get_string(s, "position"), kPositions, std::size(kPositions));
	st.duration_s = int(std::clamp<long long>(obs_data_get_int(s, "duration_s"), 3, 30));
	st.scale = int(std::clamp<long long>(obs_data_get_int(s, "scale"), 50, 150));
	st.color_gap_min = int(std::clamp<long long>(obs_data_get_int(s, "color_gap_min"), 0, 30));
	st.accent = rgb_from_obs(obs_data_get_int(s, "accent"));
	st.only_live = obs_data_get_bool(s, "only_live");
	std::lock_guard<std::mutex> lock(e->mutex);
	e->settings = std::move(st);
	e->settings_changed = true;
}

void ev_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	ev_apply(data, s);
	obs_data_release(s);
}

void ev_defaults(obs_data_t *s)
{
	for (int i = 0; i < TypeCount; i++) {
		const std::string k = std::string("ev_") + kTypes[i].key;
		obs_data_set_default_bool(s, k.c_str(), kTypes[i].on);
		obs_data_set_default_string(s, (k + "_title").c_str(), T(type_label(i, ".Title").c_str()));
		obs_data_set_default_string(s, (k + "_line").c_str(), T(type_label(i, ".Line").c_str()));
	}
	obs_data_set_default_string(s, "printer", "@");
	obs_data_set_default_string(s, "position", kPositions[0]);
	obs_data_set_default_int(s, "duration_s", 6);
	obs_data_set_default_int(s, "scale", 100);
	obs_data_set_default_int(s, "color_gap_min", 2);
	obs_data_set_default_int(s, "accent", 0xFFFF9C7C); // #7C9CFF
	obs_data_set_default_bool(s, "only_live", true);
}

bool sample_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	static_cast<Events *>(data)->sample = true;
	return false;
}

// Settings in the FilMaNH window
obs_properties_t *ev_settings(void *data)
{
	auto *e = static_cast<Events *>(data);
	const auto snap = Client::shared().snapshot();
	std::string serial;
	{
		std::lock_guard<std::mutex> lock(e->mutex);
		serial = e->settings.serial;
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *general = obs_properties_create();
	if (e->page.missing() != Browser::Missing::None) {
		p = obs_properties_add_text(general, "ev_state",
					    T(e->page.missing() == Browser::Missing::Page ? "Ads.State.NoPage"
											   : "Ads.State.NoBrowser"),
					    OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_ERROR);
		obs_property_text_set_info_word_wrap(p, true);
	}
	obs_properties_add_button2(general, "sample", T("Events.Sample"), sample_clicked, e);
	obs_properties_add_bool(general, "only_live", T("Ads.OnlyLive"));
	p = obs_properties_add_int_slider(general, "duration_s", T("Ads.Duration"), 3, 30, 1);
	obs_property_int_set_suffix(p, " s");
	p = obs_properties_add_list(general, "position", T("Ads.Position"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (const char *pos : kPositions)
		obs_property_list_add_string(p, T(("Ads.Pos." + std::string(pos)).c_str()), pos);
	p = obs_properties_add_int_slider(general, "scale", T("Ads.Scale"), 50, 150, 5);
	obs_property_int_set_suffix(p, " %");
	p = obs_properties_add_int_slider(general, "color_gap_min", T("Events.ColorGap"), 0, 30, 1);
	obs_property_int_set_suffix(p, " min");
	p = obs_properties_add_text(general, "ev_help", T("Events.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "group_general", T("Events.Group.General"), OBS_GROUP_NORMAL, general);

	for (int i = 0; i < TypeCount; i++) {
		const std::string k = std::string("ev_") + kTypes[i].key;
		obs_properties_t *g = obs_properties_create();
		obs_properties_add_text(g, (k + "_title").c_str(), T("Ads.Text.Title"), OBS_TEXT_DEFAULT);
		obs_properties_add_text(g, (k + "_line").c_str(), T("Ads.Text.Line"), OBS_TEXT_DEFAULT);
		obs_properties_add_group(props, k.c_str(), T(type_label(i, "").c_str()), OBS_GROUP_CHECKABLE, g);
	}
	return props;
}

obs_properties_t *ev_properties(void *data)
{
	return source_properties(static_cast<Events *>(data)->source, settings::kEvents);
}

void ev_tick(void *data, float seconds)
{
	auto *e = static_cast<Events *>(data);
	{
		std::lock_guard<std::mutex> lock(e->mutex);
		if (e->settings_changed) {
			e->st = e->settings;
			e->settings_changed = false;
		}
	}
	if (e->page.tick(seconds)) {
		e->busy = 0;
		e->notice.clear(); // the page reloaded: send the notice again
	}
	e->busy = std::max(0.0, e->busy - seconds);

	const bool on_air = obs_source_active(e->source);
	const bool live = live_output() || !e->st.only_live;
	const bool allowed = on_air && live;

	Client &client = Client::shared();
	const uint64_t generation = client.generation(); // read before the snapshot
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	// Evaluate only new snapshots. Queue even while not on program output (during automatic scene switches
	// the source often is not at that moment), but show only on program output. Off air (if so set): record only.
	if (fresh && (!e->evaluated || generation != e->generation)) {
		e->evaluated = true;
		e->generation = generation;
		detect(e, *snap, live);
	}

	detect_youtube(e, live);

	// Leaving program output removes the current overlay at once; queued events stay until their deadline
	if (e->was_on_air && !on_air) {
		if (e->busy > 0)
			e->page.send("filmanhStopp", "{\"sofort\":true}");
		e->busy = std::min(e->busy, 0.5);
	}
	e->was_on_air = on_air;
	if (!live)
		e->queue.clear();

	const double max_age = queue_max_seconds(e->st);
	for (auto &ev : e->queue)
		ev.age += seconds;
	std::erase_if(e->queue, [&](const Event &ev) {
		return ev.age > (from_youtube(ev.type) ? kYoutubeSeconds : max_age) || !still_true(ev, fresh ? snap.get() : nullptr);
	});

	// Result card: after the 3D model's rebuild, before anything else that waits
	{
		const std::string n = allowed && e->page.ready() ? notice(e, fresh ? snap.get() : nullptr) : std::string();
		if (n != e->notice && e->page.ready()) {
			e->page.send("filmanhHinweis", n.empty() ? std::string("{\"aus\":true}") : n);
			if (n.empty() != e->notice.empty())
				blog(LOG_INFO, "[filmanh] Ereignisse: Hinweis %s", n.empty() ? "weg" : "an");
			e->notice = n;
		}
	}
	std::erase_if(e->leftover, [](const auto &f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
	if (const int pv = finale::preview_count(); pv != e->seen_preview) {
		e->seen_preview = pv;
		e->preview_in = finale::kCardDelaySeconds;
	}
	// Never on air (the button is blocked then; this source may also be newer than the click)
	if (e->preview_in >= 0 && (e->preview_in -= seconds) < 0 && e->page.ready() && obs_source_showing(e->source) &&
	    !live_output()) {
		e->page.send("filmanhStopp", "{\"sofort\":true}");
		e->page.send("filmanhSpot", finale::sample_card(hex(e->st.accent), hex(deeper(e->st.accent)), finale::kCardMs));
		e->busy = finale::kCardMs / 1000.0 + kAnimationSeconds;
	}
	if (e->finale) {
		auto &fin = *e->finale;
		fin.waited += seconds;
		const bool files = !fin.waste.valid() || fin.waste.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
		const filmanh::Printer *p = fresh ? snap->find(fin.serial) : nullptr;
		if (!live || fin.waited > finale::kCardDelaySeconds + kFinaleLate) {
			blog(LOG_INFO, "[filmanh] Finale: Ergebniskarte ausgelassen (%s)", live ? "keine Gelegenheit" : "nicht live");
			drop_finale(e);
		} else if (fin.waited >= finale::kCardDelaySeconds && (files || fin.waited >= finale::kCardDelaySeconds + kFinaleFiles) &&
			   p && e->busy <= 0 && e->page.ready() && allowed) {
			std::optional<double> waste;
			if (files && fin.waste.valid())
				waste = fin.waste.get();
			std::optional<finale::Winner> won;
			if (const filmanh::PrintInfo *pr = p->print ? &*p->print : nullptr)
				if (const auto w = tipps::winner(pr->job_id, pr->started_ms, pr->ended_ms ? pr->ended_ms : fin.finished_ms))
					won = finale::Winner{w->name, w->guess, w->off_min};
			e->page.send("filmanhSpot", finale::card(*snap, *p, fin.finished_ms, waste, won, hex(e->st.accent),
								 hex(deeper(e->st.accent)), finale::kCardMs));
			blog(LOG_INFO, "[filmanh] Ereignis: Finale%s", waste ? "" : " (ohne Spülanteil)");
			e->busy = finale::kCardMs / 1000.0 + kAnimationSeconds;
			// "Finished" didn't get its turn before: the result card has said it now
			std::erase_if(e->queue, [&](const Event &q) { return q.type == Finish && q.serial == fin.serial; });
			drop_finale(e);
		}
	}

	if (e->sample.load() && e->busy <= 0 && e->page.ready()) {
		e->sample = false;
		if (obs_source_showing(e->source)) {
			const filmanh::Printer *p = fresh ? snap->pick(e->st.serial, e->recent) : nullptr;
			if (const auto ev = sample_event(e, fresh ? snap.get() : nullptr, p))
				show(e, *ev);
			else
				blog(LOG_INFO, "[filmanh] Ereignisse: alle Ereignisse sind ausgeschaltet – kein Beispiel");
		} else {
			blog(LOG_INFO, "[filmanh] Ereignisse: Quelle ist nirgends zu sehen – kein Beispiel");
		}
	} else if (!e->queue.empty() && e->busy <= 0 && e->page.ready() && allowed &&
		   (!e->finale || e->finale->waited + e->st.duration_s + kAnimationSeconds <
					  finale::kCardDelaySeconds + kFinaleLate - 1)) {
		// While the result card is due, only cards that are over in time ("finished"): others would push it out
		show(e, e->queue.front());
		e->queue.pop_front();
	}
	if (fresh)
		if (const filmanh::Printer *p = snap->pick(e->st.serial, e->recent); p && p->connected && p->printing())
			e->recent = p->serial;
}

void *ev_create(obs_data_t *settings, obs_source_t *source)
{
	auto *e = new Events();
	e->source = source;
	e->seen_preview = finale::preview_count(); // a click before this source existed is not for it
	ev_update(e, settings);
	e->page.create(source, "FilMaNH Ereignisse");
	return e;
}

void ev_destroy(void *data)
{
	auto *e = static_cast<Events *>(data);
	e->page.destroy();
	e->cancel->store(true); // the futures' destructors wait for their tasks
	delete e;
}

} // namespace

void register_ereignis_source()
{
	settings::register_kind({kSourceId, settings::kEvents, ev_defaults, ev_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_BROWSER;
	info.get_name = [](void *) { return T("Events.SourceName"); };
	info.create = ev_create;
	info.destroy = ev_destroy;
	info.update = ev_update;
	info.get_defaults = ev_defaults;
	info.get_properties = ev_properties;
	info.get_width = [](void *data) -> uint32_t { return static_cast<Events *>(data)->page.width(); };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Events *>(data)->page.height(); };
	info.video_tick = ev_tick;
	info.video_render = [](void *data, gs_effect_t *) { static_cast<Events *>(data)->page.render(); };
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t cb, void *param) {
		static_cast<Events *>(data)->page.enumerate(cb, param);
	};
	info.enum_all_sources = info.enum_active_sources;
	obs_register_source(&info);
}
