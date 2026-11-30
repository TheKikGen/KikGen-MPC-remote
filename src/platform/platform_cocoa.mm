// macOS window backend (Cocoa / AppKit).
//
// The interface is drawn by the application into an ARGB buffer, so this file
// only owns an NSWindow and a layer-backed NSView, turns AppKit events into the
// toolkit's event queue, and hands the pixels to CoreAnimation.
//
// Objective-C++ without ARC: the few objects created here are released in the
// destructor.  Links against Cocoa, CoreGraphics and Foundation.

#if defined(MPC_WITH_COCOA)

#import <Cocoa/Cocoa.h>
#include <CoreGraphics/CoreGraphics.h>

#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "platform/platform.h"

using namespace plat;

namespace {

uint32_t modifiersFromFlags(NSEventModifierFlags flags) {
  uint32_t mods = 0;
  if (flags & NSEventModifierFlagShift) mods |= 1;
  if (flags & NSEventModifierFlagControl) mods |= 2;
  if (flags & NSEventModifierFlagOption) mods |= 4;
  if (flags & NSEventModifierFlagCommand) mods |= 8;
  return mods;
}

// Maps a macOS key event to the toolkit's key constants; printable characters
// are reported as their ASCII code, like the other backends do.
int keyFromEvent(NSEvent* event) {
  switch ([event keyCode]) {
    case 53: return kKeyEscape;
    case 36:
    case 76: return kKeyEnter;
    case 48: return kKeyTab;
    case 51: return kKeyBackspace;
    case 117: return kKeyDelete;
    case 123: return kKeyLeft;
    case 124: return kKeyRight;
    case 126: return kKeyUp;
    case 125: return kKeyDown;
    case 115: return kKeyHome;
    case 119: return kKeyEnd;
    case 116: return kKeyPageUp;
    case 121: return kKeyPageDown;
    case 122: return kKeyF1;
    case 120: return kKeyF1 + 1;
    case 99: return kKeyF1 + 2;
    case 118: return kKeyF1 + 3;
    case 96: return kKeyF1 + 4;
    case 97: return kKeyF1 + 5;
    case 98: return kKeyF1 + 6;
    case 100: return kKeyF1 + 7;
    case 101: return kKeyF1 + 8;
    case 109: return kKeyF1 + 9;
    case 103: return kKeyF11;
    case 111: return kKeyF12;
    default: break;
  }
  NSString* chars = [event charactersIgnoringModifiers];
  if ([chars length] == 1) {
    const unichar c = [chars characterAtIndex:0];
    if (c >= 0x20 && c <= 0x7e) return int(c);
  }
  return 0;
}

void releaseBytes(void* info, const void* data, size_t size) {
  (void)info;
  (void)size;
  std::free(const_cast<void*>(data));
}

}  // namespace

// ---------------------------------------------------------------------- view
@interface KmpcView : NSView {
 @private
  CGImageRef image_;
  std::deque<Event>* queue_;
  CGFloat scale_;
}
- (void)setEventQueue:(std::deque<Event>*)queue;
- (void)setPixels:(const uint32_t*)argb width:(int)width height:(int)height;
- (void)pushEvent:(const Event&)event;
- (NSPoint)pointInPixels:(NSEvent*)event;
@end

@implementation KmpcView

- (id)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (self) {
    image_ = nullptr;
    queue_ = nullptr;
    scale_ = 1.0;
  }
  return self;
}

- (BOOL)acceptsFirstResponder {
  return YES;
}

- (BOOL)isOpaque {
  return YES;
}

- (void)setEventQueue:(std::deque<Event>*)queue {
  queue_ = queue;
}

- (void)dealloc {
  if (image_) CGImageRelease(image_);
  [super dealloc];
}

