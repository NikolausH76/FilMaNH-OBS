// FilMaNH Kamera: the live picture of the printer shown (the common one or its own), fetched through FilMaNH – no
// camera address, access code or format to enter. Plays through a private OBS media source fed by the local relay.

#include "camera-source.h"

#include "camera-relay.h"
#include "filmanh-client.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"

#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>

using namespace filmanh_obs;

namespace {

constexpr const char *kSourceId = "filmanh_camera";
constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kCheckMs = 1000;
constexpr int64_t kStallMs = 6000;  // no data this long: the frozen frame is dimmed and a notice shows
constexpr float kDimSeconds = 0.6f; // fade of the dimming
constexpr float kDimmed = 0.62f;    // how dark the frozen frame gets

// Camera sources whose picture hangs, and since when (the notice stays while any of them hangs)
std::mutex g_stall_mutex;
std::map<const void *, int64_t> g_stalled;

void set_stalled(const void *c, int64_t since)
{
	std::lock_guard<std::mutex> lock(g_stall_mutex);
	if (since)
		g_stalled[c] = since;
	else
		g_stalled.erase(c);
}

struct Camera {
	std::mutex mutex; // printer and recent: the window reads them on the UI thread
	obs_source_t *source = nullptr;
	obs_source_t *child = nullptr; // private ffmpeg_source
	std::string printer;            // setting: serial, "" = automatic
	std::string recent;             // last printer that was printing (automatic after the print ends)
	std::string serial, type;       // what the child plays ("" = nothing); graphics thread
	std::atomic<bool> showing{false}; // a picture is playing (read on other threads for the size)
	int64_t next_check = 0;
	int64_t on_air_since = 0; // when the picture last went on air (data counts only after that)
	int64_t stalled_since = 0;
	float dim = 0;            // 0 … 1
	gs_effect_t *solid = nullptr;
};

// Plays this printer's picture (empty serial: nothing)
void play(Camera *c, const std::string &serial, const std::string &type)
{
	if (serial == c->serial && type == c->type)
		return;
	if (!c->child)
		return;
	const std::string url = serial.empty() || type.empty() ? std::string() : camera_relay::url(serial);
	if (!serial.empty() && !type.empty() && url.empty())
		return; // relay not available: try again on the next check
	c->serial = serial;
	c->type = type;
	c->showing = !url.empty();
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", false);
	obs_data_set_string(s, "input", url.c_str());
	obs_data_set_string(s, "input_format", type == "h264" ? "h264" : "mpjpeg");
	// No timestamps in the raw stream: take the arrival time, and do not buffer ahead
	obs_data_set_string(s, "ffmpeg_options", "use_wallclock_as_timestamps=1 fflags=nobuffer");
	obs_data_set_int(s, "reconnect_delay_sec", 2);
	obs_data_set_int(s, "buffering_mb", 1);
	obs_data_set_bool(s, "hw_decode", true);
	// The camera only runs while the picture is on air (FilMaNH turns it off again without viewers)
	obs_data_set_bool(s, "close_when_inactive", true);
	obs_data_set_bool(s, "restart_on_activate", true);
	obs_data_set_bool(s, "clear_on_media_end", url.empty());
	obs_data_set_bool(s, "looping", false);
	obs_source_update(c->child, s);
	obs_data_release(s);
	if (!url.empty())
		blog(LOG_INFO, "[filmanh] Kamera: %s-Bild über FilMaNH", type.c_str());
}

// The printer this source shows, from a fresh snapshot (nullptr: none)
const filmanh::Printer *shown(const filmanh::Snapshot *snap, Camera *c)
{
	std::lock_guard<std::mutex> lock(c->mutex);
	const filmanh::Printer *p = snap ? snap->pick(c->printer, c->recent) : nullptr;
	if (p && p->connected && p->printing())
		c->recent = p->serial;
	return p;
}

// The picture stalls (the media source keeps the last frame): dim it and report it, until data flows again
void watch_stall(Camera *c, int64_t now, float seconds)
{
	const bool on_air = c->showing.load() && obs_source_active(c->source);
	if (!on_air) {
		c->on_air_since = 0;
	} else if (!c->on_air_since) {
		c->on_air_since = now;
	}
	bool stalled = false;
	if (on_air && !c->serial.empty()) {
		const int64_t since = camera_relay::since_data_ms(c->serial);
		const int64_t quiet = since < 0 ? now - c->on_air_since : std::min(since, now - c->on_air_since);
		stalled = quiet > kStallMs;
	}
	if (stalled && !c->stalled_since) {
		c->stalled_since = now;
		set_stalled(c, now);
		blog(LOG_INFO, "[filmanh] Kamera: Bild hängt – abgedunkelt, Hinweis an");
	} else if (!stalled && c->stalled_since) {
		c->stalled_since = 0;
		set_stalled(c, 0);
		if (on_air)
			blog(LOG_INFO, "[filmanh] Kamera: Bild läuft wieder");
	}
	c->dim = std::clamp(c->dim + (stalled ? seconds : -seconds) / kDimSeconds, 0.0f, 1.0f);
}

void camera_tick(void *data, float seconds)
{
	auto *c = static_cast<Camera *>(data);
	const int64_t now = now_ms();
	watch_stall(c, now, seconds);
	if (now < c->next_check)
		return;
	c->next_check = now + kCheckMs;
	const auto snap = filmanh::Client::shared().snapshot();
	const bool fresh = snap && (filmanh::Client::shared().status().link == filmanh::Link::Online ||
				    now - snap->received_ms < kStaleMs);
	// Briefly unreachable: the last state stays fresh for a minute and the picture with it. Longer, or no longer
	// paired: no picture (a frozen frame on air would look like a live one).
	const filmanh::Printer *p = fresh ? shown(snap.get(), c) : nullptr;
	if (p && p->connected && !p->camera.empty()) {
		// What actually arrives decides the format (a wrong one makes the media source fail and retry)
		const std::string delivered = camera_relay::delivered_type(p->serial);
		play(c, p->serial, delivered.empty() ? p->camera : delivered);
	}
	else
		play(c, "", "");
}

void camera_apply(void *data, obs_data_t *s)
{
	auto *c = static_cast<Camera *>(data);
	const std::string printer = obs_data_get_string(s, "printer");
	std::lock_guard<std::mutex> lock(c->mutex);
	if (printer != c->printer) {
		c->printer = printer;
		c->next_check = 0;
	}
}

void camera_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	camera_apply(data, s);
	obs_data_release(s);
}

