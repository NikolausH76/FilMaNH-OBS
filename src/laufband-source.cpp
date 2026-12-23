// "FilMaNH Laufband" source: a ticker about the current print, drawn by a private browser source
// (data/werbung/laufband.html). State is sent as "filmanhLaufband" events, at most once per second and only on change.

#include <obs-module.h>

#include "filmanh-client.h"
#include "laufband-source.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"
#include "spot-common.h"
#include "tippspiel.h"
#include "werbung-format.h"
#include "youtube-client.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <future>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace filmanh_obs;
using namespace filmanh_obs::spot;
using filmanh::Client;
using filmanh::Link;

constexpr const char *kSourceId = "filmanh_laufband";
constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kSearchBackMs = 7LL * 24 * 3600 * 1000; // print file: search this far back
constexpr int64_t kStartSlackMs = 10LL * 60 * 1000;        // ... or this far before an observed print start
constexpr double kScanSeconds = 30;   // retry while the print file or its layers are missing
constexpr double kRescanSeconds = 300; // once found, recheck rarely (FilMaNH may re-analyze)
constexpr double kSampleSeconds = 60;
constexpr double kOfflineGrace = 300; // short disconnect (Wi-Fi): keep running with the last state this long
const char *const kDot = "\xC2\xB7"; // "·"

struct Settings {
	uint32_t width = 1920, height = 64;
	int tempo = 5;      // 1-10
	int warn_every = 3; // warning after every n items
	bool brand = true;  // fixed "FilMaNH" label
	int opacity = 86;
	uint32_t accent = 0x7C9CFF;
	bool show_progress = true, show_temps = true, show_colors = true, show_change = true, show_cost = true,
	     show_humidity = true, show_warnings = true, show_model = true;
	std::string serial;
};

// Spool feeding a filament and the printed grams at which it took over (spool change mid-print)
struct SpoolSince {
	int64_t spool_id = 0;
	double from_g = 0;
};

struct Ticker {
	obs_source_t *source = nullptr;
	Browser page;

	std::mutex mutex;
	Settings settings;
	bool settings_changed = true;
	std::atomic<bool> sample{false};

	// Graphics thread only
	Settings st;
	std::string recent;
	double build_timer = 1;
	std::string last_json; // last sent; only changes are sent
	double sample_left = 0;
	double offline_s = 0; // how long the printing printer has been disconnected
	std::string job_key;
	int64_t job_since_ms = 0; // print files from here on (start observed), else the last days
	filmanh::CancelFlag cancel = filmanh::make_cancel();
	std::future<JobInfo> job_pending;
	std::string job_pending_key; // print the pending search belongs to
	JobInfo job;
	double scan_timer = kScanSeconds;
	std::map<size_t, SpoolSince> spool_since; // per filament (0-based)
};

struct Part {
	std::string t, farbe;
	bool leise = false, wert = false;
	int stufe = -1; // spool fill level 1..4 for the swatch, -1 unknown
};

struct Item {
	std::string id;
	const char *art = "info"; // info, warnung, kritisch
	std::vector<Part> parts;
};

using Values = std::vector<std::pair<std::string, std::string>>;

std::string trimmed(const std::string &s)
{
	const size_t a = s.find_first_not_of(' ');
	if (a == std::string::npos)
		return {};
	return s.substr(a, s.find_last_not_of(' ') - a + 1);
}

// Fill level of a spool as the ticker draws it (same steps as the status panel): 1 (almost empty) .. 4 (full)
int level_of(const filmanh::Spool *s)
{
	if (!s)
		return -1;
	const double full = s->nominal_g > 0 ? s->nominal_g : s->initial_g > 0 ? s->initial_g : 1000.0;
	return std::clamp(int(std::ceil(std::max(0.0, s->remaining_g) / full * 4 - 0.25)), 1, 4);
}

// {swatch} becomes a color dot. Sections separated by "·" are dropped entirely when one of their placeholders is
// empty (e.g. no finish time).
std::vector<Part> parts_of(const std::string &tpl, const Values &values, const std::string &swatch = {}, int level = -1)
{
	auto value_of = [&](const std::string &key, bool &known) -> std::string {
		for (const auto &[k, v] : values)
			if (k == key) {
				known = true;
				return v;
			}
		known = false;
		return {};
	};
	std::vector<Part> out;
	size_t start = 0;
	while (start <= tpl.size()) {
		size_t end = tpl.find(kDot, start);
		if (end == std::string::npos)
			end = tpl.size();
		const std::string section = tpl.substr(start, end - start);
		std::vector<Part> parts;
		bool keep = true;
		size_t pos = 0;
		while (pos < section.size() && keep) {
			const size_t open = section.find('{', pos);
			const size_t close = open == std::string::npos ? open : section.find('}', open);
			const std::string literal = trimmed(section.substr(pos, (close == std::string::npos ? section.size() : open) - pos));
			if (!literal.empty())
				parts.push_back({literal, {}, true, false});
			if (close == std::string::npos)
				break;
			const std::string key = section.substr(open + 1, close - open - 1);
			if (key == "swatch") {
				if (!swatch.empty())
					parts.push_back({{}, swatch, false, false, level});
			} else {
				bool known = false;
				const std::string v = value_of(key, known);
				if (!known || v.empty())
					keep = false;
				else
					parts.push_back({v, {}, false, true});
			}
			pos = close + 1;
		}
		if (keep && !parts.empty()) {
			if (!out.empty())
				out.push_back({kDot, {}, true, false});
			out.insert(out.end(), parts.begin(), parts.end());
		}
		if (end == tpl.size())
			break;
		start = end + std::char_traits<char>::length(kDot);
	}
	return out;
}

