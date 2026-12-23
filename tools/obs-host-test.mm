// Loads the built plugin into libobs from /Applications/OBS.app (no OBS UI, no user scenes), creates a source,
// lists its properties and renders it to a PNG. Pairing and WINDOW_MSGS go through the FilMaNH window's messages.
//
//   FILMANH_OBS_PAIRING_FILE=/path/pairing.json \
//     build/filmanh-obs-host-test build/filmanh-obs.plugin out.png [seconds] [pair-link|-] [source-id]
//
// Env: SETTINGS=<json>, WINDOW_MSGS=<file, one message per line>, EXTRA_MODULES=<a.plugin:b.plugin>, FRAMES=n [FRAME_MS=n], ACTIVE=1, ALSO_ACTIVE=1, BACKDROP=r,g,b, ALSO_SOURCE=<id> [ALSO_SETTINGS=<json>], MORE_SOURCES/LATE_SOURCES=<json list>,
// ADS_PRESSES=n, ADS_GAP=s, ADS_BUTTON=<name>, FILMANH_TEST_GOLIVE=1|manual=<s>.

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include <obs.h>
#include <graphics/graphics.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <cmath>
#include <dlfcn.h>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

static void list_properties(obs_properties_t *props, int depth)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		printf("%*s- %s [%d] %s\n", depth * 2, "", obs_property_name(p), (int)obs_property_get_type(p),
		       obs_property_description(p));
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP)
			list_properties(obs_property_group_content(p), depth + 1);
		if (obs_property_get_type(p) == OBS_PROPERTY_LIST)
			for (size_t i = 0; i < obs_property_list_item_count(p); i++)
				printf("%*s  · %s\n", depth * 2, "", obs_property_list_item_name(p, i));
	}
}

// ---------- Ads, events, chat: press a button, print the state ----------

static void print_info(obs_source_t *source, const char *key)
{
	obs_properties_t *props = obs_source_properties(source);
	if (obs_property_t *p = obs_properties_get(props, key))
		printf("%s: %s\n", key, obs_property_description(p));
	obs_properties_destroy(props);
}

static int ads_test(obs_source_t *source, const char *button)
{
	if (getenv("ADS_BUTTON"))
		button = getenv("ADS_BUTTON");
	const int presses = getenv("ADS_PRESSES") ? atoi(getenv("ADS_PRESSES")) : 0;
	const int gap = getenv("ADS_GAP") ? std::max(1, atoi(getenv("ADS_GAP"))) : 2;
	for (int i = 0; i < presses; i++) {
		obs_properties_t *props = obs_source_properties(source);
		if (obs_property_t *b = obs_properties_get(props, button))
			obs_property_button_clicked(b, source);
		obs_properties_destroy(props);
		fprintf(stderr, "Knopf „%s“ gedrückt (%d)\n", button, i + 1);
		std::this_thread::sleep_for(std::chrono::seconds(gap));
	}
	print_info(source, "ads_state");
	print_info(source, "live_info");
	print_info(source, "yt_status");
	print_info(source, "live_status");
	return 0;
}

// ---------- Music: measure the output level and exercise the media controls ----------

struct Meter {
	std::mutex mutex;
	uint64_t frames = 0;
	double sum = 0;
	uint64_t samples = 0;
};

static void on_audio(void *param, obs_source_t *, const struct audio_data *audio, bool)
{
	auto *m = static_cast<Meter *>(param);
	std::lock_guard<std::mutex> lock(m->mutex);
	m->frames += audio->frames;
	for (int ch = 0; ch < 2; ch++)
		if (audio->data[ch])
			for (uint32_t i = 0; i < audio->frames; i++) {
				const float v = reinterpret_cast<const float *>(audio->data[ch])[i];
				m->sum += double(v) * v;
				m->samples++;
			}
}

