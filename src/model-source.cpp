// "FilMaNH 3D-Modell" source: the current print's toolpaths as a rotating 3D model that grows layer by layer.
// Uses the newest matching 3d.bin since the observed print start (job-files.h); it stays until the next print starts.

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

#include "filmanh-client.h"
#include "job-files.h"
#include "model-source.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"
#include "toolpath.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace filmanh_obs;
using filmanh::Client;

constexpr const char *kSourceId = "filmanh_model_3d";
constexpr float kFovDeg = 34.0f;
constexpr float kScanSeconds = 5.0f;
constexpr int64_t kStaleMs = 60 * 1000;
constexpr float kPi = 3.14159265358979f;
constexpr int64_t kStartMarginMs = 2 * 60 * 1000;          // margin before the observed print start
constexpr int64_t kUnknownStartMs = 7LL * 24 * 3600 * 1000; // print start not observed: search this far back
constexpr uint64_t kMaxFileBytes = 256ull << 20;            // generous cap; FilMaNH files stay around 21 MB
constexpr uint32_t kMaxSmoothPixels = 4096 * 4096;          // 2x supersampling only up to this size

using CancelFlag = std::shared_ptr<std::atomic<bool>>;

bool printing_state(const std::string &s)
{
	return s == "RUNNING" || s == "PAUSE" || s == "PREPARE";
}

struct RGB {
	float r = 0.63f, g = 0.63f, b = 0.63f;
};

std::optional<RGB> parse_hex(const std::string &s)
{
	if (s.size() < 7 || s[0] != '#')
		return std::nullopt;
	// Keep the substring in a variable: end points into its buffer
	const std::string digits = s.substr(1, 6);
	char *end = nullptr;
	const unsigned long v = strtoul(digits.c_str(), &end, 16);
	if (!end || *end)
		return std::nullopt;
	return RGB{((v >> 16) & 0xFF) / 255.0f, ((v >> 8) & 0xFF) / 255.0f, (v & 0xFF) / 255.0f};
}

// Brighten very dark and slightly darken very bright filaments so they stay visible on the dark background
RGB visible_color(RGB c)
{
	constexpr float floor = 0.42f;
	const float lum = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
	if (lum < floor - 0.08f) {
		c.r = std::min(1.0f, c.r + floor - lum);
		c.g = std::min(1.0f, c.g + floor - lum);
		c.b = std::min(1.0f, c.b + floor - lum);
	}
	if (lum > 0.82f) {
		c.r *= 0.92f;
		c.g *= 0.92f;
		c.b *= 0.92f;
	}
	return c;
}

uint32_t pack(float r, float g, float b)
{
	auto byte = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
	return byte(r) | byte(g) << 8 | byte(b) << 16 | 0xFF000000u;
}

struct Geometry {
	gs_vb_data *lines = nullptr; // owned here until uploaded
	gs_vb_data *grid = nullptr;
	uint32_t vertices = 0;
	uint32_t grid_vertices = 0;
	std::vector<uint32_t> layer_end; // vertex count up to and including layer i
	float radius = 1;
	float target_z = 0;
	float half_x = 1, half_y = 1, z_min = 0, z_max = 1; // bounding box of the model (without the plate)
	std::vector<float> outline;                         // sampled points (x, y, z) for fitting

	Geometry() = default;
	Geometry(const Geometry &) = delete;
	Geometry &operator=(const Geometry &) = delete;
	~Geometry()
	{
		if (lines)
			gs_vbdata_destroy(lines);
		if (grid)
			gs_vbdata_destroy(grid);
	}
};

