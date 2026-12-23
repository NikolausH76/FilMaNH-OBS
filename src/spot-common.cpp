#include "spot-common.h"
#include "stream-state.h"

#include <obs-frontend-api.h>

#include "source-common.h"
#include "werbung-format.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace filmanh_obs::spot {

namespace {
constexpr const char *kBrowserId = "browser_source";
constexpr double kPageLoadSeconds = 3.0; // the page is still loading this long after creation or resize
} // namespace

std::string trim(const std::string &s)
{
	const char *ws = " \t\r\n";
	const auto a = s.find_first_not_of(ws);
	if (a == std::string::npos)
		return {};
	return s.substr(a, s.find_last_not_of(ws) - a + 1);
}

bool printing_state(const std::string &s)
{
	return s == "RUNNING" || s == "PAUSE" || s == "PREPARE";
}

bool live_output()
{
	// Test override: see stream-state.h
	return streaming_active() || obs_frontend_recording_active();
}

std::string quote(const std::string &s)
{
	std::string out = "\"";
	const auto *b = reinterpret_cast<const unsigned char *>(s.data());
	const size_t n = s.size();
	for (size_t i = 0; i < n;) {
		const unsigned char c = b[i];
		if (c < 0x80) {
			if (c == '"' || c == '\\') {
				out += '\\';
				out += char(c);
			} else if (c < 0x20) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			} else {
				out += char(c);
			}
			i++;
			continue;
		}
		size_t len = c >= 0xF0 && c <= 0xF4 ? 4 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xC2 && c <= 0xDF ? 2 : 0;
		bool ok = len > 0 && i + len <= n;
		for (size_t k = 1; ok && k < len; k++)
			ok = (b[i + k] & 0xC0) == 0x80;
		if (ok && len == 3) // no surrogate halves, no overlong forms
			ok = !(c == 0xE0 && b[i + 1] < 0xA0) && !(c == 0xED && b[i + 1] >= 0xA0);
		if (ok && len == 4)
			ok = !(c == 0xF0 && b[i + 1] < 0x90) && !(c == 0xF4 && b[i + 1] >= 0x90);
		if (!ok) {
			out += "\\ufffd";
			i++;
			continue;
		}
		out.append(s, i, len);
		i += len;
	}
	return out + "\"";
}

Json &Json::list(const char *key, const std::vector<std::string> &values)
{
	std::string json = "[";
	for (size_t i = 0; i < values.size(); i++)
		json += (i ? "," : "") + quote(values[i]);
	return raw(key, json + "]");
}

Json &Json::raw(const char *key, const std::string &json)
{
	s_ += s_.size() > 1 ? "," : "";
	s_ += quote(key) + ":" + json;
	return *this;
}

std::string hex(uint32_t rgb)
{
	char buf[8];
	snprintf(buf, sizeof(buf), "#%06X", rgb & 0xFFFFFF);
	return buf;
}

uint32_t deeper(uint32_t rgb)
{
	const double r = ((rgb >> 16) & 255) / 255.0, g = ((rgb >> 8) & 255) / 255.0, b = (rgb & 255) / 255.0;
	const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
	double l = (mx + mn) / 2, s = 0, h = 0;
	if (d > 1e-9) {
		s = d / (1 - std::fabs(2 * l - 1));
		if (mx == r)
			h = std::fmod((g - b) / d, 6.0);
		else if (mx == g)
			h = (b - r) / d + 2;
		else
			h = (r - g) / d + 4;
		h *= 60;
		if (h < 0)
			h += 360;
	}
	l *= 0.68;
	s = std::min(1.0, s * 0.7);
	const double c = (1 - std::fabs(2 * l - 1)) * s, x = c * (1 - std::fabs(std::fmod(h / 60, 2.0) - 1)),
		     m = l - c / 2;
	double rr = 0, gg = 0, bb = 0;
	switch (int(h / 60) % 6) {
	case 0: rr = c, gg = x; break;
	case 1: rr = x, gg = c; break;
	case 2: gg = c, bb = x; break;
	case 3: gg = x, bb = c; break;
	case 4: rr = x, bb = c; break;
	default: rr = c, bb = x; break;
	}
	auto ch = [m](double v) { return uint32_t(std::clamp(std::lround((v + m) * 255), 0L, 255L)); };
	return (ch(rr) << 16) | (ch(gg) << 8) | ch(bb);
}

uint32_t rgb_from_obs(long long abgr)
{
	const auto v = static_cast<uint32_t>(abgr);
	return ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF);
}

