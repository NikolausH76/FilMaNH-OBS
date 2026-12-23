#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>

#include "overlay-render.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>

namespace filmanh {
namespace {

template<typename T> using CF = std::shared_ptr<std::remove_pointer_t<T>>;

template<typename T> CF<T> own(T ref)
{
	return CF<T>(ref, [](T r) {
		if (r)
			CFRelease(r);
	});
}

NSString *ns(const std::string &s)
{
	return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

struct Color {
	CGFloat r = 0, g = 0, b = 0, a = 1;
	Color alpha(CGFloat x) const { return {r, g, b, a * x}; }
};

Color rgb(uint32_t v, CGFloat a = 1)
{
	return {((v >> 16) & 0xFF) / 255.0, ((v >> 8) & 0xFF) / 255.0, (v & 0xFF) / 255.0, a};
}

std::optional<Color> parse_hex(const std::string &text)
{
	std::string h = text;
	if (!h.empty() && h[0] == '#')
		h.erase(0, 1);
	if (h.size() < 6)
		return std::nullopt;
	// Keep the substring in a variable: end points into its buffer
	const std::string digits = h.substr(0, 6);
	char *end = nullptr;
	const unsigned long v = strtoul(digits.c_str(), &end, 16);
	if (!end || *end)
		return std::nullopt;
	return rgb(static_cast<uint32_t>(v));
}

struct Palette {
	Color glass_top, glass_bottom, sheen, glow, border, primary, secondary, label, track, accent, green, amber, red,
		gray, divider;
	bool dark = true;
	bool shadow = false; // text shadow when the background is nearly transparent
	Color shadow_color;  // dark for the dark theme, light for the light theme
};

// Glass as in the FilMaNH videos: dark blue, lighter at the top, a thin edge and a faint glow in the accent color
Palette make_palette(const Style &st)
{
	const CGFloat opacity = std::clamp(st.background_opacity, 0, 100) / 100.0;
	const CGFloat edge = std::min<CGFloat>(1, 0.25 + opacity);
	Palette p;
	p.accent = rgb(st.accent);
	p.dark = !st.light;
	if (st.light) {
		p.glass_top = rgb(0xFFFFFF, opacity);
		p.glass_bottom = rgb(0xEEF2FB, std::min<CGFloat>(1, opacity * 1.08));
		p.sheen = rgb(0xFFFFFF, 0.35 * opacity);
		p.glow = p.accent.alpha(0.16 * edge);
		p.border = p.accent.alpha(0.42 * edge);
		p.primary = rgb(0x14161A);
		p.secondary = rgb(0x4E5563);
		p.label = rgb(0x6B7280);
		p.track = rgb(0x000000, 0.10);
		p.green = rgb(0x1E9E52);
		p.amber = rgb(0xC77A00);
		p.red = rgb(0xD93636);
		p.gray = rgb(0x8A909C);
		p.divider = rgb(0x000000, 0.08);
	} else {
		p.glass_top = rgb(0x141C34, opacity);
		p.glass_bottom = rgb(0x080B16, std::min<CGFloat>(1, opacity * 1.1));
		p.sheen = rgb(0xFFFFFF, 0.07 * opacity);
		p.glow = p.accent.alpha(0.20 * edge);
		p.border = p.accent.alpha(0.38 * edge);
		p.primary = rgb(0xF1F3F7);
		p.secondary = rgb(0xB4B8C0);
		p.label = rgb(0x8A8F98);
		p.track = rgb(0xFFFFFF, 0.12);
		p.green = rgb(0x4ADE80);
		p.amber = rgb(0xFFB020);
		p.red = rgb(0xFF6B6B);
		p.gray = rgb(0x8A909C);
		p.divider = rgb(0xFFFFFF, 0.08);
	}
	// Nearly transparent background: the text sits on the camera image, so use stronger colors plus shadow or glow
	p.shadow = opacity < 0.5;
	if (p.shadow && !st.light) {
		p.secondary = rgb(0xDDE1E8);
		p.label = rgb(0xC9CED8);
		p.track = rgb(0xFFFFFF, 0.28);
		p.shadow_color = rgb(0x000000, 0.9);
	} else if (p.shadow) {
		p.secondary = rgb(0x2E333B);
		p.label = rgb(0x3A404A);
		p.track = rgb(0x000000, 0.22);
		p.shadow_color = rgb(0xFFFFFF, 0.95);
	}
	return p;
}

// mono: monospaced digits so percent and time do not jitter
CF<CTFontRef> make_font_uncached(CGFloat size, CGFloat weight, bool mono)
{
	auto base = own(CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, nullptr));
	NSString *family = CFBridgingRelease(CTFontCopyFamilyName(base.get()));
	NSDictionary *attrs = @{
		(id)kCTFontFamilyNameAttribute: family,
		(id)kCTFontTraitsAttribute: @{(id)kCTFontWeightTrait: @(weight)},
	};
	auto desc = own(CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)attrs));
	if (mono)
		desc = own(CTFontDescriptorCreateCopyWithFeature(desc.get(), (__bridge CFNumberRef) @(kNumberSpacingType),
								  (__bridge CFNumberRef) @(kMonospacedNumbersSelector)));
	return own(CTFontCreateWithFontDescriptor(desc.get(), size, nullptr));
}

// Fonts are made again for every frame while the ring animates; keep them
CF<CTFontRef> make_font(CGFloat size, CGFloat weight, bool mono = false)
{
	static std::mutex mutex;
	static std::map<std::tuple<long, long, bool>, CF<CTFontRef>> fonts;
	const auto key = std::make_tuple(std::lround(size * 100), std::lround(weight * 100), mono);
	std::lock_guard<std::mutex> lock(mutex);
	auto it = fonts.find(key);
	if (it != fonts.end())
		return it->second;
	if (fonts.size() > 64)
		fonts.clear();
	return fonts[key] = make_font_uncached(size, weight, mono);
}

