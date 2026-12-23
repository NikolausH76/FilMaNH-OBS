// "FilMaNH Druckerstatus" source: info panel for one printer, rendered into a texture.

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <graphics/graphics.h>

#include "automation.h"
#include "filmanh-client.h"
#include "overlay-render.h"
#include "overlay-source.h"
#include "settings-store.h"
#include "source-props.h"
#include "source-common.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <map>
#include <mutex>
#include <string>

namespace {

using namespace filmanh_obs;
using filmanh::Client;
using filmanh::Link;
using filmanh::Notice;

constexpr const char *kSourceId = "filmanh_printer_status";
// Keep showing the last state this long when FilMaNH stops answering
constexpr int64_t kStaleMs = 60 * 1000;

struct Overlay {
	obs_source_t *source = nullptr;
	std::string locale;

	// update() and the properties run on other threads than tick() (graphics thread)
	std::mutex mutex;
	filmanh::Style style;
	std::string serial;
	bool only_printing = false;
	bool dirty = true;

	// Graphics thread only
	std::string footer; // countdown last drawn
	std::string recent; // last printer that was printing (for "automatic" after the print ends)
	std::map<std::string, int64_t> temps_seen_ms; // last time FilMaNH reported temperatures, per printer
	uint64_t seen_generation = 0;
	float since_render = 0;
	// Progress ring glides to the new value instead of jumping (and counts up when it first appears)
	double shown_percent = -1;
	std::string shown_serial;
	bool animating = false;
	gs_texture_t *texture = nullptr;
	std::atomic<uint32_t> cx{0}, cy{0};
};

void overlay_apply(void *data, obs_data_t *settings)
{
	auto *o = static_cast<Overlay *>(data);
	std::lock_guard<std::mutex> lock(o->mutex);
	filmanh::Style &st = o->style;
	st.scale = static_cast<float>(obs_data_get_int(settings, "scale")) / 100.0f;
	st.light = obs_data_get_int(settings, "theme") == 1;
	st.background_opacity = static_cast<int>(obs_data_get_int(settings, "opacity"));
	// OBS stores colors as 0xAABBGGRR
	const auto abgr = static_cast<uint32_t>(obs_data_get_int(settings, "accent"));
	st.accent = ((abgr & 0xFF) << 16) | (abgr & 0xFF00) | ((abgr >> 16) & 0xFF);
	st.show_name = obs_data_get_bool(settings, "show_name");
	st.show_job = obs_data_get_bool(settings, "show_job");
	st.show_progress = obs_data_get_bool(settings, "show_progress");
	st.show_time = obs_data_get_bool(settings, "show_time");
	st.show_layer = obs_data_get_bool(settings, "show_layer");
	st.show_temps = obs_data_get_bool(settings, "show_temps");
	st.show_ams = obs_data_get_bool(settings, "show_ams");
	st.show_filament = obs_data_get_bool(settings, "show_filament");
	o->serial = obs_data_get_string(settings, "printer");
	o->only_printing = obs_data_get_bool(settings, "only_printing");
	o->dirty = true;
}

void overlay_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	overlay_apply(data, s);
	obs_data_release(s);
}

void overlay_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "printer", "@");
	obs_data_set_default_bool(settings, "only_printing", false);
	for (const char *key : {"show_name", "show_job", "show_progress", "show_time", "show_layer", "show_temps",
				"show_ams", "show_filament"})
		obs_data_set_default_bool(settings, key, true);
	obs_data_set_default_int(settings, "scale", 100);
	obs_data_set_default_int(settings, "theme", 0);
	obs_data_set_default_int(settings, "opacity", 80);
	obs_data_set_default_int(settings, "accent", 0xFFFF9C7C); // #7C9CFF
	obs_data_set_default_bool(settings, "auto_stop", false);
	obs_data_set_default_int(settings, "auto_stop_delay", 2);
	obs_data_set_default_bool(settings, "auto_stop_failed", false);
	obs_data_set_default_bool(settings, "auto_stop_recording", false);
	obs_data_set_default_bool(settings, "scene_switch", false);
	obs_data_set_default_bool(settings, "scene_only_live", true);
	obs_data_set_default_int(settings, "scene_finished_delay", 30);
	for (const char *key : {"scene_printing", "scene_problem", "scene_finished"})
		obs_data_set_default_string(settings, key, "");
}

