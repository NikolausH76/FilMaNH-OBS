#include "window-pages.h"

#include "auto-live.h"
#include "automation.h"
#include "filmanh-client.h"
#include "finale.h"
#include "model-source.h"
#include "settings-store.h"
#include "spot-common.h"
#include "source-common.h"
#include "vorhang.h"

#include <obs-frontend-api.h>

#include <string>

namespace filmanh_obs::pages {

namespace {

void add_info(obs_properties_t *props, const char *key, const std::string &text,
	      obs_text_info_type type = OBS_TEXT_INFO_NORMAL)
{
	obs_property_t *p = obs_properties_add_text(props, key, text.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, type);
	obs_property_text_set_info_word_wrap(p, true);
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

bool setup_key_clicked(obs_properties_t *, obs_property_t *, void *)
{
	auto_live_setup_key();
	return false;
}

bool show_wipe_clicked(obs_properties_t *, obs_property_t *, void *)
{
	vorhang::preview_wipe();
	return false;
}

bool show_intro_clicked(obs_properties_t *, obs_property_t *, void *)
{
	vorhang::preview_intro();
	return false;
}

// The finale as at a print end: the 3D model rebuilds the print, then the result card with sample values
bool show_finale_clicked(obs_properties_t *, obs_property_t *, void *)
{
	if (spot::live_output()) {
		blog(LOG_INFO, "[filmanh] Finale: Vorschau nur ohne Stream und Aufnahme");
		return false;
	}
	model_preview_finale();
	finale::preview();
	return false;
}

} // namespace

obs_properties_t *common()
{
	obs_properties_t *props = obs_properties_create();
	const auto snap = filmanh::Client::shared().snapshot();
	const std::string current = settings::printer();
	obs_property_t *p = obs_properties_add_list(props, "allgemein.printer", T("Printer"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T("Printer.Auto"), "");
	bool found = current.empty();
	if (snap)
		for (const auto &pr : snap->printers) {
			std::string label = pr.name.empty() ? pr.serial : pr.name;
			if (!pr.model.empty() && pr.model != label)
				label += " (" + pr.model + ")";
			obs_property_list_add_string(p, label.c_str(), pr.serial.c_str());
			found = found || pr.serial == current;
		}
	if (!found)
		obs_property_list_add_string(p, fill(T("Printer.Missing"), {{"serial", current}}).c_str(), current.c_str());
	obs_properties_add_color(props, "allgemein.accent", T("Look.Accent"));
	p = obs_properties_add_list(props, "allgemein.theme", T("Look.Theme"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Look.Theme.Dark"), 0);
	obs_property_list_add_int(p, T("Look.Theme.Light"), 1);
	return props;
}

obs_properties_t *stream()
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	const std::string printer = settings::printer();
	if (!automation::sources_present())
		add_info(props, "auto_idle", T("Window.AutoIdle"), OBS_TEXT_INFO_WARNING);

	// ---------- Automatic start ----------
	obs_properties_t *live = obs_properties_create();
	{
		obs_data_t *l = settings::effective(settings::kLive);
		AutoLiveSettings ls;
		ls.enabled = obs_data_get_bool(l, "auto_live");
		ls.serial = printer;
		ls.title = obs_data_get_string(l, "live_title");
		obs_data_release(l);
		const AutoLiveInfo info = auto_live_info(ls);
		add_info(live, "live_status", info.text,
			 info.level >= 2   ? OBS_TEXT_INFO_ERROR
			 : info.level == 1 ? OBS_TEXT_INFO_WARNING
					   : OBS_TEXT_INFO_NORMAL);
		p = obs_properties_add_int_slider(live, "live.live_min", T("AutoLive.MinMinutes"), 0, 240, 5);
		obs_property_int_set_suffix(p, " min");
		p = obs_properties_add_list(live, "live.live_privacy", T("AutoLive.Privacy"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, T("AutoLive.Privacy.Public"), "public");
		obs_property_list_add_string(p, T("AutoLive.Privacy.Unlisted"), "unlisted");
		obs_property_list_add_string(p, T("AutoLive.Privacy.Private"), "private");
		obs_properties_add_text(live, "live.live_title", T("AutoLive.Title"), OBS_TEXT_DEFAULT);
		// Title preview with the shown printer and its current print, or a sample name
		const auto snap = filmanh::Client::shared().snapshot();
		const filmanh::Printer *chosen = snap ? snap->pick(printer) : nullptr;
		const ModelName m = split_model(chosen ? chosen->model : "Bambu Lab H2C");
		const std::string name = chosen && !chosen->name.empty() ? chosen->name : m.model;
		const std::string job = chosen && chosen->printing() && !chosen->job.empty()
						? auto_live_job_name(chosen->job)
						: T("AutoLive.SampleJob");
		add_info(live, "live_title_sample",
			 fill(T("AutoLive.TitleSample"),
			      {{"title", auto_live_fill(ls.title.empty() ? T("AutoLive.Default.Title") : ls.title, m.brand,
							m.model, name, job, "", "")}}));
		obs_properties_add_text(live, "live.live_description", T("AutoLive.Description"), OBS_TEXT_MULTILINE);
		obs_properties_add_bool(live, "live.live_thumbnail", T("AutoLive.Thumbnail"));
		obs_properties_add_path(live, "live.live_logo", T("AutoLive.Logo"), OBS_PATH_FILE, T("AutoLive.Logo.Filter"),
					nullptr);
		obs_properties_add_bool(live, "live.live_manual", T("AutoLive.Manual"));
		obs_properties_add_button2(live, "live_setup_key", T("AutoLive.SetupKey"), setup_key_clicked, nullptr);
		add_info(live, "live_help", T("AutoLive.Help"));
	}
	obs_properties_add_group(props, "live.auto_live", T("AutoLive.Group"), OBS_GROUP_CHECKABLE, live);

	// ---------- Automatic stop ----------
	obs_properties_t *stop = obs_properties_create();
	if (auto left = automation::countdown_ms())
		add_info(stop, "auto_stop_running", fill(T("AutoStop.Running"), {{"time", clock_text(*left)}}),
			 OBS_TEXT_INFO_WARNING);
	p = obs_properties_add_int_slider(stop, "ende.auto_stop_delay", T("AutoStop.Delay"), 0, 60, 1);
	obs_property_int_set_suffix(p, " min");
	obs_properties_add_bool(stop, "ende.auto_stop_failed", T("AutoStop.Failed"));
	obs_properties_add_bool(stop, "ende.auto_stop_recording", T("AutoStop.Recording"));
	add_info(stop, "auto_stop_help", T("AutoStop.Help"));
	obs_properties_add_group(props, "ende.auto_stop", T("AutoStop.Enabled"), OBS_GROUP_CHECKABLE, stop);

	// ---------- Scene switching ----------
	obs_properties_t *sw = obs_properties_create();
	obs_data_t *s = settings::effective(settings::kScenes);
	add_scene_list(sw, "szenen.scene_printing", T("Scenes.Printing"), obs_data_get_string(s, "scene_printing"));
	add_scene_list(sw, "szenen.scene_problem", T("Scenes.Problem"), obs_data_get_string(s, "scene_problem"));
	add_scene_list(sw, "szenen.scene_finished", T("Scenes.Finished"), obs_data_get_string(s, "scene_finished"));
	obs_data_release(s);
	p = obs_properties_add_int_slider(sw, "szenen.scene_finished_delay", T("Scenes.FinishedDelay"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(sw, "szenen.scene_only_live", T("Scenes.OnlyLive"));
	add_info(sw, "scene_help", T("Scenes.Help"));
	obs_properties_add_group(props, "szenen.scene_switch", T("Group.Scenes"), OBS_GROUP_CHECKABLE, sw);

	// ---------- Curtain: wipe, intro, outro ----------
	obs_properties_t *fx = obs_properties_create();
	obs_properties_add_bool(fx, "szenen.fx_wipe", T("Curtain.Wipe"));
	obs_properties_add_bool(fx, "szenen.fx_intro", T("Curtain.Intro"));
	obs_properties_add_bool(fx, "szenen.fx_outro", T("Curtain.Outro"));
	obs_properties_add_bool(fx, "szenen.fx_finale", T("Curtain.Finale"));
	obs_properties_add_button2(fx, "fx_show_wipe", T("Curtain.ShowWipe"), show_wipe_clicked, nullptr);
	obs_properties_add_button2(fx, "fx_show_intro", T("Curtain.ShowIntro"), show_intro_clicked, nullptr);
	obs_properties_add_button2(fx, "fx_show_finale", T("Curtain.ShowFinale"), show_finale_clicked, nullptr);
	add_info(fx, "fx_help", T("Curtain.Help"));
	obs_properties_add_group(props, "fx_group", T("Group.Curtain"), OBS_GROUP_NORMAL, fx);
	return props;
}

obs_properties_t *youtube()
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	obs_properties_add_text(props, "youtube.yt_video_id", T("Chat.VideoId"), OBS_TEXT_DEFAULT);
	p = obs_properties_add_int_slider(props, "youtube.yt_budget", T("Chat.Budget"), 500, 10000, 500);
	obs_property_int_set_suffix(p, T("Chat.Units"));
	p = obs_properties_add_int_slider(props, "youtube.yt_hours", T("Chat.Hours"), 1, 24, 1);
	obs_property_int_set_suffix(p, " h");
	add_info(props, "yt_budget_help", T("Chat.BudgetHelp"));
	obs_properties_add_bool(props, "youtube.yt_testing", T("AutoLive.Testing"));
	obs_properties_add_bool(props, "youtube.yt_chapters", T("Chapters.Setting"));
	add_info(props, "yt_chapters_help", T("Chapters.Help"));
	return props;
}

} // namespace filmanh_obs::pages
