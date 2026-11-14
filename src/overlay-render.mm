#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>

#include "overlay-render.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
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
	Color background, border, primary, secondary, track, accent, green, amber, red, gray, empty_slot, chip_edge;
	bool shadow = false; // text shadow when the background is nearly transparent
	Color shadow_color;  // dark for the dark theme, light for the light theme
};

Palette make_palette(const Style &st)
{
	const CGFloat opacity = std::clamp(st.background_opacity, 0, 100) / 100.0;
	Palette p;
	if (st.light) {
		p.background = rgb(0xFFFFFF, opacity);
		p.border = rgb(0x000000, 0.08 * opacity);
		p.primary = rgb(0x14161A);
		p.secondary = rgb(0x5B6270);
		p.track = rgb(0x000000, 0.10);
		p.green = rgb(0x1E9E52);
		p.amber = rgb(0xC77A00);
		p.red = rgb(0xD93636);
		p.gray = rgb(0x8A909C);
		p.empty_slot = rgb(0x000000, 0.28);
		p.chip_edge = rgb(0x000000, 0.18);
	} else {
		p.background = rgb(0x121418, opacity);
		p.border = rgb(0xFFFFFF, 0.08 * opacity);
		p.primary = rgb(0xF3F5F8);
		p.secondary = rgb(0xA3AAB8);
		p.track = rgb(0xFFFFFF, 0.14);
		p.green = rgb(0x3ECF6E);
		p.amber = rgb(0xFFB020);
		p.red = rgb(0xFF5A5A);
		p.gray = rgb(0x8A909C);
		p.empty_slot = rgb(0xFFFFFF, 0.30);
		p.chip_edge = rgb(0xFFFFFF, 0.22);
	}
	p.accent = rgb(st.accent);
	// Nearly transparent background: the text sits on the camera image, so use stronger colors plus shadow or glow
	p.shadow = opacity < 0.5;
	if (p.shadow && !st.light) {
		p.secondary = rgb(0xDDE1E8);
		p.track = rgb(0xFFFFFF, 0.28);
		p.shadow_color = rgb(0x000000, 0.9);
	} else if (p.shadow) {
		p.secondary = rgb(0x2E333B);
		p.track = rgb(0x000000, 0.22);
		p.shadow_color = rgb(0xFFFFFF, 0.95);
	}
	return p;
}

// mono: monospaced digits so percent and time do not jitter
CF<CTFontRef> make_font(CGFloat size, CGFloat weight, bool mono = false)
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

constexpr CGFloat kRegular = 0.0, kMedium = 0.23, kSemibold = 0.3;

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