void add(std::vector<Item> &items, std::string id, std::vector<Part> parts, const char *art = "info")
{
	if (!parts.empty())
		items.push_back({std::move(id), art, std::move(parts)});
}

// Finish time as clock time ("17:30")
std::string clock_text(std::optional<int> minutes)
{
	if (!minutes || *minutes < 0)
		return {};
	const std::time_t end = std::time(nullptr) + std::time_t(*minutes) * 60;
	std::tm tm = {};
	localtime_r(&end, &tm);
	char buf[16];
	std::strftime(buf, sizeof(buf), "%H:%M", &tm);
	return buf;
}

std::string upper7(const std::string &c)
{
	std::string out = c.substr(0, 7);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) { return std::toupper(ch); });
	return out;
}

bool same_material(const std::string &a, const std::string &b)
{
	if (a.empty() || b.empty())
		return true;
	std::string x = a, y = b;
	for (auto *s : {&x, &y})
		std::transform(s->begin(), s->end(), s->begin(), [](unsigned char ch) { return std::toupper(ch); });
	return x.rfind(y, 0) == 0 || y.rfind(x, 0) == 0;
}

// Slots matching a filament's color and material; the active slot first
std::vector<const filmanh::Slot *> slots_for(const filmanh::Printer &p, const filmanh::SliceFilament &f)
{
	std::vector<const filmanh::Slot *> out;
	if (f.color.size() < 7)
		return out;
	const std::string want = upper7(f.color);
	for (const auto &u : p.units)
		for (const auto &s : u.slots)
			if (s.color.size() >= 7 && upper7(s.color) == want && same_material(s.material, f.material))
				out.push_back(&s);
	std::stable_partition(out.begin(), out.end(), [](const filmanh::Slot *s) { return s->printing; });
	return out;
}

struct FilamentView {
	size_t idx = 0;
	const filmanh::SliceFilament *file = nullptr;     // from the print file (slot matched by color)
	const filmanh::PrintFilament *exact = nullptr;    // from FilMaNH 1.2.7+ (slot, spool, forecast)
	const filmanh::Slot *slot = nullptr;   // slot it comes from, if known
	const filmanh::Spool *spool = nullptr; // spool in that slot
	std::string name, swatch;
	double planned_g = 0, printed_g = 0;
	bool has_layers = false;
	int layers_left = 0; // layers from the current one on that still need it
};

const filmanh::Slot *slot_at(const filmanh::Printer &p, std::optional<int> ams_id, std::optional<int> slot_id)
{
	if (!ams_id || !slot_id)
		return nullptr;
	for (const auto &u : p.units)
		if (u.ams_id == *ams_id)
			for (const auto &s : u.slots)
				if (s.slot_id == *slot_id)
					return &s;
	return nullptr;
}

void name_from_spool(FilamentView &v, const std::string &material, const std::string &color)
{
	if (v.spool) {
		v.name = !v.spool->color_name.empty() ? v.spool->color_name : v.spool->name;
		if (!v.spool->colors.empty())
			v.swatch = v.spool->colors.front();
	}
	if (v.name.empty())
		v.name = material;
	if (v.swatch.empty())
		v.swatch = color;
}

// Layers from the current one on that still use filament idx (schichten.json); nullopt = unknown
std::optional<int> layers_left_from(const filmanh::LayerTable &table, size_t idx, int layer)
{
	const auto &cum = table.cum;
	if (cum.empty() || idx >= cum.back().size() || cum.back()[idx] <= 0)
		return std::nullopt;
	int left = 0;
	for (size_t k = size_t(std::max(0, layer - 1)); k < cum.size(); k++)
		if (idx < cum[k].size() && cum[k][idx] > (k ? cum[k - 1][idx] : 0.f) + 0.01f)
			left++;
	return left;
}

