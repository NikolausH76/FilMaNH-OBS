#include "live-thumbnail.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include "auto-live.h"
#include "filmanh-client.h"
#include "job-files.h"
#include "model-source.h"
#include "realistic-render.h"
#include "source-common.h"
#include "spot-common.h"
#include "werbung-format.h"
#include "youtube-client.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

namespace filmanh_obs {
namespace {

constexpr size_t kWidth = 1280, kHeight = 720; // 16:9, YouTube's thumbnail size
constexpr double kModelX = 632, kModelW = 648; // the model fills the right part
constexpr double kLeft = 48, kTextW = 600;     // text column
constexpr double kCardsW = 620;                // the card row may reach a little further
constexpr double kNameW = 1180;                // the name may run across the model
constexpr double kLogoBox = 232, kLogoTop = 22;
constexpr double kModelWait = 600; // wait this long for the 3D model, then fall back to the print file's image
constexpr double kTryEvery = 1.0;

enum Icon { kClock, kCoin, kLayers, kSpool };

struct Facts {
	std::string name, printer;
	struct Card {
		Icon icon;
		std::string label, value;
	};
	std::vector<Card> cards;
	struct Color {
		CGFloat r, g, b;
		std::string name;
	};
	std::vector<Color> colors;
	std::string materials;
};

bool parse_hex(const std::string &s, Facts::Color &c)
{
	std::string h = !s.empty() && s[0] == '#' ? s.substr(1) : s;
	if (h.size() != 6 && h.size() != 8)
		return false;
	for (char ch : h)
		if (!std::isxdigit(static_cast<unsigned char>(ch)))
			return false;
	const unsigned long v = std::stoul(h.substr(0, 6), nullptr, 16);
	c.r = ((v >> 16) & 255) / 255.0;
	c.g = ((v >> 8) & 255) / 255.0;
	c.b = (v & 255) / 255.0;
	return true;
}

// Graphics thread: the facts as FilMaNH reports them now (right after the print starts)
Facts gather(const std::string &serial)
{
	Facts f;
	const auto snap = filmanh::Client::shared().snapshot();
	if (!snap)
		return f;
	const filmanh::Printer *p = nullptr;
	for (const auto &x : snap->printers)
		if (x.serial == serial)
			p = &x;
	if (!p)
		return f;
	const filmanh::PrintInfo *pr = p->current_print();
	f.name = auto_live_job_name(!p->job.empty() || !pr ? p->job : pr->name);
	if (const std::string model = split_model(p->model).full(); !model.empty())
		f.printer = fill(T("AutoLive.Thumb.Printer"), {{"modell", model}});

	// Whole print time: the remaining time scaled by the progress (both the same right after the start)
	if (p->remaining_min && *p->remaining_min > 0) {
		const int pct = std::clamp(p->percent.value_or(0), 0, 100);
		if (pct <= 90) {
			int total = int(std::lround(*p->remaining_min * 100.0 / (100 - pct)));
			if (pct > 0 && total > 60)
				total = (total + 2) / 5 * 5;
			f.cards.push_back({kClock, T("AutoLive.Thumb.Time"), spot::duration_text(total)});
		}
	}
	if (pr) {
		std::string currency;
		bool one_currency = true;
		int64_t total = 0;
		for (const auto *a : {&pr->material, &pr->energy, &pr->machine})
			if (*a) {
				if (!currency.empty() && (*a)->currency != currency)
					one_currency = false;
				currency = (*a)->currency;
				total += snap->show_gross ? (*a)->total_gross : (*a)->total_net;
			}
		if (one_currency && !currency.empty() && total > 0)
			f.cards.push_back({kCoin, T("AutoLive.Thumb.Cost"),
					   fill(T(pr->material_incomplete || !pr->analyzed ? "AutoLive.Thumb.CostAtLeast"
									  : "AutoLive.Thumb.CostAbout"),
						{{"betrag", format_money(total, currency)}})});
	}
	if (p->total_layers && *p->total_layers > 0)
		f.cards.push_back({kLayers, T("AutoLive.Thumb.Layers"), std::to_string(*p->total_layers)});
	if (!pr)
		return f;

	double grams = 0;
	bool planned = false;
	for (const auto &fl : pr->filaments) {
		grams += fl.planned_g;
		planned = planned || fl.planned_g > 0;
	}
	if (const std::string g = format_grams(grams); !g.empty())
		f.cards.push_back({kSpool, T("AutoLive.Thumb.Filament"), g});
	std::vector<std::string> seen, materials;
	for (const auto &fl : pr->filaments) {
		if (planned && fl.planned_g <= 0)
			continue; // set up in the slicer but not used
		if (!fl.material.empty() && std::find(materials.begin(), materials.end(), fl.material) == materials.end())
			materials.push_back(fl.material);
		Facts::Color c{};
		std::string key = fl.color.substr(0, std::min<size_t>(fl.color.size(), 7));
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return std::tolower(ch); });
		if (!parse_hex(fl.color, c) || std::find(seen.begin(), seen.end(), key) != seen.end())
			continue;
		seen.push_back(key);
		if (const filmanh::Spool *s = snap->spool(fl.spool_id))
			c.name = s->color_name;
		f.colors.push_back(c);
	}
	for (const auto &m : materials)
		f.materials += (f.materials.empty() ? "" : " · ") + m;
	return f;
}