std::unique_ptr<Geometry> build_geometry(const filmanh::Toolpath &t, const std::vector<RGB> &colors, bool tower,
					 const std::atomic<bool> &cancel)
{
	const size_t n = t.segments;
	auto included = [&](size_t i) { return tower || t.kind[i] != filmanh::path_kind::TOWER; };

	float mn[3] = {1e9f, 1e9f, 1e9f}, mx[3] = {-1e9f, -1e9f, -1e9f};
	size_t count = 0;
	float s[6];
	for (size_t i = 0; i < n; i++) {
		if (!included(i))
			continue;
		t.segment(i, s);
		for (int e = 0; e < 2; e++)
			for (int a = 0; a < 3; a++) {
				mn[a] = std::min(mn[a], s[e * 3 + a]);
				mx[a] = std::max(mx[a], s[e * 3 + a]);
			}
		count++;
	}
	if (!count || cancel)
		return nullptr;

	auto g = std::make_unique<Geometry>();
	const float cx = (mn[0] + mx[0]) / 2, cy = (mn[1] + mx[1]) / 2;
	const float z_top = std::max(1.0f, mx[2]);
	const float kind_factor[4] = {1.0f, 0.8f, 0.9f, 0.85f};
	const RGB grey;

	const size_t capacity = count * 2;
	g->lines = gs_vbdata_create();
	g->lines->num = capacity;
	g->lines->points = static_cast<vec3 *>(bmalloc(sizeof(vec3) * capacity));
	g->lines->colors = static_cast<uint32_t *>(bmalloc(sizeof(uint32_t) * capacity));
	g->layer_end.assign(t.layers, 0);

	size_t v = 0;
	for (uint32_t layer = 0; layer < t.layers; layer++) {
		if ((layer & 63) == 0 && cancel)
			return nullptr;
		const size_t from = layer == 0 ? 0 : t.layer_starts[layer];
		const size_t to = layer + 1 < t.layers ? std::max<size_t>(from, t.layer_starts[layer + 1]) : n;
		for (size_t i = from; i < to && i < n; i++) {
			if (!included(i))
				continue;
			if (v + 2 > capacity) // only with a corrupt file (parse_toolpath already checks)
				return nullptr;
			t.segment(i, s);
			const float ax = s[0] - cx, ay = s[1] - cy, az = s[2];
			const float bx = s[3] - cx, by = s[4] - cy, bz = s[5];
			// Shade by path direction, kind (inner walls darker) and height
			const float dx = bx - ax, dy = by - ay, l = std::hypot(dx, dy);
			const float dir = l > 0 ? std::fabs(dx / l * 0.6f + dy / l * 0.8f) : 1.0f;
			const float k = t.kind[i] < 4 ? kind_factor[t.kind[i]] : 1.0f;
			const float shade = (0.74f + 0.26f * dir) * k * (0.94f + 0.06f * std::min(1.0f, az / z_top));
			const RGB &c = t.filament[i] < colors.size() ? colors[t.filament[i]] : grey;
			const uint32_t col = pack(c.r * shade, c.g * shade, c.b * shade);
			vec3_set(&g->lines->points[v], ax, ay, az);
			vec3_set(&g->lines->points[v + 1], bx, by, bz);
			g->lines->colors[v] = col;
			g->lines->colors[v + 1] = col;
			v += 2;
		}
		g->layer_end[layer] = static_cast<uint32_t>(v);
	}
	g->vertices = static_cast<uint32_t>(v);
	// Sample for fitting the model (thumbnail): about 6000 points plus the extremes per axis, so a thin spike
	// cannot fall between samples and get clipped
	const size_t every = std::max<size_t>(1, v / 6000);
	size_t extreme[6] = {};
	for (size_t i = 0; i < v; i++) {
		const vec3 &pt = g->lines->points[i];
		for (int a = 0; a < 3; a++) {
			const float c = a == 0 ? pt.x : a == 1 ? pt.y : pt.z;
			const vec3 &lo = g->lines->points[extreme[a * 2]], &hi = g->lines->points[extreme[a * 2 + 1]];
			if (c < (a == 0 ? lo.x : a == 1 ? lo.y : lo.z))
				extreme[a * 2] = i;
			if (c > (a == 0 ? hi.x : a == 1 ? hi.y : hi.z))
				extreme[a * 2 + 1] = i;
		}
		if (i % every == 0)
			g->outline.insert(g->outline.end(), {pt.x, pt.y, pt.z});
	}
	for (size_t e : extreme)
		if (v > 0)
			g->outline.insert(g->outline.end(),
					  {g->lines->points[e].x, g->lines->points[e].y, g->lines->points[e].z});

	// Build plate grid (10 mm), slightly larger than the model
	const float margin = 6.0f, step = 10.0f;
	const float w = (mx[0] - mn[0]) / 2 + margin, h = (mx[1] - mn[1]) / 2 + margin;
	std::vector<float> pts;
	for (float x = -std::ceil(w / step) * step; x <= w; x += step)
		pts.insert(pts.end(), {x, -h, -0.05f, x, h, -0.05f});
	for (float y = -std::ceil(h / step) * step; y <= h; y += step)
		pts.insert(pts.end(), {-w, y, -0.05f, w, y, -0.05f});
	const size_t gv = pts.size() / 3;
	g->grid = gs_vbdata_create();
	g->grid->num = gv;
	g->grid->points = static_cast<vec3 *>(bmalloc(sizeof(vec3) * gv));
	g->grid->colors = static_cast<uint32_t *>(bmalloc(sizeof(uint32_t) * gv));
	for (size_t i = 0; i < gv; i++) {
		vec3_set(&g->grid->points[i], pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2]);
		g->grid->colors[i] = pack(0.62f, 0.64f, 0.68f);
	}
	g->grid_vertices = static_cast<uint32_t>(gv);

	// Bounding sphere of model and plate keeps the size constant while rotating
	g->radius = std::hypot(2 * std::max(w, (mx[0] - mn[0]) / 2), 2 * std::max(h, (mx[1] - mn[1]) / 2),
			       mx[2] - std::min(0.0f, mn[2])) /
			    2 +
		    2;
	g->target_z = (std::min(0.0f, mn[2]) + mx[2]) / 2;
	g->half_x = (mx[0] - mn[0]) / 2;
	g->half_y = (mx[1] - mn[1]) / 2;
	g->z_min = std::min(0.0f, mn[2]);
	g->z_max = mx[2];
	return g;
}

