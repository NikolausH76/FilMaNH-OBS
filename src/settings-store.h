// All settings in one place (plugin_config/filmanh-obs/einstellungen.json), edited in the FilMaNH window. A source
// keeps only its own printer (an exception to the common one); everything else comes from its section here.
//
// Before the file exists (first start after the update) the sources run on their own settings as before; once OBS
// has loaded the scene collection, migrate() builds the file from them – nothing is lost.
#pragma once

#include <obs-module.h>

#include <cstdint>
#include <string>
#include <vector>

namespace filmanh_obs::settings {

// Sections
constexpr const char *kGeneral = "allgemein"; // printer ("" = automatic), accent, theme
constexpr const char *kStatus = "status";
constexpr const char *kTicker = "laufband";
constexpr const char *kEvents = "ereignisse";
constexpr const char *kAds = "werbung";
constexpr const char *kModel = "modell";
constexpr const char *kChat = "chat";
constexpr const char *kMusic = "musik";
constexpr const char *kCamera = "kamera";
constexpr const char *kLive = "live";       // automatic go-live
constexpr const char *kStop = "ende";       // automatic stop
constexpr const char *kScenes = "szenen";   // scene switching
constexpr const char *kYouTube = "youtube"; // client id, quota, test project (the secret stays in the keychain)

// A source of the plugin: its OBS id, its section, its defaults and the settings the window shows for it (built
// from a source's data, like the properties of OBS: buttons act on that source)
struct Kind {
	const char *source_id;
	const char *section;
	void (*defaults)(obs_data_t *);
	obs_properties_t *(*props)(void *data);
};
void register_kind(const Kind &kind);
const Kind *kind_of_section(const std::string &section);
const Kind *kind_of_source(const char *source_id);
std::vector<Kind> kinds();

void load();   // module load
void unload(); // module unload: writes pending changes
// True once the file exists (loaded or migrated); before that every source uses its own settings.
bool active();
// Changes with every change (also when the file is created).
uint64_t generation();

// New reference: the stored values of a section (without defaults).
obs_data_t *section(const char *name);
// New reference: the section with the defaults of its source type (kinds) and the common values.
obs_data_t *effective(const char *name);
// Changes keys of a section (JSON object); saves soon and updates all sources. Any thread.
void change(const char *name, obs_data_t *values);
// The common printer: "" = automatic
std::string printer();

// What a source sees: its section, the common values and its printer (own exception or the common one). New
// reference. Before active(): the source's own settings unchanged.
obs_data_t *compose(const char *source_id, obs_data_t *own);
// Own printer of a source: "" when it follows the common one (key absent)
bool has_own_printer(obs_data_t *own);

// Once after OBS loaded the scene collection: creates the file from the existing sources if it is missing.
void migrate();
// After switching the scene collection: takes over the settings of source types met for the first time (their
// section was never filled from a source); values already set win.
void take_over_new_types();
// A section of the file (not the file's own keys)
bool is_section(const char *name);
// Re-applies the settings to every source of the plugin, or only to the sources of this type (after a change).
void refresh_sources(const char *source_id = nullptr);

} // namespace filmanh_obs::settings