// ---------- Drawing (top-down coordinates, see compose) ----------

struct Font {
	CTFontRef ref;
	explicit Font(CFStringRef name, CGFloat size) : ref(CTFontCreateWithName(name, size, nullptr)) {}
	~Font() { CFRelease(ref); }
	Font(const Font &) = delete;
	Font &operator=(const Font &) = delete;
};

struct Line {
	CTLineRef ref = nullptr;
	double width = 0;
	Line(const std::string &text, const Font &font, CGFloat kern = 0)
	{
		NSString *s = [NSString stringWithUTF8String:text.c_str()] ?: @"";
		NSDictionary *attrs = @{(id)kCTFontAttributeName: (__bridge id)font.ref, (id)kCTKernAttributeName: @(kern)};
		ref = CTLineCreateWithAttributedString(
			(__bridge CFAttributedStringRef)[[NSAttributedString alloc] initWithString:s attributes:attrs]);
		width = CTLineGetTypographicBounds(ref, nullptr, nullptr, nullptr);
	}
	// Cut to max_width with an ellipsis
	void truncate(double max_width, const Font &font)
	{
		if (width <= max_width)
			return;
		Line dots("…", font);
		if (CTLineRef cut = CTLineCreateTruncatedLine(ref, max_width, kCTLineTruncationEnd, dots.ref)) {
			CFRelease(ref);
			ref = cut;
			width = CTLineGetTypographicBounds(ref, nullptr, nullptr, nullptr);
		}
	}
	~Line() { CFRelease(ref); }
	Line(const Line &) = delete;
	Line &operator=(const Line &) = delete;
};

// The glyphs as one path, baseline at y (the context is flipped, glyphs are not)
CF_RETURNS_RETAINED CGPathRef text_path(const Line &line, CGFloat x, CGFloat y)
{
	CGMutablePathRef path = CGPathCreateMutable();
	CFArrayRef runs = CTLineGetGlyphRuns(line.ref);
	for (CFIndex r = 0; r < CFArrayGetCount(runs); r++) {
		auto run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(runs, r));
		auto font = static_cast<CTFontRef>(CFDictionaryGetValue(CTRunGetAttributes(run), kCTFontAttributeName));
		const CFIndex n = CTRunGetGlyphCount(run);
		std::vector<CGGlyph> glyphs(static_cast<size_t>(n));
		std::vector<CGPoint> pos(static_cast<size_t>(n));
		CTRunGetGlyphs(run, CFRangeMake(0, n), glyphs.data());
		CTRunGetPositions(run, CFRangeMake(0, n), pos.data());
		for (CFIndex i = 0; i < n; i++)
			if (CGPathRef g = CTFontCreatePathForGlyph(font, glyphs[size_t(i)], nullptr)) {
				const CGAffineTransform t =
					CGAffineTransformMake(1, 0, 0, -1, x + pos[size_t(i)].x, y - pos[size_t(i)].y);
				CGPathAddPath(path, &t, g);
				CGPathRelease(g);
			}
	}
	return path;
}

void set_fill(CGContextRef ctx, uint32_t rgb, CGFloat alpha = 1)
{
	CGContextSetRGBFillColor(ctx, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0,
				 alpha);
}

void set_stroke(CGContextRef ctx, uint32_t rgb, CGFloat alpha = 1)
{
	CGContextSetRGBStrokeColor(ctx, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0,
				   alpha);
}

