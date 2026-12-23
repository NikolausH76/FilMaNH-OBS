// "FilMaNH 3D-Modell" source: the current print's toolpaths as a rotating 3D model that grows layer by layer.
// Uses the newest matching 3d.bin since the observed print start (job-files.h); it stays until the next print starts.

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/bmem.h>

#include "cancel.h"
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
constexpr float kFinaleSeconds = 16.0f;                      // finale: one fast turn …
constexpr float kFinaleBuildSeconds = 11.0f;                 // … while the print rebuilds
constexpr int64_t kAfterFinaleMs = 10 * 60 * 1000;           // the finished model stays this long after it
// Close-up: now and then the camera flies to the current layer and follows the nozzle drawing it
constexpr float kOverviewSeconds = 45.0f; // whole model …
constexpr float kCloseSeconds = 24.0f;    // … then this long close to the nozzle
constexpr float kFlySeconds = 3.2f;       // flight between the two
constexpr float kTrailSeconds = 2.5f;     // glowing trail behind the nozzle (what it printed in this time) …
constexpr float kTrailMinMm = 14.0f, kTrailMaxMm = 60.0f; // … within these lengths
constexpr float kHoldShare = 0.97f;       // the estimate never finishes a layer before the printer does

using filmanh::CancelFlag;

std::atomic<int> g_finale_preview{0}; // counts "show finale" clicks

bool finale_enabled()
{
	obs_data_t *s = settings::effective(settings::kScenes);
	const bool on = obs_data_get_bool(s, "fx_finale");
	obs_data_release(s);
	return on;
}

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

constexpr size_t kMaxTubePoints = 2500000; // above this the print is drawn as lines (GPU memory)
constexpr float kStrandRadius = 0.22f;     // half line width of the tubes (mm)

// Strands: shaded by the lights, so dark filaments need much less lifting than flat lines
RGB strand_color(RGB c)
{
	constexpr float floor = 0.16f;
	const float lum = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
	if (lum < floor) {
		c.r = std::min(1.0f, c.r + floor - lum);
		c.g = std::min(1.0f, c.g + floor - lum);
		c.b = std::min(1.0f, c.b + floor - lum);
	}
	return c;
}

// One piece of a ribbon (6 indices), in print order: for the nozzle close-up
struct Piece {
	float a[3], b[3];
	float cum;      // path length within its layer up to the end of this piece (mm)
	uint32_t color; // packed strand color
};

struct Geometry {
	gs_vb_data *lines = nullptr; // only for very large prints (instead of tubes); owned here until uploaded
	gs_vb_data *grid = nullptr;
	gs_vb_data *tubes = nullptr; // two vertices per joint: point, normal (direction + side in w), color
	uint32_t *tube_indices = nullptr;
	gs_vb_data *ghost = nullptr; // outer walls as lines (hologram of the part still to print)
	gs_vb_data *plate = nullptr; // quad, triangle strip
	uint32_t vertices = 0;
	uint32_t grid_vertices = 0;
	uint32_t tube_index_count = 0;
	uint32_t ghost_vertices = 0;
	std::vector<uint32_t> layer_end;       // lines: vertex count up to and including layer i
	std::vector<uint32_t> tube_layer_end;  // tubes: index count up to and including layer i
	std::vector<uint32_t> ghost_layer_end; // ghost: vertex count up to and including layer i
	float radius = 1;
	float target_z = 0;
	float half_x = 1, half_y = 1, z_min = 0, z_max = 1; // bounding box of the model (without the plate)
	float plate_w = 1, plate_h = 1;
	std::vector<float> outline; // sampled points (x, y, z) for fitting
	std::vector<Piece> pieces;  // tubes only

	Geometry() = default;
	Geometry(const Geometry &) = delete;
	Geometry &operator=(const Geometry &) = delete;
	~Geometry()
	{
		for (gs_vb_data *d : {lines, grid, tubes, ghost, plate})
			if (d)
				gs_vbdata_destroy(d);
		bfree(tube_indices);
	}
};

gs_vb_data *new_vb(size_t n, bool normals)
{
	gs_vb_data *d = gs_vbdata_create();
	d->num = n;
	d->points = static_cast<vec3 *>(bmalloc(sizeof(vec3) * std::max<size_t>(n, 1)));
	d->colors = static_cast<uint32_t *>(bmalloc(sizeof(uint32_t) * std::max<size_t>(n, 1)));
	if (normals)
		d->normals = static_cast<vec3 *>(bmalloc(sizeof(vec3) * std::max<size_t>(n, 1)));
	return d;
}

// Collects the connected pieces of one strand and turns them into a ribbon with shared joints
struct TubeBuilder {
	std::vector<float> pts; // x, y, z of the current strand
	uint32_t color = 0;
	std::vector<float> pos, dir;         // per joint
	std::vector<uint32_t> col, index;    // per joint, 6 indices per piece
	std::vector<Piece> pieces;           // per piece
	float run = 0;                       // path length so far in the current layer
	int16_t last_q[3] = {};

	void flush()
	{
		const size_t n = pts.size() / 3;
		if (n >= 2) {
			const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
			for (size_t k = 0; k < n; k++) {
				float d[3] = {0, 0, 0};
				for (int side : {-1, 1}) {
					const long j = long(k) + side;
					if (j < 0 || j >= long(n))
						continue;
					const float *a = &pts[(side < 0 ? j : k) * 3], *b = &pts[(side < 0 ? k : j) * 3];
					const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
					const float l = std::sqrt(dx * dx + dy * dy + dz * dz);
					if (l > 0) {
						d[0] += dx / l;
						d[1] += dy / l;
						d[2] += dz / l;
					}
				}
				float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
				if (l <= 0) {
					d[0] = 1;
					l = 1;
				}
				pos.insert(pos.end(), {pts[k * 3], pts[k * 3 + 1], pts[k * 3 + 2]});
				dir.insert(dir.end(), {d[0] / l, d[1] / l, d[2] / l});
				col.push_back(color);
			}
			for (uint32_t k = 0; k + 1 < n; k++) {
				const uint32_t v = base + k;
				index.insert(index.end(), {2 * v, 2 * v + 1, 2 * v + 2, 2 * v + 1, 2 * v + 3, 2 * v + 2});
				const float *a = &pts[k * 3], *b = &pts[(k + 1) * 3];
				run += std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) +
						 (b[2] - a[2]) * (b[2] - a[2]));
				pieces.push_back({{a[0], a[1], a[2]}, {b[0], b[1], b[2]}, run, color});
			}
		}
		pts.clear();
	}
	size_t points() const { return pos.size() / 3; }
};

