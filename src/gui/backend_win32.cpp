#if defined(_WIN32)
#include <windows.h>
#include <windowsx.h>

#include <deque>
#include <string>

#include "gui.h"

namespace {

class Win32Backend : public GuiBackend {
 public:
  ~Win32Backend() override { shutdown(); }

  bool init(const std::string& title, int width, int height,
            std::string& error) override {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Win32Backend::wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"XplayGuiWindow";
    if (!RegisterClassExW(&wc)) {
      error = "cannot register GUI window class";
      return false;
    }
    std::wstring wtitle(title.begin(), title.end());
    RECT rc{0, 0, width, height};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, wtitle.c_str(),
                            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            rc.right - rc.left, rc.bottom - rc.top, nullptr,
                            nullptr, inst, this);
    if (!hwnd_) {
      error = "cannot create GUI window";
      return false;
    }
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    width_ = width;
    height_ = height;
    return true;
  }

  void present(const GuiFramebuffer& fb) override {
    if (!hwnd_) return;
    HDC hdc = GetDC(hwnd_);
    if (!hdc) return;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = fb.width;
    bmi.bmiHeader.biHeight = -fb.height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(hdc, 0, 0, width_, height_, 0, 0, fb.width, fb.height,
                  fb.pixels.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(hwnd_, hdc);
  }

  bool poll(GuiEvent& ev, int timeout_ms) override {
    if (!events_.empty()) {
      ev = events_.front();
      events_.pop_front();
      return true;
    }
    MSG msg;
    DWORD start = GetTickCount();
    for (;;) {
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (!events_.empty()) {
          ev = events_.front();
          events_.pop_front();
          return true;
        }
        if (msg.message == WM_QUIT) {
          ev = GuiEvent{};
          ev.type = GuiEventType::Close;
          return true;
        }
      }
      DWORD elapsed = GetTickCount() - start;
      if ((int)elapsed >= timeout_ms) return false;
      Sleep(5);
    }
  }

  void get_size(int& width, int& height) const override {
    width = width_;
    height = height_;
  }

  void shutdown() override {
    if (hwnd_) {
      DestroyWindow(hwnd_);
      hwnd_ = nullptr;
    }
  }

 private:
  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Win32Backend* self = reinterpret_cast<Win32Backend*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      self = reinterpret_cast<Win32Backend*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      self->hwnd_ = hwnd;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle(hwnd, msg, wp, lp);
  }

  LRESULT handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
      case WM_SIZE:
        width_ = LOWORD(lp);
        height_ = HIWORD(lp);
        if (width_ > 0 && height_ > 0) {
          GuiEvent ev; ev.type = GuiEventType::Resize; ev.width = width_; ev.height = height_;
          events_.push_back(ev);
        }
        return 0;
      case WM_CLOSE:
        events_.push_back(GuiEvent{GuiEventType::Close});
        return 0;
      case WM_KEYDOWN: {
        GuiEvent ev;
        ev.type = GuiEventType::Key;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        switch (wp) {
          case VK_UP: ev.key = Key::SelectUp; break;
          case VK_DOWN: ev.key = Key::SelectDown; break;
          case VK_LEFT: ev.key = Key::SwitchPrev; break;
          case VK_RIGHT: ev.key = Key::SwitchTab; break;
          case VK_TAB: ev.key = (GetKeyState(VK_SHIFT) & 0x8000) ? Key::SwitchPrev : Key::SwitchTab; break;
          case VK_RETURN: ev.key = Key::PlaySelected; break;
          case VK_BACK: ev.key = Key::Back; break;
          case VK_ESCAPE: ev.key = Key::Cancel; break;
          case 'N':
            if (!ctrl) return 0;
            ev.key = Key::NewFolder;
            break;
          case 'F':
            if (!ctrl) return 0;
            ev.key = Key::Find;
            break;
          default: return 0;
        }
        events_.push_back(ev);
        return 0;
      }
      case WM_CHAR: {
        wchar_t ch = (wchar_t)wp;
        if (ch >= 0x20 && ch < 0x7F) {
          GuiEvent ev; ev.type = GuiEventType::Text; ev.text = (char)ch;
          events_.push_back(ev);
        }
        return 0;
      }
      case WM_LBUTTONDOWN: {
        GuiEvent ev; ev.type = GuiEventType::MouseDown;
        ev.x = GET_X_LPARAM(lp); ev.y = GET_Y_LPARAM(lp);
        events_.push_back(ev);
        return 0;
      }
      case WM_MOUSEWHEEL: {
        GuiEvent ev; ev.type = GuiEventType::MouseWheel;
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        ev.x = pt.x; ev.y = pt.y;
        ev.wheel = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1;
        events_.push_back(ev);
        return 0;
      }
      case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
      default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
  }

  HWND hwnd_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  std::deque<GuiEvent> events_;
};

}  // namespace

std::unique_ptr<GuiBackend> create_gui_backend() {
  return std::make_unique<Win32Backend>();
}
#endif