void set_shadow(CGContextRef ctx, CGSize offset, CGFloat blur, CGFloat r, CGFloat g, CGFloat b, CGFloat a)
{
	CGColorRef c = CGColorCreateSRGB(r, g, b, a);
	CGContextSetShadowWithColor(ctx, offset, blur, c);
	CGColorRelease(c);
}

void draw_text(CGContextRef ctx, const Line &line, CGFloat x, CGFloat y, uint32_t rgb)
{
	CGPathRef path = text_path(line, x, y);
	set_fill(ctx, rgb);
	CGContextAddPath(ctx, path);
	CGContextFillPath(ctx);
	CGPathRelease(path);
}

// Images are stored top-down; undo the flip for them
void draw_image(CGContextRef ctx, CGImageRef img, CGRect r)
{
	CGContextSaveGState(ctx);
	CGContextTranslateCTM(ctx, r.origin.x, r.origin.y + r.size.height);
	CGContextScaleCTM(ctx, 1, -1);
	CGContextDrawImage(ctx, CGRectMake(0, 0, r.size.width, r.size.height), img);
	CGContextRestoreGState(ctx);
}

CF_RETURNS_RETAINED CGGradientRef gradient(CGColorSpaceRef cs,
					   std::initializer_list<std::pair<uint32_t, CGFloat>> stops,
					   std::initializer_list<CGFloat> at, CGFloat alpha = 1)
{
	std::vector<CGFloat> comp;
	for (const auto &[rgb, a] : stops)
		comp.insert(comp.end(), {((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0,
					 a * alpha});
	return CGGradientCreateWithColorComponents(cs, comp.data(), std::data(at), stops.size());
}

void draw_icon(CGContextRef ctx, Icon icon, CGFloat cx, CGFloat cy)
{
	CGContextSaveGState(ctx);
	CGContextTranslateCTM(ctx, cx, cy);
	set_stroke(ctx, 0xC9A06A);
	CGContextSetLineWidth(ctx, 2.4);
	CGContextSetLineCap(ctx, kCGLineCapRound);
	CGContextSetLineJoin(ctx, kCGLineJoinRound);
	CGMutablePathRef p = CGPathCreateMutable();
	switch (icon) {
	case kClock:
		CGPathAddEllipseInRect(p, nullptr, CGRectMake(-9, -9, 18, 18));
		CGPathMoveToPoint(p, nullptr, 0, -5);
		CGPathAddLineToPoint(p, nullptr, 0, 0);
		CGPathAddLineToPoint(p, nullptr, 4, 3);
		break;
	case kCoin: {
		CGPathAddEllipseInRect(p, nullptr, CGRectMake(-10, -9, 20, 8));
		CGPathMoveToPoint(p, nullptr, -10, -5);
		CGPathAddLineToPoint(p, nullptr, -10, 5);
		CGPathMoveToPoint(p, nullptr, 10, -5);
		CGPathAddLineToPoint(p, nullptr, 10, 5);
		for (CGFloat y : {0.0, 5.0}) {
			const CGAffineTransform t = CGAffineTransformMake(1, 0, 0, 0.4, 0, y);
			CGPathMoveToPoint(p, &t, 10, 0);
			CGPathAddArc(p, &t, 0, 0, 10, 0, M_PI, false);
		}
		break;
	}
	case kLayers: {
		const CGPoint top[] = {{-10, -5}, {0, -10}, {10, -5}, {0, 0}};
		CGPathAddLines(p, nullptr, top, 4);
		CGPathCloseSubpath(p);
		for (CGFloat y : {0.0, 5.0}) {
			const CGPoint chevron[] = {{-10, y}, {0, y + 5}, {10, y}};
			CGPathAddLines(p, nullptr, chevron, 3);
		}
		break;
	}
	case kSpool:
		CGPathAddEllipseInRect(p, nullptr, CGRectMake(-10, -10, 20, 20));
		CGPathAddEllipseInRect(p, nullptr, CGRectMake(-3.5, -3.5, 7, 7));
		break;
	}
	CGContextAddPath(ctx, p);
	CGContextStrokePath(ctx);
	CGPathRelease(p);
	CGContextRestoreGState(ctx);
}

// The logo, cut to its visible part (a dark or transparent margin is dropped, the background is black anyway)
CF_RETURNS_RETAINED CGImageRef load_logo(const std::string &path)
{
	if (path.empty())
		return nullptr;
	NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()] ?: @""];
	CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
	if (!src) {
		blog(LOG_WARNING, "[filmanh] Vorschaubild: Logo nicht lesbar");
		return nullptr;
	}
	NSDictionary *opt = @{
		(id)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
		(id)kCGImageSourceCreateThumbnailWithTransform: @YES,
		(id)kCGImageSourceThumbnailMaxPixelSize: @1024,
	};
	CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opt);
	CFRelease(src);
	if (!img) {
		blog(LOG_WARNING, "[filmanh] Vorschaubild: Logo nicht lesbar");
		return nullptr;
	}
	const size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
	std::vector<uint8_t> px(w * h * 4);
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef c = CGBitmapContextCreate(px.data(), w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	CGColorSpaceRelease(cs);
	if (!c)
		return img;
	CGContextDrawImage(c, CGRectMake(0, 0, w, h), img);
	CGContextRelease(c);
	size_t x0 = w, y0 = h, x1 = 0, y1 = 0;
	for (size_t y = 0; y < h; y++)
		for (size_t x = 0; x < w; x++) {
			const uint8_t *q = &px[(y * w + x) * 4];
			if (q[3] > 16 && std::max({q[0], q[1], q[2]}) > 28) {
				x0 = std::min(x0, x), x1 = std::max(x1, x);
				y0 = std::min(y0, y), y1 = std::max(y1, y);
			}
		}
	if (x1 <= x0 || y1 <= y0)
		return img;
	const double m = std::max(w, h) * 0.01;
	const CGRect r = CGRectIntersection(CGRectMake(x0 - m, y0 - m, x1 - x0 + 1 + 2 * m, y1 - y0 + 1 + 2 * m),
					    CGRectMake(0, 0, w, h));
	CGImageRef cut = CGImageCreateWithImageInRect(img, r);
	if (!cut)
		return img;
	CGImageRelease(img);
	return cut;
}

