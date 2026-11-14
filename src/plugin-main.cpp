// OBS module entry: registers the sources and starts the FilMaNH and YouTube clients.

#include <obs-module.h>

#include "filmanh-client.h"
#include "model-source.h"
#include "music-source.h"
#include "overlay-source.h"
#include "pairing-task.h"
#include "scene-switch.h"
#include "auto-live.h"
#include "chat-source.h"
#include "laufband-source.h"
#include "ereignis-source.h"
#include "werbung-source.h"
#include "youtube-client.h"

#include <cstdlib>
#include <string>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("filmanh-obs", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "FilMaNH";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Druckerstatus aus FilMaNH als Overlay (Bambu-Lab-Drucker).";
}

bool obs_module_load(void)
{
	const char *locale = obs_get_locale();
	std::string language = locale ? locale : "en";
	language = language.substr(0, language.find('-'));

	register_overlay_source();
	register_model_source();
	register_music_source();
	register_werbung_source();
	register_ereignis_source();
	register_chat_source();
	register_laufband_source();
	filmanh_obs::scene_switch_watch();
	// Test switches; warn about them so a forgotten `launchctl setenv` does not go unnoticed
	if (const char *file = getenv("FILMANH_OBS_PAIRING_FILE"))
		filmanh::Client::shared().set_storage_file(file);
	if (const char *file = getenv("FILMANH_YOUTUBE_FILE"))
		youtube::Client::shared().set_test_file(file);
	for (const char *name : {"FILMANH_OBS_PAIRING_FILE", "FILMANH_TEST_STREAMING", "FILMANH_TEST_GOLIVE",
				 "FILMANH_TEST_OBS_ACCOUNT", "FILMANH_DATA_DIR", "FILMANH_YOUTUBE_FILE"})
		if (getenv(name))
			blog(LOG_WARNING, "[filmanh] TESTMODUS: Umgebungsvariable %s ist gesetzt – nur für Tests gedacht", name);
	filmanh::Client::shared().start(language);
	youtube::Client::shared().start();
	filmanh_obs::auto_live_load();
	blog(LOG_INFO, "[filmanh] Plugin %s geladen", FILMANH_OBS_VERSION);
	return true;
}

void obs_module_unload(void)
{
	filmanh_obs::scene_switch_unwatch();
	filmanh_obs::auto_live_unload();
	youtube::Client::shared().stop();
	// Cancels the network requests (and a running pairing) before the pairing thread is joined
	filmanh::Client::shared().stop();
	filmanh_obs::stop_pairing();
}
