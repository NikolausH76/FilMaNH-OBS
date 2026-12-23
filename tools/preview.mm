// Renders the overlay from a saved /v1/state response to a PNG, without OBS.
//
//   filmanh-preview <state.json> <out.png> [--serial S] [--scale 1.5] [--light] [--opacity 0-100]
//                   [--accent RRGGBB] [--locale de-DE] [--notice unpaired|connecting|unreachable|revoked|foreign]
//                   [--hide name,job,progress,time,layer,temps,ams,filament] [--backdrop]

#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include "filmanh-parse.h"
#include "overlay-render.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

static std::map<std::string, std::string> load_locale(const std::string &locale)
{
	std::map<std::string, std::string> out;
	std::ifstream in(std::string(FILMANH_SOURCE_DIR) + "/data/locale/" + locale + ".ini");
	std::string line;
	while (std::getline(in, line)) {
		auto eq = line.find('=');
		if (eq == std::string::npos || line.empty() || line[0] == '#' || line[0] == ';')
			continue;
		std::string key = line.substr(0, eq), value = line.substr(eq + 1);
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
			value = value.substr(1, value.size() - 2);
		out[key] = value;
	}
	return out;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 3) {
			fprintf(stderr, "Aufruf: %s <state.json> <out.png> [Optionen]\n", argv[0]);
			return 2;
		}
		std::string serial, locale = "de-DE", notice;
		filmanh::set_design_dir(std::string(FILMANH_SOURCE_DIR) + "/data/design");
		filmanh::Style style;
		bool backdrop = false;
		for (int i = 3; i < argc; i++) {
			std::string a = argv[i];
			auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
			if (a == "--serial")
				serial = next();
			else if (a == "--scale")
				style.scale = std::stof(next());
			else if (a == "--light")
				style.light = true;
			else if (a == "--opacity")
				style.background_opacity = std::stoi(next());
			else if (a == "--accent")
				style.accent = (uint32_t)std::stoul(next(), nullptr, 16);
			else if (a == "--locale")
				locale = next();
			else if (a == "--notice")
				notice = next();
			else if (a == "--backdrop")
				backdrop = true;
			else if (a == "--hide") {
				std::stringstream list(next());
				std::string item;
				while (std::getline(list, item, ',')) {
					if (item == "name") style.show_name = false;
					else if (item == "job") style.show_job = false;
					else if (item == "progress") style.show_progress = false;
					else if (item == "time") style.show_time = false;
					else if (item == "layer") style.show_layer = false;
					else if (item == "temps") style.show_temps = false;
					else if (item == "ams") style.show_ams = false;
					else if (item == "filament") style.show_filament = false;
				}
			}
		}

		NSData *json = [NSData dataWithContentsOfFile:@(argv[1])];
		filmanh::Snapshot snap;
		std::string err;
		if (!json || !filmanh::parse_state(json.bytes, json.length, snap, &err)) {
			fprintf(stderr, "JSON nicht lesbar: %s\n", err.c_str());
			return 1;
		}
		snap.received_ms = (int64_t)([NSDate date].timeIntervalSince1970 * 1000);

		auto strings = load_locale(locale);
		filmanh::Scene scene;
		scene.snapshot = &snap;
		scene.computer = snap.computer;
		scene.now_ms = snap.received_ms;
		scene.locale = locale;
		if (notice.empty()) {
			scene.printer = snap.pick(serial);
			if (!scene.printer)
				scene.notice = filmanh::Notice::NoPrinter;
		} else {
			scene.notice = notice == "unpaired"      ? filmanh::Notice::Unpaired
				       : notice == "connecting"  ? filmanh::Notice::Connecting
				       : notice == "unreachable" ? filmanh::Notice::Unreachable
				       : notice == "revoked"     ? filmanh::Notice::Revoked
				       : notice == "foreign"     ? filmanh::Notice::Foreign
								 : filmanh::Notice::NoPrinter;
		}

		auto lookup = [&](const char *key) -> const char * {
			auto it = strings.find(key);
			return it == strings.end() ? key : it->second.c_str();
		};
		// First render loads the 3D parts and the font; FILMANH_PREVIEW_REPEAT measures the following ones
		filmanh::render_overlay(scene, style, lookup);
		const int repeat = getenv("FILMANH_PREVIEW_REPEAT") ? std::max(1, atoi(getenv("FILMANH_PREVIEW_REPEAT"))) : 1;
		NSDate *t0 = [NSDate date];
		filmanh::Bitmap bmp;
		for (int i = 0; i < repeat; i++) {
			if (repeat > 1)
				scene.shown_percent = 100.0 * i / repeat;
			bmp = filmanh::render_overlay(scene, style, lookup);
		}
		double ms = -[t0 timeIntervalSinceNow] * 1000 / repeat;
		if (!bmp.width) {
			fprintf(stderr, "Zeichnen fehlgeschlagen\n");
			return 1;
		}

		CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
		const uint32_t info =
			static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Little);
		CGContextRef src = CGBitmapContextCreate(bmp.bgra.data(), bmp.width, bmp.height, 8, bmp.width * 4, space, info);
		CGImageRef overlay = CGBitmapContextCreateImage(src);
		CGImageRef out = overlay;
		if (backdrop) {
			// Busy, camera-like background to judge legibility
			const int m = 40, w = bmp.width + 2 * m, h = bmp.height + 2 * m;
			CGContextRef c = CGBitmapContextCreate(nullptr, w, h, 8, 0, space, info);
			CGFloat colors[] = {0.55, 0.50, 0.42, 1, 0.20, 0.24, 0.28, 1, 0.85, 0.82, 0.78, 1};
			CGFloat locs[] = {0, 0.55, 1};
			CGGradientRef g = CGGradientCreateWithColorComponents(space, colors, locs, 3);
			CGContextDrawLinearGradient(c, g, CGPointMake(0, 0), CGPointMake(w, h), 0);
			CGGradientRelease(g);
			CGContextDrawImage(c, CGRectMake(m, m, bmp.width, bmp.height), overlay);
			out = CGBitmapContextCreateImage(c);
			CGContextRelease(c);
		}
		NSURL *url = [NSURL fileURLWithPath:@(argv[2])];
		CGImageDestinationRef dest =
			CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
		CGImageDestinationAddImage(dest, out, nullptr);
		bool ok = CGImageDestinationFinalize(dest);
		CFRelease(dest);
		if (out != overlay)
			CGImageRelease(out);
		CGImageRelease(overlay);
		CGContextRelease(src);
		CGColorSpaceRelease(space);
		printf("%s: %d × %d px, gezeichnet in %.1f ms\n", argv[2], bmp.width, bmp.height, ms);
		return ok ? 0 : 1;
	}
}