std::vector<FilamentView> filament_views(const filmanh::Snapshot &snap, const filmanh::Printer &p, const JobInfo &job)
{
	std::vector<FilamentView> out;
	// FilMaNH 1.2.7+ reports slot, spool and usage per filament
	if (const filmanh::PrintInfo *pr = p.current_print(); pr && pr->analyzed && !pr->filaments.empty()) {
		for (const auto &pf : pr->filaments) {
			if (pf.planned_g <= 0 || pf.idx < 1)
				continue;
			FilamentView v;
			v.idx = size_t(pf.idx - 1);
			v.exact = &pf;
			v.slot = slot_at(p, pf.ams_id, pf.slot_id);
			v.spool = snap.spool(pf.spool_id);
			name_from_spool(v, pf.material, pf.color);
			v.planned_g = pf.planned_g;
			v.printed_g = pf.printed_g;
			// Not reported by FilMaNH: count from schichten.json
			const auto left = pf.layers_left ? pf.layers_left
							 : layers_left_from(job.layers, v.idx, p.layer.value_or(0));
			v.has_layers = left.has_value();
			v.layers_left = std::max(0, left.value_or(0));
			out.push_back(std::move(v));
		}
		return out;
	}
	size_t used = 0;
	for (const auto &f : job.filaments)
		used += f.used_g > 0;
	const auto &cum = job.layers.cum;
	const int layer = p.layer.value_or(0);
	for (size_t i = 0; i < job.filaments.size(); i++) {
		const auto &f = job.filaments[i];
		if (f.used_g <= 0)
			continue;
		FilamentView v;
		v.idx = i;
		v.file = &f;
		v.planned_g = f.used_g;
		// The phone API does not say which slot a filament comes from: single-color prints use the active slot,
		// otherwise match by color (Bambu Studio takes the colors from the AMS)
		if (used == 1)
			v.slot = p.printing_slot();
		if (!v.slot) {
			const auto slots = slots_for(p, f);
			if (!slots.empty())
				v.slot = slots.front();
		}
		v.spool = v.slot ? snap.slot_spool(*v.slot) : nullptr;
		name_from_spool(v, f.material, f.color);
		if (const auto left = layers_left_from(job.layers, i, layer)) {
			v.has_layers = true;
			v.layers_left = *left;
			const float total = cum.back()[i];
			// Printed grams = planned grams × share of the filament's mm up to the last finished layer
			const int done = std::clamp(layer - 1, 0, int(cum.size()));
			v.printed_g = done > 0 ? f.used_g * std::min(1.0, double(cum[size_t(done) - 1][i]) / total) : 0;
		}
		out.push_back(std::move(v));
	}
	return out;
}

std::optional<int64_t> spool_price(const filmanh::Snapshot &snap, const filmanh::Spool &s)
{
	const auto price = snap.show_gross ? (s.price_gross_minor ? s.price_gross_minor : s.price_net_minor)
					   : (s.price_net_minor ? s.price_net_minor : s.price_gross_minor);
	if (!price || *price <= 0)
		return std::nullopt;
	return price;
}

// Amount as configured in FilMaNH (gross or net)
int64_t shown(const filmanh::Snapshot &snap, const filmanh::Amounts &a, bool total)
{
	return total ? (snap.show_gross ? a.total_gross : a.total_net) : (snap.show_gross ? a.so_far_gross : a.so_far_net);
}

// Cost so far and expected (FilMaNH 1.2.7+). A missing price is shown as "+ ?", like in FilMaNH – also while the
// print file is not analyzed yet (then only energy and machine time are known).
std::vector<Part> cost_parts(const filmanh::Snapshot &snap, const filmanh::PrintInfo &pr)
{
	const std::string open = pr.material_incomplete || !pr.analyzed ? " + ?" : "";
	std::string currency;
	bool one_currency = true;
	int64_t so_far = 0, total = 0;
	for (const auto *a : {&pr.material, &pr.energy, &pr.machine})
		if (*a) {
			if (!currency.empty() && (*a)->currency != currency)
				one_currency = false;
			currency = (*a)->currency;
			so_far += shown(snap, **a, false);
			total += shown(snap, **a, true);
		}
	if (currency.empty())
		return {};
	auto money = [&](const std::optional<filmanh::Amounts> &a, const std::string &suffix = {}) {
		return a ? format_money(shown(snap, *a, true), a->currency) + suffix : std::string();
	};
	return parts_of(T("Ticker.Cost.Full"),
			{{"so_far", one_currency ? format_money(so_far, currency) + open : std::string()},
			 {"total", one_currency ? format_money(total, currency) + open : std::string()},
			 {"material", money(pr.material, open)},
			 {"energy", money(pr.energy)},
			 {"machine", money(pr.machine)}});
}

std::string speed_name(int level)
{
	static const char *const keys[] = {"Ticker.Speed.1", "Ticker.Speed.2", "Ticker.Speed.3", "Ticker.Speed.4"};
	return level >= 1 && level <= 4 ? T(keys[level - 1]) : std::string();
}