std::unique_ptr<Geometry> build_geometry(const filmanh::Toolpath &t, const std::vector<RGB> &colors, bool tower,
					 const std::atomic<bool> &cancel)
{
	const size_t n = t.segments;
	auto included = [&](size_t i) { return tower || t.kind[i] != filmanh::path_kind::TOWER; };
	auto layer_range = [&](uint32_t layer, size_t &from, size_t &to) {
		from = layer == 0 ? 0 : t.layer_starts[layer];
		to = layer + 1 < t.layers ? std::max<size_t>(from, t.layer_starts[layer + 1]) : n;
		to = std::min(to, n);
	};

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
	const RGB grey;
	auto filament = [&](size_t i) -> const RGB & { return t.filament[i] < colors.size() ? colors[t.filament[i]] : grey; };

	// ---------- Tubes: connected, flat pieces of the same filament form a strand; nearly straight pieces merge
	TubeBuilder tb;
	g->tube_layer_end.assign(t.layers, 0);
	g->ghost_layer_end.assign(t.layers, 0);
	std::vector<float> ghost;
	const float straight = std::cos(3.0f * kPi / 180.0f), sharp = std::cos(70.0f * kPi / 180.0f);
	bool too_big = false;
	for (uint32_t layer = 0; layer < t.layers && !too_big; layer++) {
		if ((layer & 63) == 0 && cancel)
			return nullptr;
		size_t from, to;
		layer_range(layer, from, to);
		uint32_t key = UINT32_MAX;
		tb.run = 0;
		for (size_t i = from; i < to; i++) {
			if (!included(i))
				continue;
			const int16_t *q = &t.coords[i * 6];
			t.segment(i, s);
			const float ax = s[0] - cx, ay = s[1] - cy, az = s[2], bx = s[3] - cx, by = s[4] - cy, bz = s[5];
			if (t.kind[i] == filmanh::path_kind::OUTER)
				ghost.insert(ghost.end(), {ax, ay, az, bx, by, bz});
			const uint32_t k = uint32_t(t.filament[i]) << 8 | (t.kind[i] == filmanh::path_kind::INNER ? 1u : 0u);
			const bool flat = q[2] == q[5];
			bool cont = !tb.pts.empty() && k == key && flat && q[0] == tb.last_q[0] && q[1] == tb.last_q[1] &&
				    q[2] == tb.last_q[2];
			if (cont) {
				const size_t m = tb.pts.size() / 3;
				const float *p0 = &tb.pts[(m - 2) * 3], *p1 = &tb.pts[(m - 1) * 3];
				const float ux = p1[0] - p0[0], uy = p1[1] - p0[1], ul = std::hypot(ux, uy);
				const float vx = bx - ax, vy = by - ay, vl = std::hypot(vx, vy);
				const float c = ul > 0 && vl > 0 ? (ux * vx + uy * vy) / (ul * vl) : 1.0f;
				if (c > straight) {
					tb.pts[(m - 1) * 3] = bx; // nearly straight on: move the end
					tb.pts[(m - 1) * 3 + 1] = by;
				} else if (c < sharp) {
					cont = false; // sharp turn: new strand, so the ribbon does not fold
				} else {
					tb.pts.insert(tb.pts.end(), {bx, by, bz});
				}
			}
			if (!cont) {
				tb.flush();
				key = k;
				RGB c = strand_color(filament(i));
				const float f = t.kind[i] == filmanh::path_kind::INNER ? 0.84f : 1.0f;
				tb.color = pack(c.r * f, c.g * f, c.b * f);
				tb.pts.insert(tb.pts.end(), {ax, ay, az, bx, by, bz});
			}
			if (!flat)
				key = UINT32_MAX; // sloped piece (spiral, z hop): nothing joins it
			std::memcpy(tb.last_q, q + 3, sizeof(tb.last_q));
		}
		tb.flush();
		g->tube_layer_end[layer] = static_cast<uint32_t>(tb.index.size());
		g->ghost_layer_end[layer] = static_cast<uint32_t>(ghost.size() / 3);
		too_big = tb.points() > kMaxTubePoints;
	}

	if (!too_big) {
		const size_t joints = tb.points();
		g->tubes = new_vb(joints * 2, true);
		for (size_t j = 0; j < joints; j++)
			for (int side = 0; side < 2; side++) {
				const size_t v = j * 2 + side;
				vec3_set(&g->tubes->points[v], tb.pos[j * 3], tb.pos[j * 3 + 1], tb.pos[j * 3 + 2]);
				vec3_set(&g->tubes->normals[v], tb.dir[j * 3], tb.dir[j * 3 + 1], tb.dir[j * 3 + 2]);
				g->tubes->normals[v].w = side ? 1.0f : -1.0f;
				g->tubes->colors[v] = tb.col[j];
			}
		g->tube_index_count = static_cast<uint32_t>(tb.index.size());
		g->tube_indices = static_cast<uint32_t *>(bmalloc(sizeof(uint32_t) * std::max<size_t>(tb.index.size(), 1)));
		std::memcpy(g->tube_indices, tb.index.data(), sizeof(uint32_t) * tb.index.size());
		const size_t gv = ghost.size() / 3;
		g->ghost = new_vb(gv, false);
		for (size_t v = 0; v < gv; v++) {
			vec3_set(&g->ghost->points[v], ghost[v * 3], ghost[v * 3 + 1], ghost[v * 3 + 2]);
			g->ghost->colors[v] = 0xFFFFFFFFu;
		}
		g->ghost_vertices = static_cast<uint32_t>(gv);
		g->pieces = std::move(tb.pieces);
	} else {
		g->tube_layer_end.clear();
		g->ghost_layer_end.clear();
	}
	// Sample for fitting the model (thumbnail): about 6000 points plus the extremes per axis, so a thin spike
	// cannot fall between samples and get clipped
	const std::vector<float> &sample_src = tb.pos;
	{
		const size_t total = too_big ? 0 : sample_src.size() / 3;
		const size_t every = std::max<size_t>(1, total / 6000);
		size_t extreme[6] = {};
		for (size_t i = 0; i < total; i++) {
			for (int a = 0; a < 3; a++) {
				if (sample_src[i * 3 + a] < sample_src[extreme[a * 2] * 3 + a])
					extreme[a * 2] = i;
				if (sample_src[i * 3 + a] > sample_src[extreme[a * 2 + 1] * 3 + a])
					extreme[a * 2 + 1] = i;
			}
			if (i % every == 0)
				g->outline.insert(g->outline.end(), {sample_src[i * 3], sample_src[i * 3 + 1], sample_src[i * 3 + 2]});
		}
		for (size_t e : extreme)
			if (total > 0)
				g->outline.insert(g->outline.end(),
						  {sample_src[e * 3], sample_src[e * 3 + 1], sample_src[e * 3 + 2]});
	}
	tb = TubeBuilder(); // free the build memory early

	// ---------- Lines: only for very large prints
	if (too_big) {
		const float z_top = std::max(1.0f, mx[2]);
		const float kind_factor[4] = {1.0f, 0.8f, 0.9f, 0.85f};
		const size_t capacity = count * 2;
		g->lines = new_vb(capacity, false);
		g->layer_end.assign(t.layers, 0);
		size_t v = 0;
		for (uint32_t layer = 0; layer < t.layers; layer++) {
			if ((layer & 63) == 0 && cancel)
				return nullptr;
			size_t from, to;
			layer_range(layer, from, to);
			for (size_t i = from; i < to; i++) {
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
				const RGB c = visible_color(filament(i));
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
		g->lines->num = v;
		const size_t every = std::max<size_t>(1, v / 6000);
		for (size_t i = 0; i < v; i += every) {
			const vec3 &pt = g->lines->points[i];
			g->outline.insert(g->outline.end(), {pt.x, pt.y, pt.z});
		}
	}

	// Build plate (glass, fading out) with a 10 mm grid, a little larger than the model
	const float margin = 14.0f, step = 10.0f;
	const float w = (mx[0] - mn[0]) / 2 + margin, h = (mx[1] - mn[1]) / 2 + margin;
	std::vector<float> pts;
	for (float x = -std::floor(w / step) * step; x <= w; x += step)
		pts.insert(pts.end(), {x, -h, -0.05f, x, h, -0.05f});
	for (float y = -std::floor(h / step) * step; y <= h; y += step)
		pts.insert(pts.end(), {-w, y, -0.05f, w, y, -0.05f});
	const size_t gv = pts.size() / 3;
	g->grid = new_vb(gv, false);
	for (size_t i = 0; i < gv; i++) {
		vec3_set(&g->grid->points[i], pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2]);
		g->grid->colors[i] = pack(0.62f, 0.64f, 0.68f);
	}
	g->grid_vertices = static_cast<uint32_t>(gv);
	g->plate = new_vb(4, false);
	const float corners[4][2] = {{-w, -h}, {w, -h}, {-w, h}, {w, h}};
	for (int i = 0; i < 4; i++) {
		vec3_set(&g->plate->points[i], corners[i][0], corners[i][1], -0.06f);
		g->plate->colors[i] = 0xFFFFFFFFu;
	}
	g->plate_w = w;
	g->plate_h = h;

	// Bounding sphere of the model and the visible part of the plate (it fades out towards its edge) keeps the size
	// constant while rotating
	const float vw = (mx[0] - mn[0]) / 2 + 6, vh = (mx[1] - mn[1]) / 2 + 6;
	g->radius = std::hypot(2 * vw, 2 * vh, mx[2] - std::min(0.0f, mn[2])) / 2 + 2;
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
		colors.push_back(parse_hex(c).value_or(RGB{}));
	out.geometry = build_geometry(*tp, colors, r.tower, *r.cancel);
	out.what = out.geometry ? Prepared::New : Prepared::None;
	return out;
}

// No exception may reach the graphics thread from the worker (it would terminate OBS)
Prepared prepare(Request r)
{
	try {
		filmanh::CancelScope scope(r.cancel);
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
	bool motion = true;    // slow camera drift (height and distance)
	bool closeup = true;   // now and then close to the nozzle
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
	CancelFlag cancel = filmanh::make_cancel();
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
	gs_vertbuffer_t *tubes = nullptr;
	gs_indexbuffer_t *tube_ib = nullptr;
	gs_vertbuffer_t *ghost = nullptr;
	gs_vertbuffer_t *plate = nullptr;
	uint32_t vertices = 0, grid_vertices = 0, tube_indices = 0, ghost_vertices = 0;
	std::vector<uint32_t> layer_end, tube_layer_end, ghost_layer_end;
	float plate_w = 1, plate_h = 1;
	double time = 0;        // seconds, for the animations (double: OBS may run for weeks)
	int done_layers = 0;    // layers drawn solid
	int hot_layer = -1;     // layer being printed (0-based), drawn glowing; -1 = none
	float finale = -1;      // seconds into the finale (the print rebuilt once), -1 = not playing
	float finale_spin = 0;  // extra rotation of the finale (degrees)
	int64_t finished_ms = 0; // when the finale started (the model stays a while after it)
	int seen_preview = 0;
	// Close-up of the nozzle
	std::vector<Piece> pieces;
	std::vector<double> len_from; // path length from the start of layer i to the end of the print
	double shot = 0;              // seconds in the overview/close-up cycle
	float closeup = 0;            // 0 = overview, 1 = close to the nozzle
	int prog_layer = -1;          // layer the estimate belongs to
	double layer_started = -1;    // time the layer was seen (to begin, if layer_whole; -1 = not seen)
	bool layer_whole = false;     // seen from its start: its duration may be measured
	double paused_at = -1;        // pause began (the paused time doesn't count into the layer)
	double rate = 0;              // measured path speed (mm/s, averaged over layers)
	int rate_samples = 0;
	float drawn = 0;              // estimated path length printed in the current layer (mm)
	float speed = 0;              // path speed used for it (mm/s)
	uint32_t cut_piece = 0;       // first piece not yet complete
	float head[3] = {}, head_dir[3] = {1, 0, 0};
	uint32_t head_color = 0;
	float follow[3] = {};         // smoothed camera target near the nozzle
	bool head_valid = false, follow_valid = false;
	gs_vertbuffer_t *dyn = nullptr; // partial piece, nozzle and beam (updated every frame)
	gs_indexbuffer_t *dyn_ib = nullptr;
	float radius = 1, target_z = 0;
	float half_x = 1, half_y = 1, z_min = 0, z_max = 1;
	std::vector<float> outline;
	uint32_t printed = 0;
	bool visible = false;
	bool rendered = false;
	gs_texrender_t *texrender = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *p_tint = nullptr, *p_opacity = nullptr;
	gs_eparam_t *p_cam_pos = nullptr, *p_cam_right = nullptr, *p_cam_up = nullptr, *p_radius = nullptr;
	gs_eparam_t *p_px_size = nullptr, *p_mirror = nullptr, *p_fade = nullptr, *p_glow = nullptr;
	gs_eparam_t *p_plate = nullptr, *p_scan = nullptr, *p_light = nullptr, *p_gloss = nullptr;
	gs_texture_t *light_map = nullptr, *gloss_map = nullptr; // matcaps baked in Blender
	// Values for all techniques of this frame; OBS clears effect values after every technique, so each draw sets them
	struct Frame {
		vec3 cam_pos, cam_right, cam_up;
		vec4 plate, scan;
		float px_size = 0.001f, fade = 6;
	} frame;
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
	for (gs_vertbuffer_t *vb : {m->lines, m->grid, m->tubes, m->ghost, m->plate})
		if (vb)
			gs_vertexbuffer_destroy(vb);
	if (m->tube_ib)
		gs_indexbuffer_destroy(m->tube_ib);
}

void drop_geometry(Model *m)
{
	if (m->lines || m->grid || m->tubes || m->tube_ib || m->ghost || m->plate) {
		obs_enter_graphics();
		destroy_buffers(m);
		obs_leave_graphics();
	}
	m->lines = m->grid = m->tubes = m->ghost = m->plate = nullptr;
	m->tube_ib = nullptr;
	m->vertices = m->grid_vertices = m->tube_indices = m->ghost_vertices = 0;
	m->layer_end.clear();
	m->tube_layer_end.clear();
	m->ghost_layer_end.clear();
	m->outline.clear();
	m->pieces.clear();
	m->len_from.clear();
	m->prog_layer = -1;
	m->paused_at = -1;
	m->layer_whole = false;
	m->rate = 0; // another print has its own pace
	m->rate_samples = 0;
	m->head_valid = false;
	m->follow_valid = false;
	m->finale = -1;
	m->finished_ms = 0;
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
	st.motion = obs_data_get_bool(s, "motion");
	st.closeup = obs_data_get_bool(s, "closeup");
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
	obs_data_set_default_bool(s, "motion", true);
	obs_data_set_default_bool(s, "closeup", true);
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
	obs_properties_add_bool(view, "motion", T("Model.Motion"));
	obs_properties_add_bool(view, "closeup", T("Model.Closeup"));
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
	Geometry &g = *r.geometry;
	obs_enter_graphics();
	destroy_buffers(m);
	auto upload = [](gs_vb_data *&d) {
		gs_vertbuffer_t *vb = d ? gs_vertexbuffer_create(d, 0) : nullptr;
		d = nullptr; // the buffer owns the data now (OBS frees it even if creation fails)
		return vb;
	};
	m->lines = upload(g.lines);
	m->grid = upload(g.grid);
	m->tubes = upload(g.tubes);
	m->ghost = upload(g.ghost);
	m->plate = upload(g.plate);
	m->tube_ib = g.tube_indices ? gs_indexbuffer_create(GS_UNSIGNED_LONG, g.tube_indices, g.tube_index_count, 0)
				    : nullptr;
	g.tube_indices = nullptr; // owned (and freed) by OBS now
	obs_leave_graphics();
	if (!m->tubes || !m->tube_ib) { // tubes failed: nothing to draw them with
		obs_enter_graphics();
		if (m->tubes)
			gs_vertexbuffer_destroy(m->tubes);
		if (m->tube_ib)
			gs_indexbuffer_destroy(m->tube_ib);
		obs_leave_graphics();
		m->tubes = nullptr;
		m->tube_ib = nullptr;
	}
	m->vertices = m->lines ? g.vertices : 0;
	m->grid_vertices = m->grid ? g.grid_vertices : 0;
	m->tube_indices = m->tubes ? g.tube_index_count : 0;
	m->ghost_vertices = m->ghost ? g.ghost_vertices : 0;
	m->layer_end = std::move(g.layer_end);
	m->tube_layer_end = std::move(g.tube_layer_end);
	m->ghost_layer_end = std::move(g.ghost_layer_end);
	m->plate_w = g.plate_w;
	m->plate_h = g.plate_h;
	m->radius = r.geometry->radius;
	m->target_z = r.geometry->target_z;
	m->half_x = r.geometry->half_x;
	m->half_y = r.geometry->half_y;
	m->z_min = r.geometry->z_min;
	m->z_max = r.geometry->z_max;
	m->outline = std::move(r.geometry->outline);
	m->pieces = m->tubes ? std::move(r.geometry->pieces) : std::vector<Piece>();
	m->len_from.assign(m->tube_layer_end.size() + 1, 0.0);
	if (!m->pieces.empty())
		for (size_t l = m->tube_layer_end.size(); l-- > 0;) {
			const uint32_t a = l == 0 ? 0 : m->tube_layer_end[l - 1] / 6, b = m->tube_layer_end[l] / 6;
			m->len_from[l] = m->len_from[l + 1] + (b > a && b <= m->pieces.size() ? m->pieces[b - 1].cum : 0.0f);
		}
	m->prog_layer = -1;
	m->file = r.file;
	m->toolpath = r.toolpath;
	m->slice_colors = r.slice_colors;
	m->colors = std::move(r.colors);
	m->key = r.key;
}

// Pieces [first, end) of a layer
std::pair<uint32_t, uint32_t> layer_pieces(const Model *m, int layer)
{
	if (layer < 0 || size_t(layer) >= m->tube_layer_end.size())
		return {0, 0};
	const uint32_t n = uint32_t(m->pieces.size());
	const uint32_t a = std::min(n, layer == 0 ? 0 : m->tube_layer_end[size_t(layer) - 1] / 6);
	const uint32_t b = std::min(n, m->tube_layer_end[size_t(layer)] / 6);
	return {a, std::max(a, b)};
}

// First piece of [a, b) whose end lies at or beyond this path length
uint32_t piece_at(const Model *m, uint32_t a, uint32_t b, float len)
{
	const auto it = std::lower_bound(m->pieces.begin() + a, m->pieces.begin() + b, len,
					 [](const Piece &x, float v) { return x.cum < v; });
	return std::min(uint32_t(it - m->pieces.begin()), b > a ? b - 1 : a);
}

// Where the nozzle is in the current layer. The printer reports only the layer: the path speed is measured over
// the layers watched from start to end (until then taken from the remaining time), and the estimate stops just
// before the layer's end until the printer reports the next one.
void estimate_nozzle(Model *m, const filmanh::Printer *p)
{
	const int hot = m->hot_layer;
	const auto [a, b] = layer_pieces(m, hot);
	if (!p || p->state != "RUNNING" || hot < 0 || m->finale >= 0 || b <= a) {
		m->head_valid = false;
		if (p && p->state == "PAUSE" && m->paused_at < 0)
			m->paused_at = m->time;
		if (!p || !p->printing())
			m->prog_layer = -1;
		return;
	}
	if (m->paused_at >= 0) { // running again: the pause is not printing time
		if (m->layer_started >= 0)
			m->layer_started += m->time - m->paused_at;
		m->paused_at = -1;
	}
	const float len = m->pieces[b - 1].cum;
	if (hot != m->prog_layer) {
		const bool next = m->prog_layer >= 0 && hot == m->prog_layer + 1;
		if (next && m->layer_whole && m->layer_started >= 0) {
			const auto [pa, pb] = layer_pieces(m, m->prog_layer);
			const double d = m->time - m->layer_started, before = pb > pa ? m->pieces[pb - 1].cum : 0.0f;
			if (d > 1.5 && before > 1) {
				const double v = before / d;
				m->rate = m->rate_samples ? std::exp(0.65 * std::log(m->rate) + 0.35 * std::log(v)) : v;
				m->rate_samples++;
			}
		}
		// A layer already underway when first seen is drawn from now on but not measured
		m->layer_started = m->time;
		m->layer_whole = next;
		m->prog_layer = hot;
		m->drawn = 0;
	}
	double rate = m->rate_samples >= 2 ? m->rate : 0;
	if (rate <= 0 && p->remaining_min && *p->remaining_min > 0 && size_t(hot) < m->len_from.size())
		rate = m->len_from[size_t(hot)] / (double(*p->remaining_min) * 60.0);
	if (rate <= 0)
		rate = m->rate > 0 ? m->rate : 8.0;
	if (m->layer_started < 0)
		m->layer_started = m->time;
	const float since = float(m->time - m->layer_started);
	m->drawn = std::max(m->drawn, float(std::min<double>(len * kHoldShare, since * rate)));
	m->speed = float(rate);

	const uint32_t j = piece_at(m, a, b, m->drawn);
	const Piece &pc = m->pieces[j];
	const float prev = j > a ? m->pieces[j - 1].cum : 0.0f;
	const float f = std::clamp((m->drawn - prev) / std::max(1e-4f, pc.cum - prev), 0.0f, 1.0f);
	float d[3], dl = 0;
	for (int k = 0; k < 3; k++) {
		m->head[k] = pc.a[k] + (pc.b[k] - pc.a[k]) * f;
		d[k] = pc.b[k] - pc.a[k];
		dl += d[k] * d[k];
	}
	dl = std::sqrt(dl);
	if (dl > 1e-5f)
		for (int k = 0; k < 3; k++)
			m->head_dir[k] = d[k] / dl;
	m->head_color = pc.color;
	m->cut_piece = j;
	m->head_valid = true;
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
	m->time += seconds;
	m->rendered = false;
	const int64_t now = now_ms();
	if (const int pv = g_finale_preview.load(); pv != m->seen_preview) {
		m->seen_preview = pv;
		if ((m->tubes || m->lines) && !st.complete) {
			m->finale = 0;
			m->finale_spin = 0;
		}
	}
	// Finale: one fast turn while the print rebuilds
	float spin = 0;
	if (m->finale >= 0) {
		m->finale += seconds;
		const float u = std::clamp(m->finale / kFinaleSeconds, 0.0f, 1.0f);
		const float before = m->finale_spin;
		m->finale_spin = 360.0f * (u * u * (3 - 2 * u)); // smoothstep: speeds up, then settles
		spin = m->finale_spin - before;
		if (m->finale >= kFinaleSeconds) {
			m->finale = -1;
			m->finale_spin = 0;
		}
	}
	const float near = m->closeup * m->closeup * (3 - 2 * m->closeup);
	m->angle = std::fmod(m->angle + st.speed * seconds * (1.0f - 0.7f * near) + spin + 360.0f, 360.0f);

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
		// Print finished while we watched: play the finale (only with a model, not for the thumbnail)
		if (was && p->state == "FINISH" && !st.complete && (m->tubes || m->lines) && finale_enabled()) {
			m->finale = 0;
			m->finale_spin = 0;
			m->finished_ms = now;
			blog(LOG_INFO, "[filmanh] 3D-Modell: Finale");
		}
		m->seen_state = p->state;
		if (is && !p->job.empty())
			m->seen_job = p->job;
	}

	const bool printing = p && p->connected && p->printing();
	const bool finished = p && (p->state == "FINISH" || p->state == "FAILED");
	const int total = p && p->total_layers ? *p->total_layers : 0;
	// After the finale the finished model stays a while (the stream usually ends meanwhile)
	const bool after_finale = m->finished_ms && now - m->finished_ms < kAfterFinaleMs && p && p->state == "FINISH";
	const bool wanted = total > 0 && (printing || (finished && (!st.only_printing || after_finale)));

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

	// Layers: done ones solid, the current one glowing
	const int layers = int(std::max(m->tube_layer_end.size(), m->layer_end.size()));
	int done = 0, hot = -1;
	if (layers > 0 && p) {
		if (p->state == "FINISH")
			done = layers;
		else if (p->state != "PREPARE" && p->layer && *p->layer > 0) {
			hot = std::min(*p->layer, layers) - 1;
			done = hot;
		}
	}
	if (st.complete) {
		done = layers;
		hot = -1;
	}
	if (m->finale >= 0 && layers > 0) {
		const float u = std::clamp(m->finale / kFinaleBuildSeconds, 0.0f, 1.0f);
		const float e = 1 - (1 - u) * (1 - u); // fast start, calm finish
		done = std::min(layers, int(std::floor(e * float(layers))));
		hot = done < layers ? done : -1;
	}
	m->done_layers = done;
	m->hot_layer = hot;
	estimate_nozzle(m, p);
	// Overview and close-up take turns (the first close-up after a whole overview)
	const bool can_close = st.closeup && !st.complete && !st.fit && m->head_valid;
	m->shot = can_close ? std::fmod(m->shot + seconds, double(kOverviewSeconds + kCloseSeconds)) : 0.0;
	const bool want_close = can_close && std::fmod(m->shot, kOverviewSeconds + kCloseSeconds) >= kOverviewSeconds;
	m->closeup = std::clamp(m->closeup + (want_close ? seconds : -seconds) / kFlySeconds, 0.0f, 1.0f);
	if (m->head_valid) {
		const float k = m->follow_valid ? 1.0f - std::exp(-seconds / 3.5f) : 1.0f; // calm: the nozzle jumps between islands
		for (int a = 0; a < 3; a++)
			m->follow[a] += (m->head[a] - m->follow[a]) * k;
		m->follow_valid = true;
	}
	uint32_t printed = 0;
	if (!m->layer_end.empty() && done > 0)
		printed = m->layer_end[std::min<size_t>(size_t(hot >= 0 ? hot + 1 : done), m->layer_end.size()) - 1];
	m->printed = std::min(printed, m->vertices);
	m->visible = wanted && ((m->lines && m->vertices > 0) || (m->tubes && m->tube_indices > 0));

	// Hidden: free the render target (large, with depth buffer)
	if (!m->visible && m->texrender) {
		obs_enter_graphics();
		gs_texrender_destroy(m->texrender);
		obs_leave_graphics();
		m->texrender = nullptr;
	}
}

struct Camera {
	float pos[3] = {}, right[3] = {}, up[3] = {};
	float px_per_dist = 0.001f; // world size of one target pixel at distance 1
};

// Camera orbits the model center. OBS (OpenGL) looks along -z and flips y for textures, so y points down here.
Camera set_camera(const Model *m, float aspect, uint32_t target_height)
{
	Camera cam;
	const float half_v = kFovDeg * kPi / 360.0f;
	const float half_h = std::atan(std::tan(half_v) * aspect);

	// Slow drift of height and distance, like a camera operator; not for the thumbnail (fixed view)
	const bool drift = m->active.motion && !m->active.complete && !m->active.fit;
	float tilt = std::clamp(m->active.tilt, 0.0f, 89.0f);
	float zoom = 1.0f;
	if (drift) {
		tilt = std::clamp(tilt + 4.5f * float(std::sin(std::fmod(m->time, 53.0) * 2 * kPi / 53.0)), 0.0f, 89.0f);
		zoom = 1.0f + 0.05f * (0.5f - 0.5f * float(std::cos(std::fmod(m->time, 71.0) * 2 * kPi / 71.0)));
	}
	if (m->finale >= 0) { // the finale starts from higher up and settles
		const float u = std::clamp(m->finale / kFinaleSeconds, 0.0f, 1.0f);
		tilt = std::clamp(tilt + 16.0f * (1 - u) * (1 - u), 0.0f, 89.0f);
	}
	// Close-up: steeper look down onto the layer being printed
	const float near = m->follow_valid ? m->closeup * m->closeup * (3 - 2 * m->closeup) : 0.0f;
	tilt += (40.0f - tilt) * near;

	// 0° = view from the front left
	const float yaw = (m->angle + m->active.start - 48.0f) * kPi / 180.0f;
	const float pitch = tilt * kPi / 180.0f;
	// Close-up: between the layer's middle and the nozzle (follows it calmly)
	const float tx = m->follow[0] * 0.5f * near, ty = m->follow[1] * 0.5f * near;
	const float tz = m->target_z + (m->follow[2] - m->target_z) * near;
	// back = target to camera, right = up_world × back, up = back × right
	const float bx = std::cos(pitch) * std::cos(yaw), by = std::cos(pitch) * std::sin(yaw), bz = std::sin(pitch);
	float rx = -by, ry = bx;
	const float rz = 0; // (0,0,1) × back
	const float rl = std::sqrt(rx * rx + ry * ry);
	rx /= rl, ry /= rl;
	const float ux = by * rz - bz * ry, uy = bz * rx - bx * rz, uz = bx * ry - by * rx;

	// Distance from the bounding sphere (constant while rotating), or fit just the model
	float dist = m->radius / std::sin(std::min(half_v, half_h)) * 1.02f * zoom;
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
	if (near > 0) {
		const float view = std::clamp(std::max(m->half_x, m->half_y) * 0.7f, 14.0f, 45.0f);
		const float close = std::min(dist, view / std::sin(std::min(half_v, half_h)));
		dist = std::exp(std::log(dist) + (std::log(close) - std::log(dist)) * near);
	}
	gs_perspective(kFovDeg, aspect, dist / 50.0f, std::max(dist * 4.0f, dist + m->radius * 2.5f));
	const float ex = tx + dist * bx, ey = ty + dist * by, ez = tz + dist * bz;

	matrix4 view;
	vec4_set(&view.x, rx, -ux, bx, 0);
	vec4_set(&view.y, ry, -uy, by, 0);
	vec4_set(&view.z, rz, -uz, bz, 0);
	vec4_set(&view.t, -(rx * ex + ry * ey + rz * ez), (ux * ex + uy * ey + uz * ez), -(bx * ex + by * ey + bz * ez),
		 1);
	gs_matrix_set(&view);

	cam.pos[0] = ex, cam.pos[1] = ey, cam.pos[2] = ez;
	cam.right[0] = rx, cam.right[1] = ry, cam.right[2] = rz;
	cam.up[0] = ux, cam.up[1] = uy, cam.up[2] = uz;
	cam.px_per_dist = 2.0f * std::tan(half_v) / float(std::max<uint32_t>(target_height, 1));
	return cam;
}

void set_frame(Model *m)
{
	const Model::Frame &f = m->frame;
	gs_effect_set_vec3(m->p_cam_pos, &f.cam_pos);
	gs_effect_set_vec3(m->p_cam_right, &f.cam_right);
	gs_effect_set_vec3(m->p_cam_up, &f.cam_up);
	gs_effect_set_float(m->p_radius, kStrandRadius);
	gs_effect_set_float(m->p_px_size, f.px_size);
	gs_effect_set_float(m->p_fade, f.fade);
	gs_effect_set_vec4(m->p_plate, &f.plate);
	gs_effect_set_vec4(m->p_scan, &f.scan);
	gs_effect_set_texture(m->p_light, m->light_map);
	gs_effect_set_texture(m->p_gloss, m->gloss_map);
	gs_effect_set_float(m->p_mirror, 1.0f);
	vec4 g;
	vec4_set(&g, 1, 1, 1, 1);
	gs_effect_set_vec4(m->p_glow, &g);
}

void draw_lines(Model *m, gs_vertbuffer_t *vb, uint32_t start, uint32_t count, const vec4 &tint, float opacity,
		const char *technique = "Draw", gs_draw_mode mode = GS_LINES)
{
	if (!vb || !count)
		return;
	set_frame(m);
	gs_effect_set_vec4(m->p_tint, &tint);
	gs_effect_set_float(m->p_opacity, opacity);
	gs_load_vertexbuffer(vb);
	gs_load_indexbuffer(nullptr);
	while (gs_effect_loop(m->effect, technique))
		gs_draw(mode, start, count);
}

// Index range of layers [from, to) of the tubes
std::pair<uint32_t, uint32_t> tube_range(const Model *m, int from, int to)
{
	const int n = int(m->tube_layer_end.size());
	from = std::clamp(from, 0, n);
	to = std::clamp(to, from, n);
	const uint32_t a = from == 0 ? 0 : m->tube_layer_end[size_t(from) - 1];
	const uint32_t b = to == 0 ? 0 : m->tube_layer_end[size_t(to) - 1];
	return {a, std::max(a, b)};
}

void draw_tubes(Model *m, const char *technique, std::pair<uint32_t, uint32_t> range, float opacity, float mirror,
		float width, const vec4 &glow, gs_vertbuffer_t *vb = nullptr, gs_indexbuffer_t *ib = nullptr)
{
	if (!vb) {
		vb = m->tubes;
		ib = m->tube_ib;
	}
	if (!vb || !ib || range.second <= range.first)
		return;
	vec4 g = glow;
	g.w = width;
	set_frame(m);
	vec4 none;
	vec4_zero(&none);
	gs_effect_set_vec4(m->p_tint, &none);
	gs_effect_set_float(m->p_opacity, opacity);
	gs_effect_set_float(m->p_mirror, mirror);
	gs_effect_set_vec4(m->p_glow, &g);
	gs_load_vertexbuffer(vb);
	gs_load_indexbuffer(ib);
	while (gs_effect_loop(m->effect, technique))
		gs_draw(GS_TRIS, range.first, range.second - range.first);
	gs_load_indexbuffer(nullptr);
}

// Ribbons of the close-up (partial piece, nozzle, beam) in a small buffer rewritten every frame
void set_ribbon(gs_vb_data *d, size_t at, const float a[3], const float b[3], uint32_t color)
{
	float t[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
	float l = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
	if (l < 1e-5f) {
		t[0] = 1, t[1] = 0, t[2] = 0;
		l = 1;
	}
	for (int j = 0; j < 2; j++)
		for (int side = 0; side < 2; side++) {
			const float *q = j ? b : a;
			const size_t v = at + size_t(j) * 2 + size_t(side);
			vec3_set(&d->points[v], q[0], q[1], q[2]);
			vec3_set(&d->normals[v], t[0] / l, t[1] / l, t[2] / l);
			d->normals[v].w = side ? 1.0f : -1.0f;
			d->colors[v] = color;
		}
}

bool update_ribbons(Model *m)
{
	if (!m->dyn) {
		gs_vb_data *d = new_vb(12, true);
		const float z[3] = {0, 0, 0};
		for (size_t r = 0; r < 3; r++)
			set_ribbon(d, r * 4, z, z, 0);
		m->dyn = gs_vertexbuffer_create(d, GS_DYNAMIC);
		auto *idx = static_cast<uint32_t *>(bmalloc(sizeof(uint32_t) * 18));
		for (uint32_t r = 0; r < 3; r++) {
			const uint32_t v = r * 4;
			const uint32_t q[6] = {v, v + 1, v + 2, v + 1, v + 3, v + 2};
			std::memcpy(idx + r * 6, q, sizeof(q));
		}
		m->dyn_ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, idx, 18, 0);
	}
	gs_vb_data *d = m->dyn ? gs_vertexbuffer_get_data(m->dyn) : nullptr;
	if (!d || !m->dyn_ib)
		return false;
	const Piece &pc = m->pieces[m->cut_piece];
	const float *h = m->head, *dir = m->head_dir;
	set_ribbon(d, 0, pc.a, h, pc.color); // the piece being printed, up to the nozzle
	const float tail[3] = {h[0] - dir[0] * 0.4f, h[1] - dir[1] * 0.4f, h[2] - dir[2] * 0.4f};
	set_ribbon(d, 4, tail, h, pc.color); // the nozzle: a short glowing core
	const float lo[3] = {h[0], h[1], h[2] + 0.6f}, hi[3] = {h[0], h[1], h[2] + 10.0f};
	set_ribbon(d, 8, lo, hi, pc.color); // a faint beam above it
	gs_vertexbuffer_flush(m->dyn);
	return true;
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
	const Camera cam = set_camera(m, float(st.width) / float(st.height), cy);

	const gs_cull_mode cull = gs_get_cull_mode();
	gs_set_cull_mode(GS_NEITHER);
	gs_enable_depth_test(true);
	gs_depth_function(GS_LESS);
	gs_blend_state_push();
	vec4 none, ghost;
	vec4_zero(&none);
	vec4_set(&ghost, 0.86f, 0.87f, 0.9f, 0.45f);

	Model::Frame &f = m->frame;
	vec3_set(&f.cam_pos, cam.pos[0], cam.pos[1], cam.pos[2]);
	vec3_set(&f.cam_right, cam.right[0], cam.right[1], cam.right[2]);
	vec3_set(&f.cam_up, cam.up[0], cam.up[1], cam.up[2]);
	f.px_size = cam.px_per_dist;
	f.fade = std::max(6.0f, (m->z_max - m->z_min) * 0.35f);
	vec4_set(&f.plate, m->plate_w, m->plate_h, m->half_x + 3, m->half_y + 3);
	// Scan band of the hologram: slowly up the model, then again
	const float span = std::max(1.0f, m->z_max - m->z_min) + 30.0f;
	vec4_set(&f.scan, m->z_min - 15.0f + float(std::fmod(m->time * 9.0, double(span))), 7.0f, 0.4f, 0);

	if (m->tubes) {
		vec4 hot, halo, holo, grid;
		vec4_set(&hot, 1.0f, 0.36f, 0.07f, 1);
		vec4_set(&halo, 1.0f, 0.30f, 0.05f, 1);
		vec4_set(&holo, 0.30f, 0.46f, 1.0f, 0);
		vec4_set(&grid, 0.42f, 0.55f, 1.0f, 0);

		auto solid = tube_range(m, 0, m->done_layers);
		auto glowing = m->hot_layer >= 0 ? tube_range(m, m->hot_layer, m->hot_layer + 1)
						 : std::pair<uint32_t, uint32_t>{0, 0};
		// Close to the nozzle: the layer appears as it is printed, with a glowing trail behind the nozzle
		const bool nozzle = m->head_valid && m->closeup > 0.5f && update_ribbons(m);
		if (nozzle) {
			const auto [a, b] = layer_pieces(m, m->hot_layer);
			const uint32_t t = piece_at(m, a, b, m->drawn - std::clamp(m->speed * kTrailSeconds, kTrailMinMm, kTrailMaxMm));
			const uint32_t j = std::max(t, m->cut_piece);
			solid = {0, std::min(t, j) * 6};
			glowing = {std::min(t, j) * 6, j * 6};
		}
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (st.plate) {
			// Reflection in the glass, then the plate over it
			draw_tubes(m, "Tube", solid, 0.42f, -1.0f, 1.0f, none);
			draw_lines(m, m->plate, 0, 4, none, 0.62f, "Plate", GS_TRISTRIP);
			draw_lines(m, m->grid, 0, m->grid_vertices, grid, 0.55f, "Grid");
		}
		gs_enable_blending(false);
		draw_tubes(m, "Tube", solid, 1.0f, 1.0f, 1.0f, none);
		draw_tubes(m, "Hot", glowing, 1.0f, 1.0f, 1.12f, hot);
		if (nozzle) {
			draw_tubes(m, "Hot", {0, 6}, 1.0f, 1.0f, 1.12f, hot, m->dyn, m->dyn_ib);
			draw_tubes(m, "Hot", {6, 12}, 1.0f, 1.0f, 2.4f, hot, m->dyn, m->dyn_ib);
		}
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ONE);
		if (st.ghost && m->ghost && !m->ghost_layer_end.empty()) {
			// Close-up: also the outline of the layer still to be filled
			const int from = m->hot_layer >= 0 ? m->hot_layer + (nozzle ? 0 : 1) : m->done_layers;
			if (from < int(m->ghost_layer_end.size())) {
				const uint32_t a = from == 0 ? 0 : m->ghost_layer_end[size_t(from) - 1];
				const float fade = m->finale >= 0 ? std::clamp(1.0f - m->finale / kFinaleBuildSeconds, 0.0f, 1.0f) : 1.0f;
				draw_lines(m, m->ghost, a, m->ghost_vertices - a, holo, 0.2f * fade, "Ghost");
			}
		}
		draw_tubes(m, "Glow", glowing, m->finale >= 0 ? 1.0f : 0.8f, 1.0f, 8.0f, halo);
		if (nozzle) {
			vec4 beam;
			vec4_set(&beam, 1.0f, 0.62f, 0.32f, 1);
			draw_tubes(m, "Glow", {0, 6}, 0.8f, 1.0f, 8.0f, halo, m->dyn, m->dyn_ib);
			draw_tubes(m, "Glow", {6, 12}, 1.0f, 1.0f, 26.0f, halo, m->dyn, m->dyn_ib);
			// The beam marks the nozzle also behind a wall
			gs_enable_depth_test(false);
			draw_tubes(m, "Glow", {12, 18}, 0.3f, 1.0f, 3.0f, beam, m->dyn, m->dyn_ib);
			gs_enable_depth_test(true);
		}
	} else {
		// Very large print: lines. Printed part opaque
		gs_enable_blending(false);
		draw_lines(m, m->lines, 0, m->printed, none, 1.0f);
		// Unprinted part and plate translucent on top
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (st.ghost)
			draw_lines(m, m->lines, m->printed, m->vertices - m->printed, ghost, 0.16f);
		if (st.plate)
			draw_lines(m, m->grid, 0, m->grid_vertices, none, 0.45f);
	}

	gs_blend_state_pop();
	gs_enable_depth_test(false);
	gs_set_cull_mode(cull);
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
	m->seen_preview = g_finale_preview.load();
	model_update(m, settings);
	m->active = m->settings;
	m->cx = m->active.width;
	m->cy = m->active.height;
	char *path = obs_module_file("effects/toolpath.effect");
	obs_enter_graphics();
	char *error = nullptr;
	m->effect = path ? gs_effect_create_from_file(path, &error) : nullptr;
	if (m->effect) {
		auto param = [&](const char *name) { return gs_effect_get_param_by_name(m->effect, name); };
		m->p_tint = param("tint");
		m->p_opacity = param("opacity");
		m->p_cam_pos = param("cam_pos");
		m->p_cam_right = param("cam_right");
		m->p_cam_up = param("cam_up");
		m->p_radius = param("radius");
		m->p_px_size = param("px_size");
		m->p_mirror = param("mirror");
		m->p_fade = param("fade_height");
		m->p_glow = param("glow");
		m->p_plate = param("plate_size");
		m->p_scan = param("scan");
		m->p_light = param("light_map");
		m->p_gloss = param("gloss_map");
	}
	// Matcaps (baked in Blender); without them a plain grey light, so the model never turns black
	auto texture = [](const char *name, uint8_t fallback) {
		char *file = obs_module_file(name);
		gs_texture_t *tex = file ? gs_texture_create_from_file(file) : nullptr;
		bfree(file);
		if (!tex) {
			blog(LOG_WARNING, "[filmanh] 3D-Modell: %s fehlt", name);
			const uint8_t px[4] = {fallback, fallback, fallback, 255};
			const uint8_t *data = px;
			tex = gs_texture_create(1, 1, GS_RGBA, 1, &data, 0);
		}
		return tex;
	};
	m->light_map = texture("design/matcap-licht.png", 200);
	m->gloss_map = texture("design/matcap-glanz.png", 0);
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
	if (m->dyn)
		gs_vertexbuffer_destroy(m->dyn);
	if (m->dyn_ib)
		gs_indexbuffer_destroy(m->dyn_ib);
	if (m->effect)
		gs_effect_destroy(m->effect);
	for (gs_texture_t *t : {m->light_map, m->gloss_map})
		if (t)
			gs_texture_destroy(t);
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
	if (!m || !m->visible || !m->effect || !(m->lines || m->tubes) || !m->file)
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

void model_preview_finale()
{
	g_finale_preview++;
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
