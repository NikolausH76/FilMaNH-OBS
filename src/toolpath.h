// Toolpaths of a print in FilMaNH's binary format (`3d.bin`), little-endian:
//   "FMTP", u32 version, u32 segments, u32 layers, f32×6 bounds (min xyz, max xyz in mm), u32 every, u32 reserved,
//   u32×layers first segment, i16×6×segments (x,y in 0.05 mm; z in 0.02 mm), u8×segments kind, u8×segments filament
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace filmanh {

namespace path_kind {
constexpr uint8_t OUTER = 0;
constexpr uint8_t INNER = 1;
constexpr uint8_t SURFACE = 2; // top/bottom surfaces, bridges
constexpr uint8_t TOWER = 3;   // prime tower
} // namespace path_kind

struct Toolpath {
	uint32_t segments = 0;
	uint32_t layers = 0; // all layers of the print, including skipped ones (see every)
	uint32_t every = 1;  // only every n-th layer has paths
	float bounds[6] = {};
	std::vector<uint32_t> layer_starts; // first segment per layer
	std::vector<int16_t> coords;        // 6 per segment, quantized
	std::vector<uint8_t> kind;          // path_kind per segment
	std::vector<uint8_t> filament;      // 0-based filament index (as in T<n>) per segment

	// Segment i in mm: x1, y1, z1, x2, y2, z2
	void segment(size_t i, float out[6]) const
	{
		const int16_t *q = &coords[i * 6];
		out[0] = q[0] * 0.05f;
		out[1] = q[1] * 0.05f;
		out[2] = q[2] * 0.02f;
		out[3] = q[3] * 0.05f;
		out[4] = q[4] * 0.05f;
		out[5] = q[5] * 0.02f;
	}
};

bool parse_toolpath(const uint8_t *data, size_t length, Toolpath &out, std::string *error = nullptr);

// Header only (fast; used to find the matching print)
bool read_toolpath_header(const std::string &path, uint32_t &layers, uint32_t &segments);

} // namespace filmanh
