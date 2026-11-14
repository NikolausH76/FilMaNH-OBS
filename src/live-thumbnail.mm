#include "live-thumbnail.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include "job-files.h"
#include "model-source.h"
#include "youtube-client.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <vector>

namespace filmanh_obs {
namespace {

constexpr size_t kWidth = 1280, kHeight = 720; // 16:9, YouTube's thumbnail size
constexpr double kModelWait = 600; // wait this long for the 3D model, then fall back to the print file's image
constexpr double kTryEvery = 1.0;

// Returns a JPEG. pixels: the rendered model (RGBA, premultiplied, fills the frame); otherwise picture is fitted
// onto the dark background.
NSData *compose(const std::vector<uint8_t> *pixels, uint32_t w, uint32_t h, CGImageRef picture)
{
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef ctx = CGBitmapContextCreate(nullptr, kWidth, kHeight, 8, 0, cs,
						 (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	if (!ctx) {
		CGColorSpaceRelease(cs);
		return nil;
	}
	const CGFloat colors[] = {0.20, 0.22, 0.27, 1.0, 0.055, 0.06, 0.075, 1.0};
	CGGradientRef g = CGGradientCreateWithColorComponents(cs, colors, nullptr, 2);
	const CGPoint center = CGPointMake(kWidth / 2.0, kHeight * 0.52);
	CGContextDrawRadialGradient(ctx, g, center, 0, center, kWidth * 0.72, kCGGradientDrawsAfterEndLocation);
	CGGradientRelease(g);
	CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);

	if (pixels && w && h) {
		CGDataProviderRef dp = CGDataProviderCreateWithData(nullptr, pixels->data(), pixels->size(), nullptr);
		CGImageRef img = CGImageCreate(w, h, 8, 32, size_t(w) * 4, cs,
					       (CGBitmapInfo)kCGImageAlphaPremultipliedLast, dp, nullptr, true,
					       kCGRenderingIntentDefault);
		if (img)
			CGContextDrawImage(ctx, CGRectMake(0, 0, kWidth, kHeight), img);
		CGImageRelease(img);
		CGDataProviderRelease(dp);
	} else if (picture) {
		const double pw = CGImageGetWidth(picture), ph = CGImageGetHeight(picture);
		const double scale = std::min(kWidth * 0.86 / pw, kHeight * 0.86 / ph);
		const double dw = pw * scale, dh = ph * scale;
		CGContextDrawImage(ctx, CGRectMake((kWidth - dw) / 2, (kHeight - dh) / 2, dw, dh), picture);
	}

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

void LiveThumbnail::begin(const std::string &serial, const std::string &video_id, int64_t job_id)
{
	cancel();
	serial_ = serial;
	video_id_ = video_id;
	job_id_ = job_id;
	waited_ = 0;
	settle_ = 0;
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "printer", serial.c_str());
	obs_data_set_bool(s, "only_printing", false);
	obs_data_set_int(s, "width", kWidth);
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
	// Let a running upload finish before OBS exits (it only encodes and queues the image, so this is short).
	if (upload_.valid())
		upload_.wait();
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
		const std::string id = video_id_;
		try {
			upload_ = std::async(std::launch::async, [id, pixels, w, h] {
				@autoreleasepool {
					upload(id, compose(pixels.get(), w, h, nullptr), "dem 3D-Modell");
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

	// No 3D model: fall back to the print's preview image, if any (may have to be fetched, so in the background).
	const int64_t job = job_id_;
	const std::string id = video_id_;
	release();
	if (job <= 0) {
		blog(LOG_INFO, "[filmanh] Vorschaubild: kein 3D-Modell und kein Bild des Drucks");
		return;
	}
	try {
	upload_ = std::async(std::launch::async, [id, job] {
		@autoreleasepool {
			const std::string path = filmanh::job_file_path(job, "bild.png");
			if (path.empty()) {
				blog(LOG_INFO, "[filmanh] Vorschaubild: kein 3D-Modell und kein Bild des Drucks");
				return;
			}
			NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
			CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
			CGImageRef img = src ? CGImageSourceCreateImageAtIndex(src, 0, nullptr) : nullptr;
			if (src)
				CFRelease(src);
			if (!img) {
				blog(LOG_INFO, "[filmanh] Vorschaubild: kein 3D-Modell und kein Bild des Drucks");
				return;
			}
			upload(id, compose(nullptr, 0, 0, img), "dem Bild der Druckdatei");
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
	if (upload_.valid())
		upload_.wait();
}

} // namespace filmanh_obs