std::vector<Item> build_items(Ticker *t, const filmanh::Snapshot &snap, const filmanh::Printer &p)
{
	const Settings &st = t->st;
	std::vector<Item> items;
	const int layer = p.layer.value_or(0);

	if (st.show_warnings && p.state == "PAUSE")
		add(items, "pause", parts_of(T("Ticker.Paused"), {}), "kritisch");
	// Printer alerts (FilMaNH 1.2.7+, text from Bambu Studio)
	if (st.show_warnings)
		for (const auto &a : p.alerts) {
			std::string text = a.text.empty() ? a.code : a.text;
			if (text.size() > 160) {
				size_t cut = 157;
				while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
					cut--; // not in the middle of a UTF-8 character
				text = text.substr(0, cut) + "…";
			}
			add(items, "alert-" + a.code, parts_of(T("Ticker.Alert"), {{"text", text}}), "kritisch");
		}

	if (st.show_progress) {
		if (!p.job.empty())
			add(items, "job", parts_of(T("Ticker.Job"), {{"job", p.job}}));
		// Guessing game: only while viewers can write in the chat
		if (const filmanh::PrintInfo *pr = p.current_print();
		    pr && tipps::enabled() && youtube::Client::shared().status().state == youtube::State::Connected)
			if (const auto s = tipps::standing(pr->job_id, pr->started_ms)) {
				const std::string count = s->count == 1 ? std::string(T("Ticker.Tips.One"))
							: fill(T("Ticker.Tips.Count"), {{"n", std::to_string(s->count)}});
				const std::string leader = s->leader.empty() ? "" : s->leader + " (" + s->leader_guess + ")";
				add(items, "tipps",
				    parts_of(T(s->open ? "Ticker.Tips.Open" : "Ticker.Tips.Closed"),
					     {{"count", s->count ? count : ""}, {"leader", leader}}));
			}
		// Remaining time as FilMaNH shows it (1.2.7+ applies a learned correction factor)
		const auto left = p.remaining_min_corrected ? p.remaining_min_corrected : p.remaining_min;
		if (p.state == "PREPARE")
			add(items, "progress", parts_of(T("Ticker.Prepare"), {}));
		else
			add(items, "progress",
			    parts_of(T("Ticker.Progress"),
				     {{"layer", p.layer ? std::to_string(*p.layer) : ""},
				      {"layers", p.total_layers ? std::to_string(*p.total_layers) : ""},
				      {"percent", percent_text(p.percent)},
				      {"left", duration_text(left)},
				      {"eta", clock_text(left)}}));
		if (p.speed_level)
			add(items, "speed", parts_of(T("Ticker.Speed"), {{"speed", speed_name(*p.speed_level)}}));
	}
	const filmanh::PrintInfo *pr = p.current_print();
	if (st.show_model && pr && !pr->design_id.empty())
		add(items, "model", parts_of(T("Ticker.Model"), {{"url", "makerworld.com/models/" + pr->design_id}}));

	if (st.show_temps)
		add(items, "temps",
		    parts_of(T("Ticker.Temps"),
			     {{"nozzle", temperature_text(p.nozzle_temp_c)},
			      {"bed", temperature_text(p.bed_temp_c)},
			      {"chamber", temperature_text(p.chamber_temp_c)}}));

	const auto views = filament_views(snap, p, t->job);

	if (st.show_colors)
		for (const auto &v : views) {
			if (!v.has_layers)
				continue;
			const char *key = v.layers_left == 0 ? "Ticker.Color.Done"
					  : v.layers_left == 1 ? "Ticker.Color.One"
							       : "Ticker.Color";
			add(items, "color-" + std::to_string(v.idx),
			    parts_of(T(key),
				     {{"name", v.name},
				      {"n", std::to_string(v.layers_left)},
				      {"printed", v.printed_g > 0 ? format_grams(v.printed_g) : std::string("0 g")},
				      {"planned", format_grams(v.planned_g)}},
				     v.swatch, level_of(v.spool)));
		}

	if (st.show_change && layer > 0 && pr && pr->next_layer && pr->next_idx) {
		// FilMaNH 1.2.7+. A change in this or the next layer means colors alternate: nothing to announce
		const int at = *pr->next_layer;
		const auto v = std::find_if(views.begin(), views.end(), [&](const FilamentView &x) { return int(x.idx) + 1 == *pr->next_idx; });
		if (at > layer + 1 && v != views.end())
			add(items, "change",
			    parts_of(T("Ticker.Change"),
				     {{"name", v->name}, {"at", std::to_string(at)}, {"in", pr->next_in_min && *pr->next_in_min > 0 ? duration_text(*pr->next_in_min) : std::string()}},
				     v->swatch, level_of(v->spool)));
	} else if (st.show_change && layer > 0)
		for (const auto &ch : t->job.layers.changes) {
			if (ch.layer <= uint32_t(layer))
				continue;
			// A change in this or the next layer means colors alternate: nothing to announce
			if (ch.layer <= uint32_t(layer) + 1)
				break;
			const auto v = std::find_if(views.begin(), views.end(), [&](const FilamentView &x) { return x.idx == ch.filament; });
			if (v == views.end())
				break;
			std::string in;
			if (ch.min_left && p.remaining_min && *p.remaining_min > *ch.min_left)
				in = duration_text(*p.remaining_min - *ch.min_left);
			add(items, "change",
			    parts_of(T("Ticker.Change"), {{"name", v->name}, {"at", std::to_string(ch.layer)}, {"in", in}},
				     v->swatch, level_of(v->spool)));
			break;
		}

	if (st.show_cost && pr && (pr->material || pr->energy || pr->machine)) {
		add(items, "cost", cost_parts(snap, *pr));
	} else if (st.show_cost && !views.empty()) {
		// Only when every color has a price, all in the same currency
		double total = 0, so_far = 0;
		std::string currency;
		bool ok = true;
		for (const auto &v : views) {
			const auto price = v.spool ? spool_price(snap, *v.spool) : std::nullopt;
			const double basis = v.spool ? (v.spool->nominal_g > 0 ? v.spool->nominal_g : v.spool->initial_g) : 0;
			if (!price || basis <= 0 || (!currency.empty() && v.spool->currency != currency)) {
				ok = false;
				break;
			}
			currency = v.spool->currency;
			const double per_g = double(*price) / basis;
			total += per_g * v.planned_g;
			so_far += per_g * (v.has_layers ? v.printed_g : v.planned_g * p.percent.value_or(0) / 100.0);
		}
		if (ok && std::isfinite(total) && total >= 1 && total < 1e9)
			add(items, "cost",
			    parts_of(T("Ticker.Cost"),
				     {{"so_far", format_money(std::llround(std::max(0.0, so_far)), currency)},
				      {"total", format_money(std::llround(total), currency)}}));
	}

	if (st.show_humidity)
		for (const auto &u : p.units) {
			if (external_unit(u) || !u.humidity_pct || !std::isfinite(*u.humidity_pct))
				continue;
			add(items, "ams-" + std::to_string(u.ams_id),
			    parts_of(T("Ticker.Humidity"),
				     {{"unit", unit_name(u.kind, u.ams_id, true)},
				      {"humidity", std::to_string(std::lround(std::clamp(*u.humidity_pct, 0.0, 100.0))) + " %"},
				      {"temp", temperature_text(u.temp_c)}}));
		}

	if (st.show_warnings)
		for (const auto &v : views) {
			const filmanh::PrintFilament *x = v.exact;
			if (!x || !x->has_forecast || !v.spool || (v.has_layers && v.layers_left == 0))
				continue;
			const std::string id = "short-" + std::to_string(v.idx);
			const std::string empty_at = x->empty_at_layer ? std::to_string(*x->empty_at_layer) : std::string();
			if (!x->enough) {
				// Not enough even with the backup spools
				const double missing = x->need_g - x->have_g - x->backup_g;
				add(items, id,
				    parts_of(T("Ticker.Short.Exact"),
					     {{"name", v.name},
					      {"layer", empty_at},
					      {"in", x->empty_in_min && *x->empty_in_min > 0 ? duration_text(*x->empty_in_min) : std::string()},
					      {"missing", missing >= 1 ? format_grams(missing) : std::string()}},
					     v.swatch, level_of(v.spool)),
				    "warnung");
			} else if (x->have_g < x->need_g && !x->backup_ids.empty() && x->empty_at_layer) {
				// Enough only with the backup spool in the AMS: announce when it takes over
				const filmanh::Slot *spare = nullptr;
				for (const auto &u : p.units)
					for (const auto &sl : u.slots)
						if (!spare && sl.spool_id && std::find(x->backup_ids.begin(), x->backup_ids.end(), *sl.spool_id) != x->backup_ids.end())
							spare = &sl;
				add(items, id,
				    parts_of(T("Ticker.Spare"), {{"name", v.name}, {"layer", empty_at}, {"slot", spare ? slot_label(p, *spare) : std::string()}}, v.swatch, level_of(v.spool)));
			}
		}
	if (st.show_warnings)
		for (const auto &v : views) {
			// Not reported by FilMaNH (before 1.2.7): estimate here
			if (v.exact || !v.spool || !v.has_layers || v.layers_left == 0)
				continue;
			// A spool swapped in mid-print only counts from there (FilMaNH deducts usage at the end)
			SpoolSince &since = t->spool_since[v.idx];
			if (since.spool_id != v.spool->id)
				since = {v.spool->id, since.spool_id == 0 ? 0.0 : v.printed_g};
			const double missing = v.planned_g - std::max(0.0, v.spool->remaining_g) - since.from_g;
			if (missing <= std::max(2.0, v.planned_g * 0.01))
				continue;
			// Backup: other slots with the same color whose spools together have enough
			double spare = 0;
			const filmanh::Slot *spare_slot = nullptr;
			for (const auto *s : slots_for(p, *v.file)) {
				const filmanh::Spool *sp = snap.slot_spool(*s);
				if (s == v.slot || !sp || sp->id == v.spool->id)
					continue;
				spare += std::max(0.0, sp->remaining_g);
				if (!spare_slot)
					spare_slot = s;
			}
			if (spare_slot && spare >= missing)
				add(items, "short-" + std::to_string(v.idx),
				    parts_of(T("Ticker.Short.Spare"), {{"name", v.name}, {"slot", slot_label(p, *spare_slot)}},
					     v.swatch, level_of(v.spool)),
				    "warnung");
			else
				add(items, "short-" + std::to_string(v.idx),
				    parts_of(T("Ticker.Short"), {{"name", v.name}, {"missing", format_grams(missing)}}, v.swatch, level_of(v.spool)),
				    "warnung");
		}
	return items;
}