std::string duration_text(std::optional<int> minutes)
{
	if (!minutes || *minutes < 0)
		return {};
	const int total = std::max(1, *minutes), h = total / 60, m = total % 60;
	if (h > 0)
		return fill(T("Ads.Duration.HoursMinutes"), {{"h", std::to_string(h)}, {"m", std::to_string(m)}});
	return fill(T("Ads.Duration.Minutes"), {{"m", std::to_string(m)}});
}

std::string percent_text(std::optional<int> p)
{
	return p ? fill(T("Ads.PercentFormat"), {{"n", std::to_string(std::clamp(*p, 0, 100))}}) : std::string();
}

std::string temperature_text(std::optional<double> c)
{
	if (!c || !std::isfinite(*c))
		return {};
	return std::to_string(std::lround(*c)) + " \xC2\xB0" "C";
}

std::vector<std::string> fill_facts_parts(const std::string &tpl, const PrintFacts &f)
{
	const std::string layer = f.layer ? std::to_string(*f.layer) : "";
	const std::string layers = f.total_layers ? std::to_string(*f.total_layers) : "";
	const std::string time = f.preparing ? "" : duration_text(f.remaining_min);
	const std::string percent = f.preparing ? "" : percent_text(f.percent);
	const std::map<std::string, std::string> values = {
		{"auftrag", f.job},       {"job", f.job},
		{"drucker", f.printer},   {"printer", f.printer},
		{"prozent", percent},     {"percent", percent},
		{"schicht", layer},       {"layer", layer},
		{"schichten", layers},    {"layers", layers},
		{"restzeit", time},       {"time", time},
		{"material", f.material}, {"farbname", f.color_name},
		{"color", f.color_name},  {"slot", f.slot},
		{"rest", f.remaining},    {"remaining", f.remaining},
		{"gramm", f.grams},       {"grams", f.grams},
		{"kosten", f.cost},       {"cost", f.cost},
		{"gesamtkosten", f.total_cost}, {"total_cost", f.total_cost},
		{"duese", f.nozzle},      {"nozzle", f.nozzle},
		{"bett", f.bed},          {"bed", f.bed}};
	std::map<std::string, std::string> all = values;
	for (const auto &[k, v] : f.extra)
		all[k] = v;
	static const std::string dot = "\xC2\xB7";
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= tpl.size()) {
		size_t end = tpl.find(dot, start);
		if (end == std::string::npos)
			end = tpl.size();
		const std::string part = tpl.substr(start, end - start);
		start = end + dot.size();
		std::string done;
		int placeholders = 0, filled = 0;
		for (size_t i = 0; i < part.size();) {
			if (part[i] == '{') {
				const size_t close = part.find('}', i);
				if (close != std::string::npos) {
					const auto it = all.find(part.substr(i + 1, close - i - 1));
					if (it != all.end()) {
						placeholders++;
						filled += it->second.empty() ? 0 : 1;
						done += it->second;
						i = close + 1;
						continue;
					}
				}
			}
			done += part[i++];
		}
		// Drop the section only if all its values are missing; otherwise keep it and collapse double spaces
		if (placeholders > 0 && filled == 0)
			continue;
		std::string tight;
		for (char c : done)
			if (c != ' ' || (!tight.empty() && tight.back() != ' '))
				tight += c;
		tight = trim(tight);
		if (tight.empty())
			continue;
		out.push_back(std::move(tight));
	}
	return out;
}

std::string fill_facts(const std::string &tpl, const PrintFacts &f)
{
	std::string out;
	for (const auto &part : fill_facts_parts(tpl, f))
		out += (out.empty() ? "" : " \xC2\xB7 ") + part;
	return out;
}

JobInfo lookup_job(filmanh::JobQuery query, filmanh::CancelFlag cancel)
{
	// No exception may reach the graphics thread
	try {
		filmanh::CancelScope scope(cancel);
		JobInfo out;
		const auto file = filmanh::find_job_file(query);
		if (!file)
			return out;
		out.found = true;
		out.dir = file->dir;
		out.filaments = filmanh::slice_filaments(file->dir);
		return out;
	} catch (...) {
		return {};
	}
}

JobInfo lookup_job_layers(filmanh::JobQuery query, filmanh::CancelFlag cancel)
{
	try {
		JobInfo out = lookup_job(query, cancel);
		if (out.found)
			out.layers = filmanh::read_layer_table(out.dir);
		return out;
	} catch (...) {
		return {};
	}
}

