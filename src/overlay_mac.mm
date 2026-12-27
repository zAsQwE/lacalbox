#include "overlay.hpp"
#include <Cocoa/Cocoa.h>
#include <algorithm>
#include <functional>

@interface LBXPortableQrView : NSView {
  @public
    lbx::QrImage image;
    std::string code;
    std::function<void()> dismiss;
}
@end
@implementation LBXPortableQrView
- (BOOL)isFlipped {
    return YES;
}
- (void)drawRect:(NSRect)dirty {
    [[NSColor colorWithCalibratedRed:0.063 green:0.078 blue:0.106 alpha:1] setFill];
    NSRectFill(self.bounds);
    NSDictionary *attributes = @{
        NSFontAttributeName : [NSFont boldSystemFontOfSize:20],
        NSForegroundColorAttributeName : [NSColor whiteColor]
    };
    NSString *label = [NSString stringWithUTF8String:code.c_str()];
    [label drawAtPoint:NSMakePoint(14, 8) withAttributes:attributes];
    [@"×" drawAtPoint:NSMakePoint(220, 8) withAttributes:attributes];
    [[NSColor whiteColor] setFill];
    NSRectFill(NSMakeRect(14, 44, 220, 226));
    if (image.size > 0) {
        int scale = std::min(220 / (image.size + 8), 226 / (image.size + 8));
        int left = (248 - (image.size + 8) * scale) / 2, top = 44 + (226 - (image.size + 8) * scale) / 2;
        [[NSColor blackColor] setFill];
        for (int y = 0; y < image.size; y++)
            for (int x = 0; x < image.size; x++)
                if (image.cells[size_t(y * image.size + x)])
                    NSRectFill(NSMakeRect(left + (x + 4) * scale, top + (y + 4) * scale, scale, scale));
    }
    [@"LocalBox" drawAtPoint:NSMakePoint(14, 278)
              withAttributes:@{
                  NSFontAttributeName : [NSFont systemFontOfSize:12],
                  NSForegroundColorAttributeName : [NSColor lightGrayColor]
              }];
}
- (void)mouseDown:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (p.x > 206 && p.y < 40 && dismiss)
        dismiss();
}
@end
namespace lbx {
struct QrOverlay::Impl {
    NSAutoreleasePool *pool = nil;
    NSWindow *window = nil;
    LBXPortableQrView *view = nil;
    std::string id, dismissed, url, corner;
    bool shown = false;
    Impl() {
        pool = [[NSAutoreleasePool alloc] init];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        if (![NSScreen mainScreen])
            return;
        window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 248, 300)
                                             styleMask:NSWindowStyleMaskBorderless
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
        [window setReleasedWhenClosed:NO];
        [window setLevel:NSStatusWindowLevel];
        [window setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces |
                                      NSWindowCollectionBehaviorFullScreenAuxiliary];
        view = [[LBXPortableQrView alloc] initWithFrame:NSMakeRect(0, 0, 248, 300)];
        [window setContentView:view];
        view->dismiss = [this] {
            dismissed = id;
            [window orderOut:nil];
            shown = false;
        };
    }
    ~Impl() {
        [window orderOut:nil];
        [window close];
        [view release];
        [window release];
        [pool drain];
    }
};
QrOverlay::QrOverlay() : impl_(std::make_unique<Impl>()) {}
QrOverlay::~QrOverlay() = default;
bool QrOverlay::available() const {
    return impl_->window != nil;
}
void QrOverlay::update(const std::string &id, const std::string &code, const std::string &url,
                       const std::string &corner, bool visible) {
    if (!available())
        return;
    @autoreleasepool {
        if (!visible || id.empty() || id == impl_->dismissed) {
            if (impl_->shown)
                [impl_->window orderOut:nil];
            impl_->shown = false;
            return;
        }
        if (impl_->id != id || impl_->url != url) {
            impl_->id = id;
            impl_->url = url;
            impl_->view->image = qrImage(url);
            impl_->view->code = code;
        }
        NSRect screen = [NSScreen mainScreen].visibleFrame;
        CGFloat x = corner.find("right") != std::string::npos ? NSMaxX(screen) - 266 : NSMinX(screen) + 18;
        CGFloat y = corner.find("bottom") != std::string::npos ? NSMinY(screen) + 18 : NSMaxY(screen) - 318;
        [impl_->window setFrameOrigin:NSMakePoint(x, y)];
        [impl_->view setNeedsDisplay:YES];
        [impl_->window orderFrontRegardless];
        impl_->shown = true;
    }
}
void QrOverlay::pump() {
    if (!available())
        return;
    @autoreleasepool {
        NSEvent *event;
        while ((event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                           untilDate:[NSDate distantPast]
                                              inMode:NSDefaultRunLoopMode
                                             dequeue:YES]))
            [NSApp sendEvent:event];
        [NSApp updateWindows];
    }
}
} // namespace lbx
