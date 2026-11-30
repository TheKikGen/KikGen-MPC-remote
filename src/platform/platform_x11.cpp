// X11 window backend (Linux/BSD).  Software canvas presented through XImage.
#include "platform/platform.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(MPC_WITH_X11)

namespace plat {
namespace {

int modsFromState(unsigned state) {
  int mods = 0;
  if (state & ShiftMask) mods |= 1;
  if (state & ControlMask) mods |= 2;
  if (state & Mod1Mask) mods |= 4;
  if (state & Mod4Mask) mods |= 8;
  return mods;
}

int keyFromKeysym(KeySym sym) {
  if (sym >= XK_F1 && sym <= XK_F12) return kKeyF1 + int(sym - XK_F1);
  switch (sym) {
    case XK_Escape: return kKeyEscape;
    case XK_Return: return kKeyEnter;
    case XK_KP_Enter: return kKeyEnter;
    case XK_Tab: return kKeyTab;
    case XK_BackSpace: return kKeyBackspace;
    case XK_Delete: return kKeyDelete;
    case XK_Left: return kKeyLeft;
    case XK_Right: return kKeyRight;
    case XK_Up: return kKeyUp;
    case XK_Down: return kKeyDown;
    case XK_Home: return kKeyHome;
    case XK_End: return kKeyEnd;
    case XK_Page_Up: return kKeyPageUp;
    case XK_Page_Down: return kKeyPageDown;
    default: break;
  }
  if (sym >= 0x20 && sym <= 0x7e) return int(sym);
  return 0;
}

class X11Window : public WindowHost {
 public:
  ~X11Window() override {
    if (img_) {
      img_->data = nullptr;
      XDestroyImage(img_);
      img_ = nullptr;
    }
    if (gc_ && dpy_) XFreeGC(dpy_, gc_);
    if (win_ && dpy_) XDestroyWindow(dpy_, win_);
    if (dpy_) XCloseDisplay(dpy_);
  }

  bool open(int width, int height, const std::string& title) override {
    dpy_ = XOpenDisplay(nullptr);
    if (!dpy_) return false;
    screen_ = DefaultScreen(dpy_);
    width_ = width;
    height_ = height;
    win_ = XCreateSimpleWindow(dpy_, RootWindow(dpy_, screen_), 0, 0, unsigned(width), unsigned(height),
                               0, BlackPixel(dpy_, screen_), BlackPixel(dpy_, screen_));
    if (!win_) return false;
    XStoreName(dpy_, win_, title.c_str());
    Atom wmDelete = XInternAtom(dpy_, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy_, win_, &wmDelete, 1);
    XSelectInput(dpy_, win_,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                     KeyPressMask | KeyReleaseMask | StructureNotifyMask | FocusChangeMask);
    gc_ = XCreateGC(dpy_, win_, 0, nullptr);
    XMapWindow(dpy_, win_);
    XFlush(dpy_);
    return true;
  }

  bool poll(Event& event) override {
    if (!dpy_) return false;
    while (XPending(dpy_)) {
      XEvent xe;
      XNextEvent(dpy_, &xe);
      switch (xe.type) {
        case ConfigureNotify:
          if (xe.xconfigure.width != width_ || xe.xconfigure.height != height_) {
            width_ = xe.xconfigure.width;
            height_ = xe.xconfigure.height;
            event.type = Event::ResizeEvent;
            event.x = width_;
            event.y = height_;
            return true;
          }
          break;
        case Expose:
          needsRedraw_ = true;
          break;
        case ButtonPress:
          if (xe.xbutton.button == Button4 || xe.xbutton.button == Button5) {
            event.type = Event::WheelEvent;
            event.dy = xe.xbutton.button == Button4 ? 1 : -1;
            event.x = xe.xbutton.x;
            event.y = xe.xbutton.y;
            return true;
          }
          event.type = Event::MouseDownEvent;
          event.x = xe.xbutton.x;
          event.y = xe.xbutton.y;
          event.button = int(xe.xbutton.button) - 1;
          if (event.button < 0) event.button = 0;
          event.mods = uint32_t(modsFromState(xe.xbutton.state));
          return true;
        case ButtonRelease:
          if (xe.xbutton.button == Button4 || xe.xbutton.button == Button5) break;
          event.type = Event::MouseUpEvent;
          event.x = xe.xbutton.x;
          event.y = xe.xbutton.y;
          event.button = int(xe.xbutton.button) - 1;
          if (event.button < 0) event.button = 0;
          event.mods = uint32_t(modsFromState(xe.xbutton.state));
          return true;
        case MotionNotify:
          event.type = Event::MouseMoveEvent;
          event.x = xe.xmotion.x;
          event.y = xe.xmotion.y;
          event.mods = uint32_t(modsFromState(xe.xmotion.state));
          return true;
        case KeyPress: {
          KeySym sym = XLookupKeysym(&xe.xkey, 0);
          char buf[8] = {0};
          KeySym lowerSym = 0;
          int n = XLookupString(&xe.xkey, buf, sizeof(buf) - 1, &lowerSym, nullptr);
          int key = keyFromKeysym(sym);
          if (key == 0) key = keyFromKeysym(lowerSym);
          event.type = Event::KeyDownEvent;
          event.key = key;
          event.mods = uint32_t(modsFromState(xe.xkey.state));
          if (n > 0 && (key == 0 || key >= 0x20)) {
            pendingText_ = std::string(buf, size_t(n));
            hasPendingText_ = true;
          }
          return true;
        }
        case KeyRelease: {
          if (XEventsQueued(dpy_, QueuedAfterReading)) {
            XEvent next;
            XPeekEvent(dpy_, &next);
            if (next.type == KeyPress && next.xkey.time == xe.xkey.time &&
                next.xkey.keycode == xe.xkey.keycode) {
              break;  // auto-repeat: drop the release
            }
          }
          KeySym sym = XLookupKeysym(&xe.xkey, 0);
          event.type = Event::KeyUpEvent;
          event.key = keyFromKeysym(sym);
          event.mods = uint32_t(modsFromState(xe.xkey.state));
          return true;
        }
        case ClientMessage:
          if (Atom(xe.xclient.data.l[0]) == XInternAtom(dpy_, "WM_DELETE_WINDOW", False)) {
            closeRequested_ = true;
            event.type = Event::CloseEvent;
            return true;
          }
          break;
        default:
          break;
      }
    }
    if (hasPendingText_) {
      hasPendingText_ = false;
      event.type = Event::TextInputEvent;
      event.text = pendingText_;
      return true;
    }
    return false;
  }