- (void)setPixels:(const uint32_t*)argb width:(int)width height:(int)height {
  if (!argb || width <= 0 || height <= 0) return;
  const size_t bytes = size_t(width) * size_t(height) * 4;
  void* copy = std::malloc(bytes);
  if (!copy) return;
  std::memcpy(copy, argb, bytes);

  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGDataProviderRef provider = CGDataProviderCreateWithData(nullptr, copy, bytes, releaseBytes);
  // The canvas stores 0xAARRGGBB words, i.e. B,G,R,A bytes: 32-bit little
  // endian with the alpha byte unused.
  CGBitmapInfo info =
      CGBitmapInfo(kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst);
  CGImageRef image = CGImageCreate(size_t(width), size_t(height), 8, 32, size_t(width) * 4, space,
                                   info, provider, nullptr, false, kCGRenderingIntentDefault);
  CGDataProviderRelease(provider);
  CGColorSpaceRelease(space);
  if (!image) return;

  if (image_) CGImageRelease(image_);
  image_ = image;
  if ([self layer]) {
    [[self layer] setContents:(id)image_];
    [[self layer] setContentsGravity:kCAGravityResize];
    [[self layer] setContentsScale:scale_];
  }
  [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect {
  (void)dirtyRect;
  CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
  if (!ctx) return;
  CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
  if (image_) {
    CGContextDrawImage(ctx, [self bounds], image_);
  } else {
    CGContextSetRGBFillColor(ctx, 0.05f, 0.05f, 0.06f, 1.0f);
    CGContextFillRect(ctx, [self bounds]);
  }
}

- (NSPoint)pointInPixels:(NSEvent*)event {
  const NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
  // AppKit's origin is bottom-left, the toolkit draws from the top-left.
  return NSMakePoint(p.x * scale_, ([self bounds].size.height - p.y) * scale_);
}

- (void)pushEvent:(const Event&)event {
  if (queue_) queue_->push_back(event);
}

- (void)mouseDown:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = [event clickCount] >= 2 ? Event::MouseDoubleEvent : Event::MouseDownEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  e.button = 0;
  e.mods = modifiersFromFlags([event modifierFlags]);
  [self pushEvent:e];
}

- (void)mouseUp:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = Event::MouseUpEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  e.button = 0;
  e.mods = modifiersFromFlags([event modifierFlags]);
  [self pushEvent:e];
}

- (void)rightMouseDown:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = Event::MouseDownEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  e.button = 1;
  [self pushEvent:e];
}

- (void)rightMouseUp:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = Event::MouseUpEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  e.button = 1;
  [self pushEvent:e];
}

- (void)mouseMoved:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = Event::MouseMoveEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  [self pushEvent:e];
}

- (void)mouseDragged:(NSEvent*)event {
  [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent*)event {
  [self mouseMoved:event];
}

- (void)scrollWheel:(NSEvent*)event {
  const NSPoint p = [self pointInPixels:event];
  Event e;
  e.type = Event::WheelEvent;
  e.x = int(p.x);
  e.y = int(p.y);
  const CGFloat delta = [event scrollingDeltaY];
  e.dy = delta > 0 ? 1 : (delta < 0 ? -1 : 0);
  e.mods = modifiersFromFlags([event modifierFlags]);
  [self pushEvent:e];
}

- (void)keyDown:(NSEvent*)event {
  Event e;
  e.type = Event::KeyDownEvent;
  e.mods = modifiersFromFlags([event modifierFlags]);
  e.key = keyFromEvent(event);
  [self pushEvent:e];

  // Printable characters travel separately, as in the other backends.
  NSString* chars = [event characters];
  if ([chars length] > 0) {
    const BOOL command = ([event modifierFlags] &
                          (NSEventModifierFlagCommand | NSEventModifierFlagControl)) != 0;
    const unichar c = [chars characterAtIndex:0];
    if (!command && c >= 0x20 && c != 0x7f) {
      Event t;
      t.type = Event::TextInputEvent;
      t.text = std::string([chars UTF8String]);
      [self pushEvent:t];
    }
  }
}

- (void)keyUp:(NSEvent*)event {
  Event e;
  e.type = Event::KeyUpEvent;
  e.mods = modifiersFromFlags([event modifierFlags]);
  e.key = keyFromEvent(event);
  [self pushEvent:e];
}

- (void)reshape {
  [super reshape];
  if ([self window]) scale_ = [[self window] backingScaleFactor];
  if ([self layer]) [[self layer] setContentsScale:scale_];
  Event e;
  e.type = Event::ResizeEvent;
  e.x = int([self bounds].size.width * scale_);
  e.y = int([self bounds].size.height * scale_);
  [self pushEvent:e];
}

@end

// ------------------------------------------------------------------ delegate
@interface KmpcWindowDelegate : NSObject <NSWindowDelegate, NSApplicationDelegate> {
 @private
  BOOL* closed_;
}
- (void)setClosedFlag:(BOOL*)flag;
@end

@implementation KmpcWindowDelegate
- (void)setClosedFlag:(BOOL*)flag {
  closed_ = flag;
}
- (void)windowWillClose:(NSNotification*)notification {
  (void)notification;
  if (closed_) *closed_ = YES;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
  (void)sender;
  return YES;
}
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication*)app {
  (void)app;
  return YES;
}
@end