void camera_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "printer", "@");
}

void *camera_create(obs_data_t *settings, obs_source_t *source)
{
	auto *c = new Camera;
	c->source = source;
	c->solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", false);
	obs_data_set_string(s, "input", "");
	c->child = obs_source_create_private("ffmpeg_source", "FilMaNH Kamera (intern)", s);
	obs_data_release(s);
	if (!c->child)
		blog(LOG_WARNING, "[filmanh] Kamera: Medienquelle von OBS fehlt");
	camera_update(c, settings);
	return c;
}

void camera_destroy(void *data)
{
	auto *c = static_cast<Camera *>(data);
	set_stalled(c, 0);
	obs_source_release(c->child);
	delete c;
}

void camera_render(void *data, gs_effect_t *)
{
	auto *c = static_cast<Camera *>(data);
	if (!c->child || !c->showing.load())
		return;
	obs_source_video_render(c->child);
	// Frozen frame: darker, so nobody takes it for live
	const uint32_t w = obs_source_get_width(c->child), h = obs_source_get_height(c->child);
	if (c->dim > 0 && c->solid && w && h) {
		const float t = c->dim * c->dim * (3 - 2 * c->dim);
		vec4 color;
		vec4_set(&color, 0.02f, 0.03f, 0.06f, kDimmed * t);
		gs_blend_state_push();
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		gs_effect_set_vec4(gs_effect_get_param_by_name(c->solid, "color"), &color);
		while (gs_effect_loop(c->solid, "Solid"))
			gs_draw_sprite(nullptr, 0, w, h);
		gs_blend_state_pop();
	}
}

uint32_t camera_width(void *data)
{
	auto *c = static_cast<Camera *>(data);
	return c->child && c->showing.load() ? obs_source_get_width(c->child) : 0;
}

uint32_t camera_height(void *data)
{
	auto *c = static_cast<Camera *>(data);
	return c->child && c->showing.load() ? obs_source_get_height(c->child) : 0;
}

void camera_enum(void *data, obs_source_enum_proc_t cb, void *param)
{
	auto *c = static_cast<Camera *>(data);
	if (c->child)
		cb(c->source, c->child, param);
}

// Settings in the FilMaNH window: only what is shown (the printer comes from there)
obs_properties_t *camera_settings(void *data)
{
	auto *c = static_cast<Camera *>(data);
	obs_properties_t *props = obs_properties_create();
	const auto snap = filmanh::Client::shared().snapshot();
	const filmanh::Printer *p = shown(snap.get(), c);
	std::string text;
	obs_text_info_type type = OBS_TEXT_INFO_NORMAL;
	if (!p) {
		text = T("Camera.NoPrinter");
		type = OBS_TEXT_INFO_WARNING;
	} else {
		const std::string name = p->name.empty() ? p->model : p->name;
		if (!p->camera.empty())
			text = fill(T("Camera.Showing"), {{"printer", name}});
		else {
			text = fill(T("Camera.None"), {{"printer", name}});
			type = OBS_TEXT_INFO_WARNING;
		}
	}
	obs_property_t *info = obs_properties_add_text(props, "camera_info", text.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(info, type);
	obs_property_text_set_info_word_wrap(info, true);
	return props;
}

obs_properties_t *camera_properties(void *data)
{
	return source_properties(static_cast<Camera *>(data)->source, settings::kCamera);
}

} // namespace

int64_t filmanh_obs::camera::stalled_since_ms()
{
	std::lock_guard<std::mutex> lock(g_stall_mutex);
	int64_t first = 0;
	for (const auto &[c, since] : g_stalled)
		if (!first || since < first)
			first = since;
	return first;
}

void register_camera_source()
{
	settings::register_kind({kSourceId, settings::kCamera, camera_defaults, camera_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	info.get_name = [](void *) { return T("Camera.SourceName"); };
	info.create = camera_create;
	info.destroy = camera_destroy;
	info.update = camera_update;
	info.get_defaults = camera_defaults;
	info.get_properties = camera_properties;
	info.get_width = camera_width;
	info.get_height = camera_height;
	info.video_tick = camera_tick;
	info.video_render = camera_render;
	info.enum_active_sources = camera_enum;
	info.enum_all_sources = camera_enum;
	obs_register_source(&info);
}
