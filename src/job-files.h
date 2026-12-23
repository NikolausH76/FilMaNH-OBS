// Read-only access to FilMaNH's per-print files on this Mac (drucke/<job>/3d.bin, druck.gcode.3mf, schichten.json).
// Without a job id, the newest 3d.bin with a matching layer count not older than earliest_ms is used.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace filmanh {

struct JobQuery {
	int total_layers = 0;
	int64_t earliest_ms = 0;
	// `print.job_id` (FilMaNH 1.2.7 or later): use exactly this folder, no guessing
	int64_t job_id = 0;
};

struct JobFile {
	std::string dir;
	std::string name; // folder name = job id in FilMaNH
	int64_t mtime_ms = 0;
	uint64_t size = 0;
	uint32_t layers = 0;
	uint32_t segments = 0;

	bool same(const JobFile &o) const { return dir == o.dir && mtime_ms == o.mtime_ms && size == o.size; }
};

// FILMANH_DATA_DIR replaces FilMaNH's data folder (tests)
std::string filmanh_jobs_dir();

// FilMaNH on this Mac only shows a FilMaNH Station that is the main device (FilMaNH 1.4+): the station's name. The
// plugin then has to pair with the station (in FilMaNH, "Show QR code" shows the station's code).
std::optional<std::string> filmanh_display_of();

// With a known job id: FilMaNH's folder on this Mac, otherwise a local copy fetched from FilMaNH 1.2.7+ over the API.
std::optional<JobFile> find_job_file(const JobQuery &query);

// Path of one file of a print (e.g. "bild.png"), local or fetched; empty if FilMaNH does not offer it. Blocking.
std::string job_file_path(int64_t job_id, const std::string &file);

// Filaments from Metadata/slice_info.config in the print file; index = filament (0-based)
struct SliceFilament {
	std::string color; // "#RRGGBB" or empty
	std::string material;
	double used_g = 0; // planned usage according to the slicer
};
std::vector<SliceFilament> slice_filaments(const std::string &job_dir);

std::vector<std::string> slice_colors(const std::string &job_dir);

// Usage per layer from `schichten.json` in the print folder: cumulative mm per layer and filament (model plus
// flushing) and the filament changes. Empty if the file is missing or invalid.
struct LayerChange {
	uint32_t layer = 0;          // 1-based like the printer's layer number
	uint32_t filament = 0;       // 0-based as in the print file
	std::optional<int> min_left; // remaining minutes according to the slicer
};

struct LayerTable {
	std::vector<std::vector<float>> cum; // [layer, 0-based][filament]: mm up to and including this layer
	std::vector<LayerChange> changes;    // in print order
	std::vector<float> flush_mm;         // [filament]: flushed in total (purging between colors)
	std::vector<float> model_mm;         // [filament]: extruded in total without flushing (object and tower)
	bool empty() const { return cum.empty(); }
};

LayerTable read_layer_table(const std::string &job_dir);

} // namespace filmanh
