#if defined(__APPLE__)
#import <Cocoa/Cocoa.h>

#include <deque>
#include <string>
#include <vector>

#include "gui.h"

class CocoaBackend;

@interface XplayView : NSView {
 @public
  CocoaBackend* owner;
  CGImageRef image;
}
@end

namespace {

class CocoaBackend : public GuiBackend {
 public:
  ~CocoaBackend() override { shutdown(); }

  bool init(const std::string& title, int width, int height,
            std::string& error) override {
    @autoreleasepool {
      [NSApplication sharedApplication];
      [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
      NSRect rect = NSMakeRect(0, 0, width, height);
      NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                         NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
      window_ = [[NSWindow alloc] initWithContentRect:rect
                                           styleMask:style
                                             backing:NSBackingStoreBuffered
                                               defer:NO];
      if (!window_) {
        error = "cannot create Cocoa window";
        return false;
      }
      NSString* t = [NSString stringWithUTF8String:title.c_str()];
      [window_ setTitle:t ? t : @"xplay"];
      view_ = [[XplayView alloc] initWithFrame:rect];
      view_->owner = this;
      view_->image = nullptr;
      [window_ setContentView:view_];
      [window_ makeFirstResponder:view_];
      [window_ makeKeyAndOrderFront:nil];
      [NSApp activateIgnoringOtherApps:YES];
    }
    width_ = width;
    height_ = height;
    return true;
  }

  void present(const GuiFramebuffer& fb) override {
    if (!view_) return;
    rgba_.resize((size_t)fb.width * (size_t)fb.height * 4);
    for (size_t i = 0; i < fb.pixels.size(); ++i) {
      uint32_t p = fb.pixels[i];
      rgba_[i * 4 + 0] = (uint8_t)((p >> 16) & 0xFF);
      rgba_[i * 4 + 1] = (uint8_t)((p >> 8) & 0xFF);
      rgba_[i * 4 + 2] = (uint8_t)(p & 0xFF);
      rgba_[i * 4 + 3] = 0xFF;
    }
    if (view_->image) {
      CGImageRelease(view_->image);
      view_->image = nullptr;
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider =
        CGDataProviderCreateWithData(nullptr, rgba_.data(), rgba_.size(), nullptr);
    view_->image = CGImageCreate((size_t)fb.width, (size_t)fb.height, 8, 32,
                                 (size_t)fb.width * 4, cs,
                                 kCGBitmapByteOrderDefault | kCGImageAlphaPremultipliedLast,
                                 provider, nullptr, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(cs);
    [view_ setNeedsDisplay:YES];
  }

  bool poll(GuiEvent& ev, int timeout_ms) override {
    if (!events_.empty()) {
      ev = events_.front();
      events_.pop_front();
      return true;
    }
    NSRect bounds = [view_ bounds];
    int w = (int)bounds.size.width;
    int h = (int)bounds.size.height;
    if (w != width_ || h != height_) {
      width_ = w;
      height_ = h;
      ev = GuiEvent{};
      ev.type = GuiEventType::Resize;
      ev.width = w;
      ev.height = h;
      return true;
    }
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:(double)timeout_ms / 1000.0];
    NSEvent* ne = [NSApp nextEventMatchingMask:NSEventMaskAny
                                    untilDate:until
                                       inMode:NSDefaultRunLoopMode
                                      dequeue:YES];
    if (ne) [NSApp sendEvent:ne];
    if (!events_.empty()) {
      ev = events_.front();
      events_.pop_front();
      return true;
    }
    return false;
  }

  void get_size(int& width, int& height) const override {
    width = width_;
    height = height_;
  }

  void shutdown() override {
    if (view_) {
      if (view_->image) {
        CGImageRelease(view_->image);
        view_->image = nullptr;
      }
      [view_ release];
      view_ = nil;
    }
    if (window_) {
      [window_ close];
      [window_ release];
      window_ = nil;
    }
  }

  void push(const GuiEvent& ev) { events_.push_back(ev); }

 private:
  NSWindow* window_ = nil;
  XplayView* view_ = nil;
  std::deque<GuiEvent> events_;
  std::vector<uint8_t> rgba_;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace

@implementation XplayView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
  [[NSColor blackColor] setFill];
  NSRectFill(dirtyRect);
  if (!image) return;
  CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
  CGContextSaveGState(ctx);
  CGContextDrawImage(ctx, self.bounds, image);
  CGContextRestoreGState(ctx);
}
- (void)keyDown:(NSEvent*)event {
  if (!owner) return;
  NSEventModifierFlags mods = [event modifierFlags];
  bool ctrl = (mods & NSEventModifierFlagControl) != 0;
  bool shift = (mods & NSEventModifierFlagShift) != 0;
  NSString* ignore = [event charactersIgnoringModifiers];
  if (ctrl && [ignore length] > 0) {
    unichar c = [ignore characterAtIndex:0];
    GuiEvent ev;
    ev.type = GuiEventType::Key;
    if (c == 'n' || c == 'N') ev.key = Key::NewFolder;
    else if (c == 'f' || c == 'F') ev.key = Key::Find;
    else return;
    owner->push(ev);
    return;
  }
  switch ([event keyCode]) {
    case 126: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::SelectUp; owner->push(e); return; }
    case 125: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::SelectDown; owner->push(e); return; }
    case 123: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::SwitchPrev; owner->push(e); return; }
    case 124: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::SwitchTab; owner->push(e); return; }
    case 48: { GuiEvent e; e.type = GuiEventType::Key; e.key = shift ? Key::SwitchPrev : Key::SwitchTab; owner->push(e); return; }
    case 36: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::PlaySelected; owner->push(e); return; }
    case 51: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::Back; owner->push(e); return; }
    case 53: { GuiEvent e; e.type = GuiEventType::Key; e.key = Key::Cancel; owner->push(e); return; }
    default: break;
  }
  NSString* chars = [event characters];
  if ([chars length] > 0) {
    unichar c = [chars characterAtIndex:0];
    if (c >= 0x20 && c < 0x7f) {
      GuiEvent e;
      e.type = GuiEventType::Text;
      e.text = (char)c;
      owner->push(e);
    }
  }
}
- (void)mouseDown:(NSEvent*)event {
  if (!owner) return;
  NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
  GuiEvent e;
  e.type = GuiEventType::MouseDown;
  e.x = (int)p.x;
  e.y = (int)p.y;
  owner->push(e);
}
- (void)scrollWheel:(NSEvent*)event {
  if (!owner) return;
  NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
  GuiEvent e;
  e.type = GuiEventType::MouseWheel;
  e.x = (int)p.x;
  e.y = (int)p.y;
  e.wheel = [event scrollingDeltaY] > 0 ? 1 : -1;
  owner->push(e);
}
@end

std::unique_ptr<GuiBackend> create_gui_backend() {
  return std::make_unique<CocoaBackend>();
}
#endif