// -------------------------------------------------------------------- window
namespace {

class CocoaWindow : public WindowHost {
 public:
  ~CocoaWindow() override {
    @autoreleasepool {
      if (window_) {
        [window_ setDelegate:nil];
        [window_ orderOut:nil];
        [window_ close];
        [window_ release];
        window_ = nil;
      }
      if (view_) {
        [view_ release];
        view_ = nil;
      }
      if (delegate_) {
        [delegate_ release];
        delegate_ = nil;
      }
    }
  }

  bool open(int width, int height, const std::string& title) override {
    @autoreleasepool {
      [NSApplication sharedApplication];
      [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

      const NSRect frame = NSMakeRect(0, 0, width, height);
      const NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                      NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
      window_ = [[NSWindow alloc] initWithContentRect:frame
                                            styleMask:style
                                              backing:NSBackingStoreBuffered
                                                defer:NO];
      if (!window_) return false;
      [window_ setTitle:[NSString stringWithUTF8String:title.c_str()]];
      [window_ setReleasedWhenClosed:NO];
      [window_ center];

      delegate_ = [[KmpcWindowDelegate alloc] init];
      [delegate_ setClosedFlag:&closed_];
      [NSApp setDelegate:delegate_];
      [window_ setDelegate:delegate_];
      [NSApp finishLaunching];

      view_ = [[KmpcView alloc] initWithFrame:frame];
      if (!view_) return false;
      [view_ setEventQueue:&queue_];
      [view_ setWantsLayer:YES];
      [window_ setContentView:view_];
      [window_ makeFirstResponder:view_];
      [window_ makeKeyAndOrderFront:nil];
      [window_ setAcceptsMouseMovedEvents:YES];
      [NSApp activateIgnoringOtherApps:YES];

      const CGFloat scale = [window_ backingScaleFactor];
      width_ = int(frame.size.width * scale);
      height_ = int(frame.size.height * scale);
      [view_ reshape];
      return true;
    }
  }

  bool poll(Event& event) override {
    @autoreleasepool {
      for (;;) {
        NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                        untilDate:[NSDate distantPast]
                                           inMode:NSDefaultRunLoopMode
                                          dequeue:YES];
        if (!e) break;
        [NSApp sendEvent:e];
      }
      if (queue_.empty()) return false;
      event = queue_.front();
      queue_.pop_front();
      if (event.type == Event::ResizeEvent) {
        width_ = event.x;
        height_ = event.y;
      }
      return true;
    }
  }

  bool shouldClose() const override { return closed_ || window_ == nil; }

  void present(const uint32_t* argb, int width, int height) override {
    if (!view_ || !argb) return;
    @autoreleasepool {
      [view_ setPixels:argb width:width height:height];
    }
  }

  void setTitle(const std::string& title) override {
    if (window_) [window_ setTitle:[NSString stringWithUTF8String:title.c_str()]];
  }

  void toggleFullscreen() override {
    if (window_) [window_ toggleFullScreen:nil];
  }

  int width() const override { return width_; }
  int height() const override { return height_; }

 private:
  NSWindow* window_ = nil;
  KmpcView* view_ = nil;
  KmpcWindowDelegate* delegate_ = nil;
  std::deque<Event> queue_;
  BOOL closed_ = NO;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace

WindowHost* WindowHost::create() { return new CocoaWindow(); }

}  // namespace plat

#endif  // MPC_WITH_COCOA
