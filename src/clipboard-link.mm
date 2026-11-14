#import <AppKit/AppKit.h>
#import <CoreImage/CoreImage.h>
#import <Vision/Vision.h>

#include "clipboard-link.h"

static NSString *const kPrefix = @"filmanh://pair";

// UTF8String returns NULL for invalid UTF-16
static std::string utf8(NSString *s)
{
	const char *c = s.UTF8String;
	return c ? std::string(c) : std::string();
}

std::string pair_link_in_image(CGImageRef image)
{
	@autoreleasepool {
		if (!image)
			return {};
		// Vision first (finds small codes in large window captures), CoreImage as fallback
		VNDetectBarcodesRequest *request = [VNDetectBarcodesRequest new];
		request.symbologies = @[VNBarcodeSymbologyQR];
		VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:image options:@{}];
		if ([handler performRequests:@[request] error:nil])
			for (VNBarcodeObservation *o in request.results) {
				NSString *message = o.payloadStringValue;
				if ([message hasPrefix:kPrefix])
					return utf8(message);
			}
		CIDetector *detector = [CIDetector detectorOfType:CIDetectorTypeQRCode
							  context:nil
							  options:@{CIDetectorAccuracy: CIDetectorAccuracyHigh}];
		for (CIFeature *f in [detector featuresInImage:[CIImage imageWithCGImage:image]]) {
			if (![f isKindOfClass:CIQRCodeFeature.class])
				continue;
			NSString *message = ((CIQRCodeFeature *)f).messageString;
			if ([message hasPrefix:kPrefix])
				return utf8(message);
		}
		return {};
	}
}

std::string pair_link_from_clipboard()
{
	@autoreleasepool {
		NSPasteboard *pb = NSPasteboard.generalPasteboard;
		NSString *text = [pb stringForType:NSPasteboardTypeString];
		if ([text containsString:kPrefix])
			return utf8(text);
		for (NSImage *img in [pb readObjectsForClasses:@[NSImage.class] options:nil]) {
			CGImageRef cg = [img CGImageForProposedRect:nil context:nil hints:nil];
			std::string link = pair_link_in_image(cg);
			if (!link.empty())
				return link;
		}
		return {};
	}
}