struct Request {
	filmanh::JobQuery query;
	std::string slot_color; // active spool (more accurate than the print file for single-color prints)
	bool tower = false;
	std::optional<filmanh::JobFile> current;
	std::string current_key;
	std::shared_ptr<const filmanh::Toolpath> current_toolpath;
	std::vector<std::string> current_slice_colors;
	std::vector<std::string> print_colors; // per filament from FilMaNH 1.2.7+ (no print file when fetched remotely)
	CancelFlag cancel;
};

struct Prepared {
	enum What { None, Unchanged, New } what = None;
	std::optional<filmanh::JobFile> file;
	std::shared_ptr<const filmanh::Toolpath> toolpath;
	std::vector<std::string> slice_colors;
	std::vector<std::string> colors; // per filament as drawn (#RRGGBB, empty = unknown)
	std::string key;
	std::unique_ptr<Geometry> geometry;
	std::string error;
};

Prepared prepare_inner(const Request &r)
{
	Prepared out;
	const auto file = filmanh::find_job_file(r.query);
	if (!file)
		return out;
	const bool same_file = r.current && r.current->same(*file) && r.current_toolpath;
	std::shared_ptr<const filmanh::Toolpath> tp = same_file ? r.current_toolpath : nullptr;
	if (!tp) {
		if (file->size > kMaxFileBytes) {
			out.error = "3d.bin zu groß";
			return out;
		}
		FILE *f = std::fopen((file->dir + "/3d.bin").c_str(), "rb");
		if (!f) {
			out.error = "3d.bin nicht lesbar";
			return out;
		}
		std::vector<uint8_t> bytes(file->size);
		const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
		std::fclose(f);
		auto parsed = std::make_shared<filmanh::Toolpath>();
		if (!filmanh::parse_toolpath(bytes.data(), got, *parsed, &out.error))
			return out;
		tp = parsed;
	}
	auto slice = same_file ? r.current_slice_colors : filmanh::slice_colors(file->dir);
	if (slice.empty())
		slice = r.print_colors;

	// Single-color print: color of the spool in the printer; otherwise the colors from the print file
	std::set<uint8_t> used(tp->filament.begin(), tp->filament.end());
	const size_t count = used.empty() ? 1 : size_t(*used.rbegin()) + 1;
	std::vector<std::string> chosen(count);
	for (size_t i = 0; i < count; i++)
		chosen[i] = i < slice.size() ? slice[i] : "";
	if (used.size() <= 1 && !r.slot_color.empty())
		chosen[used.empty() ? 0 : *used.begin()] = r.slot_color;

	std::string key = file->dir + "|" + std::to_string(file->mtime_ms) + "|" + std::to_string(file->size) + "|" +
			  (r.tower ? "T" : "-");
	for (const auto &c : chosen)
		key += "|" + c;

	out.file = file;
	out.toolpath = tp;
	out.slice_colors = slice;
	out.colors = chosen;
	out.key = key;
	if (key == r.current_key) {
		out.what = Prepared::Unchanged;
		return out;
	}
	std::vector<RGB> colors;
	for (const auto &c : chosen)
		colors.push_back(visible_color(parse_hex(c).value_or(RGB{})));
	out.geometry = build_geometry(*tp, colors, r.tower, *r.cancel);
	out.what = out.geometry ? Prepared::New : Prepared::None;
	return out;
}

// No exception may reach the graphics thread from the worker (it would terminate OBS)
Prepared prepare(Request r)
{
	try {
		return prepare_inner(r);
	} catch (const std::exception &e) {
		Prepared out;
		out.error = e.what();
		return out;
	} catch (...) {
		Prepared out;
		out.error = "unbekannter Fehler";
		return out;
	}
}

struct Settings {
	std::string serial;
	bool only_printing = true; // hide after the print ends (printers keep reporting "finished" for a long time)
	uint32_t width = 600, height = 600;
	float speed = 20;  // degrees per second
	float start = 0;   // rotation angle (fixed view at speed 0)
	float tilt = 28;   // degrees above the build plate
	bool ghost = true; // show the unprinted part faded
	bool plate = true;
	bool tower = false;
	bool smooth = true;
	bool complete = false; // whole model in color, no progress (thumbnail only, not in the properties)
	bool fit = false;      // fit only the model, not the plate (thumbnail)
};