// For "show example", also without a print
std::vector<Item> sample_items()
{
	std::vector<Item> items;
	const std::string a = "#F4D03F", b = "#98E2C6";
	add(items, "job", parts_of(T("Ticker.Job"), {{"job", T("Ticker.Sample.Job")}}));
	add(items, "progress",
	    parts_of(T("Ticker.Progress"), {{"layer", "212"}, {"layers", "640"}, {"percent", percent_text(33)},
					    {"left", duration_text(372)}, {"eta", clock_text(372)}}));
	add(items, "speed", parts_of(T("Ticker.Speed"), {{"speed", speed_name(2)}}));
	add(items, "temps",
	    parts_of(T("Ticker.Temps"),
		     {{"nozzle", temperature_text(220.0)}, {"bed", temperature_text(55.0)}, {"chamber", temperature_text(31.0)}}));
	add(items, "color-0",
	    parts_of(T("Ticker.Color"), {{"name", T("Ticker.Sample.ColorA")}, {"n", "87"}, {"printed", format_grams(42)},
					 {"planned", format_grams(118)}},
		     a, 3));
	add(items, "color-1",
	    parts_of(T("Ticker.Color"), {{"name", T("Ticker.Sample.ColorB")}, {"n", "412"}, {"printed", format_grams(179)},
					 {"planned", format_grams(486)}},
		     b, 4));
	add(items, "change",
	    parts_of(T("Ticker.Change"), {{"name", T("Ticker.Sample.ColorB")}, {"at", "230"}, {"in", duration_text(18)}}, b, 4));
	add(items, "cost",
	    parts_of(T("Ticker.Cost.Full"), {{"so_far", format_money(231, "EUR")}, {"total", format_money(690, "EUR")},
					     {"material", format_money(585, "EUR")}, {"energy", format_money(85, "EUR")},
					     {"machine", format_money(20, "EUR")}}));
	add(items, "ams-0",
	    parts_of(T("Ticker.Humidity"), {{"unit", unit_name("ams", 0, true)}, {"humidity", "18 %"},
					    {"temp", temperature_text(27.0)}}));
	add(items, "short-1",
	    parts_of(T("Ticker.Short"), {{"name", T("Ticker.Sample.ColorB")}, {"missing", format_grams(35)}}, b, 1), "warnung");
	return items;
}