namespace {

// External holder or input: 254/255, on nozzle-rack printers (H3C/P3C) also 247–253, one per nozzle
bool external_id(int ams_id)
{
	return ams_id >= 247 && ams_id <= 255;
}

// Tool changer (Snapmaker U1, Klipper): every slot is a head
bool head_kind(const std::string &k)
{
	return k == "u1" || k == "heads";
}

// Nozzle rack (Bambu H3C/P3C): AMS 3H/3P or external inputs below 254
bool rack_printer(const filmanh::Printer &p)
{
	for (const auto &u : p.units)
		if (u.kind == "ams_3h" || u.kind == "ams_3p" || (u.kind == "external" && u.ams_id >= 247 && u.ams_id < 254))
			return true;
	return p.model.find("H3C") != std::string::npos || p.model.find("P3C") != std::string::npos;
}

} // namespace

// Name as in FilMaNH: AMS, AMS lite, AMS HT, heads, MMU, AFC, QIDI Box, CFS, ACE, Canvas, IFS
std::string unit_name(const std::string &kind, int id, bool numbered)
{
	const std::string n = std::to_string(id + 1);
	if (head_kind(kind))
		return T("Unit.Heads");
	if (kind == "mmu")
		return "MMU";
	if (kind == "afc")
		return "AFC";
	if (kind == "qidi_box")
		return "QIDI Box " + n;
	if (kind == "cfs")
		return "CFS " + n;
	if (kind == "ace")
		return "ACE " + n;
	if (kind == "canvas")
		return id ? "Canvas " + n : "Canvas";
	if (kind == "ifs")
		return "IFS";
	if (kind == "ams_ht" || id >= 128)
		return "AMS HT " + std::to_string(id >= 128 ? id - 127 : id + 1);
	if (kind == "ams_3h")
		return "AMS 3H";
	if (kind == "ams_3p")
		return "AMS 3P";
	if (kind == "ams_lite")
		return "AMS lite";
	return numbered ? "AMS " + n : "AMS";
}

bool external_unit(const filmanh::Unit &u)
{
	return u.kind == "external" || external_id(u.ams_id);
}

// Label as shown in FilMaNH: "AMS 1 · Slot 3", "AMS HT 1", "Kopf 2" (tool changer), "CFS 1 · B", "Extern",
// on dual-nozzle printers "Extern links" (254) / "Extern rechts" (255), on nozzle racks "Extern 1" … "Extern 9"
std::string slot_label(const filmanh::Printer &p, const filmanh::Slot &slot)
{
	for (const auto &u : p.units)
		for (const auto &s : u.slots)
			if (&s == &slot) {
				const std::string n = std::to_string(slot.slot_id + 1);
				if (external_unit(u)) {
					if (rack_printer(p))
						return fill(T("Spot.Slot.ExternalNumber"), {{"n", std::to_string(256 - u.ams_id)}});
					if (p.two_nozzles)
						return T(u.ams_id == 254 ? "Spot.Slot.ExternalLeft" : "Spot.Slot.ExternalRight");
					return T("Spot.Slot.External");
				}
				if (u.ams_id >= 128)
					return "AMS HT " + std::to_string(u.ams_id - 127);
				if (head_kind(u.kind))
					return fill(T("Spot.Slot.Head"), {{"n", n}});
				if (u.kind == "cfs" && slot.slot_id >= 0 && slot.slot_id < 26)
					return "CFS " + std::to_string(u.ams_id + 1) + " \xC2\xB7 " + std::string(1, char('A' + slot.slot_id));
				return fill(T("Spot.Slot.Unit"), {{"unit", unit_name(u.kind, u.ams_id, true)}, {"slot", n}});
			}
	return {};
}

PrintFacts basic_facts(const filmanh::Snapshot &snap, const filmanh::Printer &p, const PrintFacts *old)
{
	PrintFacts f;
	f.printer = p.name.empty() ? p.model : p.name;
	f.job = p.job.empty() && old ? old->job : p.job; // briefly without a name: keep the last one
	f.percent = p.percent;
	f.layer = p.layer;
	f.total_layers = p.total_layers;
	f.remaining_min = p.remaining_min;
	f.preparing = p.state == "PREPARE";
	f.nozzle = temperature_text(p.nozzle_temp_c);
	f.bed = temperature_text(p.bed_temp_c);
	if (const filmanh::Slot *slot = p.printing_slot()) {
		f.slot = slot_label(p, *slot);
		if (const filmanh::Spool *sp = snap.slot_spool(*slot)) {
			f.color_name = sp->color_name;
			f.remaining = format_grams(std::max(0.0, sp->remaining_g));
			f.material = sp->material;
		} else {
			f.material = slot->material;
		}
	}
	return f;
}