struct Model {
	obs_source_t *source = nullptr;

	std::mutex mutex; // guards settings and info
	Settings settings;
	bool settings_changed = true;
	std::string info;
	obs_text_info_type info_type = OBS_TEXT_INFO_NORMAL;

	// Graphics thread only
	Settings active;
	std::atomic<uint32_t> cx{600}, cy{600}; // read by get_width/get_height on the UI thread
	float angle = 0;
	float scan_timer = kScanSeconds;
	bool request_now = true;
	CancelFlag cancel = std::make_shared<std::atomic<bool>>(false);
	std::future<Prepared> pending;
	std::string last_error;
	std::optional<filmanh::JobFile> file;
	std::shared_ptr<const filmanh::Toolpath> toolpath;
	std::vector<std::string> slice_colors;
	std::vector<std::string> colors;
	std::string key;
	std::string slot_color; // last reported spool (survives short gaps, e.g. while purging)
	std::string recent;     // last printer that was printing (for "automatic" after the print ends)
	std::string seen_serial;
	std::string seen_state;
	std::string seen_job;
	std::optional<int64_t> print_start_ms; // nullopt = start not observed
	gs_vertbuffer_t *lines = nullptr;
	gs_vertbuffer_t *grid = nullptr;
	uint32_t vertices = 0, grid_vertices = 0;
	std::vector<uint32_t> layer_end;
	float radius = 1, target_z = 0;
	float half_x = 1, half_y = 1, z_min = 0, z_max = 1;
	std::vector<float> outline;
	uint32_t printed = 0;
	bool visible = false;
	bool rendered = false;
	gs_texrender_t *texrender = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *p_tint = nullptr, *p_opacity = nullptr;
};

void set_info(Model *m, std::string text, obs_text_info_type type = OBS_TEXT_INFO_NORMAL)
{
	std::lock_guard<std::mutex> lock(m->mutex);
	if (m->info == text && m->info_type == type)
		return;
	m->info = std::move(text);
	m->info_type = type;
}

void destroy_buffers(Model *m)
{
	if (m->lines)
		gs_vertexbuffer_destroy(m->lines);
	if (m->grid)
		gs_vertexbuffer_destroy(m->grid);
}

void drop_geometry(Model *m)
{
	if (m->lines || m->grid) {
		obs_enter_graphics();
		destroy_buffers(m);
		obs_leave_graphics();
	}
	m->lines = nullptr;
	m->grid = nullptr;
	m->vertices = m->grid_vertices = 0;
	m->layer_end.clear();
	m->outline.clear();
}

// New print or different printer: drop the model and search again
void reset_print(Model *m, std::optional<int64_t> start_ms)
{
	drop_geometry(m);
	m->file.reset();
	m->toolpath.reset();
	m->slice_colors.clear();
	m->colors.clear();
	m->key.clear();
	m->slot_color.clear();
	m->last_error.clear();
	m->print_start_ms = start_ms;
	m->request_now = true;
}

void model_apply(void *data, obs_data_t *s)
{
	auto *m = static_cast<Model *>(data);
	std::lock_guard<std::mutex> lock(m->mutex);
	Settings &st = m->settings;
	st.serial = obs_data_get_string(s, "printer");
	st.only_printing = obs_data_get_bool(s, "only_printing");
	st.width = static_cast<uint32_t>(std::clamp<long long>(obs_data_get_int(s, "width"), 64, 4096));
	st.height = static_cast<uint32_t>(std::clamp<long long>(obs_data_get_int(s, "height"), 64, 4096));
	st.speed = static_cast<float>(obs_data_get_int(s, "speed"));
	st.start = static_cast<float>(obs_data_get_int(s, "angle"));
	st.tilt = static_cast<float>(obs_data_get_int(s, "tilt"));
	st.ghost = obs_data_get_bool(s, "ghost");
	st.plate = obs_data_get_bool(s, "plate");
	st.tower = obs_data_get_bool(s, "tower");
	st.smooth = obs_data_get_bool(s, "smooth");
	st.complete = obs_data_get_bool(s, "complete");
	st.fit = obs_data_get_bool(s, "fit");
	m->settings_changed = true;
}

void model_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	model_apply(data, s);
	obs_data_release(s);
}

void model_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "printer", "@");
	obs_data_set_default_bool(s, "only_printing", true);
	obs_data_set_default_int(s, "width", 600);
	obs_data_set_default_int(s, "height", 600);
	obs_data_set_default_int(s, "speed", 20);
	obs_data_set_default_int(s, "angle", 0);
	obs_data_set_default_int(s, "tilt", 28);
	obs_data_set_default_bool(s, "ghost", true);
	obs_data_set_default_bool(s, "plate", true);
	obs_data_set_default_bool(s, "tower", false);
	obs_data_set_default_bool(s, "smooth", true);
}

