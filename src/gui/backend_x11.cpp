#if defined(__unix__) || defined(__linux__)
#include "gui.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

struct XApi {
  void* lib = nullptr;
  decltype(&XOpenDisplay) open_display = nullptr;
  decltype(&XCloseDisplay) close_display = nullptr;
  decltype(&XCreateSimpleWindow) create_simple_window = nullptr;
  decltype(&XStoreName) store_name = nullptr;
  decltype(&XSelectInput) select_input = nullptr;
  decltype(&XMapWindow) map_window = nullptr;
  decltype(&XFlush) flush = nullptr;
  decltype(&XSync) sync = nullptr;
  decltype(&XCreateImage) create_image = nullptr;
  decltype(&XPutImage) put_image = nullptr;
  decltype(&XInternAtom) intern_atom = nullptr;
  decltype(&XSetWMProtocols) set_wm_protocols = nullptr;
  decltype(&XNextEvent) next_event = nullptr;
  decltype(&XPending) pending = nullptr;
  decltype(&XLookupString) lookup_string = nullptr;
  decltype(&XDestroyWindow) destroy_window = nullptr;
  decltype(&XResizeWindow) resize_window = nullptr;
  decltype(&XFree) xfree = nullptr;
};

bool load_symbol(void* lib, void*& slot, const char* name, std::string& error) {
  slot = dlsym(lib, name);
  if (!slot) {
    error = std::string("missing X11 symbol: ") + name;
    return false;
  }
  return true;
}

class X11Backend : public GuiBackend {
 public:
  ~X11Backend() override { shutdown(); }

  bool init(const std::string& title, int width, int height,
            std::string& error) override {
    api_.lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!api_.lib) api_.lib = dlopen("libX11.so", RTLD_NOW | RTLD_LOCAL);
    if (!api_.lib) {
      error = "cannot load libX11";
      return false;
    }
#define LOAD(fn, sym) \
  if (!load_symbol(api_.lib, reinterpret_cast<void*&>(api_.fn), sym, error)) return false
    LOAD(open_display, "XOpenDisplay");
    LOAD(close_display, "XCloseDisplay");
    LOAD(create_simple_window, "XCreateSimpleWindow");
    LOAD(store_name, "XStoreName");
    LOAD(select_input, "XSelectInput");
    LOAD(map_window, "XMapWindow");
    LOAD(flush, "XFlush");
    LOAD(sync, "XSync");
    LOAD(create_image, "XCreateImage");
    LOAD(put_image, "XPutImage");
    LOAD(intern_atom, "XInternAtom");
    LOAD(set_wm_protocols, "XSetWMProtocols");
    LOAD(next_event, "XNextEvent");
    LOAD(pending, "XPending");
    LOAD(lookup_string, "XLookupString");
    LOAD(destroy_window, "XDestroyWindow");
    LOAD(resize_window, "XResizeWindow");
    LOAD(xfree, "XFree");
#undef LOAD

