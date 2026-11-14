#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include "clipboard-link.h"
#include "window-qr.h"

#include <util/base.h>

#include <memory>
#include <mutex>

// FilMaNH and its development build: exact bundle IDs, no prefix match
static BOOL FMIsFilmanh(NSString *bundle)
{
	return [bundle isEqualToString:@"de.nikolaushass.filmanh"] || [bundle isEqualToString:@"de.nikolaushass.filmanh.dev"];
}

static bool wait(dispatch_semaphore_t sem, double seconds)
{
	return dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC))) == 0;
}

static std::string text(NSError *error)
{
	return error ? std::string(error.localizedDescription.UTF8String) : std::string("unbekannter Fehler");
}

WindowScanResult pair_link_from_filmanh_window()
{
	@autoreleasepool {
		WindowScanResult out;
		if (@available(macOS 14.0, *)) {
			dispatch_semaphore_t got = dispatch_semaphore_create(0);
			__block SCShareableContent *content = nil;
			__block NSError *error = nil;
			[SCShareableContent getShareableContentExcludingDesktopWindows:YES
								   onScreenWindowsOnly:YES
								     completionHandler:^(SCShareableContent *c, NSError *e) {
									     content = c;
									     error = e;
									     dispatch_semaphore_signal(got);
								     }];
			if (!wait(got, 5)) {
				out.detail = "keine Antwort von macOS";
				return out;
			}
			if (!content) {
				out.result = error.code == SCStreamErrorUserDeclined ? WindowScan::NoPermission
										     : WindowScan::Failed;
				out.detail = text(error);
				return out;
			}

			NSMutableArray<SCWindow *> *windows = [NSMutableArray array];
			for (SCWindow *w in content.windows)
				if (FMIsFilmanh(w.owningApplication.bundleIdentifier) &&
				    w.frame.size.width >= 200 && w.frame.size.height >= 200)
					[windows addObject:w];
			if (!windows.count) {
				out.result = WindowScan::NoWindow;
				return out;
			}
			// Largest window first (the main window shows the dialog)
			[windows sortUsingComparator:^NSComparisonResult(SCWindow *a, SCWindow *b) {
				CGFloat fa = a.frame.size.width * a.frame.size.height;
				CGFloat fb = b.frame.size.width * b.frame.size.height;
				return fa > fb ? NSOrderedAscending : fa < fb ? NSOrderedDescending : NSOrderedSame;
			}];

			for (SCWindow *w in windows) {
				SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:w];
				SCStreamConfiguration *cfg = [SCStreamConfiguration new];
				const CGFloat scale = filter.pointPixelScale > 0 ? filter.pointPixelScale : 2;
				cfg.width = (size_t)(filter.contentRect.size.width * scale);
				cfg.height = (size_t)(filter.contentRect.size.height * scale);
				cfg.showsCursor = NO;
				cfg.ignoreShadowsSingleWindow = YES;
				// Shared result: an image arriving after the timeout is not retained, so it cannot leak
				struct Shot {
					std::mutex mutex;
					bool abandoned = false;
					CGImageRef image = nullptr;
					NSError *error = nil;
				};
				auto result = std::make_shared<Shot>();
				dispatch_semaphore_t shot = dispatch_semaphore_create(0);
				[SCScreenshotManager captureImageWithFilter:filter
							      configuration:cfg
							  completionHandler:^(CGImageRef img, NSError *e) {
								  std::lock_guard<std::mutex> lock(result->mutex);
								  if (!result->abandoned && img)
									  result->image = CGImageRetain(img);
								  result->error = e;
								  dispatch_semaphore_signal(shot);
							  }];
				const bool arrived = wait(shot, 5);
				CGImageRef image = nullptr;
				NSError *shot_error = nil;
				{
					std::lock_guard<std::mutex> lock(result->mutex);
					result->abandoned = !arrived;
					image = result->image;
					result->image = nullptr;
					shot_error = result->error;
				}
				if (!arrived) {
					if (image)
						CGImageRelease(image);
					out.detail = "Aufnahme dauert zu lange";
					continue;
				}
				if (!image) {
					if (shot_error.code == SCStreamErrorUserDeclined) {
						out.result = WindowScan::NoPermission;
						out.detail = text(shot_error);
						return out;
					}
					out.detail = text(shot_error);
					continue;
				}
				std::string link = pair_link_in_image(image);
				CGImageRelease(image);
				if (!link.empty()) {
					out.result = WindowScan::Found;
					out.link = link;
					return out;
				}
				out.result = WindowScan::NoQr;
			}
			if (out.result != WindowScan::NoQr)
				out.result = WindowScan::Failed;
			return out;
		}
		out.detail = "braucht macOS 14";
		return out;
	}
}