// Settings in the FilMaNH window
obs_properties_t *model_settings(void *data)
{
	auto *m = static_cast<Model *>(data);
	Client::shared().poke();
	const auto snap = Client::shared().snapshot();
	std::string serial, info;
	obs_text_info_type info_type;
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		serial = m->settings.serial;
		info = m->info;
		info_type = m->info_type;
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	if (!Client::shared().paired()) {
		p = obs_properties_add_text(props, "model_unpaired", T("Model.Unpaired"), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);
		obs_property_text_set_info_word_wrap(p, true);
	}
	if (!info.empty()) {
		p = obs_properties_add_text(props, "model_info", info.c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, info_type);
		obs_property_text_set_info_word_wrap(p, true);
	}

	obs_properties_t *printer = obs_properties_create();
	obs_properties_add_bool(printer, "only_printing", T("Model.OnlyWhilePrinting"));
	obs_properties_add_group(props, "group_printer", T("Group.Printer"), OBS_GROUP_NORMAL, printer);

	obs_properties_t *view = obs_properties_create();
	p = obs_properties_add_int(view, "width", T("Model.Width"), 64, 4096, 10);
	obs_property_int_set_suffix(p, " px");
	p = obs_properties_add_int(view, "height", T("Model.Height"), 64, 4096, 10);
	obs_property_int_set_suffix(p, " px");
	p = obs_properties_add_int_slider(view, "speed", T("Model.Speed"), 0, 120, 1);
	obs_property_int_set_suffix(p, " °/s");
	p = obs_properties_add_int_slider(view, "angle", T("Model.Angle"), 0, 359, 1);
	obs_property_int_set_suffix(p, " °");
	p = obs_properties_add_int_slider(view, "tilt", T("Model.Tilt"), 0, 89, 1);
	obs_property_int_set_suffix(p, " °");
	obs_properties_add_bool(view, "ghost", T("Model.Ghost"));
	obs_properties_add_bool(view, "plate", T("Model.Plate"));
	obs_properties_add_bool(view, "tower", T("Model.Tower"));
	obs_properties_add_bool(view, "smooth", T("Model.Smooth"));
	obs_properties_add_group(props, "group_view", T("Group.View"), OBS_GROUP_NORMAL, view);
	return props;
}

obs_properties_t *model_properties(void *data)
{
	return source_properties(static_cast<Model *>(data)->source, settings::kModel);
}

void apply_prepared(Model *m, Prepared r)
{
	if (r.what == Prepared::None) {
		// A model that was already found stays; the error only shows while there is none
		m->last_error = r.error;
		return;
	}
	m->last_error.clear();
	if (r.what != Prepared::New)
		return;
	if (!m->file || m->file->dir != r.file->dir)
		blog(LOG_INFO, "[filmanh] 3D-Modell: Druck %s (%u Schichten, %u Wege)", r.file->name.c_str(),
		     r.file->layers, r.file->segments);
	obs_enter_graphics();
	destroy_buffers(m);
	m->lines = gs_vertexbuffer_create(r.geometry->lines, 0);
	m->grid = gs_vertexbuffer_create(r.geometry->grid, 0);
	obs_leave_graphics();
	// The buffers own the data now (OBS frees it even if creation fails)
	r.geometry->lines = nullptr;
	r.geometry->grid = nullptr;
	m->vertices = m->lines ? r.geometry->vertices : 0;
	m->grid_vertices = m->grid ? r.geometry->grid_vertices : 0;
	m->layer_end = std::move(r.geometry->layer_end);
	m->radius = r.geometry->radius;
	m->target_z = r.geometry->target_z;
	m->half_x = r.geometry->half_x;
	m->half_y = r.geometry->half_y;
	m->z_min = r.geometry->z_min;
	m->z_max = r.geometry->z_max;
	m->outline = std::move(r.geometry->outline);
	m->file = r.file;
	m->toolpath = r.toolpath;
	m->slice_colors = r.slice_colors;
	m->colors = std::move(r.colors);
	m->key = r.key;
}