// Template with "{name}" placeholders: literal text styled as lit, inserted values as val
std::vector<Run> template_runs(NSString *format, NSDictionary<NSString *, NSString *> *values, const Run &lit,
			       const Run &val)
{
	std::vector<Run> runs;
	const NSUInteger len = format.length;
	NSUInteger pos = 0;
	while (pos < len) {
		NSRange open = [format rangeOfString:@"{" options:0 range:NSMakeRange(pos, len - pos)];
		NSRange close = open.location == NSNotFound
					? open
					: [format rangeOfString:@"}" options:0 range:NSMakeRange(open.location, len - open.location)];
		if (close.location == NSNotFound) {
			runs.push_back({[format substringFromIndex:pos], lit.font, lit.color});
			break;
		}
		if (open.location > pos)
			runs.push_back({[format substringWithRange:NSMakeRange(pos, open.location - pos)], lit.font, lit.color});
		NSRange whole = NSMakeRange(open.location, close.location - open.location + 1);
		NSString *key = [format substringWithRange:NSMakeRange(whole.location + 1, whole.length - 2)];
		if (NSString *v = values[key])
			runs.push_back({v, val.font, val.color});
		else
			runs.push_back({[format substringWithRange:whole], lit.font, lit.color});
		pos = NSMaxRange(whole);
	}
	return runs;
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

void fill_round(CGContextRef c, CGRect r, CGFloat radius, Color col)
{
	radius = std::min({radius, r.size.width / 2, r.size.height / 2});
	if (r.size.width <= 0 || r.size.height <= 0)
		return;
	CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
	CGContextSetRGBFillColor(c, col.r, col.g, col.b, col.a);
	CGContextAddPath(c, path);
	CGContextFillPath(c);
	CGPathRelease(path);
}

void stroke_round(CGContextRef c, CGRect r, CGFloat radius, Color col, CGFloat width)
{
	radius = std::min({radius, r.size.width / 2, r.size.height / 2});
	CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
	CGContextSetRGBStrokeColor(c, col.r, col.g, col.b, col.a);
	CGContextSetLineWidth(c, width);
	CGContextAddPath(c, path);
	CGContextStrokePath(c);
	CGPathRelease(path);
}

// Multicolor filaments are drawn as vertical stripes
void draw_chip(CGContextRef c, CGRect r, CGFloat radius, const std::vector<Color> &colors, const Palette &pal,
	       CGFloat line)
{
	if (colors.empty()) {
		CGContextSaveGState(c);
		CGFloat dash[2] = {line * 2.2, line * 1.6};
		CGContextSetLineDash(c, 0, dash, 2);
		stroke_round(c, CGRectInset(r, line / 2, line / 2), radius, pal.empty_slot, line);
		CGContextRestoreGState(c);
		return;
	}
	CGContextSaveGState(c);
	CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
	CGContextAddPath(c, path);
	CGContextClip(c);
	CGFloat w = r.size.width / colors.size();
	for (size_t i = 0; i < colors.size(); i++) {
		const Color &col = colors[i];
		CGContextSetRGBFillColor(c, col.r, col.g, col.b, 1);
		CGContextFillRect(c, CGRectMake(r.origin.x + i * w, r.origin.y, w + 0.5, r.size.height));
	}
	CGPathRelease(path);
	CGContextRestoreGState(c);
	stroke_round(c, CGRectInset(r, line / 4, line / 4), radius, pal.chip_edge, line / 2);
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

Bitmap render_overlay(const Scene &scene, const Style &style, const TextLookup &lookup)
{
	@autoreleasepool {
		auto T = [&](const char *key) -> NSString * {
			const char *v = lookup ? lookup(key) : nullptr;
			return [NSString stringWithUTF8String:v ? v : key] ?: @"";
		};

		const CGFloat s = std::clamp(style.scale, 0.25f, 4.0f);
		const CGFloat W = std::round(520 * s);
		const CGFloat pad = std::round(18 * s);
		const CGFloat inner = W - 2 * pad;
		const Palette pal = make_palette(style);
		auto space = own(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));

		auto f_label = make_font(13 * s, kSemibold);
		auto f_name = make_font(13 * s, kMedium);
		auto f_title = make_font(20 * s, kSemibold);
		auto f_percent = make_font(22 * s, kSemibold, true);
		auto f_info = make_font(13.5 * s, kRegular);
		auto f_info_value = make_font(13.5 * s, kMedium, true);
		auto f_message = make_font(17 * s, kSemibold);
		auto f_notice = make_font(14.5 * s, kMedium);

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
					CGFloat comps[4] = {sc.r, sc.g, sc.b, sc.a};
					auto col = own(CGColorCreate(space.get(), comps));
					CGContextSetShadowWithColor(c, CGSizeMake(0, 1 * s), 4 * s, col.get());
				}
				CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
				CGContextSetTextPosition(c, x, baseline);
				CTLineDraw(line.get(), c);
				CGContextRestoreGState(c);
			});
		};

		auto put_dot = [&](CGFloat cx, CGFloat cy, CGFloat r, Color col) {
			ops.push_back([=](CGContextRef c) {
				CGContextSetRGBFillColor(c, col.r, col.g, col.b, col.a);
				CGContextFillEllipseInRect(c, CGRectMake(cx - r, cy - r, 2 * r, 2 * r));
			});
		};

		auto header = [&](NSString *label, Color color, NSString *right) {
			const CGFloat h = std::round(18 * s);
			put_dot(pad + 4.5 * s, y + h / 2, 4.5 * s, color);
			Line left = make_line({{label, f_label, color}}, space.get());
			put_line(left, pad + 15 * s, y, h);
			if (right.length) {
				CGFloat max = inner - 15 * s - left.width - 16 * s;
				Run style_run{right, f_name, pal.secondary};
				Line r = fit(make_line({style_run}, space.get()), max, style_run, space.get());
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
			y += std::round(8 * s);
			CGFloat comps[4] = {pal.secondary.r, pal.secondary.g, pal.secondary.b, pal.secondary.a};
			auto color = own(CGColorCreate(space.get(), comps));
			NSAttributedString *as = [[NSAttributedString alloc]
				initWithString:message
				    attributes:@{
					    (id)kCTFontAttributeName: (__bridge id)f_notice.get(),
					    (id)kCTForegroundColorAttributeName: (__bridge id)color.get(),
				    }];
			auto setter = own(CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)as));
			CFIndex start = 0;
			const CGFloat lh = std::round(20 * s);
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

			if (p->connected && p->printing()) {
				// While preparing, the printer still reports progress of the previous print
				const bool preparing = p->state == "PREPARE";
				const bool show_percent = style.show_progress && p->percent.has_value() && !preparing;
				const bool show_job = style.show_job && !p->job.empty();
				if (show_percent || show_job) {
					y += std::round(8 * s);
					const CGFloat h = std::round(28 * s);
					CGFloat right = 0;
					if (show_percent) {
						NSString *pct = fill(T("Format.Percent"),
								     @{@"n": [NSString stringWithFormat:@"%d", *p->percent]});
						Line l = make_line({{pct, f_percent, pal.primary}}, space.get());
						put_line(l, pad + inner - l.width, y, h);
						right = l.width + 14 * s;
					}
					if (show_job) {
						Run job{ns(p->job), f_title, pal.primary};
						Line l = fit(make_line({job}, space.get()), inner - right, job, space.get());
						put_line(l, pad, y, h);
					}
					y += h;
				}
				if (show_percent) {
					y += std::round(10 * s);
					const CGFloat bh = std::round(8 * s);
					const CGFloat frac = std::clamp(*p->percent, 0, 100) / 100.0;
					const Color fillc = p->state == "PAUSE" ? pal.amber : pal.accent;
					const CGRect track = CGRectMake(pad, y, inner, bh);
					const Color trackc = pal.track;
					ops.push_back([=](CGContextRef c) {
						fill_round(c, track, bh / 2, trackc);
						if (frac > 0)
							fill_round(c, CGRectMake(track.origin.x, track.origin.y,
										 std::max(bh, inner * frac), bh),
								   bh / 2, fillc);
					});
					y += bh;
				}

				Run lit{@"", f_info, pal.secondary};
				Run val{@"", f_info_value, pal.primary};
				std::optional<Line> time_line, layer_line;
				const bool has_time = p->remaining_min && !preparing;
				if (style.show_time && has_time) {
					int m = std::max(0, *p->remaining_min);
					NSString *dur;
					if (m < 60)
						dur = fill(T("Duration.Minutes"), @{@"m": [NSString stringWithFormat:@"%d", m]});
					else if (m % 60 == 0)
						dur = fill(T("Duration.Hours"), @{@"h": [NSString stringWithFormat:@"%d", m / 60]});
					else
						dur = fill(T("Duration.HoursMinutes"), @{
							@"h": [NSString stringWithFormat:@"%d", m / 60],
							@"m": [NSString stringWithFormat:@"%d", m % 60],
						});
					NSDate *end = [NSDate dateWithTimeIntervalSince1970:scene.now_ms / 1000.0 + m * 60.0];
					NSDateFormatter *df = [NSDateFormatter new];
					// 12/24 h format from the macOS settings, not from the OBS language
					df.locale = NSLocale.autoupdatingCurrentLocale;
					NSDate *ref = [NSDate dateWithTimeIntervalSince1970:scene.now_ms / 1000.0];
					BOOL same_day = [NSCalendar.currentCalendar isDate:end inSameDayAsDate:ref];
					[df setLocalizedDateFormatFromTemplate:same_day ? @"jmm" : @"EEEjmm"];
					time_line = make_line(template_runs(T("Info.Time"),
									    @{@"duration": dur, @"eta": [df stringFromDate:end]},
									    lit, val),
							      space.get());
				}
				if (style.show_layer && p->layer && p->total_layers && *p->total_layers > 0) {
					layer_line = make_line(
						template_runs(T("Info.Layer"),
							      @{
								      @"layer": [NSString stringWithFormat:@"%d", *p->layer],
								      @"total": [NSString stringWithFormat:@"%d", *p->total_layers],
							      },
							      lit, val),
						space.get());
				}
				if (time_line || layer_line) {
					y += std::round(10 * s);
					const CGFloat h = std::round(18 * s);
					CGFloat right = 0;
					if (layer_line) {
						put_line(*layer_line, pad + inner - layer_line->width, y, h);
						right = layer_line->width + 16 * s;
					}
					if (time_line)
						put_line(fit(*time_line, inner - right, lit, space.get()), pad, y, h);
					y += h;
				}
			} else {
				const char *key = !p->connected            ? "Message.Offline"
						  : p->state == "FINISH" ? "Message.Finish"
						  : p->state == "FAILED" ? "Message.Failed"
									 : "Message.Idle";
				y += std::round(8 * s);
				const CGFloat h = std::round(24 * s);
				Run msg{T(key), f_message, pal.secondary};
				put_line(fit(make_line({msg}, space.get()), inner, msg, space.get()), pad, y, h);
				y += h;
			}

			if (style.show_temps && p->connected && (p->nozzle_temp_c || p->bed_temp_c || scene.temps_known)) {
				Run t_lit{@"", f_info, pal.secondary};
				Run t_val{@"", f_info_value, pal.primary};
				std::vector<Run> runs;
				auto add = [&](const char *key, std::optional<double> t) {
					if (!runs.empty())
						runs.push_back({@"  \u00B7  ", f_info, pal.secondary});
					// No value yet (e.g. just connected): show "–" so the layout does not jump
					NSString *v = t ? [NSString stringWithFormat:@"%ld \u00B0C", std::lround(*t)] : @"\u2013";
					const auto r = template_runs(T(key), @{@"t": v}, t_lit, t_val);
					runs.insert(runs.end(), r.begin(), r.end());
				};
				add("Info.Nozzle", p->nozzle_temp_c);
				add("Info.Bed", p->bed_temp_c);
				y += std::round(8 * s);
				const CGFloat h = std::round(18 * s);
				put_line(fit(make_line(runs, space.get()), inner, t_lit, space.get()), pad, y, h);
				y += h;
			}

			// The slot currently printing from is drawn with a ring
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
			const bool printing = p->connected && p->printing();
			if (style.show_ams && !p->units.empty()) {
				const CGFloat chip = std::round(18 * s);
				const CGFloat gap = std::round(6 * s);
				const CGFloat unit_gap = std::round(16 * s);
				const CGFloat ring = std::round(4 * s);
				const CGFloat row_h = chip + 2 * ring;
				y += std::round(14 * s) - ring;
				CGFloat x = pad;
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
					CGFloat need = u.slots.size() * chip + (u.slots.size() - 1) * gap;
					if (!first)
						x += unit_gap;
					if (!first && x + need > pad + inner) {
						x = pad;
						y += row_h;
					}
					first = false;
					for (const auto &slot : u.slots) {
						CGRect r = CGRectMake(x, y + ring, chip, chip);
						std::vector<Color> colors = slot_colors(slot);
						bool ring_on = printing && slot.printing;
						Palette pl = pal;
						ops.push_back([=](CGContextRef c) {
							draw_chip(c, r, 5 * s, colors, pl, std::max<CGFloat>(1, 1.5 * s));
							if (ring_on)
								stroke_round(c, CGRectInset(r, -2.75 * s, -2.75 * s),
									     5 * s + 2.75 * s, pl.accent, 2 * s);
						});
						x += chip + gap;
					}
					x -= gap;
				}
				y += row_h - ring;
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
						y += std::round(style.show_ams ? 6 * s : 12 * s);
						const CGFloat h = std::round(18 * s);
						CGFloat x = pad;
						if (!style.show_ams) {
							const CGFloat c = std::round(12 * s);
							CGRect r = CGRectMake(x, y + (h - c) / 2, c, c);
							std::vector<Color> colors = slot_colors(*slot);
							Palette pl = pal;
							ops.push_back([=](CGContextRef ctx) {
								draw_chip(ctx, r, 3.5 * s, colors, pl, std::max<CGFloat>(1, 1.2 * s));
							});
							x += c + 8 * s;
						}
						std::vector<Run> runs{{title, f_info_value, pal.primary}};
						if (details.count)
							runs.push_back({[@" · " stringByAppendingString:[details componentsJoinedByString:@" · "]],
									f_info, pal.secondary});
						Run lit{@"", f_info, pal.secondary};
						put_line(fit(make_line(runs, space.get()), pad + inner - x, lit, space.get()), x, y, h);
						y += h;
					}
				}
			}
		}

		if (!scene.footer.empty()) {
			y += std::round(12 * s);
			const CGFloat h = std::round(18 * s);
			const CGFloat r = 4 * s;
			put_dot(pad + r, y + h / 2, r, pal.amber);
			Run run{ns(scene.footer), f_label, pal.amber};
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

		const CGFloat radius = 14 * s;
		const CGFloat bw = std::max<CGFloat>(1, s);
		CGRect panel = CGRectMake(0, 0, width, height);
		fill_round(c, panel, radius, pal.background);
		if (pal.border.a > 0)
			stroke_round(c, CGRectInset(panel, bw / 2, bw / 2), radius - bw / 2, pal.border, bw);
		for (const auto &op : ops)
			op(c);
		CGContextRelease(c);
		return bmp;
	}
}

} // namespace filmanh
