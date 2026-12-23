#include "settings-store.h"

#include "source-common.h"

#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace filmanh_obs::settings {

namespace {

std::mutex m;
std::vector<Kind> kind_list;   // guarded by m
obs_data_t *root = nullptr;    // guarded by m; null = not active
std::atomic<uint64_t> gen{1};

std::string file_path()
{
	char *p = obs_module_config_path("einstellungen.json");
	std::string path = p ? p : "";
	bfree(p);
	return path;
}

void save_locked()
{
	if (!root)
		return;
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	const std::string path = file_path();
	if (!obs_data_save_json_pretty_safe(root, path.c_str(), ".tmp", ".bak"))
		blog(LOG_WARNING, "[filmanh] Einstellungen: %s nicht geschrieben", path.c_str());
}

// Defaults of the sections that belong to no source
void general_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "printer", "");
	obs_data_set_default_int(s, "accent", 0xFFFF9C7C); // #7C9CFF (OBS stores colors as ABGR)
	obs_data_set_default_int(s, "theme", 0);
}

void stop_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "auto_stop", false);
	obs_data_set_default_int(s, "auto_stop_delay", 2);
	obs_data_set_default_bool(s, "auto_stop_failed", false);
	obs_data_set_default_bool(s, "auto_stop_recording", false);
}

void scenes_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "scene_switch", false);
	obs_data_set_default_bool(s, "scene_only_live", true);
	obs_data_set_default_int(s, "scene_finished_delay", 30);
	// Curtain (vorhang.cpp): wipe on automatic scene switches, intro at stream start, outro before the auto stop
	obs_data_set_default_bool(s, "fx_wipe", true);
	obs_data_set_default_bool(s, "fx_intro", true);
	obs_data_set_default_bool(s, "fx_outro", true);
	obs_data_set_default_bool(s, "fx_finale", true); // finale of the 3D model and the result card at the print end
	for (const char *key : {"scene_printing", "scene_problem", "scene_finished"})
		obs_data_set_default_string(s, key, "");
}

void youtube_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "yt_client_id", "");
	obs_data_set_default_int(s, "yt_budget", 9000);
	obs_data_set_default_int(s, "yt_hours", 4);
	obs_data_set_default_bool(s, "yt_write", false);
	obs_data_set_default_bool(s, "yt_testing", true);
	obs_data_set_default_bool(s, "yt_chapters", true); // chapters in the description after the stream
	obs_data_set_default_string(s, "yt_video_id", "");
}

void live_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "auto_live", false);
	obs_data_set_default_int(s, "live_min", 10);
	obs_data_set_default_string(s, "live_privacy", "public");
	obs_data_set_default_string(s, "live_title", T("AutoLive.Default.Title"));
	obs_data_set_default_string(s, "live_description", T("AutoLive.Default.Description"));
	obs_data_set_default_bool(s, "live_thumbnail", true);
	obs_data_set_default_string(s, "live_logo", "");
	obs_data_set_default_bool(s, "live_manual", true);
}

using Defaults = void (*)(obs_data_t *);

Defaults defaults_of(const std::string &name)
{
	if (name == kGeneral)
		return general_defaults;
	if (name == kStop)
		return stop_defaults;
	if (name == kScenes)
		return scenes_defaults;
	if (name == kYouTube)
		return youtube_defaults;
	if (name == kLive)
		return live_defaults;
	if (const Kind *k = kind_of_section(name))
		return k->defaults;
	return nullptr;
}

// New reference; root must be locked
obs_data_t *section_locked(const char *name)
{
	obs_data_t *s = root ? obs_data_get_obj(root, name) : nullptr;
	if (!s)
		s = obs_data_create();
	return s;
}

// Keys that moved out of a source's settings into other sections during the migration
struct Move {
	const char *source_id, *key, *to;
};