constexpr CGFloat kRegular = 0.0, kMedium = 0.23, kSemibold = 0.3, kBold = 0.4;

// ---------- Design parts (data/design) ----------

std::mutex g_design_mutex;
std::string g_design_dir;
std::map<std::string, CF<CGImageRef>> g_images; // failures are cached as empty entries
CF<CTFontDescriptorRef> g_mono;
bool g_mono_tried = false;

CGImageRef design_image(const std::string &name)
{
	std::lock_guard<std::mutex> lock(g_design_mutex);
	auto it = g_images.find(name);
	if (it != g_images.end())
		return it->second.get();
	CF<CGImageRef> img;
	if (!g_design_dir.empty()) {
		NSURL *url = [NSURL fileURLWithPath:[ns(g_design_dir) stringByAppendingPathComponent:ns(name)]];
		auto src = own(CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr));
		if (src)
			img = own(CGImageSourceCreateImageAtIndex(src.get(), 0, nullptr));
	}
	return (g_images[name] = img).get();
}

// Numbers in JetBrains Mono as in the videos; system font with monospaced digits if the file is missing
CF<CTFontRef> number_font(CGFloat size)
{
	CTFontDescriptorRef d = nullptr;
	{
		std::lock_guard<std::mutex> lock(g_design_mutex);
		if (!g_mono_tried && !g_design_dir.empty()) {
			g_mono_tried = true;
			NSString *path = [ns(g_design_dir) stringByAppendingPathComponent:@"jetbrains-mono-700.woff2"];
			if (NSData *data = [NSData dataWithContentsOfFile:path]) {
				auto list = own(CTFontManagerCreateFontDescriptorsFromData((__bridge CFDataRef)data));
				if (list && CFArrayGetCount(list.get()) > 0) {
					auto first = (CTFontDescriptorRef)CFArrayGetValueAtIndex(list.get(), 0);
					CFRetain(first);
					g_mono = own(first);
				}
			}
		}
		d = g_mono.get();
	}
	if (!d)
		return make_font(size, kSemibold, true);
	static std::mutex mutex;
	static std::map<long, CF<CTFontRef>> fonts;
	std::lock_guard<std::mutex> lock(mutex);
	auto &f = fonts[std::lround(size * 100)];
	if (!f)
		f = own(CTFontCreateWithFontDescriptor(d, size, nullptr));
	return f;
}

struct Run {
	NSString *text;
	CF<CTFontRef> font;
	Color color;
};

struct Line {
	CF<CTLineRef> line;
	CGFloat width = 0, ascent = 0, descent = 0;
};

Line make_line(const std::vector<Run> &runs, CGColorSpaceRef space)
{
	NSMutableAttributedString *s = [NSMutableAttributedString new];
	for (const auto &r : runs) {
		if (!r.text.length)
			continue;
		CGFloat comps[4] = {r.color.r, r.color.g, r.color.b, r.color.a};
		auto color = own(CGColorCreate(space, comps));
		NSDictionary *a = @{
			(id)kCTFontAttributeName: (__bridge id)r.font.get(),
			(id)kCTForegroundColorAttributeName: (__bridge id)color.get(),
		};
		[s appendAttributedString:[[NSAttributedString alloc] initWithString:r.text attributes:a]];
	}
	Line l;
	l.line = own(CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)s));
	CGFloat leading = 0;
	l.width = CTLineGetTypographicBounds(l.line.get(), &l.ascent, &l.descent, &leading);
	return l;
}

// Truncates with "…" when wider than max
Line fit(Line l, CGFloat max, const Run &style, CGColorSpaceRef space)
{
	if (l.width <= max || max <= 0)
		return l;
	Line token = make_line({{@"…", style.font, style.color}}, space);
	CTLineRef cut = CTLineCreateTruncatedLine(l.line.get(), max, kCTLineTruncationEnd, token.line.get());
	if (!cut)
		return l;
	Line out;
	out.line = own(cut);
	CGFloat leading = 0;
	out.width = CTLineGetTypographicBounds(cut, &out.ascent, &out.descent, &leading);
	return out;
}

NSString *fill(NSString *format, NSDictionary<NSString *, NSString *> *values)
{
	NSMutableString *s = [format mutableCopy];
	for (NSString *k in values)
		[s replaceOccurrencesOfString:[NSString stringWithFormat:@"{%@}", k]
				   withString:values[k]
				      options:0
					range:NSMakeRange(0, s.length)];
	return s;
}

using Op = std::function<void(CGContextRef)>;

CGPathRef rounded(CGRect r, CGFloat radius)
{
	radius = std::min({radius, r.size.width / 2, r.size.height / 2});
	return CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
}

void fill_round(CGContextRef c, CGRect r, CGFloat radius, Color col)
{
	if (r.size.width <= 0 || r.size.height <= 0)
		return;
	CGPathRef path = rounded(r, radius);
	CGContextSetRGBFillColor(c, col.r, col.g, col.b, col.a);
	CGContextAddPath(c, path);
	CGContextFillPath(c);
	CGPathRelease(path);
}

void stroke_round(CGContextRef c, CGRect r, CGFloat radius, Color col, CGFloat width)
{
	CGPathRef path = rounded(r, radius);
	CGContextSetRGBStrokeColor(c, col.r, col.g, col.b, col.a);
	CGContextSetLineWidth(c, width);
	CGContextAddPath(c, path);
	CGContextStrokePath(c);
	CGPathRelease(path);
}

