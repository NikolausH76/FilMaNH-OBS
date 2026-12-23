#include "scene-setup.h"

#include "settings-store.h"
#include "source-common.h"

#include <obs-frontend-api.h>

#include <algorithm>
#include <cstring>
#include <set>

namespace filmanh_obs::scene_setup {

namespace {

// Source ids of the plugin used in any scene (also inside groups and nested scenes)
struct Collect {
	std::set<std::string> ids;
	std::set<obs_source_t *> seen;
};

void collect(obs_scene_t *scene, Collect &c)
{
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *c = static_cast<Collect *>(param);
			obs_source_t *src = obs_sceneitem_get_source(item);
			if (const char *id = obs_source_get_unversioned_id(src))
				c->ids.insert(id);
			if (obs_sceneitem_is_group(item)) {
				if (obs_scene_t *g = obs_sceneitem_group_get_scene(item))
					collect(g, *c);
			} else if (obs_scene_t *nested = obs_scene_from_source(src)) {
				if (c->seen.insert(src).second)
					collect(nested, *c);
			}
			return true;
		},
		&c);
}

std::set<std::string> ids_in_scenes()
{
	Collect c;
	obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++)
		if (obs_scene_t *s = obs_scene_from_source(scenes.sources.array[i]))
			if (c.seen.insert(scenes.sources.array[i]).second)
				collect(s, c);
	obs_frontend_source_list_free(&scenes);
	return c.ids;
}

// First source of a type (strong reference) or null
obs_source_t *first_of(const char *source_id)
{
	struct Find {
		const char *id;
		obs_source_t *found = nullptr;
	} f{source_id};
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			auto *f = static_cast<Find *>(param);
			const char *id = obs_source_get_unversioned_id(src);
			if (id && strcmp(id, f->id) == 0) {
				f->found = obs_source_get_ref(src);
				return false;
			}
			return true;
		},
		&f);
	return f.found;
}

// An existing source of the type, or a new one under its display name
obs_source_t *source_for(const settings::Kind &k)
{
	if (obs_source_t *s = first_of(k.source_id))
		return s;
	const char *name = obs_source_get_display_name(k.source_id);
	return obs_source_create(k.source_id, name ? name : k.source_id, nullptr, nullptr);
}

struct Canvas {
	float w = 1920, h = 1080;
};

Canvas canvas()
{
	obs_video_info ovi = {};
	Canvas c;
	if (obs_get_video_info(&ovi)) {
		c.w = float(ovi.base_width);
		c.h = float(ovi.base_height);
	}
	return c;
}

// Where an element sits in a new scene item (relative to the canvas)
void place(obs_sceneitem_t *item, const std::string &section, const Canvas &c)
{
	const float m = c.h * 0.03f; // margin
	vec2 pos;
	vec2_set(&pos, m, m);
	uint32_t align = OBS_ALIGN_TOP | OBS_ALIGN_LEFT;
	if (section == settings::kCamera) {
		vec2 bounds;
		vec2_set(&bounds, c.w, c.h);
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
		obs_sceneitem_set_bounds(item, &bounds);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		vec2_set(&pos, 0, 0);
	} else if (section == settings::kTicker) {
		vec2_set(&pos, 0, c.h);
		align = OBS_ALIGN_BOTTOM | OBS_ALIGN_LEFT;
	} else if (section == settings::kModel) {
		vec2_set(&pos, m, c.h - c.h * 0.08f);
		align = OBS_ALIGN_BOTTOM | OBS_ALIGN_LEFT;
		const float s = (c.h * 0.4f) / 600.0f; // default model size 600 px -> 40 % of the height
		vec2 scale;
		vec2_set(&scale, s, s);
		obs_sceneitem_set_scale(item, &scale);
	} else if (section == settings::kChat) {
		vec2_set(&pos, c.w - m, m);
		align = OBS_ALIGN_TOP | OBS_ALIGN_RIGHT;
	} else if (section == settings::kAds || section == settings::kEvents) {
		vec2_set(&pos, 0, 0); // canvas-sized pages
	}
	obs_sceneitem_set_alignment(item, align);
	obs_sceneitem_set_pos(item, &pos);
}