const Move kMoves[] = {
	{"filmanh_printer_status", "auto_stop", kStop},
	{"filmanh_printer_status", "auto_stop_delay", kStop},
	{"filmanh_printer_status", "auto_stop_failed", kStop},
	{"filmanh_printer_status", "auto_stop_recording", kStop},
	{"filmanh_printer_status", "scene_switch", kScenes},
	{"filmanh_printer_status", "scene_only_live", kScenes},
	{"filmanh_printer_status", "scene_printing", kScenes},
	{"filmanh_printer_status", "scene_problem", kScenes},
	{"filmanh_printer_status", "scene_finished", kScenes},
	{"filmanh_printer_status", "scene_finished_delay", kScenes},
	{"filmanh_printer_status", "theme", kGeneral},
	{"filmanh_chat", "auto_live", kLive},
	{"filmanh_chat", "live_min", kLive},
	{"filmanh_chat", "live_privacy", kLive},
	{"filmanh_chat", "live_title", kLive},
	{"filmanh_chat", "live_description", kLive},
	{"filmanh_chat", "live_thumbnail", kLive},
	{"filmanh_chat", "live_logo", kLive},
	{"filmanh_chat", "live_manual", kLive},
	{"filmanh_chat", "yt_client_id", kYouTube},
	{"filmanh_chat", "yt_budget", kYouTube},
	{"filmanh_chat", "yt_hours", kYouTube},
	{"filmanh_chat", "yt_video_id", kYouTube},
	{"filmanh_chat", "yt_write", kYouTube},
	{"filmanh_chat", "yt_testing", kYouTube},
};

// Keys never taken over: per source, secrets, test switches
const char *const kDropped[] = {"printer", "live_printer", "accent", "yt_client_secret", "pair_link"};

} // namespace

void register_kind(const Kind &kind)
{
	std::lock_guard<std::mutex> lock(m);
	kind_list.push_back(kind);
}

const Kind *kind_of_section(const std::string &section)
{
	std::lock_guard<std::mutex> lock(m);
	for (const Kind &k : kind_list)
		if (section == k.section)
			return &k;
	return nullptr;
}

const Kind *kind_of_source(const char *source_id)
{
	if (!source_id)
		return nullptr;
	std::lock_guard<std::mutex> lock(m);
	for (const Kind &k : kind_list)
		if (strcmp(source_id, k.source_id) == 0)
			return &k;
	return nullptr;
}

std::vector<Kind> kinds()
{
	std::lock_guard<std::mutex> lock(m);
	return kind_list;
}

bool is_section(const char *name)
{
	return name && defaults_of(name) != nullptr;
}

void load()
{
	const std::string path = file_path();
	const std::string bak = path + ".bak";
	obs_data_t *data = nullptr;
	if (os_file_exists(path.c_str()))
		data = obs_data_create_from_json_file_safe(path.c_str(), ".bak");
	else if (os_file_exists(bak.c_str())) // saving stopped between its two steps
		data = obs_data_create_from_json_file(bak.c_str());
	if (!data && (os_file_exists(path.c_str()) || os_file_exists(bak.c_str()))) {
		// Unreadable: keep it for inspection; the settings are taken over from the sources again
		const std::string broken = path + ".defekt";
		os_unlink(broken.c_str());
		if (os_rename(os_file_exists(path.c_str()) ? path.c_str() : bak.c_str(), broken.c_str()) == 0)
			blog(LOG_WARNING, "[filmanh] Einstellungen nicht lesbar – beiseitegelegt als einstellungen.json.defekt");
	}
	std::lock_guard<std::mutex> lock(m);
	if (root)
		obs_data_release(root);
	root = data;
	if (root)
		blog(LOG_INFO, "[filmanh] Einstellungen geladen");
	gen++;
}

void unload()
{
	std::lock_guard<std::mutex> lock(m);
	if (root)
		obs_data_release(root);
	root = nullptr;
}

bool active()
{
	std::lock_guard<std::mutex> lock(m);
	return root != nullptr;
}

uint64_t generation()
{
	return gen.load();
}

obs_data_t *section(const char *name)
{
	std::lock_guard<std::mutex> lock(m);
	obs_data_t *s = section_locked(name);
	obs_data_t *copy = obs_data_create_from_json(obs_data_get_json(s));
	obs_data_release(s);
	return copy ? copy : obs_data_create();
}