std::string items_json(const std::vector<Item> &items)
{
	std::string out = "[";
	for (size_t i = 0; i < items.size(); i++) {
		std::string parts = "[";
		for (size_t k = 0; k < items[i].parts.size(); k++) {
			const Part &p = items[i].parts[k];
			Json j;
			if (!p.t.empty())
				j.str("t", p.t);
			if (!p.farbe.empty())
				j.str("farbe", p.farbe);
			if (p.leise)
				j.raw("leise", "true");
			if (p.wert)
				j.raw("wert", "true");
			if (!p.farbe.empty() && p.stufe >= 0)
				j.num("stufe", p.stufe);
			parts += (k ? "," : "") + j.done();
		}
		out += (i ? "," : "") +
		       Json().str("id", items[i].id).str("art", items[i].art).raw("teile", parts + "]").done();
	}
	return out + "]";
}

std::string style_json(const Settings &st)
{
	return Json()
		.num("tempo", st.tempo)
		.num("warnungAlle", st.warn_every)
		.str("marke", st.brand ? "FilMaNH" : "")
		.num("deckkraftProzent", st.opacity)
		.str("akzent", hex(st.accent))
		.str("akzentTief", hex(deeper(st.accent)))
		.done();
}

void ticker_tick(void *data, float seconds)
{
	auto *t = static_cast<Ticker *>(data);
	bool resized = false, restyled = false;
	{
		std::lock_guard<std::mutex> lock(t->mutex);
		if (t->settings_changed) {
			resized = t->st.width != t->settings.width || t->st.height != t->settings.height;
			t->st = t->settings;
			t->settings_changed = false;
			restyled = true;
		}
	}
	if (resized)
		t->page.set_size(t->st.width, t->st.height);
	if (t->page.tick(seconds))
		t->last_json.clear(); // page reloads: send everything again
	if (t->sample.exchange(false))
		t->sample_left = kSampleSeconds;
	t->sample_left = std::max(0.0, t->sample_left - seconds);

	Client &client = Client::shared();
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	const filmanh::Printer *p = fresh ? snap->pick(t->st.serial, t->recent) : nullptr;
	// Short disconnects keep the ticker running; longer ones (printer off) hide it
	t->offline_s = p && p->printing() && !p->connected ? t->offline_s + seconds : 0;
	const bool printing = p && p->printing() && (p->connected || t->offline_s < kOfflineGrace);
	if (printing)
		t->recent = p->serial;

	if (t->job_pending.valid() && t->job_pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		try {
			JobInfo got = t->job_pending.get();
			// Ignore a result for the previous print
			if (got.found && t->job_pending_key == t->job_key)
				t->job = std::move(got);
		} catch (...) {
		}
	}
	const int layers = printing && p->total_layers ? *p->total_layers : 0;
	// No job name in the key (it is sometimes briefly missing); between two prints the key is always empty
	const std::string key = printing ? p->serial + "|" + std::to_string(layers) : std::string();
	if (key != t->job_key) {
		t->job_key = key;
		t->job = {};
		t->spool_since.clear();
		t->scan_timer = kScanSeconds;
		// Start observed: skip older files with the same layer count while FilMaNH is still writing the new one
		const bool start_seen = printing && (p->state == "PREPARE" || p->layer.value_or(0) <= 1);
		t->job_since_ms = now_ms() - (start_seen ? kStartSlackMs : kSearchBackMs);
	}
	t->scan_timer += seconds;
	const bool complete = t->job.found && !t->job.layers.empty();
	if (layers > 0 && !t->job_pending.valid() && t->scan_timer >= (complete ? kRescanSeconds : kScanSeconds)) {
		t->scan_timer = 0;
		filmanh::JobQuery q;
		q.total_layers = layers;
		q.earliest_ms = t->job_since_ms;
		q.job_id = p->current_print() ? p->current_print()->job_id : 0;
		try {
			t->job_pending_key = t->job_key;
			t->job_pending = std::async(std::launch::async, lookup_job_layers, q, t->cancel);
		} catch (...) {
		}
	}

	t->build_timer += seconds;
	if (t->build_timer < 1 && !restyled)
		return;
	t->build_timer = 0;
	if (!t->page.ready())
		return;
	std::vector<Item> items;
	if (t->sample_left > 0)
		items = sample_items();
	else if (printing)
		items = build_items(t, *snap, *p);
	const std::string json = Json().raw("stil", style_json(t->st)).raw("eintraege", items_json(items)).done();
	if (json == t->last_json)
		return;
	t->last_json = json;
	t->page.send("filmanhLaufband", json);
}