  bool shouldClose() const override { return closeRequested_; }

  void present(const uint32_t* argb, int width, int height) override {
    if (!dpy_ || !win_) return;
    ensureImage(width, height);
    if (!img_) return;
    auto* dst = reinterpret_cast<uint32_t*>(img_->data);
    if (width == width_ && height == height_) {
      for (int i = 0; i < width * height; ++i) dst[i] = argb[i] & 0x00ffffffu;
    } else {
      for (int y = 0; y < height_; ++y) {
        int sy = y * height / std::max(1, height_);
        for (int x = 0; x < width_; ++x) {
          int sx = x * width / std::max(1, width_);
          dst[size_t(y) * width_ + x] = argb[size_t(sy) * width + sx] & 0x00ffffffu;
        }
      }
    }
    XPutImage(dpy_, win_, gc_, img_, 0, 0, 0, 0, unsigned(width_), unsigned(height_));
    XFlush(dpy_);
    needsRedraw_ = false;
  }

  void setTitle(const std::string& title) override {
    if (dpy_ && win_) XStoreName(dpy_, win_, title.c_str());
  }

  void toggleFullscreen() override {
    if (!dpy_ || !win_) return;
    fullscreen_ = !fullscreen_;
    if (haveWindowManager()) {
      // EWMH: let the window manager handle the state change.
      Atom wmState = XInternAtom(dpy_, "_NET_WM_STATE", False);
      Atom fullscreen = XInternAtom(dpy_, "_NET_WM_STATE_FULLSCREEN", False);
      XEvent xe;
      std::memset(&xe, 0, sizeof(xe));
      xe.type = ClientMessage;
      xe.xclient.window = win_;
      xe.xclient.message_type = wmState;
      xe.xclient.format = 32;
      xe.xclient.data.l[0] = fullscreen_ ? 1 : 0;
      xe.xclient.data.l[1] = long(fullscreen);
      XSendEvent(dpy_, RootWindow(dpy_, screen_), False,
                 SubstructureNotifyMask | SubstructureRedirectMask, &xe);
      XFlush(dpy_);
      return;
    }
    // No window manager (bare X server, kiosk, tests): resize ourselves.
    if (fullscreen_) {
      restoreW_ = width_;
      restoreH_ = height_;
      XMoveResizeWindow(dpy_, win_, 0, 0, unsigned(DisplayWidth(dpy_, screen_)),
                        unsigned(DisplayHeight(dpy_, screen_)));
    } else {
      XMoveResizeWindow(dpy_, win_, 0, 0, unsigned(restoreW_), unsigned(restoreH_));
    }
    XFlush(dpy_);
  }

  int width() const override { return width_; }
  int height() const override { return height_; }

 private:
  void ensureImage(int width, int height) {
    if (img_ && imgWidth_ == width_ && imgHeight_ == height_) return;
    if (img_) {
      img_->data = nullptr;
      XDestroyImage(img_);
      img_ = nullptr;
    }
    imgWidth_ = width_;
    imgHeight_ = height_;
    std::vector<char> data(size_t(width_) * size_t(height_) * 4, 0);
    char* raw = static_cast<char*>(std::malloc(data.size()));
    if (!raw) return;
    std::memset(raw, 0, data.size());
    img_ = XCreateImage(dpy_, DefaultVisual(dpy_, screen_), unsigned(DefaultDepth(dpy_, screen_)),
                        ZPixmap, 0, raw, unsigned(width_), unsigned(height_), 32, 0);
    if (!img_) std::free(raw);
    (void)width;
    (void)height;
  }

  Display* dpy_ = nullptr;
  int screen_ = 0;
  ::Window win_ = 0;
  GC gc_ = nullptr;
  XImage* img_ = nullptr;
  bool haveWindowManager() const {
    Atom check = XInternAtom(dpy_, "_NET_SUPPORTING_WM_CHECK", False);
    Atom type = None;
    int fmt = 0;
    unsigned long count = 0, after = 0;
    unsigned char* data = nullptr;
    const bool ok = XGetWindowProperty(dpy_, RootWindow(dpy_, screen_), check, 0, 1, False, AnyPropertyType,
                                       &type, &fmt, &count, &after, &data) == Success &&
                    data != nullptr && count == 1;
    if (data) XFree(data);
    return ok;
  }

  int width_ = 0, height_ = 0;
  int restoreW_ = 1100, restoreH_ = 700;
  int imgWidth_ = 0, imgHeight_ = 0;
  bool closeRequested_ = false;
  bool fullscreen_ = false;
  bool needsRedraw_ = false;
  std::string pendingText_;
  bool hasPendingText_ = false;
};

}  // namespace

WindowHost* WindowHost::create() { return new X11Window(); }

}  // namespace plat

#endif  // MPC_WITH_X11