bool scene_has(obs_scene_t *scene, obs_source_t *src)
{
	const char *name = obs_source_get_name(src);
	return name && obs_scene_find_source_recursive(scene, name); // also inside groups
}

// Order from back to front
const char *const kLayers[] = {settings::kCamera, settings::kModel, settings::kStatus, settings::kTicker,
			       settings::kChat,   settings::kEvents, settings::kAds,   settings::kMusic};

// Scene by name; created if missing (new reference)
obs_source_t *scene_named(const std::string &name, bool &created)
{
	created = false;
	if (obs_source_t *s = obs_get_source_by_name(name.c_str())) {
		if (obs_scene_from_source(s))
			return s;
		obs_source_release(s);
		return nullptr; // a source of another type has this name
	}
	obs_scene_t *scene = obs_scene_create(name.c_str());
	created = scene != nullptr;
	return scene ? obs_scene_get_source(scene) : nullptr; // the reference of the creation (OBS keeps its own)
}

} // namespace

std::vector<Element> elements()
{
	const std::set<std::string> used = ids_in_scenes();
	std::vector<Element> out;
	for (const settings::Kind &k : settings::kinds()) {
		Element e;
		e.section = k.section;
		const char *name = obs_source_get_display_name(k.source_id);
		e.name = name ? name : k.source_id;
		e.in_scene = used.count(k.source_id) > 0;
		struct Count {
			const char *id;
			int n = 0, own = 0;
		} c{k.source_id};
		obs_enum_sources(
			[](void *param, obs_source_t *src) {
				auto *c = static_cast<Count *>(param);
				const char *id = obs_source_get_unversioned_id(src);
				if (id && strcmp(id, c->id) == 0) {
					c->n++;
					obs_data_t *own = obs_source_get_settings(src);
					c->own += settings::has_own_printer(own) ? 1 : 0;
					obs_data_release(own);
				}
				return true;
			},
			&c);
		e.sources = c.n;
		e.own_printer = c.own;
		out.push_back(e);
	}
	return out;
}

namespace {

// What already lies in a scene: a camera picture set up by hand (OBS media source with a network address) and the
// lowest FilMaNH element
struct InScene {
	obs_sceneitem_t *stream = nullptr; // the only network media source, else nullptr
	int streams = 0;
	int lowest_filmanh = -1; // order position, -1 = none
};

InScene look_at(obs_scene_t *scene)
{
	InScene in;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *in = static_cast<InScene *>(param);
			obs_source_t *src = obs_sceneitem_get_source(item);
			const char *id = obs_source_get_unversioned_id(src);
			if (id && strcmp(id, "ffmpeg_source") == 0) {
				obs_data_t *d = obs_source_get_settings(src);
				if (!obs_data_get_bool(d, "is_local_file") && *obs_data_get_string(d, "input")) {
					in->stream = item;
					in->streams++;
				}
				obs_data_release(d);
			} else if (settings::kind_of_source(id) && in->lowest_filmanh < 0) {
				in->lowest_filmanh = obs_sceneitem_get_order_position(item);
			}
			return true;
		},
		&in);
	if (in.streams != 1)
		in.stream = nullptr;
	return in;
}

} // namespace

std::string add_to_current_scene(const std::string &section)
{
	const settings::Kind *k = settings::kind_of_section(section);
	if (!k)
		return {};
	obs_source_t *current = obs_frontend_get_current_scene();
	obs_scene_t *scene = obs_scene_from_source(current);
	std::string msg;
	if (scene) {
		obs_source_t *src = source_for(*k);
		if (src && !scene_has(scene, src)) {
			const InScene in = look_at(scene);
			msg = fill(T("Window.Added"), {{"scene", obs_source_get_name(current)}});
			if (obs_sceneitem_t *item = obs_scene_add(scene, src)) {
				if (section == settings::kCamera && in.stream) {
					// Takes the place of the camera picture set up by hand: same spot, size and crop, just above
					// it (the old one stays until it is deleted)
					obs_transform_info info;
					obs_sceneitem_get_info2(in.stream, &info);
					obs_sceneitem_set_info2(item, &info);
					obs_sceneitem_crop crop;
					obs_sceneitem_get_crop(in.stream, &crop);
					obs_sceneitem_set_crop(item, &crop);
					obs_sceneitem_set_order_position(item, obs_sceneitem_get_order_position(in.stream) + 1);
					msg = fill(T("Window.AddedInstead"),
						   {{"scene", obs_source_get_name(current)},
						    {"source", obs_source_get_name(obs_sceneitem_get_source(in.stream))}});
				} else {
					place(item, section, canvas());
					// The picture goes behind every FilMaNH element (or to the very back)
					if (section == settings::kCamera)
						obs_sceneitem_set_order_position(item, std::max(0, in.lowest_filmanh));
				}
			}
		}
		obs_source_release(src);
	}
	obs_source_release(current);
	return msg;
}