void ticker_apply(void *data, obs_data_t *s)
{
	auto *t = static_cast<Ticker *>(data);
	Settings st;
	st.width = uint32_t(std::clamp<long long>(obs_data_get_int(s, "width"), 200, 7680));
	st.height = uint32_t(std::clamp<long long>(obs_data_get_int(s, "height"), 24, 400));
	st.tempo = int(std::clamp<long long>(obs_data_get_int(s, "tempo"), 1, 10));
	st.warn_every = int(std::clamp<long long>(obs_data_get_int(s, "warn_every"), 1, 20));
	st.brand = obs_data_get_bool(s, "brand");
	st.opacity = int(std::clamp<long long>(obs_data_get_int(s, "opacity"), 0, 100));
	st.accent = rgb_from_obs(obs_data_get_int(s, "accent"));
	st.show_progress = obs_data_get_bool(s, "show_progress");
	st.show_temps = obs_data_get_bool(s, "show_temps");
	st.show_colors = obs_data_get_bool(s, "show_colors");
	st.show_change = obs_data_get_bool(s, "show_change");
	st.show_cost = obs_data_get_bool(s, "show_cost");
	st.show_humidity = obs_data_get_bool(s, "show_humidity");
	st.show_warnings = obs_data_get_bool(s, "show_warnings");
	st.show_model = obs_data_get_bool(s, "show_model");
	st.serial = obs_data_get_string(s, "printer");
	std::lock_guard<std::mutex> lock(t->mutex);
	t->settings = std::move(st);
	t->settings_changed = true;
}

