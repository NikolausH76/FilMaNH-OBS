// "FilMaNH Druckerstatus" source: info panel for one printer, rendered into a texture.

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <graphics/graphics.h>

#include "auto-stop.h"
#include "clipboard-link.h"
#include "filmanh-client.h"
#include "job-files.h"
#include "overlay-render.h"
#include "overlay-source.h"
#include "pairing-task.h"
#include "scene-switch.h"
#include "source-common.h"

#include <algorithm>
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
// How long the pair/unpair message stays in the properties
constexpr int64_t kMessageMs = 3 * 60 * 1000;

std::string trim(const std::string &s)
{
	const char *ws = " \t\r\n";
	auto a = s.find_first_not_of(ws);
	if (a == std::string::npos)
		return {};
	return s.substr(a, s.find_last_not_of(ws) - a + 1);
}

struct Overlay {
	obs_source_t *source = nullptr;
	std::string locale;

	// update() and the properties run on other threads than tick() (graphics thread)
	std::mutex mutex;
	filmanh::Style style;
	std::string serial;
	bool only_printing = false;
	bool dirty = true;
	AutoStopSettings auto_stop_settings;
	AutoStop auto_stop; // guarded by mutex (the properties read the countdown)
	SceneSwitchSettings scene_settings;
	SceneSwitch scene_switch; // guarded by mutex

	// Graphics thread only
	std::string footer; // countdown last drawn
	std::string recent; // last printer that was printing (for "automatic" after the print ends)
	std::map<std::string, int64_t> temps_seen_ms; // last time FilMaNH reported temperatures, per printer
	uint64_t seen_generation = 0;
	uint64_t seen_pair_seq = 0;
	Link seen_link = Link::Unpaired;
	float since_render = 0;
	gs_texture_t *texture = nullptr;
	std::atomic<uint32_t> cx{0}, cy{0};
};

void overlay_update(void *data, obs_data_t *settings)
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
	AutoStopSettings &as = o->auto_stop_settings;
	as.enabled = obs_data_get_bool(settings, "auto_stop");
	as.serial = o->serial;
	as.delay_ms = obs_data_get_int(settings, "auto_stop_delay") * 60 * 1000;
	as.on_failed = obs_data_get_bool(settings, "auto_stop_failed");
	as.recording = obs_data_get_bool(settings, "auto_stop_recording");
	SceneSwitchSettings &ss = o->scene_settings;
	ss.enabled = obs_data_get_bool(settings, "scene_switch");
	ss.only_live = obs_data_get_bool(settings, "scene_only_live");
	ss.serial = o->serial;
	ss.printing = obs_data_get_string(settings, "scene_printing");
	ss.problem = obs_data_get_string(settings, "scene_problem");
	ss.finished = obs_data_get_string(settings, "scene_finished");
	ss.finished_delay_ms = std::clamp<long long>(obs_data_get_int(settings, "scene_finished_delay"), 0, 600) * 1000;
	o->dirty = true;
}

void overlay_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "printer", "");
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

// A saved scene that currently does not exist stays selectable
void add_scene_list(obs_properties_t *props, const char *key, const char *label, const std::string &current)
{
	obs_property_t *p = obs_properties_add_list(props, key, label, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T("Scenes.None"), "");
	bool found = current.empty();
	if (char **names = obs_frontend_get_scene_names()) {
		for (char **n = names; *n; n++) {
			obs_property_list_add_string(p, *n, *n);
			found = found || current == *n;
		}
		bfree(names);
	}
	if (!found)
		obs_property_list_add_string(p, fill(T("Scenes.Missing"), {{"scene", current}}).c_str(), current.c_str());
}

std::string clock_text(int64_t ms)
{
	const int64_t s = (ms + 999) / 1000;
	char buf[32];
	snprintf(buf, sizeof(buf), "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
	return buf;
}

bool pair_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *o = static_cast<Overlay *>(data);
	obs_data_t *settings = obs_source_get_settings(o->source);
	// "pair_link" is only read in test mode (not in the UI), so a foreign scene collection cannot inject a link.
	// Read the clipboard here on the UI thread; it is only used after confirmation.
	const std::string direct = test_mode() ? trim(obs_data_get_string(settings, "pair_link")) : std::string();
	obs_data_erase(settings, "pair_link");
	obs_data_release(settings);
	const std::string clipboard = direct.empty() ? pair_link_from_clipboard() : std::string();
	start_pairing(clipboard, direct);
	return true;
}