// Name in capitals, may run across the model: one line if it fits large enough, else two (split after a space or
// hyphen, as evenly as possible; small enough that the block still fits below the logo); what still doesn't fit is
// cut with an ellipsis.
struct NameFit {
	std::vector<std::string> lines;
	CGFloat size = 0;
};

const CFStringRef kNameFont = CFSTR("Futura-CondensedExtraBold");

NameFit fit_name(const std::string &name)
{
	auto width = [](const std::string &s) {
		Font f(kNameFont, 100);
		return Line(s, f).width;
	};
	const double whole = width(name);
	if (whole <= 0)
		return {};
	const CGFloat one = CGFloat(std::min(118.0, kNameW / whole * 100));
	if (one >= 74)
		return {{name}, one};
	std::string best_a, best_b;
	double best = 0;
	for (size_t i = 1; i + 1 < name.size(); i++) {
		if (name[i] != ' ' && name[i] != '-')
			continue;
		const std::string a = name.substr(0, name[i] == '-' ? i + 1 : i), b = name.substr(i + 1);
		const double w = std::max(width(a), width(b));
		if (best == 0 || w < best)
			best = w, best_a = a, best_b = b;
	}
	if (best > 0)
		return {{best_a, best_b}, CGFloat(std::clamp(kNameW / best * 100, 56.0, 74.0))};
	return {{name}, std::max<CGFloat>(one, 74)};
}