obs_data_t *effective(const char *name)
{
	obs_data_t *out = obs_data_create();
	if (Defaults d = defaults_of(name))
		d(out);
	obs_data_t *s = section(name);
	obs_data_apply(out, s);
	obs_data_release(s);
	return out;
}

void change(const char *name, obs_data_t *values)
{
	{
		std::lock_guard<std::mutex> lock(m);
		if (!root)
			return;
		obs_data_t *s = section_locked(name);
		obs_data_apply(s, values);
		obs_data_set_obj(root, name, s);
		obs_data_release(s);
		save_locked();
	}
	gen++;
	// Only the sources that read this section (the common values reach all of them; the automation sections none)
	if (strcmp(name, kGeneral) == 0)
		refresh_sources();
	else if (const Kind *k = kind_of_section(name))
		refresh_sources(k->source_id);
}

std::string printer()
{
	obs_data_t *g = effective(kGeneral);
	std::string p = obs_data_get_string(g, "printer");
	obs_data_release(g);
	return p;
}

bool has_own_printer(obs_data_t *own)
{
	// "@" = follows the common printer (the list entry for it)
	return own && obs_data_has_user_value(own, "printer") && strcmp(obs_data_get_string(own, "printer"), "@") != 0;
}

obs_data_t *compose(const char *source_id, obs_data_t *own)
{
	const Kind *k = kind_of_source(source_id);
	if (!k || !active()) {
		// Before the migration: the source's own settings, "follow the common printer" meaning automatic
		obs_data_t *out = obs_data_create_from_json(obs_data_get_json(own));
		if (!out)
			out = obs_data_create();
		if (k)
			k->defaults(out);
		if (!has_own_printer(own))
			obs_data_set_string(out, "printer", "");
		return out;
	}
	obs_data_t *out = obs_data_create();
	k->defaults(out);
	obs_data_t *s = section(k->section);
	obs_data_apply(out, s);
	obs_data_release(s);
	obs_data_t *g = effective(kGeneral);
	obs_data_set_int(out, "accent", obs_data_get_int(g, "accent"));
	obs_data_set_int(out, "theme", obs_data_get_int(g, "theme"));
	obs_data_set_string(out, "printer",
			    has_own_printer(own) ? obs_data_get_string(own, "printer") : obs_data_get_string(g, "printer"));
	obs_data_release(g);
	return out;
}

namespace {

struct Found {
	std::string id;
	obs_source_t *source; // strong reference
	obs_data_t *own;      // its settings (reference)
};

std::vector<Found> plugin_sources()
{
	std::vector<Found> found;
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			const char *id = obs_source_get_unversioned_id(src);
			if (kind_of_source(id))
				static_cast<std::vector<Found> *>(param)->push_back(
					{id, obs_source_get_ref(src), obs_source_get_settings(src)});
			return true;
		},
		&found);
	return found;
}

void release(std::vector<Found> &found)
{
	for (Found &f : found) {
		obs_data_release(f.own);
		obs_source_release(f.source);
	}
	found.clear();
}

// Copies one key with its type
void copy_key(obs_data_t *from, const char *key, obs_data_t *to)
{
	obs_data_item_t *item = obs_data_item_byname(from, key);
	if (!item)
		return;
	switch (obs_data_item_gettype(item)) {
	case OBS_DATA_STRING:
		obs_data_set_string(to, key, obs_data_item_get_string(item));
		break;
	case OBS_DATA_NUMBER:
		if (obs_data_item_numtype(item) == OBS_DATA_NUM_DOUBLE)
			obs_data_set_double(to, key, obs_data_item_get_double(item));
		else
			obs_data_set_int(to, key, obs_data_item_get_int(item));
		break;
	case OBS_DATA_BOOLEAN:
		obs_data_set_bool(to, key, obs_data_item_get_bool(item));
		break;
	default:
		break;
	}
	obs_data_item_release(&item);
}

// The feature a moved key belongs to was switched on in this source
bool feature_on(obs_data_t *own, const char *to)
{
	if (strcmp(to, kStop) == 0)
		return obs_data_get_bool(own, "auto_stop");
	if (strcmp(to, kScenes) == 0)
		return obs_data_get_bool(own, "scene_switch");
	if (strcmp(to, kLive) == 0)
		return obs_data_get_bool(own, "auto_live");
	if (strcmp(to, kYouTube) == 0)
		return *obs_data_get_string(own, "yt_client_id") != 0;
	return false;
}