void describe_material(const filmanh::Snapshot &snap, const filmanh::Printer &p, const JobInfo &job, PrintFacts &f)
{
	// FilMaNH 1.2.7+: exact usage and material cost, also for multicolor prints
	if (const filmanh::PrintInfo *pr = p.current_print(); pr && pr->analyzed && !pr->filaments.empty()) {
		double grams = 0;
		std::vector<std::string> names;
		for (const auto &pf : pr->filaments) {
			if (pf.planned_g <= 0)
				continue;
			// Planned amount while printing, afterwards the printed amount (end card)
			grams += pr->running() ? pf.planned_g : pf.printed_g;
			if (!pf.material.empty() && std::find(names.begin(), names.end(), pf.material) == names.end())
				names.push_back(pf.material);
		}
		f.grams = format_grams(grams);
		// Facts carried over (end card) must not keep an older amount
		f.cost.clear();
		f.total_cost.clear();
		if (!names.empty()) {
			f.material.clear();
			for (size_t i = 0; i < names.size() && i < 3; i++)
				f.material += (i ? "/" : "") + names[i];
		}
		if (pr->material && !pr->material_incomplete) {
			const auto &a = *pr->material;
			if (const int64_t v = snap.show_gross ? a.total_gross : a.total_net; v > 0) {
				f.cost = format_money(v, a.currency);
				// Total only with the material complete and everything in one currency
				int64_t total = 0;
				bool one_currency = true;
				for (const auto *x : {&pr->material, &pr->energy, &pr->machine})
					if (*x) {
						one_currency = one_currency && (*x)->currency == a.currency;
						total += snap.show_gross ? (*x)->total_gross : (*x)->total_net;
					}
				if (one_currency)
					f.total_cost = format_money(total, a.currency);
			}
		}
		f.booked = pr->booked;
		return;
	}
	const filmanh::Slot *slot = p.printing_slot();
	const filmanh::Spool *spool = slot ? snap.slot_spool(*slot) : nullptr;
	std::vector<const filmanh::SliceFilament *> used;
	double grams = 0;
	for (const auto &fil : job.filaments)
		if (fil.used_g > 0) {
			used.push_back(&fil);
			grams += fil.used_g;
		}
	f.grams = format_grams(grams);

	if (used.size() > 1) {
		// Multiple filaments: list all materials; cost needs the slot mapping, which only FilMaNH knows
		std::vector<std::string> names;
		for (const auto *fil : used)
			if (!fil->material.empty() && std::find(names.begin(), names.end(), fil->material) == names.end())
				names.push_back(fil->material);
		f.material.clear();
		for (size_t i = 0; i < names.size() && i < 3; i++)
			f.material += (i ? "/" : "") + names[i];
		return;
	}
	if (spool && !spool->material.empty())
		f.material = spool->material;
	else if (used.size() == 1 && !used[0]->material.empty())
		f.material = used[0]->material;
	else if (slot)
		f.material = slot->material;

	// Single color: price per gram of the active spool × planned usage (used_g includes purging). Price per gram is
	// price / nominal weight, not / initial weight (smaller for spools added partly used), as in FilMaNH.
	const double basis_g = spool ? (spool->nominal_g > 0 ? spool->nominal_g : spool->initial_g) : 0;
	if (used.size() == 1 && spool && basis_g > 0) {
		const auto price = snap.show_gross ? (spool->price_gross_minor ? spool->price_gross_minor
									     : spool->price_net_minor)
						   : (spool->price_net_minor ? spool->price_net_minor
									     : spool->price_gross_minor);
		if (price && *price > 0) {
			const double cost = double(*price) * grams / basis_g;
			if (std::isfinite(cost) && cost < 1e9)
				f.cost = format_money(std::max<int64_t>(1, std::llround(cost)), spool->currency);
		}
	}
}

namespace {

void canvas_size(uint32_t &w, uint32_t &h, int &fps)
{
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height) {
		w = ovi.base_width;
		h = ovi.base_height;
		fps = ovi.fps_den ? int(std::lround(double(ovi.fps_num) / ovi.fps_den)) : 30;
	} else {
		w = 1920;
		h = 1080;
		fps = 30;
	}
	fps = std::clamp(fps, 1, 60);
}

} // namespace