// Returns a JPEG. pixels: the rendered model (RGBA, premultiplied, top-down); otherwise picture (may be null) is
// fitted into the model area.
NSData *compose(const Facts &facts, const std::vector<uint8_t> *pixels, uint32_t w, uint32_t h, CGImageRef picture,
		const std::string &logo_path)
{
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef ctx = CGBitmapContextCreate(nullptr, kWidth, kHeight, 8, 0, cs,
						 (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	if (!ctx) {
		CGColorSpaceRelease(cs);
		return nil;
	}
	CGContextTranslateCTM(ctx, 0, kHeight);
	CGContextScaleCTM(ctx, 1, -1);
	CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);

	// Black (like a logo on black) with a bronze glow behind the model
	set_fill(ctx, 0x000000);
	CGContextFillRect(ctx, CGRectMake(0, 0, kWidth, kHeight));
	const CGPoint glow_at = CGPointMake(kModelX + kModelW / 2, 440);
	CGGradientRef glow = gradient(cs, {{0x8A6236, 0.55}, {0x4A3420, 0.30}, {0x000000, 0}}, {0, 0.45, 1});
	CGContextDrawRadialGradient(ctx, glow, glow_at, 0, glow_at, 600, 0);
	CGGradientRelease(glow);

	CGContextSaveGState(ctx);
	set_shadow(ctx, CGSizeZero, 34, 0.85, 0.64, 0.36, 0.35);
	if (pixels && w && h) {
		CGDataProviderRef dp = CGDataProviderCreateWithData(nullptr, pixels->data(), pixels->size(), nullptr);
		CGImageRef img = CGImageCreate(w, h, 8, 32, size_t(w) * 4, cs,
					       (CGBitmapInfo)kCGImageAlphaPremultipliedLast, dp, nullptr, true,
					       kCGRenderingIntentDefault);
		if (img)
			draw_image(ctx, img, CGRectMake(kModelX, 0, kModelW, kHeight));
		CGImageRelease(img);
		CGDataProviderRelease(dp);
	} else if (picture) {
		const double pw = CGImageGetWidth(picture), ph = CGImageGetHeight(picture);
		const double scale = std::min(kModelW * 0.86 / pw, kHeight * 0.80 / ph);
		const double dw = pw * scale, dh = ph * scale;
		draw_image(ctx, picture, CGRectMake(kModelX + (kModelW - dw) / 2, (kHeight - dh) / 2, dw, dh));
	}
	CGContextRestoreGState(ctx);

	// ---------- Text column: measure first (offsets from the block's top), then place it ----------
	std::string upper;
	@autoreleasepool {
		NSString *n = [NSString stringWithUTF8String:facts.name.c_str()] ?: @"";
		upper = [[n uppercaseStringWithLocale:NSLocale.currentLocale] UTF8String] ?: "";
	}
	const NameFit nf = fit_name(upper);
	Font name_font(kNameFont, nf.size > 0 ? nf.size : 100);
	std::vector<std::unique_ptr<Line>> name_lines;
	for (const auto &l : nf.lines) {
		name_lines.push_back(std::make_unique<Line>(l, name_font));
		name_lines.back()->truncate(kNameW, name_font);
	}
	const CGFloat cap = CTFontGetCapHeight(name_font.ref);

	Font live_font(CFSTR("AvenirNextCondensed-Heavy"), 27), kicker_font(CFSTR("AvenirNextCondensed-Bold"), 27);
	Font printer_font(CFSTR("AvenirNextCondensed-DemiBold"), 36);
	Font label_font(CFSTR("AvenirNextCondensed-Bold"), 17), value_font(CFSTR("AvenirNextCondensed-DemiBold"), 31);
	Font color_font(CFSTR("AvenirNextCondensed-DemiBold"), 29);
	Line live(T("AutoLive.Thumb.Live"), live_font, 1), kicker(T("AutoLive.Thumb.Kicker"), kicker_font, 4);
	Line printer(facts.printer, printer_font);
	printer.truncate(kTextW, printer_font);

	double y = 40; // below the "LIVE" pill
	std::vector<double> name_y;
	for (size_t i = 0; i < name_lines.size(); i++) {
		y += i == 0 ? 16 + cap : nf.size * 0.89;
		name_y.push_back(y);
	}
	double printer_y = 0;
	if (!facts.printer.empty())
		y = printer_y = y + 48;
	const double rule_y = y + 22;
	y = rule_y + 2;

	// Cards: as wide as their text; the least important ones go if the row is too long
	constexpr double pad = 14, gap = 8, card_h = 76, icon_w = 26;
	struct Card {
		const Facts::Card *src;
		std::unique_ptr<Line> label, value;
		double width;
	};
	std::vector<Card> cards;
	for (const auto &c : facts.cards) {
		auto label = std::make_unique<Line>(c.label, label_font, 2.5);
		auto value = std::make_unique<Line>(c.value, value_font);
		const double width = std::ceil(std::max(label->width + icon_w, value->width)) + 2 * pad;
		cards.push_back({&c, std::move(label), std::move(value), width});
	}
	auto row_width = [&] {
		double sum = 0;
		for (const auto &c : cards)
			sum += c.width + gap;
		return cards.empty() ? 0 : sum - gap;
	};
	for (Icon drop : {kLayers, kSpool, kCoin})
		if (row_width() > kCardsW)
			cards.erase(std::remove_if(cards.begin(), cards.end(), [&](const Card &c) { return c.src->icon == drop; }),
				    cards.end());
	const double cards_y = y + 18;
	if (!cards.empty())
		y = cards_y + card_h;

	// Colors: dot and name, without names if too long, and only as many dots as fit
	struct Dot {
		const Facts::Color *src;
		std::unique_ptr<Line> name;
	};
	std::vector<Dot> dots;
	for (const auto &c : facts.colors)
		dots.push_back({&c, c.name.empty() ? nullptr : std::make_unique<Line>(c.name, color_font)});
	std::unique_ptr<Line> materials =
		facts.materials.empty() ? nullptr : std::make_unique<Line>("· " + facts.materials, color_font);
	auto dots_width = [&](bool names) {
		double x = 0;
		for (const auto &d : dots)
			x += 30 + (names && d.name ? 9 + d.name->width + 22 : 10);
		return x + (materials ? materials->width : 0);
	};
	bool names = dots_width(true) <= kTextW;
	while (!names && dots.size() > 1 && dots_width(false) > kTextW)
		dots.pop_back();
	const double dots_cy = y + 50;
	if (!dots.empty())
		y = dots_cy + 16;
	const double block_h = y;

	// Logo top left, always the same size; the block sits at the bottom below it (or centered without a logo)
	CGImageRef logo = load_logo(logo_path);
	double top;
	if (logo) {
		const double lw = CGImageGetWidth(logo), lh = CGImageGetHeight(logo);
		const double scale = std::min(kLogoBox / lw, kLogoBox / lh);
		const double logo_h = lh * scale;
		draw_image(ctx, logo, CGRectMake(44, kLogoTop, lw * scale, logo_h));
		CGImageRelease(logo);
		top = std::max(662 - block_h, kLogoTop + logo_h + 16);
	} else {
		top = std::max(40.0, (kHeight - block_h) / 2);
	}

	// "LIVE" pill and kicker
	const double pill_w = 32 + live.width + 14;
	set_fill(ctx, 0xE53935);
	CGPathRef pill = CGPathCreateWithRoundedRect(CGRectMake(kLeft, top, pill_w, 40), 8, 8, nullptr);
	CGContextAddPath(ctx, pill);
	CGContextFillPath(ctx);
	CGPathRelease(pill);
	set_fill(ctx, 0xFFFFFF);
	CGContextFillEllipseInRect(ctx, CGRectMake(kLeft + 14, top + 14, 12, 12));
	draw_text(ctx, live, kLeft + 32, top + 30, 0xFFFFFF);
	draw_text(ctx, kicker, kLeft + pill_w + 16, top + 30, 0xD7B07A);

	// Name: dark outline and shadow, then bronze from top to bottom
	for (size_t i = 0; i < name_lines.size(); i++) {
		const double base = top + name_y[i];
		CGPathRef path = text_path(*name_lines[i], kLeft - 4, base);
		CGContextSaveGState(ctx);
		set_shadow(ctx, CGSizeMake(0, -4), 10, 0, 0, 0, 0.9); // offset in device space, which is not flipped
		set_fill(ctx, 0x24180A);
		set_stroke(ctx, 0x24180A);
		CGContextSetLineWidth(ctx, 6);
		CGContextSetLineJoin(ctx, kCGLineJoinRound);
		CGContextAddPath(ctx, path);
		CGContextDrawPath(ctx, kCGPathFillStroke);
		CGContextRestoreGState(ctx);
		CGContextSaveGState(ctx);
		CGContextAddPath(ctx, path);
		CGContextClip(ctx);
		CGGradientRef bronze = gradient(cs, {{0xFFF4DE, 1}, {0xEBCB94, 1}, {0xB9894F, 1}, {0x7D5630, 1}},
						{0, 0.46, 0.54, 1});
		CGContextDrawLinearGradient(ctx, bronze, CGPointMake(0, base - cap - 2), CGPointMake(0, base + 2),
					    kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
		CGGradientRelease(bronze);
		CGContextRestoreGState(ctx);
		CGPathRelease(path);
	}
	if (!facts.printer.empty())
		draw_text(ctx, printer, kLeft, top + printer_y, 0xEFE7DA);

	CGGradientRef rule = gradient(cs, {{0xC79A5E, 1}, {0xC79A5E, 0}}, {0, 1});
	CGContextSaveGState(ctx);
	CGContextClipToRect(ctx, CGRectMake(kLeft, top + rule_y, 520, 2));
	CGContextDrawLinearGradient(ctx, rule, CGPointMake(kLeft, 0), CGPointMake(kLeft + 520, 0), 0);
	CGContextRestoreGState(ctx);
	CGGradientRelease(rule);

	double x = kLeft;
	for (const auto &c : cards) {
		const double cy = top + cards_y;
		CGPathRef box = CGPathCreateWithRoundedRect(CGRectMake(x, cy, c.width, card_h), 12, 12, nullptr);
		set_fill(ctx, 0x1B140C);
		set_stroke(ctx, 0x5C4428);
		CGContextSetLineWidth(ctx, 1.5);
		CGContextAddPath(ctx, box);
		CGContextDrawPath(ctx, kCGPathFillStroke);
		CGPathRelease(box);
		draw_icon(ctx, c.src->icon, x + pad + 9, cy + 22);
		draw_text(ctx, *c.label, x + pad + icon_w, cy + 28, 0xC9A06A);
		draw_text(ctx, *c.value, x + pad, cy + 63, 0xFFFFFF);
		x += c.width + gap;
	}

	x = kLeft;
	for (const auto &d : dots) {
		const double cy = top + dots_cy;
		CGContextSetRGBFillColor(ctx, d.src->r, d.src->g, d.src->b, 1);
		CGContextFillEllipseInRect(ctx, CGRectMake(x + 3, cy - 15, 30, 30));
		CGContextSetRGBStrokeColor(ctx, 1, 1, 1, 0.35);
		CGContextSetLineWidth(ctx, 2);
		CGContextStrokeEllipseInRect(ctx, CGRectMake(x + 3, cy - 15, 30, 30));
		x += 30;
		if (names && d.name) {
			draw_text(ctx, *d.name, x + 9, cy + 10, 0xEFE7DA);
			x += 9 + d.name->width + 22;
		} else {
			x += 10;
		}
	}
	if (materials && !dots.empty())
		draw_text(ctx, *materials, x + (names ? -6 : 4), top + dots_cy + 10, 0x9C8A72);

	CGImageRef out = CGBitmapContextCreateImage(ctx);
	CGContextRelease(ctx);
	CGColorSpaceRelease(cs);
	if (!out)
		return nil;
	NSMutableData *data = [NSMutableData data];
	CGImageDestinationRef dest =
		CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data, CFSTR("public.jpeg"), 1, nullptr);
	bool ok = false;
	if (dest) {
		CGImageDestinationAddImage(dest, out,
					   (__bridge CFDictionaryRef) @{(id)kCGImageDestinationLossyCompressionQuality: @0.9});
		ok = CGImageDestinationFinalize(dest);
		CFRelease(dest);
	}
	CGImageRelease(out);
	return ok ? data : nil;
}

void upload(const std::string &video_id, NSData *jpeg, const char *what)
{
	if (!jpeg.length) {
		blog(LOG_WARNING, "[filmanh] Vorschaubild: Bild nicht erzeugt");
		return;
	}
	blog(LOG_INFO, "[filmanh] Vorschaubild aus %s (%zu KB)", what, size_t(jpeg.length / 1024));
	// Tests only: save the image next to the sign-in file for inspection
	if (const char *file = getenv("FILMANH_YOUTUBE_FILE"))
		[jpeg writeToFile:[NSString stringWithFormat:@"%s.vorschaubild.jpg", file] atomically:YES];
	const auto *bytes = static_cast<const uint8_t *>(jpeg.bytes);
	youtube::Client::shared().set_thumbnail(video_id, std::vector<uint8_t>(bytes, bytes + jpeg.length), "image/jpeg");
}

} // namespace

