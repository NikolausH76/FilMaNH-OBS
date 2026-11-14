#include "notice-window.h"

#import <AppKit/AppKit.h>

#include <obs-module.h>

#include <cstdlib>

@interface FMNoticeCloser : NSObject
@property(nonatomic, strong) NSPanel *panel;
- (void)close:(id)sender;
@end

@implementation FMNoticeCloser
- (void)close:(id)sender
{
	(void)sender;
	[self.panel orderOut:nil];
	self.panel = nil;
}
@end

// Builds the panel without showing it.
NSPanel *FMMakeNoticePanel(NSString *title, NSString *body, id target)
{
	const CGFloat width = 440;
	NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, width, 160)
						    styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
							      NSWindowStyleMaskUtilityWindow
						      backing:NSBackingStoreBuffered
							defer:NO];
	panel.title = [@"FilMaNH – " stringByAppendingString:title];
	panel.releasedWhenClosed = NO;
	panel.hidesOnDeactivate = NO;
	panel.floatingPanel = YES;

	NSTextField *label = [NSTextField wrappingLabelWithString:body];
	label.preferredMaxLayoutWidth = width - 40;
	label.selectable = YES;
	NSButton *ok = [NSButton buttonWithTitle:@"OK" target:target action:@selector(close:)];
	ok.keyEquivalent = @"\r";

	NSStackView *stack = [NSStackView stackViewWithViews:@[label, ok]];
	stack.orientation = NSUserInterfaceLayoutOrientationVertical;
	stack.alignment = NSLayoutAttributeTrailing;
	stack.spacing = 14;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[panel.contentView addSubview:stack];
	[NSLayoutConstraint activateConstraints:@[
		[stack.leadingAnchor constraintEqualToAnchor:panel.contentView.leadingAnchor constant:20],
		[stack.trailingAnchor constraintEqualToAnchor:panel.contentView.trailingAnchor constant:-20],
		[stack.topAnchor constraintEqualToAnchor:panel.contentView.topAnchor constant:18],
		[stack.bottomAnchor constraintEqualToAnchor:panel.contentView.bottomAnchor constant:-16],
		[label.widthAnchor constraintEqualToConstant:width - 40],
	]];
	[panel layoutIfNeeded];
	[panel setContentSize:panel.contentView.fittingSize];
	return panel;
}

namespace filmanh_obs {

void show_notice(const std::string &title, const std::string &text)
{
	blog(LOG_INFO, "[filmanh] Hinweis: %s – %s", title.c_str(), text.c_str());
	// Headless test runs: log only
	if (getenv("FILMANH_YOUTUBE_FILE") || getenv("FILMANH_TEST_GOLIVE") || !NSApp)
		return;
	NSString *t = [NSString stringWithUTF8String:title.c_str()] ?: @"FilMaNH";
	NSString *body = [NSString stringWithUTF8String:text.c_str()] ?: @"";
	dispatch_async(dispatch_get_main_queue(), ^{
		static NSMutableArray<FMNoticeCloser *> *open = [NSMutableArray array];
		FMNoticeCloser *closer = [FMNoticeCloser new];
		NSPanel *panel = FMMakeNoticePanel(t, body, closer);
		closer.panel = panel;
		[open addObject:closer];
		if (open.count > 5)
			[open removeObjectAtIndex:0];
		[panel center];
		[panel orderFrontRegardless];
	});
}

} // namespace filmanh_obs
