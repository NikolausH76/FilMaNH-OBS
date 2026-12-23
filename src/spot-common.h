// Shared code of the animated sources ("FilMaNH Werbung", "FilMaNH Ereignisse"): print facts and placeholders,
// JSON for the page, colors and the private browser source showing data/werbung/plugin.html.
#pragma once

#include <obs-module.h>

#include "cancel.h"
#include "filmanh-model.h"
#include "job-files.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace filmanh_obs::spot {

// Facts about a running (or just finished) print, already formatted for the placeholders
struct PrintFacts {
	std::string printer, job, material, grams, cost;
	// Everything as in the ticker and the thumbnail: material, energy and machine time (FilMaNH 1.2.7+)
	std::string total_cost;
	// End card: FilMaNH has booked the print (values are the booked ones)
	bool booked = false;
	std::string color_name; // color name of the active spool
	std::string slot;       // e.g. "AMS 1 · Slot 3"
	std::string remaining;  // left on the spool ("120 g")
	std::string nozzle, bed; // "220 °C", empty = not reported
	std::optional<int> percent, layer, total_layers, remaining_min;
	bool preparing = false;
	// Extra placeholders (e.g. from YouTube chat: name, betrag, nachricht, stufe, monate, anzahl)
	std::vector<std::pair<std::string, std::string>> extra;
};

struct JobInfo {
	bool found = false;
	std::string dir; // job folder in FilMaNH
	std::vector<filmanh::SliceFilament> filaments;
	filmanh::LayerTable layers; // only filled by lookup_job_layers
};

std::string trim(const std::string &s);
bool printing_state(const std::string &s);
// Streaming or recording is active (always true with FILMANH_TEST_STREAMING)
bool live_output();

// Invalid UTF-8 becomes U+FFFD
std::string quote(const std::string &s);

// Minimal JSON object. Integers only: %g depends on LC_NUMERIC and could write "1,25".
class Json {
public:
	Json &str(const char *key, const std::string &value) { return raw(key, quote(value)); }
	Json &num(const char *key, long long value) { return raw(key, std::to_string(value)); }
	Json &list(const char *key, const std::vector<std::string> &values);
	Json &raw(const char *key, const std::string &json);
	std::string done() const { return s_ + "}"; }

private:
	std::string s_ = "{";
};

std::string hex(uint32_t rgb);
// Darker, slightly desaturated accent for gradients and bars (#7C9CFF -> #2A59D6)
uint32_t deeper(uint32_t rgb);
// OBS stores colors as 0xAABBGGRR
uint32_t rgb_from_obs(long long abgr);

std::string duration_text(std::optional<int> minutes);
std::string percent_text(std::optional<int> percent);
std::string temperature_text(std::optional<double> celsius);

// The text is split into sections by "·". A section whose placeholders are all empty is dropped (so no "ca. "
// without an amount remains); if only some are empty, the section stays.
std::vector<std::string> fill_facts_parts(const std::string &tpl, const PrintFacts &f);
std::string fill_facts(const std::string &tpl, const PrintFacts &f);

// Finds the print file and reads its filaments; never throws (runs via std::async). cancel: set it before waiting for
// the task, otherwise a running download holds OBS up.
JobInfo lookup_job(filmanh::JobQuery query, filmanh::CancelFlag cancel);
// Same, plus per-layer usage from schichten.json
JobInfo lookup_job_layers(filmanh::JobQuery query, filmanh::CancelFlag cancel);

// Slot label as shown in FilMaNH, e.g. "AMS 1 · Slot 3", "Kopf 2" (slot points into p.units)
std::string slot_label(const filmanh::Printer &p, const filmanh::Slot &slot);
// Unit name as shown in FilMaNH ("AMS 1", "AMS HT 1", "Köpfe", "CFS 2" …); numbered: "AMS 1" instead of "AMS"
std::string unit_name(const std::string &kind, int id, bool numbered);
// External holder or input (no humidity, hidden while empty)
bool external_unit(const filmanh::Unit &u);
// old: previous facts; keeps the job name while it is briefly missing
PrintFacts basic_facts(const filmanh::Snapshot &snap, const filmanh::Printer &p, const PrintFacts *old);
// Material, planned usage and cost from the print file (single-color prints only)
void describe_material(const filmanh::Snapshot &snap, const filmanh::Printer &p, const JobInfo &job, PrintFacts &f);

// Private browser source sized to the OBS canvas. Each spot is sent to the page as an event via obs-browser's
// "javascript_event" proc handler.
class Browser {
public:
	enum class Missing { None, Browser, Page };

	// page: file in data/; width/height 0 = canvas size
	void create(obs_source_t *parent, const char *name, const char *page = "werbung/plugin.html", uint32_t width = 0,
		    uint32_t height = 0);
	// 0 = canvas size
	void set_size(uint32_t width, uint32_t height);
	void destroy();
	// Graphics thread: follows canvas size and frame rate, waits for the page to load. Returns true when the page
	// reloads (a running spot is lost).
	bool tick(float seconds);
	bool ready() const { return page_wait_ <= 0; } // without obs-browser (test tool) spots only go to the log
	Missing missing() const { return missing_; }
	void send(const char *event, const std::string &json);
	void render() const;
	void enumerate(obs_source_enum_proc_t cb, void *param) const;
	uint32_t width() const;
	uint32_t height() const;

private:
	obs_source_t *parent_ = nullptr;
	obs_source_t *source_ = nullptr;
	Missing missing_ = Missing::None;
	double page_wait_ = 0;
	double size_timer_ = 0;
	uint32_t width_ = 0, height_ = 0;
	uint32_t fixed_width_ = 0, fixed_height_ = 0; // 0 = canvas size
	int fps_ = 0;
};

} // namespace filmanh_obs::spot