void LiveThumbnail::begin(const std::string &serial, const std::string &video_id, int64_t job_id,
			  const std::string &logo)
{
	cancel();
	serial_ = serial;
	video_id_ = video_id;
	job_id_ = job_id;
	logo_ = logo;
	waited_ = 0;
	settle_ = 0;
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "printer", serial.c_str());
	obs_data_set_bool(s, "only_printing", false);
	obs_data_set_int(s, "width", int(kModelW));
	obs_data_set_int(s, "height", kHeight);
	obs_data_set_int(s, "speed", 0);
	obs_data_set_int(s, "angle", 0);
	obs_data_set_int(s, "tilt", 28);
	obs_data_set_bool(s, "ghost", false);
	obs_data_set_bool(s, "plate", true);
	obs_data_set_bool(s, "tower", false);
	obs_data_set_bool(s, "smooth", true);
	obs_data_set_bool(s, "complete", true);
	obs_data_set_bool(s, "fit", true);
	obs_data_set_bool(s, "closeup", false); // always the whole model
	model_ = obs_source_create_private("filmanh_model_3d", "FilMaNH Vorschaubild", s);
	obs_data_release(s);
	if (model_)
		signal_handler_connect(obs_source_get_signal_handler(model_), "destroy", destroyed, this);
	blog(LOG_INFO, "[filmanh] Vorschaubild: warte auf das 3D-Modell");
}