std::string setup_scenes()
{
	struct Plan {
		const char *name_key, *setting;
		std::set<std::string> sections;
	};
	const std::set<std::string> all = {settings::kCamera, settings::kModel, settings::kStatus, settings::kTicker,
					   settings::kChat,   settings::kEvents, settings::kAds,   settings::kMusic};
	const Plan plans[] = {
		{"Window.Scene.Printing", "scene_printing", all},
		{"Window.Scene.Finished", "scene_finished",
		 {settings::kCamera, settings::kModel, settings::kStatus, settings::kChat, settings::kAds, settings::kMusic}},
		{"Window.Scene.Problem", "scene_problem",
		 {settings::kCamera, settings::kStatus, settings::kChat, settings::kEvents, settings::kMusic}},
	};
	const Canvas c = canvas();
	// The ticker spans the canvas unless set otherwise
	obs_data_t *ticker = settings::section(settings::kTicker);
	if (!obs_data_has_user_value(ticker, "width")) {
		obs_data_t *one = obs_data_create();
		obs_data_set_int(one, "width", (long long)c.w);
		settings::change(settings::kTicker, one);
		obs_data_release(one);
	}
	obs_data_release(ticker);

	obs_data_t *scenes = obs_data_create();
	int created = 0;
	obs_source_t *first_scene = nullptr;
	for (const Plan &plan : plans) {
		const std::string name = T(plan.name_key);
		bool is_new = false;
		obs_source_t *scene_src = scene_named(name, is_new);
		if (!scene_src)
			continue;
		created += is_new ? 1 : 0;
		obs_scene_t *scene = obs_scene_from_source(scene_src);
		for (const char *section : kLayers) {
			if (!plan.sections.count(section))
				continue;
			const settings::Kind *k = settings::kind_of_section(section);
			if (!k)
				continue;
			obs_source_t *src = source_for(*k);
			if (src && !scene_has(scene, src))
				if (obs_sceneitem_t *item = obs_scene_add(scene, src))
					place(item, section, c);
			obs_source_release(src);
		}
		obs_data_set_string(scenes, plan.setting, name.c_str());
		if (!first_scene)
			first_scene = obs_source_get_ref(scene_src);
		obs_source_release(scene_src);
	}
	obs_data_set_bool(scenes, "scene_switch", true);
	settings::change(settings::kScenes, scenes);
	obs_data_release(scenes);
	if (first_scene) {
		// Not while on air: the viewers would see the switch
		if (!obs_frontend_streaming_active() && !obs_frontend_recording_active())
			obs_frontend_set_current_scene(first_scene);
		obs_source_release(first_scene);
	}
	blog(LOG_INFO, "[filmanh] Szenen eingerichtet (%d neu)", created);
	return T("Window.ScenesDone");
}

void clear_own_printers()
{
	obs_enum_sources(
		[](void *, obs_source_t *src) {
			if (settings::kind_of_source(obs_source_get_unversioned_id(src))) {
				obs_data_t *own = obs_source_get_settings(src);
				if (obs_data_has_user_value(own, "printer")) {
					obs_data_unset_user_value(own, "printer");
					obs_source_update(src, nullptr);
				}
				obs_data_release(own);
			}
			return true;
		},
		nullptr);
}

} // namespace filmanh_obs::scene_setup