    display_ = api_.open_display(nullptr);
    if (!display_) {
      error = "cannot open X11 display";
      return false;
    }
    screen_ = DefaultScreen(display_);
    unsigned long black = BlackPixel(display_, screen_);
    win_ = api_.create_simple_window(display_, RootWindow(display_, screen_), 0, 0,
                                    (unsigned)width, (unsigned)height, 0, black, black);
    if (!win_) {
      error = "cannot create X11 window";
      return false;
    }
    api_.store_name(display_, win_, title.c_str());
    api_.select_input(display_, win_,
                      ExposureMask | KeyPressMask | ButtonPressMask |
                          StructureNotifyMask | PointerMotionMask);
    wm_delete_ = api_.intern_atom(display_, "WM_DELETE_WINDOW", False);
    api_.set_wm_protocols(display_, win_, &wm_delete_, 1);
    api_.map_window(display_, win_);
    api_.flush(display_);
    width_ = width;
    height_ = height;
    gc_ = DefaultGC(display_, screen_);
    if (!make_image(error)) return false;
    return true;
  }

  void present(const GuiFramebuffer& fb) override {
    if (!display_ || !win_) return;
    if (fb.width != width_ || fb.height != height_) {
      width_ = fb.width;
      height_ = fb.height;
      api_.resize_window(display_, win_, (unsigned)width_, (unsigned)height_);
      std::string error;
      make_image(error);
    }
    if (!image_) return;
    Visual* vis = DefaultVisual(display_, screen_);
    for (int y = 0; y < height_; ++y) {
      uint32_t* row = reinterpret_cast<uint32_t*>(
          image_->data + (size_t)y * (size_t)image_->bytes_per_line);
      for (int x = 0; x < width_; ++x) {
        uint32_t p = fb.pixels[(size_t)y * (size_t)fb.width + (size_t)x];
        uint8_t r = (uint8_t)((p >> 16) & 0xFF);
        uint8_t g = (uint8_t)((p >> 8) & 0xFF);
        uint8_t b = (uint8_t)(p & 0xFF);
        unsigned long px = pack_channel(r, vis->red_mask) |
                           pack_channel(g, vis->green_mask) |
                           pack_channel(b, vis->blue_mask);
        row[x] = (uint32_t)px;
      }
    }
    api_.put_image(display_, win_, gc_, image_, 0, 0, 0, 0,
                   (unsigned)width_, (unsigned)height_);
    api_.flush(display_);
  }

  bool poll(GuiEvent& ev, int timeout_ms) override {
    if (!display_) return false;
    if (api_.pending(display_) == 0) {
      pollfd pfd{};
      pfd.fd = ConnectionNumber(display_);
      pfd.events = POLLIN;
      int r = ::poll(&pfd, 1, timeout_ms);
      if (r <= 0) return false;
    }
    while (api_.pending(display_) > 0) {
      XEvent xe;
      api_.next_event(display_, &xe);
      if (map_event(xe, ev)) return true;
    }
    return false;
  }

  void get_size(int& width, int& height) const override {
    width = width_;
    height = height_;
  }

  void shutdown() override {
    if (image_) {
      XDestroyImage(image_);
      image_ = nullptr;
    }
    if (display_ && win_) {
      api_.destroy_window(display_, win_);
      win_ = 0;
    }
    if (display_) {
      api_.close_display(display_);
      display_ = nullptr;
    }
  }

 private:
  static unsigned long pack_channel(uint8_t v, unsigned long mask) {
    if (!mask) return 0;
    int shift = 0;
    unsigned long m = mask;
    while (!(m & 1ul)) {
      m >>= 1;
      ++shift;
    }
    return ((unsigned long)v * m / 255ul) << shift;
  }

  bool make_image(std::string& error) {
    if (image_) {
      XDestroyImage(image_);
      image_ = nullptr;
    }
    Visual* vis = DefaultVisual(display_, screen_);
    int depth = DefaultDepth(display_, screen_);
    char* data = (char*)calloc((size_t)width_ * (size_t)height_, 4);
    if (!data) {
      error = "out of memory for X11 image";
      return false;
    }
    image_ = api_.create_image(display_, vis, (unsigned)depth, ZPixmap, 0, data,
                              width_, height_, 32, 0);
    if (!image_) {
      free(data);
      error = "cannot create X11 image";
      return false;
    }
    return true;
  }

  bool map_event(XEvent& xe, GuiEvent& ev) {
    ev = GuiEvent{};
    switch (xe.type) {
      case KeyPress: {
        char buf[16] = {0};
        KeySym ks = 0;
        XComposeStatus cs{};
        int n = api_.lookup_string(&xe.xkey, buf, sizeof(buf) - 1, &ks, &cs);
        bool ctrl = (xe.xkey.state & ControlMask) != 0;
        bool shift = (xe.xkey.state & ShiftMask) != 0;
        if (ctrl && ks == XK_n) {
          ev.type = GuiEventType::Key;
          ev.key = Key::NewFolder;
          return true;
        }
        if (ctrl && ks == XK_f) {
          ev.type = GuiEventType::Key;
          ev.key = Key::Find;
          return true;
        }
        switch (ks) {
          case XK_Up:
            ev.type = GuiEventType::Key;
            ev.key = Key::SelectUp;
            return true;
          case XK_Down:
            ev.type = GuiEventType::Key;
            ev.key = Key::SelectDown;
            return true;
          case XK_Left:
            ev.type = GuiEventType::Key;
            ev.key = Key::SwitchPrev;
            return true;
          case XK_Right:
            ev.type = GuiEventType::Key;
            ev.key = Key::SwitchTab;
            return true;
          case XK_Tab:
            ev.type = GuiEventType::Key;
            ev.key = shift ? Key::SwitchPrev : Key::SwitchTab;
            return true;
          case XK_Return:
          case XK_KP_Enter:
            ev.type = GuiEventType::Key;
            ev.key = Key::PlaySelected;
            return true;
          case XK_BackSpace:
            ev.type = GuiEventType::Key;
            ev.key = Key::Back;
            return true;
          case XK_Escape:
            ev.type = GuiEventType::Key;
            ev.key = Key::Cancel;
            return true;
          default:
            break;
        }
        if (n > 0) {
          unsigned char ch = (unsigned char)buf[0];
          if (ch >= 0x20) {
            ev.type = GuiEventType::Text;
            ev.text = (char)ch;
            return true;
          }
        }
        return false;
      }
      case ButtonPress:
        if (xe.xbutton.button == Button1) {
          ev.type = GuiEventType::MouseDown;
          ev.x = xe.xbutton.x;
          ev.y = xe.xbutton.y;
          return true;
        }
        if (xe.xbutton.button == Button4 || xe.xbutton.button == Button5) {
          ev.type = GuiEventType::MouseWheel;
          ev.x = xe.xbutton.x;
          ev.y = xe.xbutton.y;
          ev.wheel = xe.xbutton.button == Button4 ? 1 : -1;
          return true;
        }
        return false;
      case ConfigureNotify:
        if (xe.xconfigure.width != width_ || xe.xconfigure.height != height_) {
          width_ = xe.xconfigure.width;
          height_ = xe.xconfigure.height;
          ev.type = GuiEventType::Resize;
          ev.width = width_;
          ev.height = height_;
          return true;
        }
        return false;
      case ClientMessage:
        if ((Atom)xe.xclient.data.l[0] == wm_delete_) {
          ev.type = GuiEventType::Close;
          return true;
        }
        return false;
      default:
        return false;
    }
  }

  XApi api_;
  Display* display_ = nullptr;
  int screen_ = 0;
  Window win_ = 0;
  GC gc_ = nullptr;
  XImage* image_ = nullptr;
  Atom wm_delete_ = 0;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace

std::unique_ptr<GuiBackend> create_gui_backend() {
  return std::make_unique<X11Backend>();
}
#endif