void ticker_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	ticker_apply(data, s);
	obs_data_release(s);
}

void ticker_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "width", 1920);
	obs_data_set_default_int(s, "height", 64);
	obs_data_set_default_int(s, "tempo", 5);
	obs_data_set_default_int(s, "warn_every", 3);
	obs_data_set_default_bool(s, "brand", true);
	obs_data_set_default_int(s, "opacity", 86);
	obs_data_set_default_int(s, "accent", 0xFFFF9C7C); // #7C9CFF
	for (const char *k : {"show_progress", "show_temps", "show_colors", "show_change", "show_cost", "show_humidity",
			      "show_warnings", "show_model"})
		obs_data_set_default_bool(s, k, true);
	obs_data_set_default_string(s, "printer", "@");
}

bool sample_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	static_cast<Ticker *>(data)->sample = true;
	return false;
}

// Settings in the FilMaNH window
obs_properties_t *ticker_settings(void *data)
{
	auto *t = static_cast<Ticker *>(data);
	const auto snap = Client::shared().snapshot();
	std::string serial;
	{
		std::lock_guard<std::mutex> lock(t->mutex);
		serial = t->settings.serial;
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *show = obs_properties_create();
	obs_properties_add_bool(show, "show_progress", T("Ticker.Show.Progress"));
	obs_properties_add_bool(show, "show_temps", T("Ticker.Show.Temps"));
	obs_properties_add_bool(show, "show_colors", T("Ticker.Show.Colors"));
	obs_properties_add_bool(show, "show_change", T("Ticker.Show.Change"));
	obs_properties_add_bool(show, "show_cost", T("Ticker.Show.Cost"));
	obs_properties_add_bool(show, "show_humidity", T("Ticker.Show.Humidity"));
	obs_properties_add_bool(show, "show_warnings", T("Ticker.Show.Warnings"));
	obs_properties_add_bool(show, "show_model", T("Ticker.Show.Model"));
	p = obs_properties_add_text(show, "show_help", T("Ticker.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "group_show", T("Group.Show"), OBS_GROUP_NORMAL, show);

	obs_properties_t *look = obs_properties_create();
	obs_properties_add_button2(look, "sample", T("Ticker.Sample"), sample_clicked, t);
	p = obs_properties_add_int(look, "width", T("Ticker.Width"), 200, 7680, 10);
	obs_property_int_set_suffix(p, " px");
	p = obs_properties_add_int(look, "height", T("Ticker.Height"), 24, 400, 2);
	obs_property_int_set_suffix(p, " px");
	obs_properties_add_int_slider(look, "tempo", T("Ticker.Tempo"), 1, 10, 1);
	obs_properties_add_int_slider(look, "warn_every", T("Ticker.WarnEvery"), 1, 20, 1);
	obs_properties_add_bool(look, "brand", T("Ticker.Brand"));
	p = obs_properties_add_int_slider(look, "opacity", T("Look.Opacity"), 0, 100, 1);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_group(props, "group_ticker_look", T("Group.Look"), OBS_GROUP_NORMAL, look);
	return props;
}

obs_properties_t *ticker_properties(void *data)
{
	return source_properties(static_cast<Ticker *>(data)->source, settings::kTicker);
}

void *ticker_create(obs_data_t *settings, obs_source_t *source)
{
	auto *t = new Ticker();
	t->source = source;
	ticker_update(t, settings);
	t->st = t->settings;
	t->page.create(source, "FilMaNH Laufband", "werbung/laufband.html", t->st.width, t->st.height);
	return t;
}

void ticker_destroy(void *data)
{
	auto *t = static_cast<Ticker *>(data);
	t->page.destroy();
	t->cancel->store(true);
	if (t->job_pending.valid())
		t->job_pending.wait();
	delete t;
}

} // namespace

void register_laufband_source()
{
	settings::register_kind({kSourceId, settings::kTicker, ticker_defaults, ticker_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_TEXT;
	info.get_name = [](void *) { return T("Ticker.SourceName"); };
	info.create = ticker_create;
	info.destroy = ticker_destroy;
	info.update = ticker_update;
	info.get_defaults = ticker_defaults;
	info.get_properties = ticker_properties;
	info.get_width = [](void *data) -> uint32_t { return static_cast<Ticker *>(data)->page.width(); };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Ticker *>(data)->page.height(); };
	info.video_tick = ticker_tick;
	info.video_render = [](void *data, gs_effect_t *) { static_cast<Ticker *>(data)->page.render(); };
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t cb, void *param) {
		static_cast<Ticker *>(data)->page.enumerate(cb, param);
	};
	info.enum_all_sources = info.enum_active_sources;
	obs_register_source(&info);
}
