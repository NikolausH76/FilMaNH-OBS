// Starts a YouTube broadcast and the OBS stream automatically when a print begins on the selected printer.
#pragma once

#include <cstdint>
#include <string>

namespace filmanh_obs {

struct AutoLiveSettings {
	bool enabled = false;
	std::string serial;   // empty = automatic (the printing printer)
	int min_minutes = 10; // only if at least this much print time remains
	std::string privacy = "public";
	std::string title, description; // templates with {modell}, {drucker}, {auftrag}, {material}, {restzeit}
	bool thumbnail = true;
	std::string logo; // image file for the thumbnail, optional
	bool manual = true;          // also set up a broadcast when the stream is started manually
	bool testing_project = true; // Google project in testing mode: sign-in expires after 7 days
};

// Settings per chat source (owner); the first enabled source wins.
void auto_live_configure(const void *owner, const AutoLiveSettings &settings);
void auto_live_forget(const void *owner);

void auto_live_load();
void auto_live_unload();

struct AutoLiveInfo {
	std::string text;
	int level = 0; // 0 normal, 1 warning, 2 error
};
AutoLiveInfo auto_live_info(const AutoLiveSettings &settings);
// Changes whenever the state changes (used to refresh the properties).
uint64_t auto_live_generation();

// Fetches or creates the plugin's own stream key and puts it into the OBS stream settings. UI thread.
void auto_live_setup_key();

// With a connected YouTube account OBS demands a manually set up broadcast before every start, which a plugin
// cannot handle, so auto go-live requires the account to be disconnected. UI thread only.
bool obs_account_connected();

// Strips Bambu Studio's "_plate_N" suffix and the file extension.
std::string auto_live_job_name(std::string job);

// Brand and model as FilMaNH reports them: "Bambu Lab H2C" → {"Bambu Lab", "H2C"}, "Snapmaker U1" →
// {"Snapmaker", "U1"}; unknown brand: {"", full name}
struct ModelName {
	std::string brand, model;
	std::string full() const { return brand.empty() ? model : brand + " " + model; }
};
ModelName split_model(const std::string &full);

// lines: drop lines with a missing value (description); otherwise only trim trailing separators (title).
// Texts written for Bambu Lab ("Bambu Lab {modell}", "#BambuLab") follow the printer's brand.
std::string auto_live_fill(const std::string &tpl, const std::string &brand, const std::string &model,
			   const std::string &printer, const std::string &job, const std::string &material,
			   const std::string &remaining, bool lines = false);

} // namespace filmanh_obs
