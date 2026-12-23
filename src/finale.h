// Result card at the print end ("finale"): what the print took, how much went into flushing and the prime tower, and
// how close FilMaNH's and the print file's time predictions came. Shown by the events source after the 3D model has
// rebuilt the print.
#pragma once

#include "filmanh-model.h"

#include <cstdint>
#include <optional>
#include <string>

namespace filmanh_obs::finale {

// From the print end until the result card has gone again: scene switch and stream end wait at least this long
constexpr int64_t kTotalMs = 30000;
// The card comes this long after the print end (the 3D model rebuilds the print first) and stays this long
constexpr double kCardDelaySeconds = 10.5;
constexpr int kCardMs = 14000;

// Finale switched on (Stream automation › transitions)
bool enabled();

// Any thread: remember FilMaNH's prediction early in each print (in a file, so an OBS restart keeps it). Later
// predictions are not taken: they would make the comparison unfair.
void observe(const filmanh::Snapshot &snap);

// Any thread (reads files; run in the background): share of all filament that went into flushing and the prime
// tower, 0 … 1; nullopt if the print's files are not available.
std::optional<double> waste_share(int64_t job_id);

struct Winner {
	std::string name, guess; // "Clara", "21:35"
	int off_min = 0;
};

// The card for the page ("filmanhSpot", art "finale"). accent/deep: "#RRGGBB".
std::string card(const filmanh::Snapshot &snap, const filmanh::Printer &p, int64_t finished_ms,
		 std::optional<double> waste, const std::optional<Winner> &winner, const std::string &accent,
		 const std::string &deep, int duration_ms);

// Sample card (preview button)
std::string sample_card(const std::string &accent, const std::string &deep, int duration_ms);

// Preview button: counter the events sources watch
void preview();
int preview_count();

} // namespace filmanh_obs::finale