void model_tick(void *data, float seconds)
{
	auto *m = static_cast<Model *>(data);
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		if (m->settings_changed) {
			if (m->settings.tower != m->active.tower)
				m->request_now = true;
			if (m->settings.serial != m->active.serial)
				m->seen_serial.clear(); // different printer: treat like a new print with unknown start
			m->active = m->settings;
			m->cx = m->active.width;
			m->cy = m->active.height;
			m->settings_changed = false;
		}
	}
	const Settings &st = m->active;
	m->angle = std::fmod(m->angle + st.speed * seconds, 360.0f);
	m->rendered = false;
	const int64_t now = now_ms();

	const auto snap = Client::shared().snapshot();
	const bool fresh = snap && (Client::shared().status().link == filmanh::Link::Online ||
				    now - snap->received_ms < kStaleMs);
	const filmanh::Printer *p = fresh ? snap->pick(st.serial, m->recent) : nullptr;
	if (p && p->connected && p->printing())
		m->recent = p->serial;

	// New print: drop the old model and only accept files written since then
	if (p && p->serial != m->seen_serial) {
		const bool first = m->seen_serial.empty() && !m->file;
		m->seen_serial = p->serial;
		m->seen_state.clear();
		m->seen_job.clear();
		if (!first || m->file)
			reset_print(m, std::nullopt);
	}
	if (p && p->connected) {
		const bool was = printing_state(m->seen_state), is = p->printing();
		const bool job_changed = is && !p->job.empty() && !m->seen_job.empty() && p->job != m->seen_job;
		if ((is && !was && !m->seen_state.empty()) || job_changed)
			reset_print(m, now - kStartMarginMs);
		m->seen_state = p->state;
		if (is && !p->job.empty())
			m->seen_job = p->job;
	}

	const bool printing = p && p->connected && p->printing();
	const bool finished = p && (p->state == "FINISH" || p->state == "FAILED");
	const int total = p && p->total_layers ? *p->total_layers : 0;
	const bool wanted = total > 0 && (printing || (finished && !st.only_printing));

	if (p) {
		if (const filmanh::Slot *slot = p->printing_slot()) {
			const filmanh::Spool *sp = snap->slot_spool(*slot);
			std::string c = sp && !sp->colors.empty() ? sp->colors.front() : slot->color;
			if (!c.empty())
				m->slot_color = c;
		}
	}

	if (m->pending.valid() && m->pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		try {
			apply_prepared(m, m->pending.get());
		} catch (...) {
			m->last_error = "unbekannter Fehler";
		}
	}

	// Rescan periodically: the file appears only after the print starts, and a newer file or spool color may arrive
	m->scan_timer += seconds;
	if (wanted && !m->pending.valid() && (m->request_now || m->scan_timer >= kScanSeconds)) {
		m->scan_timer = 0;
		m->request_now = false;
		Request rq;
		rq.query.total_layers = total;
		rq.query.earliest_ms = m->print_start_ms ? *m->print_start_ms : now - kUnknownStartMs;
		// FilMaNH 1.2.7 and later report the job id and the filament colors
		if (const filmanh::PrintInfo *pr = p ? p->current_print() : nullptr) {
			rq.query.job_id = pr->job_id;
			for (const auto &f : pr->filaments)
				if (f.idx >= 1 && f.idx <= 64) {
					if (rq.print_colors.size() < size_t(f.idx))
						rq.print_colors.resize(size_t(f.idx));
					rq.print_colors[size_t(f.idx) - 1] = f.color;
				}
		}
		rq.slot_color = m->slot_color;
		rq.tower = st.tower;
		rq.current = m->file;
		rq.current_key = m->key;
		rq.current_toolpath = m->toolpath;
		rq.current_slice_colors = m->slice_colors;
		rq.cancel = m->cancel;
		try {
			m->pending = std::async(std::launch::async, prepare, std::move(rq));
		} catch (...) {
			m->last_error = "Hintergrund-Thread nicht verfügbar";
		}
	}

	if (!p)
		set_info(m, T("Model.Info.NoPrinter"));
	else if (!wanted)
		set_info(m, T("Model.Info.Idle"));
	else if (m->file)
		set_info(m, fill(T("Model.Info.Found"), {{"job", m->file->name},
							  {"layers", std::to_string(m->file->layers)},
							  {"segments", std::to_string(m->file->segments)}}));
	else if (!m->last_error.empty())
		set_info(m, fill(T("Model.Info.Error"), {{"detail", m->last_error}}), OBS_TEXT_INFO_WARNING);
	else
		set_info(m, T("Model.Info.Missing"), OBS_TEXT_INFO_WARNING);

	uint32_t printed = 0;
	if (!m->layer_end.empty() && p) {
		if (p->state == "FINISH")
			printed = m->vertices;
		else if (p->state != "PREPARE" && p->layer && *p->layer > 0)
			printed = m->layer_end[std::min<size_t>(*p->layer, m->layer_end.size()) - 1];
	}
	if (st.complete)
		printed = m->vertices;
	m->printed = std::min(printed, m->vertices);
	m->visible = wanted && m->lines && m->vertices > 0;

	// Hidden: free the render target (large, with depth buffer)
	if (!m->visible && m->texrender) {
		obs_enter_graphics();
		gs_texrender_destroy(m->texrender);
		obs_leave_graphics();
		m->texrender = nullptr;
	}
}