std::string clock_text(int64_t ms)
{
	const int64_t s = (ms + 999) / 1000;
	char buf[32];
	snprintf(buf, sizeof(buf), "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
	return buf;
}

obs_properties_t *overlay_properties(void *data)
{
	return source_properties(static_cast<Overlay *>(data)->source, settings::kStatus);
}

// Settings in the FilMaNH window
obs_properties_t *overlay_settings(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	obs_properties_t *show = obs_properties_create();
	obs_properties_add_bool(show, "only_printing", T("Show.OnlyWhilePrinting"));
	obs_properties_add_bool(show, "show_name", T("Show.Name"));
	obs_properties_add_bool(show, "show_job", T("Show.Job"));
	obs_properties_add_bool(show, "show_progress", T("Show.Progress"));
	obs_properties_add_bool(show, "show_time", T("Show.Time"));
	obs_properties_add_bool(show, "show_layer", T("Show.Layer"));
	obs_properties_add_bool(show, "show_temps", T("Show.Temps"));
	obs_properties_add_bool(show, "show_ams", T("Show.Ams"));
	obs_properties_add_bool(show, "show_filament", T("Show.Filament"));
	obs_properties_add_group(props, "group_show", T("Group.Show"), OBS_GROUP_NORMAL, show);

	obs_properties_t *look = obs_properties_create();
	p = obs_properties_add_int_slider(look, "scale", T("Look.Scale"), 50, 300, 5);
	obs_property_int_set_suffix(p, " %");
	p = obs_properties_add_int_slider(look, "opacity", T("Look.Opacity"), 0, 100, 5);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_group(props, "group_look", T("Group.Look"), OBS_GROUP_NORMAL, look);
	return props;
}

void overlay_tick(void *data, float seconds)
{
	auto *o = static_cast<Overlay *>(data);
	Client &client = Client::shared();
	const uint64_t generation = client.generation();
	o->since_render += seconds;

	const filmanh::Status status = client.status();

	const auto snap = client.snapshot();
	const bool fresh = snap && (status.link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	std::string footer;
	if (auto left = automation::countdown_ms())
		footer = fill(T("AutoStop.Countdown"), {{"time", clock_text(*left)}});

	if (!obs_source_showing(o->source))
		return;
	const bool footer_changed = footer != o->footer;
	o->footer = footer;

	filmanh::Style style;
	std::string serial;
	bool only_printing;
	{
		std::lock_guard<std::mutex> lock(o->mutex);
		// Also redraw periodically so a stale state gets replaced
		// While the ring glides: about 30 redraws per second are enough
		const bool animate_now = o->animating && o->since_render >= 1.0f / 30;
		if (!o->dirty && !footer_changed && !animate_now && generation == o->seen_generation &&
		    o->since_render < 10.0f)
			return;
		o->dirty = false;
		style = o->style;
		serial = o->serial;
		only_printing = o->only_printing;
	}
	o->seen_generation = generation;
	const float elapsed = o->since_render;
	o->since_render = 0;

	filmanh::Scene scene;
	scene.locale = o->locale;
	scene.footer = footer;
	if (fresh) {
		scene.snapshot = snap.get();
		scene.printer = snap->pick(serial, o->recent);
		if (scene.printer && (scene.printer->nozzle_temp_c || scene.printer->bed_temp_c))
			o->temps_seen_ms[scene.printer->serial] = snap->received_ms;
		if (scene.printer) {
			const auto it = o->temps_seen_ms.find(scene.printer->serial);
			scene.temps_known = it != o->temps_seen_ms.end() && snap->received_ms - it->second < 5 * 60 * 1000;
		}
		scene.now_ms = snap->received_ms;
		if (!scene.printer)
			scene.notice = Notice::NoPrinter;
		else if (scene.printer->connected && scene.printer->printing())
			o->recent = scene.printer->serial;
	} else {
		switch (status.link) {
		case Link::Unpaired:
			scene.notice = Notice::Unpaired;
			break;
		case Link::Connecting:
		case Link::Online:
			scene.notice = Notice::Connecting;
			break;
		case Link::Unreachable:
			scene.notice = Notice::Unreachable;
			break;
		case Link::Revoked:
			scene.notice = Notice::Revoked;
			break;
		case Link::Foreign:
			scene.notice = Notice::Foreign;
			break;
		}
	}

	const filmanh::Printer *pr = scene.printer;
	if (pr && pr->connected && pr->printing() && pr->state != "PREPARE" && pr->percent) {
		const double target = std::clamp(*pr->percent, 0, 100);
		if (o->shown_percent < 0 || o->shown_serial != pr->serial)
			o->shown_percent = 0;
		o->shown_serial = pr->serial;
		const double rest = target - o->shown_percent;
		// Exponential approach, about 1.5 s for any distance
		o->shown_percent += rest * (1.0 - std::exp(-5.0 * std::min(elapsed, 0.25f)));
		o->animating = std::fabs(target - o->shown_percent) > 0.05;
		if (!o->animating)
			o->shown_percent = target;
		scene.shown_percent = o->shown_percent;
	} else {
		o->shown_percent = -1;
		o->animating = false;
	}

	// "Only while printing" still shows a running countdown
	const bool visible = !only_printing || !footer.empty() ||
			     (scene.printer && scene.printer->connected && scene.printer->printing());
	filmanh::Bitmap bmp;
	if (visible)
		bmp = filmanh::render_overlay(scene, style, [](const char *key) { return obs_module_text(key); });

	obs_enter_graphics();
	if (!bmp.width) {
		if (o->texture)
			gs_texture_destroy(o->texture);
		o->texture = nullptr;
		o->cx = 0;
		o->cy = 0;
	} else if (o->texture && o->cx == (uint32_t)bmp.width && o->cy == (uint32_t)bmp.height) {
		gs_texture_set_image(o->texture, bmp.bgra.data(), bmp.width * 4, false);
	} else {
		if (o->texture)
			gs_texture_destroy(o->texture);
		const uint8_t *pixels = bmp.bgra.data();
		o->texture = gs_texture_create(bmp.width, bmp.height, GS_BGRA, 1, &pixels, GS_DYNAMIC);
		o->cx = o->texture ? bmp.width : 0;
		o->cy = o->texture ? bmp.height : 0;
	}
	obs_leave_graphics();
}

void overlay_render(void *data, gs_effect_t *effect)
{
	auto *o = static_cast<Overlay *>(data);
	if (!o->texture)
		return;
	// Like the OBS image source: premultiplied alpha, sRGB colors
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
	gs_effect_set_texture_srgb(image, o->texture);
	gs_draw_sprite(o->texture, 0, o->cx, o->cy);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

void *overlay_create(obs_data_t *settings, obs_source_t *source)
{
	auto *o = new Overlay();
	o->source = source;
	const char *locale = obs_get_locale();
	o->locale = locale ? locale : "";
	overlay_update(o, settings);
	return o;
}

void overlay_destroy(void *data)
{
	auto *o = static_cast<Overlay *>(data);
	if (o->texture) {
		obs_enter_graphics();
		gs_texture_destroy(o->texture);
		obs_leave_graphics();
	}
	delete o;
}

} // namespace

void register_overlay_source()
{
	settings::register_kind({kSourceId, settings::kStatus, overlay_defaults, overlay_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_TEXT;
	info.get_name = [](void *) { return T("SourceName"); };
	info.create = overlay_create;
	info.destroy = overlay_destroy;
	info.update = overlay_update;
	info.get_defaults = overlay_defaults;
	info.get_properties = overlay_properties;
	info.get_width = [](void *data) -> uint32_t { return static_cast<Overlay *>(data)->cx; };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Overlay *>(data)->cy; };
	info.video_tick = overlay_tick;
	info.video_render = overlay_render;
	obs_register_source(&info);
}