const Found *first_of(const std::vector<Found> &found, const char *id, bool (*ok)(obs_data_t *) = nullptr)
{
	for (const Found &f : found)
		if (f.id == id && (!ok || ok(f.own)))
			return &f;
	return nullptr;
}

std::string own_printer(obs_data_t *own)
{
	return has_own_printer(own) ? obs_data_get_string(own, "printer") : "";
}

// Takes the settings of every source type whose section has not been taken over yet (the first source of the type;
// keys of a feature that moved come from the source where it was on). Section data: new references.
void take_sections(const std::vector<Found> &found, const std::set<std::string> &taken,
		   std::map<std::string, obs_data_t *> &out, std::set<std::string> &newly)
{
	auto sec = [&](const char *name) {
		auto it = out.find(name);
		if (it == out.end())
			it = out.emplace(name, obs_data_create()).first;
		return it->second;
	};
	for (const Kind &k : kinds()) {
		if (taken.count(k.section))
			continue;
		const Found *first = first_of(found, k.source_id);
		if (!first)
			continue;
		newly.insert(k.section);
		// Only user values: the JSON of a source's settings omits defaults
		obs_data_t *copy = obs_data_create_from_json(obs_data_get_json(first->own));
		if (!copy)
			copy = obs_data_create();
		for (const Move &mv : kMoves) {
			if (strcmp(k.source_id, mv.source_id) != 0)
				continue;
			obs_data_erase(copy, mv.key);
			const Found *from = nullptr;
			for (const Found &f : found)
				if (f.id == mv.source_id && feature_on(f.own, mv.to)) {
					from = &f;
					break;
				}
			if (!from)
				for (const Found &f : found)
					if (f.id == mv.source_id && obs_data_has_user_value(f.own, mv.key)) {
						from = &f;
						break;
					}
			if (from && obs_data_has_user_value(from->own, mv.key))
				copy_key(from->own, mv.key, sec(mv.to));
		}
		for (const char *key : kDropped)
			obs_data_erase(copy, key);
		obs_data_apply(sec(k.section), copy);
		obs_data_release(copy);
	}
}

// Writes taken-over sections into root without overwriting what is already set there (root locked)
void merge_locked(std::map<std::string, obs_data_t *> &sections, const std::set<std::string> &newly)
{
	for (auto &[name, data] : sections) {
		obs_data_t *have = section_locked(name.c_str());
		obs_data_apply(data, have); // values already in the file win
		obs_data_set_obj(root, name.c_str(), data);
		obs_data_release(have);
		obs_data_release(data);
	}
	sections.clear();
	obs_data_t *t = obs_data_get_obj(root, "uebernommen");
	if (!t)
		t = obs_data_create();
	for (const std::string &name : newly)
		obs_data_set_bool(t, name.c_str(), true);
	obs_data_set_obj(root, "uebernommen", t);
	obs_data_release(t);
}

std::set<std::string> taken_locked()
{
	std::set<std::string> taken;
	obs_data_t *t = root ? obs_data_get_obj(root, "uebernommen") : nullptr;
	if (t) {
		for (obs_data_item_t *it = obs_data_first(t); it; obs_data_item_next(&it))
			if (obs_data_item_get_bool(it))
				taken.insert(obs_data_item_get_name(it));
		obs_data_release(t);
	}
	return taken;
}

} // namespace