bool confirm_clicked(obs_properties_t *, obs_property_t *, void *)
{
	confirm_pairing();
	return true;
}

bool cancel_clicked(obs_properties_t *, obs_property_t *, void *)
{
	cancel_confirmation();
	return true;
}

bool unpair_clicked(obs_properties_t *, obs_property_t *, void *)
{
	Client::shared().unpair(); // non-blocking; the revoke request runs in the background
	set_pairing_message(T("Unpair.Done"), OBS_TEXT_INFO_NORMAL);
	return true;
}

obs_properties_t *overlay_properties(void *data)
{
	auto *o = static_cast<Overlay *>(data);
	Client &client = Client::shared();
	client.poke();
	const filmanh::Status status = client.status();
	const auto snap = client.snapshot();
	const PairTaskState pairing = pairing_state();
	std::string serial, footer;
	SceneSwitchSettings scenes;
	{
		std::lock_guard<std::mutex> lock(o->mutex);
		if (auto left = o->auto_stop.remaining_ms())
			footer = clock_text(*left);
		serial = o->serial;
		scenes = o->scene_settings;
	}

	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *conn = obs_properties_create();
	std::string text;
	obs_text_info_type type = OBS_TEXT_INFO_NORMAL;
	switch (status.link) {
	case Link::Unpaired:
		text = T("Status.Unpaired");
		break;
	case Link::Connecting:
		text = fill(T("Status.Connecting"), {{"computer", status.computer}});
		break;
	case Link::Online:
		text = fill(T("Status.Online"), {{"computer", status.computer},
						 {"version", snap ? snap->version : ""},
						 {"count", std::to_string(snap ? snap->printers.size() : 0)}});
		break;
	case Link::Unreachable:
		// FilMaNH on this Mac only shows a station now: pair with the station instead
		if (const auto station = filmanh::filmanh_display_of(); station && *station != status.computer)
			text = fill(T("Status.Display"), {{"computer", status.computer}, {"station", *station}});
		else
			text = fill(T("Status.Unreachable"), {{"computer", status.computer}, {"detail", status.detail}});
		type = OBS_TEXT_INFO_WARNING;
		break;
	case Link::Revoked:
		text = T("Status.Revoked");
		type = OBS_TEXT_INFO_ERROR;
		break;
	case Link::Foreign:
		text = T("Status.Foreign");
		type = OBS_TEXT_INFO_ERROR;
		break;
	}
	p = obs_properties_add_text(conn, "status_info", text.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, type);
	obs_property_text_set_info_word_wrap(p, true);

	if (pairing.stage == PairStage::Running) {
		p = obs_properties_add_text(conn, "pair_result", T("Pair.Running"), OBS_TEXT_INFO);
		obs_property_text_set_info_word_wrap(p, true);
	} else if (pairing.stage == PairStage::NeedsConfirm) {
		p = obs_properties_add_text(conn, "pair_result",
					    fill(T("Pair.Confirm"), {{"target", pairing.confirm_text}}).c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);
		obs_property_text_set_info_word_wrap(p, true);
		obs_properties_add_button2(conn, "pair_confirm", T("Pair.ConfirmButton"), confirm_clicked, o);
		obs_properties_add_button2(conn, "pair_cancel", T("Pair.CancelButton"), cancel_clicked, o);
	} else if (!pairing.message.empty() && now_ms() - pairing.message_ms < kMessageMs) {
		p = obs_properties_add_text(conn, "pair_result", pairing.message.c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, pairing.type);
		obs_property_text_set_info_word_wrap(p, true);
	}
	if (client.paired()) {
		obs_properties_add_button2(conn, "unpair", T("Unpair.Button"), unpair_clicked, o);
	} else if (pairing.stage == PairStage::Idle) {
		p = obs_properties_add_text(conn, "pair_help", T("Pair.Help"), OBS_TEXT_INFO);
		obs_property_text_set_info_word_wrap(p, true);
		obs_properties_add_button2(conn, "pair", T("Pair.Button"), pair_clicked, o);
	}
	obs_properties_add_group(props, "group_connection", T("Group.Connection"), OBS_GROUP_NORMAL, conn);

	obs_properties_t *printer = obs_properties_create();
	add_printer_list(printer, snap.get(), serial);
	obs_properties_add_bool(printer, "only_printing", T("Show.OnlyWhilePrinting"));
	obs_properties_add_group(props, "group_printer", T("Group.Printer"), OBS_GROUP_NORMAL, printer);

	obs_properties_t *show = obs_properties_create();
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
	p = obs_properties_add_list(look, "theme", T("Look.Theme"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Look.Theme.Dark"), 0);
	obs_property_list_add_int(p, T("Look.Theme.Light"), 1);
	p = obs_properties_add_int_slider(look, "opacity", T("Look.Opacity"), 0, 100, 5);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_color(look, "accent", T("Look.Accent"));
	obs_properties_add_group(props, "group_look", T("Group.Look"), OBS_GROUP_NORMAL, look);

	obs_properties_t *automatic = obs_properties_create();
	if (!footer.empty()) {
		p = obs_properties_add_text(automatic, "auto_stop_running",
					    fill(T("AutoStop.Running"), {{"time", footer}}).c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);
	}
	obs_properties_add_bool(automatic, "auto_stop", T("AutoStop.Enabled"));
	p = obs_properties_add_int_slider(automatic, "auto_stop_delay", T("AutoStop.Delay"), 0, 60, 1);
	obs_property_int_set_suffix(p, " min");
	obs_properties_add_bool(automatic, "auto_stop_failed", T("AutoStop.Failed"));
	obs_properties_add_bool(automatic, "auto_stop_recording", T("AutoStop.Recording"));
	p = obs_properties_add_text(automatic, "auto_stop_help", T("AutoStop.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	p = obs_properties_add_text(automatic, "auto_start_hint", T("AutoStop.StartHint"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "group_auto_stop", T("Group.AutoStop"), OBS_GROUP_NORMAL, automatic);

	obs_properties_t *sw = obs_properties_create();
	add_scene_list(sw, "scene_printing", T("Scenes.Printing"), scenes.printing);
	add_scene_list(sw, "scene_problem", T("Scenes.Problem"), scenes.problem);
	add_scene_list(sw, "scene_finished", T("Scenes.Finished"), scenes.finished);
	p = obs_properties_add_int_slider(sw, "scene_finished_delay", T("Scenes.FinishedDelay"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(sw, "scene_only_live", T("Scenes.OnlyLive"));
	p = obs_properties_add_text(sw, "scene_help", T("Scenes.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "scene_switch", T("Group.Scenes"), OBS_GROUP_CHECKABLE, sw);

	return props;
}

void overlay_tick(void *data, float seconds)
{
	auto *o = static_cast<Overlay *>(data);
	Client &client = Client::shared();
	const uint64_t generation = client.generation();
	o->since_render += seconds;

	const filmanh::Status status = client.status();
	const uint64_t pair_seq = pairing_seq();
	if (pair_seq != o->seen_pair_seq || status.link != o->seen_link) {
		o->seen_pair_seq = pair_seq;
		o->seen_link = status.link;
		obs_source_update_properties(o->source);
	}

	// Auto-stop is checked on every tick, even while the source is hidden
	const auto snap = client.snapshot();
	const bool fresh = snap && (status.link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	std::string footer;
	{
		std::lock_guard<std::mutex> lock(o->mutex);
		o->auto_stop.update(fresh ? snap.get() : nullptr, o->auto_stop_settings);
		o->scene_switch.update(fresh ? snap.get() : nullptr, o->scene_settings);
		if (auto left = o->auto_stop.remaining_ms())
			footer = fill(T("AutoStop.Countdown"), {{"time", clock_text(*left)}});
	}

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
		if (!o->dirty && !footer_changed && generation == o->seen_generation && o->since_render < 10.0f)
			return;
		o->dirty = false;
		style = o->style;
		serial = o->serial;
		only_printing = o->only_printing;
	}
	o->seen_generation = generation;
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
