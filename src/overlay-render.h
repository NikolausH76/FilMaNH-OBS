// Renders the printer info panel as a BGRA bitmap (premultiplied alpha, sRGB, rows top-down).
// No OBS dependency, so tools/preview can render the same panel to PNG.
#pragma once

#include "filmanh-model.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace filmanh {

struct Style {
	float scale = 1.0f; // 1.0 = 520 px wide
	bool light = false;
	int background_opacity = 80;  // 0-100 %
	uint32_t accent = 0x7C9CFF;   // 0xRRGGBB
	bool show_name = true;
	bool show_job = true;
	bool show_progress = true;
	bool show_time = true;        // remaining time and finish time
	bool show_layer = true;
	bool show_temps = true;       // nozzle and bed, if FilMaNH reports them
	bool show_ams = true;         // AMS slots with filament colors
	bool show_filament = true;    // active filament and what is left on the spool
};

// Shown instead of printer data
enum class Notice { None, Unpaired, Connecting, Unreachable, Revoked, Foreign, NoPrinter };

struct Scene {
	const Snapshot *snapshot = nullptr; // for spool names
	const Printer *printer = nullptr;   // nullptr: show the notice
	Notice notice = Notice::None;
	std::string computer;  // computer name used in notices
	int64_t now_ms = 0;    // for the finish time
	std::string locale;    // OBS locale, e.g. de-DE (currently unused; times follow the macOS region)
	std::string footer;    // line at the bottom (e.g. stream end countdown), empty = none
	bool temps_known = false; // temperatures seen recently (show the row with "–" if missing)
	std::optional<double> shown_percent; // progress while it animates towards printer->percent
};

struct Bitmap {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> bgra; // width * height * 4
};

// Looks up a key from data/locale/*.ini
using TextLookup = std::function<const char *(const char *key)>;

Bitmap render_overlay(const Scene &scene, const Style &style, const TextLookup &text);

// Folder with the 3D parts and the number font (data/design). Set once before the first render; without it the
// panel falls back to flat shapes and the system font.
void set_design_dir(const std::string &dir);

} // namespace filmanh
