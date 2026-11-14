#include "toolpath.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace filmanh {
namespace {

constexpr size_t kHeader = 48;

uint32_t u32(const uint8_t *p)
{
	return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

float f32(const uint8_t *p)
{
	uint32_t v = u32(p);
	float f;
	std::memcpy(&f, &v, 4);
	return f;
}

} // namespace

bool parse_toolpath(const uint8_t *data, size_t length, Toolpath &out, std::string *error)
{
	auto fail = [&](const char *why) {
		if (error)
			*error = why;
		return false;
	};
	if (length < kHeader || std::memcmp(data, "FMTP", 4) != 0)
		return fail("keine 3D-Daten von FilMaNH");
	if (u32(data + 4) != 1)
		return fail("unbekannte Version der 3D-Daten");
	const uint64_t n = u32(data + 8), layers = u32(data + 12);
	const uint64_t need = kHeader + layers * 4 + n * 12 + n + n;
	if (length < need)
		return fail("3D-Daten unvollständig");

	Toolpath t;
	t.segments = static_cast<uint32_t>(n);
	t.layers = static_cast<uint32_t>(layers);
	for (int i = 0; i < 6; i++)
		t.bounds[i] = f32(data + 16 + i * 4);
	t.every = u32(data + 40) ? u32(data + 40) : 1;

	const uint8_t *p = data + kHeader;
	t.layer_starts.resize(layers);
	for (uint64_t i = 0; i < layers; i++) {
		t.layer_starts[i] = u32(p + i * 4);
		// Must ascend and stay in range, otherwise drawing would read past the buffers
		if (t.layer_starts[i] > t.segments || (i > 0 && t.layer_starts[i] < t.layer_starts[i - 1]))
			return fail("Schichttabelle der 3D-Daten fehlerhaft");
	}
	p += layers * 4;
	t.coords.resize(n * 6);
	for (uint64_t i = 0; i < n * 6; i++)
		t.coords[i] = static_cast<int16_t>(uint16_t(p[i * 2]) | uint16_t(p[i * 2 + 1]) << 8);
	p += n * 12;
	t.kind.assign(p, p + n);
	p += n;
	t.filament.assign(p, p + n);
	out = std::move(t);
	return true;
}

bool read_toolpath_header(const std::string &path, uint32_t &layers, uint32_t &segments)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	uint8_t head[kHeader];
	const bool ok = std::fread(head, 1, kHeader, f) == kHeader && std::memcmp(head, "FMTP", 4) == 0;
	std::fclose(f);
	if (!ok)
		return false;
	segments = u32(head + 8);
	layers = u32(head + 12);
	return true;
}

} // namespace filmanh