static int music_test(obs_source_t *source)
{
	Meter meter;
	obs_source_add_audio_capture_callback(source, on_audio, &meter);
	auto measure = [&](const char *what, int ms) {
		{
			std::lock_guard<std::mutex> lock(meter.mutex);
			meter.frames = 0, meter.sum = 0, meter.samples = 0;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(ms));
		std::lock_guard<std::mutex> lock(meter.mutex);
		const double rms = meter.samples ? std::sqrt(meter.sum / meter.samples) : 0;
		const char *states[] = {"NONE", "PLAYING", "OPENING", "BUFFERING", "PAUSED", "STOPPED", "ENDED", "ERROR"};
		obs_properties_t *props = obs_source_properties(source);
		obs_property_t *info = obs_properties_get(props, "music_info");
		printf("%-26s %6llu Frames in %d ms (%.0f/s), RMS %.3f, Zustand %s, Zeit %lld/%lld ms\n  %s\n", what,
		       (unsigned long long)meter.frames, ms, meter.frames * 1000.0 / ms, rms,
		       states[obs_source_media_get_state(source)], (long long)obs_source_media_get_time(source),
		       (long long)obs_source_media_get_duration(source), info ? obs_property_description(info) : "-");
		obs_properties_destroy(props);
	};
	measure("Start (spielt sofort)", 2000);
	obs_source_media_next(source);
	measure("Weiter", 1200);
	obs_source_media_set_time(source, obs_source_media_get_duration(source) - 1500);
	measure("Sprung ans Liedende", 2500);
	obs_source_media_play_pause(source, true);
	measure("Pause", 1000);
	obs_source_media_play_pause(source, false);
	measure("Weiterspielen", 1000);
	obs_source_media_stop(source);
	measure("Stopp", 1000);
	// Next after Stop must play the next track, not track 1
	obs_source_media_next(source);
	measure("Weiter nach Stopp", 1200);
	// A seek while paused applies only to the current track
	obs_source_media_play_pause(source, true);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	obs_source_media_set_time(source, 150000);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	obs_source_media_next(source);
	obs_source_media_play_pause(source, false);
	measure("Pause, Sprung, Weiter", 1200);
	obs_source_remove_audio_capture_callback(source, on_audio, &meter);
	obs_source_release(source);
	obs_shutdown();
	printf("Nicht freigegebener Speicher: %ld\n", bnum_allocs());
	return 0;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 3) {
			fprintf(stderr, "Aufruf: %s <filmanh-obs.plugin> <out.png> [Sekunden]\n", argv[0]);
			return 2;
		}
		if (!getenv("FILMANH_OBS_PAIRING_FILE")) {
			fprintf(stderr, "FILMANH_OBS_PAIRING_FILE setzen (nie den Schlüsselbund-Eintrag von OBS benutzen)\n");
			return 2;
		}
		// Never touch OBS's keychain item for YouTube either: without a test file, use an empty one
		if (!getenv("FILMANH_YOUTUBE_FILE")) {
			NSString *yt = [NSTemporaryDirectory() stringByAppendingPathComponent:@"filmanh-obs-host-test-youtube.json"];
			setenv("FILMANH_YOUTUBE_FILE", yt.UTF8String, 1);
		}
		const std::string bundle = argv[1];
		const int seconds = argc > 3 ? atoi(argv[3]) : 4;
		// CONFIG_DIR: own settings folder per run, so that several tests can run at the same time
		NSString *config = getenv("CONFIG_DIR") ? @(getenv("CONFIG_DIR"))
							: [NSTemporaryDirectory() stringByAppendingPathComponent:@"filmanh-obs-host-test"];

		// Every run starts like a first start after the update: the common settings come from the test sources
		for (NSString *f in @[@"einstellungen.json", @"einstellungen.json.bak", @"einstellungen.json.tmp"])
			[NSFileManager.defaultManager removeItemAtPath:[[config stringByAppendingPathComponent:@"filmanh-obs"]
									       stringByAppendingPathComponent:f]
								error:nil];
		if (!obs_startup("de-DE", config.UTF8String, nullptr)) {
			fprintf(stderr, "obs_startup fehlgeschlagen\n");
			return 1;
		}
		obs_audio_info oai = {48000, SPEAKERS_STEREO};
		if (!obs_reset_audio(&oai)) {
			fprintf(stderr, "obs_reset_audio fehlgeschlagen\n");
			return 1;
		}
		obs_video_info ovi = {};
		ovi.graphics_module = "/Applications/OBS.app/Contents/Frameworks/libobs-opengl.dylib";
		ovi.fps_num = 30;
		ovi.fps_den = 1;
		ovi.base_width = ovi.output_width = 1920;
		ovi.base_height = ovi.output_height = 1080;
		ovi.output_format = VIDEO_FORMAT_NV12;
		ovi.colorspace = VIDEO_CS_709;
		ovi.range = VIDEO_RANGE_PARTIAL;
		ovi.scale_type = OBS_SCALE_BICUBIC;
		ovi.gpu_conversion = true;
		int rv = obs_reset_video(&ovi);
		if (rv != OBS_VIDEO_SUCCESS) {
			fprintf(stderr, "obs_reset_video: %d\n", rv);
			return 1;
		}

		// EXTRA_MODULES=a.plugin:b.plugin – OBS's own modules the test needs (e.g. obs-ffmpeg for the camera)
		if (const char *extra = getenv("EXTRA_MODULES")) {
			std::string list = extra;
			for (size_t start = 0; start < list.size();) {
				size_t end = list.find(':', start);
				if (end == std::string::npos)
					end = list.size();
				const std::string plugin = list.substr(start, end - start);
				start = end + 1;
				const std::string name = plugin.substr(plugin.rfind('/') + 1, plugin.rfind('.') - plugin.rfind('/') - 1);
				obs_module_t *mod = nullptr;
				if (obs_open_module(&mod, (plugin + "/Contents/MacOS/" + name).c_str(),
						    (plugin + "/Contents/Resources").c_str()) != MODULE_SUCCESS ||
				    !obs_init_module(mod))
					fprintf(stderr, "Modul %s nicht geladen\n", name.c_str());
			}
		}

		obs_module_t *module = nullptr;
		int rm = obs_open_module(&module, (bundle + "/Contents/MacOS/filmanh-obs").c_str(),
					 (bundle + "/Contents/Resources").c_str());
		if (rm != MODULE_SUCCESS || !obs_init_module(module)) {
			fprintf(stderr, "Modul nicht geladen: %d\n", rm);
			return 1;
		}
		obs_post_load_modules();
		printf("Modul: %s – %s\n", obs_get_module_name(module), obs_get_module_description(module));

		const std::string source_id = argc > 5 ? argv[5] : "filmanh_printer_status";
		obs_data_t *settings = getenv("SETTINGS") ? obs_data_create_from_json(getenv("SETTINGS")) : obs_data_create();
		if (!getenv("SETTINGS"))
			obs_data_set_int(settings, "scale", 150);
		obs_source_t *source = obs_source_create(source_id.c_str(), "Test", settings, nullptr);
		obs_data_release(settings);
		if (!source) {
			fprintf(stderr, "Quelle nicht angelegt\n");
			return 1;
		}
		printf("Quelle: %s\n", obs_source_get_display_name(source_id.c_str()));
		// The source only renders while showing
		obs_source_inc_showing(source);
		if (getenv("ACTIVE"))
			obs_set_output_source(0, source);
		obs_source_t *also = nullptr;
		if (const char *id = getenv("ALSO_SOURCE")) {
			obs_data_t *as = getenv("ALSO_SETTINGS") ? obs_data_create_from_json(getenv("ALSO_SETTINGS"))
								 : obs_data_create();
			also = obs_source_create(id, "Zweite", as, nullptr);
			obs_data_release(as);
			if (also)
				obs_source_inc_showing(also);
			if (also && getenv("ALSO_ACTIVE"))
				obs_set_output_source(1, also);
		}

		// The FilMaNH window's message interface (pairing, window pages)
		using WindowFn = char *(*)(const char *);
		void *lib = dlopen((bundle + "/Contents/MacOS/filmanh-obs").c_str(), RTLD_NOW | RTLD_NOLOAD);
		auto window = lib ? reinterpret_cast<WindowFn>(dlsym(lib, "filmanh_obs_window_message")) : nullptr;
		auto ask = [&](const std::string &json) {
			std::string out;
			if (char *r = window ? window(json.c_str()) : nullptr) {
				out = r;
				bfree(r);
			}
			return out;
		};

		// MORE_SOURCES / LATE_SOURCES=[{"id":…,"settings":{…}},…]: more sources before the takeover, and sources
		// met only later (as after switching the scene collection)
		std::vector<obs_source_t *> extra;
		auto make_sources = [&](const char *env) {
			obs_data_t *wrap = getenv(env) ? obs_data_create_from_json(
								 (std::string("{\"l\":") + getenv(env) + "}").c_str())
						       : nullptr;
			obs_data_array_t *list = wrap ? obs_data_get_array(wrap, "l") : nullptr;
			for (size_t i = 0; list && i < obs_data_array_count(list); i++) {
				obs_data_t *it = obs_data_array_item(list, i);
				obs_data_t *st = obs_data_get_obj(it, "settings");
				const std::string name = std::string(env) + " " + std::to_string(i + 1);
				if (obs_source_t *x = obs_source_create(obs_data_get_string(it, "id"), name.c_str(), st, nullptr))
					extra.push_back(x);
				obs_data_release(st);
				obs_data_release(it);
			}
			obs_data_array_release(list);
			obs_data_release(wrap);
		};
		make_sources("MORE_SOURCES");

		// As OBS does once the scene collection is loaded (SETTINGS/ALSO_SETTINGS become the common settings)
		ask("{\"t\":\"migrate\"}");
		if (getenv("LATE_SOURCES")) {
			make_sources("LATE_SOURCES");
			ask("{\"t\":\"take_over\"}");
		}

		if (argc > 4 && std::string(argv[4]) != "-") {
			obs_data_t *m = obs_data_create();
			obs_data_set_string(m, "t", "pair");
			obs_data_set_string(m, "link", argv[4]);
			ask(obs_data_get_json(m));
			obs_data_release(m);
			// Pairing runs asynchronously; wait up to 20 s
			for (int i = 0; i < 80; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				obs_data_t *ov = obs_data_create_from_json(ask("{\"t\":\"overview\"}").c_str());
				const std::string stage = ov ? obs_data_get_string(ov, "pair_stage") : "";
				const std::string text = ov ? obs_data_get_string(ov, "pair_text") : "";
				obs_data_release(ov);
				if (stage == "idle" && !text.empty()) {
					printf("Koppeln: %s\n", text.c_str());
					break;
				}
			}
		}

		// Chat: "Bei YouTube anmelden" is in the FilMaNH window now – ADS_PRESSES signs in with SETTINGS' client
		if (source_id == "filmanh_chat" && !getenv("ADS_BUTTON") && getenv("ADS_PRESSES")) {
			const int presses = atoi(getenv("ADS_PRESSES"));
			const int gap = getenv("ADS_GAP") ? std::max(1, atoi(getenv("ADS_GAP"))) : 2;
			obs_data_t *cfg = getenv("SETTINGS") ? obs_data_create_from_json(getenv("SETTINGS")) : obs_data_create();
			for (int i = 0; i < presses; i++) {
				obs_data_t *m = obs_data_create();
				obs_data_set_string(m, "t", "yt_login");
				obs_data_set_string(m, "client_id", obs_data_get_string(cfg, "yt_client_id"));
				obs_data_set_string(m, "secret", obs_data_get_string(cfg, "yt_client_secret"));
				obs_data_set_bool(m, "write", obs_data_get_bool(cfg, "yt_write"));
				ask(obs_data_get_json(m));
				obs_data_release(m);
				fprintf(stderr, "Bei YouTube anmelden (%d)\n", i + 1);
				std::this_thread::sleep_for(std::chrono::seconds(gap));
			}
			obs_data_release(cfg);
			setenv("ADS_PRESSES", "0", 1);
			obs_data_t *ov = obs_data_create_from_json(ask("{\"t\":\"overview\"}").c_str());
			printf("YouTube: %s\n", ov ? obs_data_get_string(ov, "yt_text") : "");
			obs_data_release(ov);
		}
		// Give the plugin time for its first poll (tick runs on the graphics thread)
		std::this_thread::sleep_for(std::chrono::seconds(seconds));

		// WINDOW_MSGS=<file with one JSON message per line>: replies of the FilMaNH window, one per line on stdout
		if (const char *msgs = getenv("WINDOW_MSGS")) {
			FILE *f = fopen(msgs, "r");
			char line[65536];
			while (window && f && fgets(line, sizeof(line), f))
				printf("REPLY %s\n", ask(line).c_str());
			if (f)
				fclose(f);
			if (!window)
				fprintf(stderr, "Fenster-Schnittstelle nicht gefunden\n");
		}

		obs_properties_t *props = obs_source_properties(source);
		list_properties(props, 0);
		obs_properties_destroy(props);

		if (source_id == "filmanh_music")
			return music_test(source);
		if (source_id == "filmanh_ads" || source_id == "filmanh_events" || source_id == "filmanh_chat") {
			const int rc = ads_test(source, source_id == "filmanh_ads"	   ? "show_now"
							: source_id == "filmanh_chat" ? "yt_login"
										      : "sample");
			obs_set_output_source(0, nullptr);
			obs_set_output_source(1, nullptr);
			for (obs_source_t *x : extra)
				obs_source_release(x);
			if (also)
				obs_source_release(also);
			obs_source_release(source);
			obs_shutdown();
			printf("Nicht freigegebener Speicher: %ld\n", bnum_allocs());
			return rc;
		}

		const uint32_t w = obs_source_get_width(source), h = obs_source_get_height(source);
		printf("Größe: %u × %u\n", w, h);
		bool ok = false;
		const int frames = getenv("FRAMES") ? std::max(1, atoi(getenv("FRAMES"))) : 1;
		for (int frame = 0; frame < frames && w && h; frame++) {
			if (frame)
				std::this_thread::sleep_for(std::chrono::milliseconds(
					getenv("FRAME_MS") ? std::max(1, atoi(getenv("FRAME_MS"))) : 1000));
			std::string out = argv[2];
			if (frames > 1)
				out = out.substr(0, out.rfind('.')) + "-" + std::to_string(frame) + ".png";
			obs_enter_graphics();
			gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
			if (gs_texrender_begin(tr, w, h)) {
				vec4 clear;
				vec4_zero(&clear);
				if (const char *b = getenv("BACKDROP")) {
					float r = 0, g = 0, bl = 0;
					sscanf(b, "%f,%f,%f", &r, &g, &bl);
					vec4_set(&clear, r, g, bl, 1.0f);
				}
				gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
				gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
				const uint64_t t0 = os_gettime_ns();
				obs_source_video_render(source);
				gs_flush();
				printf("Zeichnen: %.1f ms\n", (os_gettime_ns() - t0) / 1e6);
				gs_texrender_end(tr);
				gs_stage_texture(stage, gs_texrender_get_texture(tr));
				uint8_t *data = nullptr;
				uint32_t linesize = 0;
				if (gs_stagesurface_map(stage, &data, &linesize)) {
					CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
					CGContextRef c = CGBitmapContextCreate(
						data, w, h, 8, linesize, space,
						static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
							static_cast<uint32_t>(kCGBitmapByteOrder32Big));
					CGImageRef img = CGBitmapContextCreateImage(c);
					NSURL *url = [NSURL fileURLWithPath:@(out.c_str())];
					CGImageDestinationRef dest = CGImageDestinationCreateWithURL(
						(__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
					CGImageDestinationAddImage(dest, img, nullptr);
					ok = CGImageDestinationFinalize(dest);
					CFRelease(dest);
					CGImageRelease(img);
					CGContextRelease(c);
					CGColorSpaceRelease(space);
					gs_stagesurface_unmap(stage);
				}
			}
			gs_stagesurface_destroy(stage);
			gs_texrender_destroy(tr);
			obs_leave_graphics();
			printf("PNG: %s\n", ok ? out.c_str() : "nicht geschrieben");
		}

		obs_set_output_source(0, nullptr);
		obs_set_output_source(1, nullptr);
		for (obs_source_t *x : extra)
			obs_source_release(x);
		if (also)
			obs_source_release(also);
		obs_source_release(source);
		obs_shutdown();
		printf("Nicht freigegebener Speicher: %ld\n", bnum_allocs());
		return ok ? 0 : 1;
	}
}