void migrate()
{
	if (active())
		return;
	std::vector<Found> found = plugin_sources();
	std::map<std::string, obs_data_t *> sections;
	std::set<std::string> newly;
	take_sections(found, {}, sections, newly);
	auto sec = [&](const char *name) {
		auto it = sections.find(name);
		if (it == sections.end())
			it = sections.emplace(name, obs_data_create()).first;
		return it->second;
	};

	// Accent: the status display's, otherwise the first one set
	const Found *accent = first_of(found, "filmanh_printer_status",
				       [](obs_data_t *o) { return obs_data_has_user_value(o, "accent"); });
	for (const Found &f : found)
		if (!accent && obs_data_has_user_value(f.own, "accent"))
			accent = &f;
	if (accent)
		obs_data_set_int(sec(kGeneral), "accent", obs_data_get_int(accent->own, "accent"));

	// The common printer. The automation keeps the printer it followed: the go-live printer, else the printer of
	// the status display that stopped the stream or switched scenes. Without automation: the one most sources
	// show (automatic on a tie). Sources showing another one keep theirs as an exception.
	std::string common;
	const char *why = "";
	const Found *live = first_of(found, "filmanh_chat", [](obs_data_t *o) { return obs_data_get_bool(o, "auto_live"); });
	const Found *stat = first_of(found, "filmanh_printer_status", [](obs_data_t *o) {
		return obs_data_get_bool(o, "auto_stop") || obs_data_get_bool(o, "scene_switch");
	});
	if (live && *obs_data_get_string(live->own, "live_printer")) {
		common = obs_data_get_string(live->own, "live_printer");
		why = "wie beim automatischen Live-Start";
	} else if (stat) {
		common = own_printer(stat->own);
		why = "wie bei der Automatik der Statusanzeige";
	} else {
		std::map<std::string, int> votes;
		for (const Found &f : found)
			votes[own_printer(f.own)]++;
		int best = 0;
		bool tie = false;
		for (const auto &[p, n] : votes) {
			if (n > best) {
				common = p;
				best = n;
				tie = false;
			} else if (n == best) {
				tie = true;
			}
		}
		if (tie)
			common.clear();
		why = "wie bei den meisten Quellen";
	}
	// Automatic go-live without a printer did nothing before; it stays off instead of starting for any print
	if (live && !*obs_data_get_string(live->own, "live_printer")) {
		obs_data_set_bool(sec(kLive), "auto_live", false);
		blog(LOG_INFO, "[filmanh] Automatisch live hatte keinen Drucker – bleibt aus");
	}
	obs_data_set_string(sec(kGeneral), "printer", common.c_str());
	int exceptions = 0;
	for (const Found &f : found) {
		const std::string p = own_printer(f.own);
		if (p == common) {
			obs_data_unset_user_value(f.own, "printer");
		} else {
			obs_data_set_string(f.own, "printer", p.c_str());
			exceptions++;
		}
	}
	const size_t count = found.size();
	release(found);

	obs_data_t *data = obs_data_create();
	obs_data_set_int(data, "version", 1);
	{
		std::lock_guard<std::mutex> lock(m);
		if (root)
			obs_data_release(root);
		root = data;
		merge_locked(sections, newly);
		save_locked();
	}
	gen++;
	blog(LOG_INFO, "[filmanh] Einstellungen aus %zu Quellen übernommen (Drucker: %s, %s; %d mit eigenem Drucker)", count,
	     common.empty() ? "automatisch" : "fest", why, exceptions);
	refresh_sources();
}

void take_over_new_types()
{
	std::set<std::string> taken;
	{
		std::lock_guard<std::mutex> lock(m);
		if (!root)
			return;
		taken = taken_locked();
	}
	std::vector<Found> found = plugin_sources();
	std::map<std::string, obs_data_t *> sections;
	std::set<std::string> newly;
	take_sections(found, taken, sections, newly);
	release(found);
	if (newly.empty()) {
		for (auto &[name, data] : sections)
			obs_data_release(data);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m);
		if (!root) {
			for (auto &[name, data] : sections)
				obs_data_release(data);
			return;
		}
		merge_locked(sections, newly);
		save_locked();
	}
	gen++;
	blog(LOG_INFO, "[filmanh] Einstellungen von %zu weiteren Quellenarten übernommen", newly.size());
	refresh_sources();
}

void refresh_sources(const char *source_id)
{
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			const char *id = obs_source_get_unversioned_id(src);
			const char *only = static_cast<const char *>(param);
			if (kind_of_source(id) && (!only || strcmp(only, id) == 0))
				obs_source_update(src, nullptr);
			return true;
		},
		const_cast<char *>(source_id));
}

} // namespace filmanh_obs::settings