CF<CGColorRef> cg(Color col)
{
	CGFloat comps[4] = {col.r, col.g, col.b, col.a};
	auto space = own(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
	return own(CGColorCreate(space.get(), comps));
}

void vertical_gradient(CGContextRef c, CGPoint from, CGPoint to, Color a, Color b)
{
	auto space = own(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
	CGFloat comps[8] = {a.r, a.g, a.b, a.a, b.r, b.g, b.b, b.a};
	CGFloat locs[2] = {0, 1};
	auto g = own(CGGradientCreateWithColorComponents(space.get(), comps, locs, 2));
	CGContextDrawLinearGradient(c, g.get(), from, to, kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
}

// The context has y pointing down; CGContextDrawImage expects y up
void draw_image(CGContextRef c, CGImageRef img, CGRect r)
{
	if (!img)
		return;
	CGContextSaveGState(c);
	CGContextTranslateCTM(c, r.origin.x, r.origin.y + r.size.height);
	CGContextScaleCTM(c, 1, -1);
	CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
	CGContextDrawImage(c, CGRectMake(0, 0, r.size.width, r.size.height), img);
	CGContextRestoreGState(c);
}

CF<CGContextRef> bitmap_context(int w, int h)
{
	auto space = own(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
	const uint32_t info = static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) |
			      static_cast<uint32_t>(kCGBitmapByteOrder32Little);
	auto c = own(CGBitmapContextCreate(nullptr, w, h, 8, 0, space.get(), info));
	if (c) {
		CGContextTranslateCTM(c.get(), 0, h);
		CGContextScaleCTM(c.get(), 1, -1);
	}
	return c;
}

// Pictures prepared at the size they are drawn at, so a redraw is a plain copy (the ring animates every frame)
std::mutex g_cache_mutex;
std::map<std::string, CF<CGImageRef>> g_cache;

CF<CGImageRef> cached(const std::string &key, int w, int h, const std::function<void(CGContextRef)> &draw)
{
	const std::string full = key + "@" + std::to_string(w) + "x" + std::to_string(h);
	{
		std::lock_guard<std::mutex> lock(g_cache_mutex);
		auto it = g_cache.find(full);
		if (it != g_cache.end())
			return it->second;
	}
	if (w <= 0 || h <= 0)
		return nullptr;
	auto c = bitmap_context(w, h);
	if (!c)
		return nullptr;
	draw(c.get());
	auto img = own(CGBitmapContextCreateImage(c.get()));
	std::lock_guard<std::mutex> lock(g_cache_mutex);
	if (g_cache.size() > 128)
		g_cache.clear(); // sizes change with the scale setting; holders keep their own reference
	g_cache[full] = img;
	return img;
}

CF<CGImageRef> scaled(const std::string &name, int w, int h)
{
	CGImageRef src = design_image(name);
	if (!src)
		return nullptr;
	return cached("bild:" + name, w, h, [&](CGContextRef c) { draw_image(c, src, CGRectMake(0, 0, w, h)); });
}

// Glass panel: gradient, light at the top, glow along the inside of the edge, thin edge
void draw_glass(CGContextRef c, CGRect panel, CGFloat radius, const Palette &pal, CGFloat s)
{
	CGPathRef path = rounded(panel, radius);
	CGContextSaveGState(c);
	CGContextAddPath(c, path);
	CGContextClip(c);
	vertical_gradient(c, CGPointMake(panel.origin.x, panel.origin.y),
			  CGPointMake(panel.origin.x + panel.size.width * 0.35, CGRectGetMaxY(panel)), pal.glass_top,
			  pal.glass_bottom);
	vertical_gradient(c, CGPointMake(0, panel.origin.y), CGPointMake(0, panel.origin.y + panel.size.height * 0.45),
			  pal.sheen, pal.sheen.alpha(0));
	if (pal.glow.a > 0) {
		// Glow along the inside of the edge: a few strokes fading inwards (a blurred shadow is too slow to redraw
		// while the ring animates)
		const int steps = 8;
		const CGFloat width = 3 * s;
		for (int i = 0; i < steps; i++) {
			const CGFloat k = 1.0 - static_cast<CGFloat>(i) / steps;
			const CGFloat inset = width * (i + 0.5);
			stroke_round(c, CGRectInset(panel, inset, inset), std::max<CGFloat>(0, radius - inset),
				     pal.glow.alpha(0.55 * k * k), width);
		}
	}
	CGContextRestoreGState(c);
	CGPathRelease(path);
	const CGFloat bw = std::max<CGFloat>(1, 1.5 * s);
	if (pal.border.a > 0)
		stroke_round(c, CGRectInset(panel, bw / 2, bw / 2), radius - bw / 2, pal.border, bw);
}

// ---------- Spool (3D, tinted with the filament colors) ----------

// Share of the spool that is left, 0..1; nullopt = unknown
std::optional<double> spool_share(const Spool *sp)
{
	if (!sp)
		return std::nullopt;
	const double full = sp->nominal_g > 0 ? sp->nominal_g : sp->initial_g > 0 ? sp->initial_g : 1000;
	return std::clamp(std::max(0.0, sp->remaining_g) / full, 0.0, 1.0);
}

// Five pictures: 0 = empty spool, 4 = full
int spool_level(std::optional<double> share, bool has_filament)
{
	if (!has_filament)
		return 0;
	if (!share)
		return 3;
	if (*share <= 0.005)
		return 0;
	return std::clamp(static_cast<int>(std::ceil(*share * 4 - 0.25)), 1, 4);
}

// Black filament would vanish on the dark glass: lift it a little
Color tint_of(Color col)
{
	return {0.14 + 0.86 * col.r, 0.14 + 0.86 * col.g, 0.14 + 0.86 * col.b, 1};
}

CF<CGImageRef> spool_picture(int level, const std::vector<Color> &colors, int w, int h)
{
	auto frame = scaled("spule-rahmen-" + std::to_string(level) + ".png", w, h);
	if (!frame)
		return nullptr;
	auto wind = level > 0 ? scaled("spule-wicklung-" + std::to_string(level) + ".png", w, h) : nullptr;
	std::string key = "spule:" + std::to_string(level);
	for (const auto &col : colors)
		key += ":" + std::to_string(std::lround(col.r * 255)) + "," + std::to_string(std::lround(col.g * 255)) + "," +
		       std::to_string(std::lround(col.b * 255));
	return cached(key, w, h, [&](CGContextRef c) {
		const CGRect r = CGRectMake(0, 0, w, h);
		if (wind) {
			draw_image(c, wind.get(), r);
			if (!colors.empty()) {
				// Multiply the light grey winding with the color, then cut back to the winding
				CGContextSetBlendMode(c, kCGBlendModeMultiply);
				const CGFloat sw = static_cast<CGFloat>(w) / colors.size();
				for (size_t i = 0; i < colors.size(); i++) {
					const Color t = tint_of(colors[i]);
					CGContextSetRGBFillColor(c, t.r, t.g, t.b, 1);
					CGContextFillRect(c, CGRectMake(i * sw, 0, sw + 0.5, h));
				}
				CGContextSetBlendMode(c, kCGBlendModeDestinationIn);
				draw_image(c, wind.get(), r);
			}
		}
		// Frame and winding were rendered as complementary layers: adding them leaves no seam
		CGContextSetBlendMode(c, kCGBlendModePlusLighter);
		draw_image(c, frame.get(), r);
	});
}

bool draw_spool(CGContextRef c, CGRect r, int level, const std::vector<Color> &colors, CGFloat alpha)
{
	r = CGRectIntegral(r);
	auto img = spool_picture(level, colors, static_cast<int>(r.size.width), static_cast<int>(r.size.height));
	if (!img)
		return false;
	CGContextSaveGState(c);
	CGContextSetAlpha(c, alpha);
	draw_image(c, img.get(), r);
	CGContextRestoreGState(c);
	return true;
}

// ---------- Progress ring (3D, like the FilMaNH logo) ----------

// Same framing as tools/design/render-3d.py: the picture spans 1.12 units, ring centre line 0.41, outer edge 0.5
constexpr CGFloat kRingImage = 1.12, kRingCentre = 0.41, kRingOuter = 0.5;

// The arc of the ring at fraction 0..1, from the top clockwise, as its own picture (size n × n px).
// recolor: hue of the arc (accent other than the default blue, amber while paused).
CF<CGImageRef> ring_arc(int n, double frac, std::optional<Color> recolor)
{
	if (n <= 0)
		return nullptr;
	auto arc_img = scaled("ring-bogen.png", n, n), cap_img = scaled("ring-kappe.png", n, n);
	if (!arc_img || !cap_img)
		return nullptr;
	CGImageRef arc = arc_img.get(), cap = cap_img.get();
	auto c = bitmap_context(n, n);
	if (!c)
		return nullptr;
	const CGFloat cx = n / 2.0, cy = n / 2.0, rc = kRingCentre / kRingImage * n;
	const CGRect all = CGRectMake(0, 0, n, n);
	frac = std::clamp(frac, 0.0, 1.0);
	const double end = frac * 2 * M_PI;
	auto at = [&](double a) { return CGPointMake(cx + rc * std::sin(a), cy - rc * std::cos(a)); };
	if (frac > 0.0005) {
		// Wedge from the centre; the clipped ends are covered by the round caps
		CGMutablePathRef wedge = CGPathCreateMutable();
		CGPathMoveToPoint(wedge, nullptr, cx, cy);
		const int steps = std::max(2, static_cast<int>(std::ceil(end / (M_PI / 120))));
		for (int i = 0; i <= steps; i++) {
			const double a = end * i / steps;
			CGPathAddLineToPoint(wedge, nullptr, cx + n * std::sin(a), cy - n * std::cos(a));
		}
		CGPathCloseSubpath(wedge);
		CGContextSaveGState(c.get());
		CGContextAddPath(c.get(), wedge);
		CGContextClip(c.get());
		draw_image(c.get(), arc, all);
		CGContextRestoreGState(c.get());
		CGPathRelease(wedge);
	}
	// Only the half of each cap that sticks out beyond the arc, so the tube runs smoothly into its round end
	for (int i = 0; i < 2; i++) {
		const double a = i == 0 ? 0.0 : end;
		const CGPoint p = at(a);
		const double dir = i == 0 ? -1 : 1; // before the start, after the end
		const CGFloat tx = dir * std::cos(a), ty = dir * std::sin(a); // along the ring
		const CGFloat nx = std::sin(a), ny = -std::cos(a);             // outwards
		CGMutablePathRef half = CGPathCreateMutable();
		CGPathMoveToPoint(half, nullptr, cx - nx * n, cy - ny * n);
		CGPathAddLineToPoint(half, nullptr, cx + nx * n, cy + ny * n);
		CGPathAddLineToPoint(half, nullptr, cx + nx * n + tx * n, cy + ny * n + ty * n);
		CGPathAddLineToPoint(half, nullptr, cx - nx * n + tx * n, cy - ny * n + ty * n);
		CGPathCloseSubpath(half);
		CGContextSaveGState(c.get());
		CGContextAddPath(c.get(), half);
		CGContextClip(c.get());
		draw_image(c.get(), cap, CGRectMake(p.x - n / 2.0, p.y - n / 2.0, n, n));
		CGContextRestoreGState(c.get());
		CGPathRelease(half);
	}
	if (recolor) {
		auto shape = own(CGBitmapContextCreateImage(c.get()));
		CGContextSetBlendMode(c.get(), kCGBlendModeColor);
		CGContextSetRGBFillColor(c.get(), recolor->r, recolor->g, recolor->b, 1);
		CGContextFillRect(c.get(), all);
		CGContextSetBlendMode(c.get(), kCGBlendModeDestinationIn);
		draw_image(c.get(), shape.get(), all);
	}
	return own(CGBitmapContextCreateImage(c.get()));
}

// Finish time; 12/24 h format from the macOS settings, not from the OBS language. Formatters are slow to make.
NSString *clock_text(NSDate *date, bool same_day)
{
	static std::mutex mutex;
	static NSDateFormatter *time_only, *with_day;
	std::lock_guard<std::mutex> lock(mutex);
	if (!time_only) {
		time_only = [NSDateFormatter new];
		time_only.locale = NSLocale.autoupdatingCurrentLocale;
		[time_only setLocalizedDateFormatFromTemplate:@"jmm"];
		with_day = [NSDateFormatter new];
		with_day.locale = NSLocale.autoupdatingCurrentLocale;
		[with_day setLocalizedDateFormatFromTemplate:@"EEEjmm"];
	}
	return [(same_day ? time_only : with_day) stringFromDate:date];
}

struct StateLook {
	const char *key;
	Color color;
};

StateLook state_look(const Printer &p, const Palette &pal)
{
	if (!p.connected)
		return {"State.Offline", pal.gray};
	if (p.state == "RUNNING")
		return {"State.Running", pal.green};
	if (p.state == "PREPARE")
		return {"State.Prepare", pal.accent};
	if (p.state == "PAUSE")
		return {"State.Pause", pal.amber};
	if (p.state == "FINISH")
		return {"State.Finish", pal.green};
	if (p.state == "FAILED")
		return {"State.Failed", pal.red};
	return {"State.Idle", pal.gray};
}

} // namespace

void set_design_dir(const std::string &dir)
{
	std::lock_guard<std::mutex> lock(g_design_mutex);
	if (g_design_dir == dir)
		return;
	g_design_dir = dir;
	g_images.clear();
	g_mono.reset();
	g_mono_tried = false;
}

Bitmap render_overlay(const Scene &scene, const Style &style, const TextLookup &lookup)
{
	@autoreleasepool {
		auto T = [&](const char *key) -> NSString * {
			const char *v = lookup ? lookup(key) : nullptr;
			return [NSString stringWithUTF8String:v ? v : key] ?: @"";
		};
		auto num = [](long long v) { return [NSString stringWithFormat:@"%lld", v]; };

		const CGFloat s = std::clamp(style.scale, 0.25f, 4.0f);
		const CGFloat W = std::round(520 * s);
		const CGFloat pad = std::round(22 * s);
		const CGFloat inner = W - 2 * pad;
		const Palette pal = make_palette(style);
		auto space = own(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
		const bool default_accent = style.accent == 0x7C9CFF;

		auto f_chip = make_font(15 * s, kSemibold);
		auto f_name = make_font(15 * s, kSemibold);
		auto f_title = make_font(27 * s, kBold);
		auto f_label = make_font(15.5 * s, kRegular);
		auto f_value = number_font(22 * s);
		auto f_value_small = number_font(17 * s);
		auto f_spool = make_font(17 * s, kSemibold);
		auto f_detail = make_font(14.5 * s, kRegular);
		auto f_message = make_font(19 * s, kSemibold);
		auto f_notice = make_font(15.5 * s, kMedium);
		auto f_footer = make_font(14 * s, kSemibold);

		std::vector<Op> ops;
		CGFloat y = pad;

		auto put_line = [&](const Line &l, CGFloat x, CGFloat top, CGFloat h) {
			CGFloat baseline = std::round(top + (h - (l.ascent + l.descent)) / 2 + l.ascent);
			auto line = l.line;
			bool shadow = pal.shadow;
			Color sc = pal.shadow_color;
			ops.push_back([=](CGContextRef c) {
				CGContextSaveGState(c);
				if (shadow) {
					auto col = cg(sc);
					CGContextSetShadowWithColor(c, CGSizeMake(0, 1 * s), 4 * s, col.get());
				}
				CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
				CGContextSetTextPosition(c, x, baseline);
				CTLineDraw(line.get(), c);
				CGContextRestoreGState(c);
			});
		};

		auto put_dot = [&](CGFloat cx, CGFloat cy, CGFloat r, Color col, bool glow) {
			ops.push_back([=](CGContextRef c) {
				CGContextSaveGState(c);
				if (glow) {
					auto g = cg(col.alpha(0.9));
					CGContextSetShadowWithColor(c, CGSizeZero, 7 * s, g.get());
				}
				CGContextSetRGBFillColor(c, col.r, col.g, col.b, col.a);
				CGContextFillEllipseInRect(c, CGRectMake(cx - r, cy - r, 2 * r, 2 * r));
				CGContextRestoreGState(c);
			});
		};

		auto divider = [&](CGFloat at) {
			const Color col = pal.divider;
			const CGFloat x0 = pad, w = inner, h = std::max<CGFloat>(1, s);
			ops.push_back([=](CGContextRef c) {
				CGContextSetRGBFillColor(c, col.r, col.g, col.b, col.a);
				CGContextFillRect(c, CGRectMake(x0, std::round(at), w, h));
			});
		};

		// Status chip ("● Druckt") on the left, printer name on the right
		auto header = [&](NSString *label, Color color, NSString *right) {
			const CGFloat h = std::round(32 * s);
			const CGFloat dot = 4.5 * s, gap = 9 * s, side = 13 * s;
			Line l = make_line({{label, f_chip, pal.primary}}, space.get());
			const CGFloat cw = side + 2 * dot + gap + l.width + side;
			const CGRect chip = CGRectMake(pad, y, cw, h);
			const Color fillc = color.alpha(pal.dark ? 0.16 : 0.13), edge = color.alpha(0.42);
			const CGFloat lw = std::max<CGFloat>(1, s);
			ops.push_back([=](CGContextRef c) {
				fill_round(c, chip, h / 2, fillc);
				stroke_round(c, CGRectInset(chip, lw / 2, lw / 2), h / 2, edge, lw);
			});
			put_dot(pad + side + dot, y + h / 2, dot, color, pal.dark);
			put_line(l, pad + side + 2 * dot + gap, y, h);
			if (right.length) {
				const CGFloat max = inner - cw - 16 * s;
				Run r_run{right, f_name, pal.label};
				Line r = fit(make_line({r_run}, space.get()), max, r_run, space.get());
				put_line(r, pad + inner - r.width, y, h);
			}
			y += h;
		};

		const Printer *p = scene.printer;
		if (!p) {
			// Never put the computer name into the image (it often contains the owner's real name)
			NSDictionary *vals = @{@"computer": @"FilMaNH"};
			NSString *message = @"";
			Color dot = pal.gray;
			switch (scene.notice) {
			case Notice::Unpaired:
				message = T("Notice.Unpaired");
				break;
			case Notice::Connecting:
				message = fill(T("Notice.Connecting"), vals);
				dot = pal.accent;
				break;
			case Notice::Unreachable:
				message = fill(T("Notice.Unreachable"), vals);
				dot = pal.amber;
				break;
			case Notice::Revoked:
				message = T("Notice.Revoked");
				dot = pal.red;
				break;
			case Notice::Foreign:
				message = T("Notice.Foreign");
				dot = pal.red;
				break;
			case Notice::NoPrinter:
			case Notice::None:
				message = T("Notice.NoPrinter");
				break;
			}
			header(@"FilMaNH", dot, @"");
			y += std::round(12 * s);
			auto color = cg(pal.secondary);
			NSAttributedString *as = [[NSAttributedString alloc]
				initWithString:message
				    attributes:@{
					    (id)kCTFontAttributeName: (__bridge id)f_notice.get(),
					    (id)kCTForegroundColorAttributeName: (__bridge id)color.get(),
				    }];
			auto setter = own(CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)as));
			CFIndex start = 0;
			const CGFloat lh = std::round(22 * s);
			while (start < (CFIndex)as.length) {
				CFIndex count = CTTypesetterSuggestLineBreak(setter.get(), start, inner);
				if (count <= 0)
					break;
				Line l;
				l.line = own(CTTypesetterCreateLine(setter.get(), CFRangeMake(start, count)));
				CGFloat leading = 0;
				l.width = CTLineGetTypographicBounds(l.line.get(), &l.ascent, &l.descent, &leading);
				put_line(l, pad, y, lh);
				y += lh;
				start += count;
			}
		} else {
			StateLook look = state_look(*p, pal);
			header(T(look.key), look.color, style.show_name ? ns(p->name) : @"");
			const bool printing = p->connected && p->printing();
			// While preparing, the printer still reports progress of the previous print
			const bool preparing = p->state == "PREPARE";

			// Label/value pairs next to the ring
			struct Pair {
				NSString *label;
				std::vector<Run> value;
			};
			std::vector<Pair> pairs;
			auto temp = [](std::optional<double> t) {
				return t ? [NSString stringWithFormat:@"%ld\u00B0", std::lround(*t)] : @"\u2013";
			};

			if (printing) {
				const bool show_job = style.show_job && !p->job.empty();
				if (show_job) {
					y += std::round(14 * s);
					const CGFloat h = std::round(34 * s);
					Run job{ns(p->job), f_title, pal.primary};
					put_line(fit(make_line({job}, space.get()), inner, job, space.get()), pad, y, h);
					y += h;
				}
				if (style.show_time && p->remaining_min && !preparing) {
					const int m = std::max(0, *p->remaining_min);
					NSString *dur = m < 60 ? fill(T("Duration.Minutes"), @{@"m": num(m)})
							       : fill(T("Duration.Compact"),
								      @{@"h": num(m / 60), @"mm": [NSString stringWithFormat:@"%02d", m % 60]});
					pairs.push_back({T("Grid.Remaining"), {{dur, f_value, pal.primary}}});
					NSDate *end = [NSDate dateWithTimeIntervalSince1970:scene.now_ms / 1000.0 + m * 60.0];
					NSDate *ref = [NSDate dateWithTimeIntervalSince1970:scene.now_ms / 1000.0];
					const bool same_day = [NSCalendar.currentCalendar isDate:end inSameDayAsDate:ref];
					pairs.push_back({T("Grid.Eta"), {{clock_text(end, same_day), f_value, pal.primary}}});
				}
				if (style.show_layer && p->layer && p->total_layers && *p->total_layers > 0)
					pairs.push_back({T("Grid.Layer"),
							 {{num(*p->layer), f_value, pal.primary},
							  {[@"/" stringByAppendingString:num(*p->total_layers)], f_value_small, pal.label}}});
			}
			if (style.show_temps && p->connected && (p->nozzle_temp_c || p->bed_temp_c || scene.temps_known))
				pairs.push_back({T("Grid.Temps"),
						 {{temp(p->nozzle_temp_c), f_value, pal.primary},
						  {@" / ", f_value_small, pal.label},
						  {temp(p->bed_temp_c), f_value, pal.primary}}});

			const bool show_ring = printing && style.show_progress && p->percent.has_value() && !preparing;
			if (!printing) {
				const char *key = !p->connected            ? "Message.Offline"
						  : p->state == "FINISH" ? "Message.Finish"
						  : p->state == "FAILED" ? "Message.Failed"
									 : "Message.Idle";
				y += std::round(12 * s);
				const CGFloat h = std::round(28 * s);
				Run msg{T(key), f_message, pal.secondary};
				put_line(fit(make_line({msg}, space.get()), inner, msg, space.get()), pad, y, h);
				y += h;
			}

			if (show_ring || !pairs.empty()) {
				y += std::round(14 * s);
				const CGFloat ring = std::round(132 * s); // outer edge of the ring
				const CGFloat row = std::round(32 * s);
				const CGFloat x0 = show_ring ? pad + ring + std::round(26 * s) : pad;
				const CGFloat block = std::max(show_ring ? ring : 0, row * pairs.size());
				if (show_ring) {
					const double target = std::clamp(*p->percent, 0, 100);
					const double shown = std::clamp(scene.shown_percent.value_or(target), 0.0, 100.0);
					const CGFloat box = ring * kRingImage / (2 * kRingOuter); // picture size around the ring
					const CGFloat top = y + (block - ring) / 2;
					const int n = static_cast<int>(std::ceil(box));
					const CGRect r = CGRectMake(std::round(pad + ring / 2 - n / 2.0), std::round(top + ring / 2 - n / 2.0), n, n);
					std::optional<Color> recolor;
					if (p->state == "PAUSE")
						recolor = pal.amber;
					else if (!default_accent)
						recolor = pal.accent;
					CF<CGImageRef> arc = ring_arc(n, shown / 100.0, recolor);
					CF<CGImageRef> track = scaled("ring-spur.png", n, n);
					const Color fallback_track = pal.track, fallback_fill = recolor.value_or(pal.accent);
					ops.push_back([=](CGContextRef c) {
						if (track && arc) {
							draw_image(c, track.get(), r);
							draw_image(c, arc.get(), r);
							return;
						}
						// Without the 3D parts: a flat ring
						const CGFloat lw = 12 * s, rr = ring / 2 - lw / 2;
						const CGPoint m = CGPointMake(CGRectGetMidX(r), CGRectGetMidY(r));
						CGContextSetLineWidth(c, lw);
						CGContextSetLineCap(c, kCGLineCapRound);
						CGContextSetRGBStrokeColor(c, fallback_track.r, fallback_track.g, fallback_track.b, fallback_track.a);
						CGContextStrokeEllipseInRect(c, CGRectMake(m.x - rr, m.y - rr, 2 * rr, 2 * rr));
						if (shown > 0) {
							CGContextSetRGBStrokeColor(c, fallback_fill.r, fallback_fill.g, fallback_fill.b, 1);
							CGContextAddArc(c, m.x, m.y, rr, -M_PI / 2, -M_PI / 2 + shown / 100 * 2 * M_PI, 0);
							CGContextStrokePath(c);
						}
					});
					// Percent in the hole; smaller if it does not fit
					NSString *pct = fill(T("Format.Percent"), @{@"n": num(std::lround(shown))});
					const CGFloat hole = ring * (kRingCentre - 0.09) / kRingOuter * 0.9;
					CGFloat size = 25 * s;
					Line l = make_line({{pct, number_font(size), pal.primary}}, space.get());
					if (l.width > hole) {
						size *= hole / l.width;
						l = make_line({{pct, number_font(size), pal.primary}}, space.get());
					}
					put_line(l, pad + ring / 2 - l.width / 2, top + ring / 2 - 15 * s, 30 * s);
				}
				CGFloat label_w = 0;
				std::vector<Line> labels;
				for (const auto &pr : pairs) {
					labels.push_back(make_line({{pr.label, f_label, pal.label}}, space.get()));
					label_w = std::max(label_w, labels.back().width);
				}
				CGFloat ry = y + (block - row * pairs.size()) / 2;
				const CGFloat vx = x0 + label_w + std::round(18 * s);
				for (size_t i = 0; i < pairs.size(); i++) {
					put_line(labels[i], x0, ry, row);
					Run base{@"", f_value, pal.primary};
					put_line(fit(make_line(pairs[i].value, space.get()), pad + inner - vx, base, space.get()), vx, ry, row);
					ry += row;
				}
				y += block;
			}

			// Spools: the slot in use is marked; with "filament" also its name and what is left
			auto slot_colors = [&](const Slot &slot) {
				std::vector<Color> out;
				if (const Spool *sp = scene.snapshot ? scene.snapshot->slot_spool(slot) : nullptr)
					for (const auto &c : sp->colors)
						if (auto col = parse_hex(c))
							out.push_back(*col);
				if (out.empty()) {
					if (auto col = parse_hex(slot.color))
						out.push_back(*col);
					else if (!slot.material.empty())
						out.push_back(pal.gray);
				}
				return out;
			};
			auto slot_level = [&](const Slot &slot) {
				const Spool *sp = scene.snapshot ? scene.snapshot->slot_spool(slot) : nullptr;
				const bool has = sp || !slot.material.empty() || !slot.color.empty();
				return spool_level(spool_share(sp), has);
			};

			bool separated = false;
			auto separate = [&]() {
				if (separated)
					return;
				separated = true;
				y += std::round(16 * s);
				divider(y);
				y += std::round(4 * s);
			};

			if (style.show_ams && !p->units.empty()) {
				const CGFloat box = std::round(54 * s); // picture; the spool fills about two thirds
				const CGFloat step = std::round(44 * s);
				const CGFloat unit_gap = std::round(14 * s);
				const CGFloat mark = std::round(4 * s);
				bool any = false;
				CGFloat x = pad - (box - step) / 2;
				bool first = true;
				for (const auto &u : p->units) {
					if (u.slots.empty())
						continue;
					// FilMaNH always reports the external holder; hide it while it is empty
					const bool empty_external =
						u.kind == "external" && std::all_of(u.slots.begin(), u.slots.end(), [](const Slot &sl) {
							return sl.material.empty() && sl.color.empty() && !sl.spool_id;
						});
					if (empty_external)
						continue;
					if (!any) {
						separate();
						y += std::round(6 * s);
						any = true;
					}
					const CGFloat need = u.slots.size() * step;
					if (!first)
						x += unit_gap;
					if (!first && x + need > pad + inner + (box - step) / 2) {
						x = pad - (box - step) / 2;
						y += box + mark;
					}
					first = false;
					for (const auto &slot : u.slots) {
						const CGRect r = CGRectMake(x, y, box, box);
						const std::vector<Color> colors = slot_colors(slot);
						const int level = slot_level(slot);
						const bool active = printing && slot.printing;
						const bool empty = colors.empty();
						const Color acc = pal.accent;
						const Color empty_edge = pal.track;
						ops.push_back([=](CGContextRef c) {
							if (!draw_spool(c, r, level, colors, empty ? 0.45 : 1.0)) {
								// Without the 3D parts: a color chip
								const CGRect chip = CGRectInset(r, r.size.width * 0.25, r.size.height * 0.25);
								if (empty)
									stroke_round(c, chip, 5 * s, empty_edge, 1.5 * s);
								else
									fill_round(c, chip, 5 * s, colors.front());
							}
							if (active) {
								const CGRect bar = CGRectMake(CGRectGetMidX(r) - 8 * s, CGRectGetMaxY(r) + 1 * s, 16 * s, mark);
								CGContextSaveGState(c);
								auto g = cg(acc);
								CGContextSetShadowWithColor(c, CGSizeZero, 6 * s, g.get());
								fill_round(c, bar, mark / 2, acc);
								CGContextRestoreGState(c);
							}
						});
						x += step;
					}
				}
				if (any)
					y += box + mark + std::round(2 * s);
			}

			if (style.show_filament && printing) {
				if (const Slot *slot = p->printing_slot()) {
					const Spool *sp = scene.snapshot ? scene.snapshot->slot_spool(*slot) : nullptr;
					NSString *title = @"";
					NSMutableArray<NSString *> *details = [NSMutableArray array];
					if (sp) {
						NSString *name = ns(sp->name);
						NSString *color_name = ns(sp->color_name);
						title = color_name.length ? (name.length ? [NSString stringWithFormat:@"%@ %@", name, color_name]
											 : color_name)
									  : name;
						if (!title.length)
							title = ns(sp->material);
						if (!sp->vendor.empty())
							[details addObject:ns(sp->vendor)];
						[details addObject:fill(T("Filament.Remaining"),
									@{@"g": [NSString stringWithFormat:@"%.0f",
													  std::max(0.0, sp->remaining_g)]})];
					} else {
						title = ns(slot->material);
					}
					if (title.length) {
						separate();
						y += std::round(style.show_ams ? 8 * s : 12 * s);
						const CGFloat box = std::round(74 * s);
						const CGFloat h = std::round(62 * s);
						const std::vector<Color> colors = slot_colors(*slot);
						const std::optional<double> share = spool_share(sp);
						const int level = spool_level(share, !colors.empty());
						const CGRect r = CGRectMake(pad - std::round(10 * s), y + (h - box) / 2, box, box);
						ops.push_back([=](CGContextRef c) {
							if (!draw_spool(c, r, level, colors, 1.0) && !colors.empty())
								fill_round(c, CGRectInset(r, r.size.width * 0.3, r.size.height * 0.3), 4 * s,
									   colors.front());
						});
						const CGFloat x = pad + box - std::round(4 * s);
						const CGFloat tw = pad + inner - x;
						Run t_run{title, f_spool, pal.primary};
						const bool bar = share.has_value() && !colors.empty();
						const CGFloat th = std::round(22 * s), dh = std::round(19 * s);
						const CGFloat top = y + (h - th - dh - (bar ? 12 * s : 0)) / 2;
						put_line(fit(make_line({t_run}, space.get()), tw, t_run, space.get()), x, top, th);
						if (details.count) {
							Run d_run{[details componentsJoinedByString:@" \u00B7 "], f_detail, pal.secondary};
							put_line(fit(make_line({d_run}, space.get()), tw, d_run, space.get()), x, top + th, dh);
						}
						if (bar) {
							const CGRect track = CGRectMake(x, top + th + dh + 5 * s, std::min(tw, 240 * s), 6 * s);
							const Color trackc = pal.track, fc = colors.front();
							const double fr = *share;
							// White filament on the light glass needs an edge
							const bool edge = !pal.dark && 0.2126 * fc.r + 0.7152 * fc.g + 0.0722 * fc.b > 0.8;
							ops.push_back([=](CGContextRef c) {
								fill_round(c, track, track.size.height / 2, trackc);
								if (edge && fr > 0)
									stroke_round(c,
										     CGRectInset(CGRectMake(track.origin.x, track.origin.y,
													    std::max(track.size.height, track.size.width * fr),
													    track.size.height),
												 0.5 * s, 0.5 * s),
										     track.size.height / 2, rgb(0x000000, 0.25), s);
								if (fr > 0) {
									CGContextSaveGState(c);
									auto g = cg(fc.alpha(0.8));
									CGContextSetShadowWithColor(c, CGSizeZero, 6 * s, g.get());
									fill_round(c,
										   CGRectMake(track.origin.x, track.origin.y,
											      std::max(track.size.height, track.size.width * fr),
											      track.size.height),
										   track.size.height / 2, fc);
									CGContextRestoreGState(c);
								}
							});
						}
						y += h;
					}
				}
			}
		}

		if (!scene.footer.empty()) {
			y += std::round(14 * s);
			const CGFloat h = std::round(20 * s);
			const CGFloat r = 4 * s;
			put_dot(pad + r, y + h / 2, r, pal.amber, pal.dark);
			Run run{ns(scene.footer), f_footer, pal.amber};
			put_line(fit(make_line({run}, space.get()), inner - 3 * r, run, space.get()), pad + 3 * r, y, h);
			y += h;
		}

		y += pad;
		const int width = static_cast<int>(W);
		const int height = static_cast<int>(std::ceil(y));

		Bitmap bmp;
		bmp.width = width;
		bmp.height = height;
		bmp.bgra.assign(static_cast<size_t>(width) * height * 4, 0);
		const uint32_t info = static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) |
				      static_cast<uint32_t>(kCGBitmapByteOrder32Little);
		CGContextRef c = CGBitmapContextCreate(bmp.bgra.data(), width, height, 8, width * 4, space.get(), info);
		if (!c)
			return {};
		// Origin top left, y pointing down
		CGContextTranslateCTM(c, 0, height);
		CGContextScaleCTM(c, 1, -1);
		CGContextSetShouldSmoothFonts(c, false);
		CGContextSetAllowsFontSubpixelPositioning(c, true);
		CGContextSetShouldSubpixelPositionFonts(c, true);

		draw_glass(c, CGRectMake(0, 0, width, height), 22 * s, pal, s);
		for (const auto &op : ops)
			op(c);
		CGContextRelease(c);
		return bmp;
	}
}

} // namespace filmanh