void LiveThumbnail::destroyed(void *data, calldata_t *)
{
	static_cast<LiveThumbnail *>(data)->model_ = nullptr;
}

void LiveThumbnail::release()
{
	if (obs_source_t *m = model_) {
		signal_handler_disconnect(obs_source_get_signal_handler(m), "destroy", destroyed, this);
		model_ = nullptr;
		obs_source_release(m);
	}
	video_id_.clear();
}

void LiveThumbnail::cancel()
{
	release();
	end_upload();
}

void LiveThumbnail::end_upload()
{
	// Apart from a download the task only encodes and queues the image, so this is short
	cancel_->store(true);
	if (upload_.valid())
		upload_.wait();
	cancel_ = filmanh::make_cancel();
}

void LiveThumbnail::tick(float seconds)
{
	if (video_id_.empty())
		return;
	waited_ += seconds;
	settle_ += seconds;
	if (settle_ < kTryEvery)
		return;
	settle_ = 0;
	if (upload_.valid() && upload_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;

	auto pixels = std::make_shared<std::vector<uint8_t>>();
	uint32_t w = 0, h = 0;
	if (model_ && model_capture(model_, *pixels, w, h)) {
		const std::string id = video_id_, logo = logo_;
		auto facts = std::make_shared<Facts>(gather(serial_));
		std::shared_ptr<const filmanh::Toolpath> toolpath;
		std::vector<std::string> colors;
		model_print(model_, toolpath, colors);
		try {
			// Rendered as plastic in the background; the captured line view is the fallback
			upload_ = std::async(std::launch::async, [id, logo, facts, pixels, w, h, toolpath, colors] {
				@autoreleasepool {
					std::vector<uint8_t> real;
					std::string error = "kein Modell";
					if (toolpath && render_realistic(*toolpath, colors, uint32_t(kModelW), uint32_t(kHeight),
									 real, error)) {
						upload(id, compose(*facts, &real, uint32_t(kModelW), uint32_t(kHeight), nullptr, logo),
						       "dem 3D-Modell");
						return;
					}
					blog(LOG_WARNING, "[filmanh] Vorschaubild: Modell nicht gerendert (%s) – Linienansicht",
					     error.c_str());
					upload(id, compose(*facts, pixels.get(), w, h, nullptr, logo), "dem 3D-Modell (Linien)");
				}
			});
		} catch (...) {
			blog(LOG_WARNING, "[filmanh] Vorschaubild: Hintergrund-Thread nicht verfügbar");
		}
		release();
		return;
	}
	static const double wait_for_model = getenv("FILMANH_YOUTUBE_FILE") && getenv("FILMANH_TEST_THUMB_WAIT")
						     ? atof(getenv("FILMANH_TEST_THUMB_WAIT"))
						     : kModelWait;
	if (waited_ < wait_for_model)
		return;

	// No 3D model: the print file's preview image instead, if any (may have to be fetched, so in the
	// background), else the facts alone.
	const int64_t job = job_id_;
	const std::string id = video_id_, logo = logo_;
	auto facts = std::make_shared<Facts>(gather(serial_));
	release();
	try {
		upload_ = std::async(std::launch::async, [id, job, logo, facts, flag = cancel_] {
			@autoreleasepool {
				filmanh::CancelScope scope(flag);
				const std::string path = job > 0 ? filmanh::job_file_path(job, "bild.png") : std::string();
				if (filmanh::cancelled())
					return;
				CGImageRef img = nullptr;
				if (!path.empty()) {
					NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
					CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
					img = src ? CGImageSourceCreateImageAtIndex(src, 0, nullptr) : nullptr;
					if (src)
						CFRelease(src);
				}
				upload(id, compose(*facts, nullptr, 0, 0, img, logo),
				       img ? "dem Bild der Druckdatei" : "den Druckangaben");
				if (img)
					CGImageRelease(img);
			}
		});
	} catch (...) {
		blog(LOG_WARNING, "[filmanh] Vorschaubild: Hintergrund-Thread nicht verfügbar");
	}
}

LiveThumbnail::~LiveThumbnail()
{
	// auto_live_unload releases the source before OBS exits; only wait for the upload here.
	end_upload();
}

} // namespace filmanh_obs