void Browser::create(obs_source_t *parent, const char *name, const char *page, uint32_t width, uint32_t height)
{
	parent_ = parent;
	fixed_width_ = width;
	fixed_height_ = height;
	if (!obs_source_get_display_name(kBrowserId)) {
		blog(LOG_WARNING, "[filmanh] %s: Browserquelle von OBS (obs-browser) fehlt", name);
		missing_ = Missing::Browser;
		return;
	}
	char *file = obs_module_file(page);
	if (!file) {
		blog(LOG_WARNING, "[filmanh] %s: %s fehlt im Plugin", name, page);
		missing_ = Missing::Page;
		return;
	}
	canvas_size(width_, height_, fps_);
	if (fixed_width_ && fixed_height_) {
		width_ = fixed_width_;
		height_ = fixed_height_;
	}
	obs_data_t *bs = obs_data_create();
	obs_data_set_bool(bs, "is_local_file", true);
	obs_data_set_string(bs, "local_file", file);
	obs_data_set_int(bs, "width", width_);
	obs_data_set_int(bs, "height", height_);
	// Match the OBS frame rate so animations stay smooth
	obs_data_set_bool(bs, "fps_custom", true);
	obs_data_set_int(bs, "fps", fps_);
	obs_data_set_bool(bs, "shutdown", false);
	obs_data_set_bool(bs, "restart_when_active", false);
	obs_data_set_bool(bs, "reroute_audio", false);
	obs_data_set_int(bs, "webpage_control_level", 0); // the page must not control OBS
	obs_data_set_string(bs, "css", "body { background-color: rgba(0, 0, 0, 0); margin: 0; overflow: hidden; }");
	bfree(file);
	const std::string browser_name = std::string(name) + " (Browser)";
	source_ = obs_source_create_private(kBrowserId, browser_name.c_str(), bs);
	obs_data_release(bs);
	page_wait_ = kPageLoadSeconds;
	if (source_) {
		obs_source_add_active_child(parent_, source_);
	} else {
		blog(LOG_WARNING, "[filmanh] %s: Browserquelle ließ sich nicht anlegen", name);
		missing_ = Missing::Browser;
	}
}

void Browser::destroy()
{
	if (source_) {
		obs_source_remove_active_child(parent_, source_);
		obs_source_release(source_);
		source_ = nullptr;
	}
}

bool Browser::tick(float seconds)
{
	page_wait_ = std::max(0.0, page_wait_ - seconds);
	size_timer_ += seconds;
	if (!source_ || size_timer_ < 2.0)
		return false;
	size_timer_ = 0;
	uint32_t w, h;
	int fps;
	canvas_size(w, h, fps);
	if (fixed_width_ && fixed_height_) {
		w = fixed_width_;
		h = fixed_height_;
	}
	if (w == width_ && h == height_ && fps == fps_)
		return false;
	// OBS canvas size or frame rate changed. obs_source_update is deferred for video sources (applied in the
	// browser source's next tick), so it may be called from the graphics thread; the page reloads afterwards.
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "width", w);
	obs_data_set_int(s, "height", h);
	obs_data_set_int(s, "fps", fps);
	obs_source_update(source_, s);
	obs_data_release(s);
	width_ = w;
	height_ = h;
	fps_ = fps;
	page_wait_ = kPageLoadSeconds;
	return true;
}

void Browser::set_size(uint32_t width, uint32_t height)
{
	fixed_width_ = width;
	fixed_height_ = height;
	size_timer_ = 2.0; // apply in the next tick
}

void Browser::send(const char *event, const std::string &json)
{
	if (test_mode())
		blog(LOG_INFO, "[filmanh] TEST %s: %s", event, json.c_str());
	if (!source_)
		return;
	proc_handler_t *ph = obs_source_get_proc_handler(source_);
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "eventName", event);
	calldata_set_string(&cd, "jsonString", json.c_str());
	proc_handler_call(ph, "javascript_event", &cd);
	calldata_free(&cd);
}

void Browser::render() const
{
	if (source_)
		obs_source_video_render(source_);
}

void Browser::enumerate(obs_source_enum_proc_t cb, void *param) const
{
	if (source_)
		cb(parent_, source_, param);
}

uint32_t Browser::width() const
{
	return source_ ? obs_source_get_width(source_) : 0;
}

uint32_t Browser::height() const
{
	return source_ ? obs_source_get_height(source_) : 0;
}

} // namespace filmanh_obs::spot
