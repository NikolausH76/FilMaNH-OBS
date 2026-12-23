#include "finale.h"

#include <obs-module.h>

#include "job-files.h"
#include "print-key.h"
#include "settings-store.h"
#include "source-common.h"
#include "spot-common.h"
#include "toolpath.h"
#include "werbung-format.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>

namespace filmanh_obs::finale {

using namespace spot;

namespace {

constexpr size_t kMaxRecords = 40;
constexpr int kLatestPercent = 10;              // FilMaNH's prediction is taken up to here, later counts as missed
constexpr uint64_t kMaxToolpathBytes = 256ull << 20;

struct Record {
	int64_t end_ms = 0; // FilMaNH's predicted end; 0 = the early moment was missed (OBS started later)
	int64_t at_ms = 0;
	int64_t start_ms = 0; // the print's start: FilMaNH reuses the number of a deleted print
};

std::mutex mutex;
bool loaded = false;
std::map<int64_t, Record> records; // per FilMaNH print number
std::atomic<int> previews{0};

std::string record_file()
{
	if (const char *f = getenv("FILMANH_OBS_PAIRING_FILE")) // tests: never the real configuration
		return std::string(f) + ".prognosen";
	char *path = obs_module_config_path("prognosen.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

void load_locked()
{
	loaded = true;
	const std::string file = record_file();
	obs_data_t *d = file.empty() ? nullptr : obs_data_create_from_json_file_safe(file.c_str(), ".bak");
	if (!d)
		return;
	obs_data_array_t *a = obs_data_get_array(d, "drucke");
	for (size_t i = 0, n = a ? obs_data_array_count(a) : 0; i < n && records.size() < kMaxRecords; i++) {
		obs_data_t *r = obs_data_array_item(a, i);
		const int64_t job = obs_data_get_int(r, "nummer");
		if (job > 0)
			records[job] = {obs_data_get_int(r, "ende_ms"), obs_data_get_int(r, "am_ms"), obs_data_get_int(r, "beginn_ms")};
		obs_data_release(r);
	}
	obs_data_array_release(a);
	obs_data_release(d);
}

void save_locked()
{
	const std::string file = record_file();
	if (file.empty())
		return;
	obs_data_t *d = obs_data_create();
	obs_data_array_t *a = obs_data_array_create();
	for (const auto &[job, r] : records) {
		obs_data_t *o = obs_data_create();
		obs_data_set_int(o, "nummer", job);
		obs_data_set_int(o, "ende_ms", r.end_ms);
		obs_data_set_int(o, "am_ms", r.at_ms);
		obs_data_set_int(o, "beginn_ms", r.start_ms);
		obs_data_array_push_back(a, o);
		obs_data_release(o);
	}
	obs_data_set_array(d, "drucke", a);
	obs_data_array_release(a);
	if (!obs_data_save_json_safe(d, file.c_str(), ".tmp", ".bak"))
		blog(LOG_WARNING, "[filmanh] Finale: Prognosen nicht gespeichert");
	obs_data_release(d);
}

std::optional<Record> record_of(int64_t job, int64_t started_ms)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (!loaded)
		load_locked();
	const auto it = records.find(job);
	return it == records.end() || !same_start(it->second.start_ms, started_ms) ? std::nullopt
										   : std::optional<Record>(it->second);
}

// "7:39" (h) or "45" (min)
std::pair<std::string, std::string> clock_value(int minutes)
{
	char buf[32];
	if (minutes >= 60) {
		snprintf(buf, sizeof(buf), "%d:%02d", minutes / 60, minutes % 60);
		return {buf, "h"};
	}
	return {std::to_string(std::max(1, minutes)), "min"};
}

std::string off_text(int minutes)
{
	if (minutes < 1)
		return T("Finale.Exact");
	return fill(T("Finale.Off"), {{"t", duration_text(minutes)}});
}

struct Value {
	std::string value, unit, label;
	long long count = -1; // counts up to this on the page; -1 = text appears as it is
};

std::string values_json(const std::vector<Value> &values)
{
	std::string out = "[";
	for (size_t i = 0; i < values.size(); i++) {
		Json j;
		j.str("wert", values[i].value).str("einheit", values[i].unit).str("text", values[i].label);
		if (values[i].count >= 0)
			j.num("zahl", values[i].count);
		out += (i ? "," : "") + j.done();
	}
	return out + "]";
}

struct Color {
	std::string color;
	double grams = 0;
};

struct Forecast {
	std::string who;
	int off_min = 0;
};

std::string card_json(const std::string &name, const std::string &printer, const std::vector<Value> &values,
		      const std::vector<Color> &colors, double total_g, std::optional<double> waste,
		      const std::vector<Forecast> &forecast, const std::optional<Winner> &winner, const std::string &accent,
		      const std::string &deep, int duration_ms)
{
	Json f;
	f.str("titel", T("Finale.Title")).str("name", name).str("drucker", printer);
	f.raw("werte", values_json(values));
	if (total_g > 0 && !colors.empty()) {
		std::string list = "[";
		for (size_t i = 0; i < colors.size(); i++) {
			Json c;
			c.str("farbe", colors[i].color).str("gramm", format_grams(colors[i].grams));
			c.num("promille", std::lround(1000.0 * colors[i].grams / total_g));
			list += (i ? "," : "") + c.done();
		}
		f.raw("farben", list + "]");
	}
	if (waste && *waste > 0 && total_g > 0) {
		Json w;
		const int pct = int(std::lround(*waste * 100));
		w.str("text", fill(T("Finale.Waste"), {{"g", format_grams(*waste * total_g)},
						       {"p", std::to_string(std::max(1, pct))}}));
		w.num("promille", std::lround(*waste * 1000));
		f.raw("spuelen", w.done());
	}
	if (forecast.size() >= 1) {
		int worst = 1;
		for (const auto &x : forecast)
			worst = std::max(worst, x.off_min);
		std::string list = "[";
		for (size_t i = 0; i < forecast.size(); i++) {
			Json c;
			c.str("wer", forecast[i].who).str("text", off_text(forecast[i].off_min));
			// Bar length: error relative to the worst one (at least a sliver, so 0 is visible)
			c.num("promille", std::max<long long>(25, std::lround(1000.0 * forecast[i].off_min / worst)));
			bool best = forecast.size() > 1;
			for (const auto &o : forecast)
				best = best && forecast[i].off_min <= o.off_min;
			if (best)
				c.raw("bester", "true");
			list += (i ? "," : "") + c.done();
		}
		f.str("prognoseTitel", T("Finale.Forecast"));
		f.raw("prognose", list + "]");
	}
	if (winner) {
		Json w;
		w.str("titel", T("Finale.TipTitle"));
		w.str("text", fill(T("Finale.TipLine"), {{"name", winner->name},
							  {"zeit", winner->guess},
							  {"t", winner->off_min < 1 ? std::string(T("Finale.Exact"))
										   : fill(T("Finale.Off"), {{"t", duration_text(winner->off_min)}})}}));
		f.raw("tipp", w.done());
	}
	Json o;
	o.str("art", "finale").num("dauerMs", duration_ms);
	o.str("akzent", accent).str("akzentTief", deep);
	o.raw("finale", f.done());
	return o.done();
}

} // namespace

bool enabled()
{
	obs_data_t *s = settings::effective(settings::kScenes);
	const bool on = obs_data_get_bool(s, "fx_finale");
	obs_data_release(s);
	return on;
}

void observe(const filmanh::Snapshot &snap)
{
	for (const auto &p : snap.printers) {
		if (!p.connected || p.state != "RUNNING" || !p.layer || *p.layer < 2)
			continue;
		const filmanh::PrintInfo *pr = p.current_print();
		if (!pr || pr->job_id <= 0)
			continue;
		std::lock_guard<std::mutex> lock(mutex);
		if (!loaded)
			load_locked();
		if (const auto it = records.find(pr->job_id);
		    it != records.end() && same_start(it->second.start_ms, pr->started_ms))
			continue;
		Record r;
		r.at_ms = snap.received_ms;
		r.start_ms = pr->started_ms;
		const bool early = p.percent && *p.percent <= kLatestPercent;
		if (early && p.remaining_min_corrected)
			r.end_ms = snap.received_ms + int64_t(*p.remaining_min_corrected) * 60000;
		else if (early)
			continue; // FilMaNH without its own prediction yet: try again with the next update
		records[pr->job_id] = r;
		while (records.size() > kMaxRecords) {
			auto oldest = records.begin();
			for (auto it = records.begin(); it != records.end(); ++it)
				if (it->second.at_ms < oldest->second.at_ms)
					oldest = it;
			records.erase(oldest);
		}
		save_locked();
		if (r.end_ms)
			blog(LOG_INFO, "[filmanh] Finale: Prognose von FilMaNH gemerkt (Druck %lld)", (long long)pr->job_id);
	}
}

std::optional<double> waste_share(int64_t job_id)
{
	try {
		const std::string layers = filmanh::job_file_path(job_id, "schichten.json");
		if (layers.empty())
			return std::nullopt;
		const filmanh::LayerTable t = filmanh::read_layer_table(layers.substr(0, layers.rfind('/')));
		double flush = 0, model = 0;
		for (float v : t.flush_mm)
			flush += v;
		for (float v : t.model_mm)
			model += v;
		if (flush + model <= 0)
			return std::nullopt;
		// Prime tower: its share of the path length (the tower is part of the model extrusion)
		double tower = 0;
		const std::string path = filmanh::job_file_path(job_id, "3d.bin");
		if (FILE *fp = path.empty() ? nullptr : std::fopen(path.c_str(), "rb")) {
			std::fseek(fp, 0, SEEK_END);
			const long size = std::ftell(fp);
			std::fseek(fp, 0, SEEK_SET);
			if (size > 0 && uint64_t(size) <= kMaxToolpathBytes) {
				std::vector<uint8_t> bytes(static_cast<size_t>(size));
				const size_t got = std::fread(bytes.data(), 1, bytes.size(), fp);
				filmanh::Toolpath tp;
				if (filmanh::parse_toolpath(bytes.data(), got, tp)) {
					double all = 0, in_tower = 0;
					float s[6];
					for (size_t i = 0; i < tp.segments; i++) {
						tp.segment(i, s);
						const double l = std::hypot(s[3] - s[0], s[4] - s[1]);
						all += l;
						if (tp.kind[i] == filmanh::path_kind::TOWER)
							in_tower += l;
					}
					if (all > 0)
						tower = in_tower / all;
				}
			}
			std::fclose(fp);
		}
		return std::clamp((flush + tower * model) / (flush + model), 0.0, 1.0);
	} catch (...) {
		return std::nullopt;
	}
}

std::string card(const filmanh::Snapshot &snap, const filmanh::Printer &p, int64_t finished_ms,
		 std::optional<double> waste, const std::optional<Winner> &winner, const std::string &accent,
		 const std::string &deep, int duration_ms)
{
	const filmanh::PrintInfo *pr = p.print ? &*p.print : nullptr;
	std::vector<Value> values;
	int64_t start = pr ? pr->started_ms : 0;
	int64_t end = pr && pr->ended_ms ? pr->ended_ms : finished_ms;
	if (start > 0 && end > start) {
		const int minutes = int((end - start + 30000) / 60000);
		auto [v, unit] = clock_value(minutes);
		values.push_back({v, unit, T("Finale.Duration")});
	}
	if (p.total_layers && *p.total_layers > 0)
		values.push_back({std::to_string(*p.total_layers), "", T("Finale.Layers"), *p.total_layers});

	std::vector<Color> colors;
	double total_g = 0;
	if (pr)
		for (const auto &f : pr->filaments) {
			const double g = f.printed_g > 0 ? f.printed_g : f.planned_g;
			if (g <= 0.05)
				continue;
			total_g += g;
			colors.push_back({f.color.size() == 7 ? f.color : std::string("#A0A0A0"), g});
		}
	std::sort(colors.begin(), colors.end(), [](const Color &a, const Color &b) { return a.grams > b.grams; });
	if (total_g > 0) {
		const long long g = std::llround(total_g);
		values.push_back({std::to_string(g), "g", T("Finale.Filament"), g});
	}
	PrintFacts facts;
	const JobInfo no_job;
	describe_material(snap, p, no_job, facts);
	const std::string &cost = !facts.total_cost.empty() ? facts.total_cost : facts.cost;
	if (!cost.empty())
		values.push_back({cost, "", T(facts.total_cost.empty() ? "Finale.Material" : "Finale.Cost")});

	std::vector<Forecast> forecast;
	if (pr && start > 0 && end > start) {
		if (const auto r = record_of(pr->job_id, pr->started_ms); r && r->end_ms > 0)
			forecast.push_back({"FilMaNH", int(std::llabs(end - r->end_ms) / 60000)});
		if (pr->prediction_s > 0)
			forecast.push_back({T("Finale.Slicer"), int(std::llabs((end - start) / 1000 - pr->prediction_s) / 60)});
	}
	const std::string name = pr && !pr->name.empty() ? pr->name : p.job;
	return card_json(name, p.name.empty() ? p.model : p.name, values, colors, total_g, waste, forecast, winner, accent,
			 deep, duration_ms);
}

std::string sample_card(const std::string &accent, const std::string &deep, int duration_ms)
{
	const std::vector<Value> values = {{"4:12", "h", T("Finale.Duration")},
					   {"240", "", T("Finale.Layers"), 240},
					   {"86", "g", T("Finale.Filament"), 86},
					   {format_money(214, "EUR"), "", T("Finale.Cost")}};
	const std::vector<Color> colors = {{"#FF6A13", 52}, {"#2F5BE0", 24}, {"#F2F2EE", 10}};
	const std::vector<Forecast> forecast = {{"FilMaNH", 2}, {T("Finale.Slicer"), 27}};
	return card_json(T("Events.Sample.Job"), "Bambu Lab", values, colors, 86, 0.1, forecast,
			 Winner{"Clara", "21:35", 1}, accent, deep, duration_ms);
}

void preview()
{
	previews++;
}

int preview_count()
{
	return previews.load();
}

} // namespace filmanh_obs::finale