// Camera orbits the model center. OBS (OpenGL) looks along -z and flips y for textures, so y points down here.
void set_camera(const Model *m, float aspect)
{
	const float half_v = kFovDeg * kPi / 360.0f;
	const float half_h = std::atan(std::tan(half_v) * aspect);

	// 0° = view from the front left
	const float yaw = (m->angle + m->active.start - 48.0f) * kPi / 180.0f;
	const float pitch = std::clamp(m->active.tilt, 0.0f, 89.0f) * kPi / 180.0f;
	const float tx = 0, ty = 0, tz = m->target_z;
	// back = target to camera, right = up_world × back, up = back × right
	const float bx = std::cos(pitch) * std::cos(yaw), by = std::cos(pitch) * std::sin(yaw), bz = std::sin(pitch);
	float rx = -by, ry = bx;
	const float rz = 0; // (0,0,1) × back
	const float rl = std::sqrt(rx * rx + ry * ry);
	rx /= rl, ry /= rl;
	const float ux = by * rz - bz * ry, uy = bz * rx - bx * rz, uz = bx * ry - by * rx;

	// Distance from the bounding sphere (constant while rotating), or fit just the model
	float dist = m->radius / std::sin(std::min(half_v, half_h)) * 1.02f;
	if (m->active.fit) {
		const float tan_h = std::tan(half_h) * 0.9f, tan_v = std::tan(half_v) * 0.9f;
		float need = 0;
		auto fit = [&](float x, float y, float z) {
			const float px = x - tx, py = y - ty, pz = z - tz;
			const float xc = px * rx + py * ry + pz * rz, yc = px * ux + py * uy + pz * uz;
			const float zc = px * bx + py * by + pz * bz;
			need = std::max({need, zc + std::fabs(xc) / tan_h, zc + std::fabs(yc) / tan_v});
		};
		if (!m->outline.empty()) {
			for (size_t i = 0; i + 2 < m->outline.size(); i += 3)
				fit(m->outline[i], m->outline[i + 1], m->outline[i + 2]);
		} else {
			for (float x : {-m->half_x, m->half_x})
				for (float y : {-m->half_y, m->half_y})
					for (float z : {m->z_min, m->z_max})
						fit(x, y, z);
		}
		if (need > 0)
			dist = need;
	}
	gs_perspective(kFovDeg, aspect, dist / 50.0f, dist * 4.0f);
	const float ex = tx + dist * bx, ey = ty + dist * by, ez = tz + dist * bz;

	matrix4 view;
	vec4_set(&view.x, rx, -ux, bx, 0);
	vec4_set(&view.y, ry, -uy, by, 0);
	vec4_set(&view.z, rz, -uz, bz, 0);
	vec4_set(&view.t, -(rx * ex + ry * ey + rz * ez), (ux * ex + uy * ey + uz * ez), -(bx * ex + by * ey + bz * ez),
		 1);
	gs_matrix_set(&view);
}

void draw_lines(Model *m, gs_vertbuffer_t *vb, uint32_t start, uint32_t count, const vec4 &tint, float opacity)
{
	if (!vb || !count)
		return;
	gs_effect_set_vec4(m->p_tint, &tint);
	gs_effect_set_float(m->p_opacity, opacity);
	gs_load_vertexbuffer(vb);
	gs_load_indexbuffer(nullptr);
	while (gs_effect_loop(m->effect, "Draw"))
		gs_draw(GS_LINES, start, count);
}

uint32_t supersampling(const Settings &st)
{
	// 2x supersampling only up to a reasonable size to limit GPU memory
	return st.smooth && uint64_t(st.width) * st.height * 4 <= kMaxSmoothPixels ? 2 : 1;
}

void render_offscreen(Model *m)
{
	const Settings &st = m->active;
	const uint32_t ss = supersampling(st);
	const uint32_t cx = st.width * ss, cy = st.height * ss;
	if (!m->texrender)
		m->texrender = gs_texrender_create(GS_RGBA, GS_Z24_S8);
	gs_texrender_reset(m->texrender);
	if (!gs_texrender_begin(m->texrender, cx, cy))
		return;

	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &clear, 1.0f, 0);
	set_camera(m, float(st.width) / float(st.height));

	gs_enable_depth_test(true);
	gs_depth_function(GS_LESS);
	gs_blend_state_push();
	vec4 none, ghost;
	vec4_zero(&none);
	vec4_set(&ghost, 0.86f, 0.87f, 0.9f, 0.45f);

	// Printed part opaque
	gs_enable_blending(false);
	draw_lines(m, m->lines, 0, m->printed, none, 1.0f);
	// Unprinted part and plate translucent on top
	gs_enable_blending(true);
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	if (st.ghost)
		draw_lines(m, m->lines, m->printed, m->vertices - m->printed, ghost, 0.16f);
	if (st.plate)
		draw_lines(m, m->grid, 0, m->grid_vertices, none, 0.45f);

	gs_blend_state_pop();
	gs_enable_depth_test(false);
	gs_enable_framebuffer_srgb(srgb);
	gs_texrender_end(m->texrender);
}

void model_render(void *data, gs_effect_t *)
{
	auto *m = static_cast<Model *>(data);
	if (!m->visible || !m->effect)
		return;
	if (!m->rendered) {
		render_offscreen(m);
		m->rendered = true;
	}
	gs_texture_t *tex = m->texrender ? gs_texrender_get_texture(m->texrender) : nullptr;
	if (!tex)
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(def, "image"), tex);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, m->active.width, m->active.height);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

void *model_create(obs_data_t *settings, obs_source_t *source)
{
	auto *m = new Model();
	m->source = source;
	model_update(m, settings);
	m->active = m->settings;
	m->cx = m->active.width;
	m->cy = m->active.height;
	char *path = obs_module_file("effects/toolpath.effect");
	obs_enter_graphics();
	char *error = nullptr;
	m->effect = path ? gs_effect_create_from_file(path, &error) : nullptr;
	if (m->effect) {
		m->p_tint = gs_effect_get_param_by_name(m->effect, "tint");
		m->p_opacity = gs_effect_get_param_by_name(m->effect, "opacity");
	}
	obs_leave_graphics();
	if (!m->effect)
		blog(LOG_ERROR, "[filmanh] Shader für das 3D-Modell nicht geladen: %s", error ? error : "Datei fehlt");
	bfree(error);
	bfree(path);
	return m;
}

void model_destroy(void *data)
{
	auto *m = static_cast<Model *>(data);
	// Cancel a running load instead of waiting for it
	m->cancel->store(true);
	if (m->pending.valid())
		m->pending.wait();
	obs_enter_graphics();
	destroy_buffers(m);
	if (m->texrender)
		gs_texrender_destroy(m->texrender);
	if (m->effect)
		gs_effect_destroy(m->effect);
	obs_leave_graphics();
	delete m;
}

} // namespace

bool model_capture(obs_source_t *source, std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
{
	const char *id = source ? obs_source_get_id(source) : nullptr;
	if (!id || strcmp(id, kSourceId) != 0)
		return false;
	auto *m = static_cast<Model *>(obs_obj_get_data(source));
	if (!m || !m->visible || !m->effect || !m->lines || !m->file)
		return false;
	bool ok = false;
	obs_enter_graphics();
	render_offscreen(m);
	gs_texture_t *tex = m->texrender ? gs_texrender_get_texture(m->texrender) : nullptr;
	if (tex) {
		const uint32_t cx = gs_texture_get_width(tex), cy = gs_texture_get_height(tex);
		if (gs_stagesurf_t *stage = gs_stagesurface_create(cx, cy, GS_RGBA)) {
			gs_stage_texture(stage, tex);
			uint8_t *data = nullptr;
			uint32_t linesize = 0;
			if (gs_stagesurface_map(stage, &data, &linesize)) {
				rgba.resize(size_t(cx) * cy * 4);
				for (uint32_t y = 0; y < cy; y++)
					memcpy(&rgba[size_t(y) * cx * 4], data + size_t(y) * linesize, size_t(cx) * 4);
				gs_stagesurface_unmap(stage);
				width = cx;
				height = cy;
				ok = true;
			}
			gs_stagesurface_destroy(stage);
		}
	}
	obs_leave_graphics();
	return ok;
}

bool model_print(obs_source_t *source, std::shared_ptr<const filmanh::Toolpath> &toolpath,
		 std::vector<std::string> &colors)
{
	const char *id = source ? obs_source_get_id(source) : nullptr;
	if (!id || strcmp(id, kSourceId) != 0)
		return false;
	auto *m = static_cast<Model *>(obs_obj_get_data(source));
	if (!m || !m->visible || !m->file || !m->toolpath)
		return false;
	toolpath = m->toolpath;
	colors = m->colors;
	return true;
}

void register_model_source()
{
	settings::register_kind({kSourceId, settings::kModel, model_defaults, model_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_IMAGE;
	info.get_name = [](void *) { return T("Model.SourceName"); };
	info.create = model_create;
	info.destroy = model_destroy;
	info.update = model_update;
	info.get_defaults = model_defaults;
	info.get_properties = model_properties;
	info.get_width = [](void *data) -> uint32_t { return static_cast<Model *>(data)->cx; };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Model *>(data)->cy; };
	info.video_tick = model_tick;
	info.video_render = model_render;
	obs_register_source(&info);
}
