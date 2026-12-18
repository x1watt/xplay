#include "tui.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#include <conio.h>
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

struct Tui::Impl {
  bool interactive = false;
  bool started = false;
#if defined(_WIN32)
  DWORD orig_in_mode = 0;
  DWORD orig_out_mode = 0;
  HANDLE h_in = nullptr;
  HANDLE h_out = nullptr;
#else
  termios orig{};
#endif
};

Tui::Tui() : impl_(std::make_unique<Impl>()) {
#if defined(_WIN32)
  impl_->interactive = _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
  impl_->interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
#endif
}

Tui::~Tui() { end(); }

bool Tui::interactive() const { return impl_->interactive; }

void Tui::begin() {
  if (!impl_->interactive || impl_->started) return;
#if defined(_WIN32)
  impl_->h_in = GetStdHandle(STD_INPUT_HANDLE);
  impl_->h_out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (GetConsoleMode(impl_->h_in, &impl_->orig_in_mode)) {
    DWORD mode = impl_->orig_in_mode;
    mode &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT);
    SetConsoleMode(impl_->h_in, mode);
  }
  if (GetConsoleMode(impl_->h_out, &impl_->orig_out_mode)) {
    DWORD mode = impl_->orig_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(impl_->h_out, mode);
  }
#else
  if (tcgetattr(STDIN_FILENO, &impl_->orig) == 0) {
    termios raw = impl_->orig;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  }
#endif
  impl_->started = true;
}

void Tui::end() {
  if (!impl_->started) return;
#if defined(_WIN32)
  if (impl_->h_in && impl_->orig_in_mode) SetConsoleMode(impl_->h_in, impl_->orig_in_mode);
  if (impl_->h_out && impl_->orig_out_mode) SetConsoleMode(impl_->h_out, impl_->orig_out_mode);
#else
  tcsetattr(STDIN_FILENO, TCSANOW, &impl_->orig);
#endif
  impl_->started = false;
}

namespace {

Key map_char(int c) {
  switch (c) {
    case 'q':
    case 'Q':
      return Key::Quit;
    case ' ':
      return Key::Pause;
    case 'n':
    case 'N':
      return Key::Next;
    case 'p':
    case 'P':
      return Key::Prev;
    case '+':
    case '=':
      return Key::VolumeUp;
    case '-':
    case '_':
      return Key::VolumeDown;
    default:
      return Key::None;
  }
}

}  // namespace

Key Tui::poll_key(int timeout_ms) {
  if (!impl_->interactive) return Key::None;
#if defined(_WIN32)
  int waited = 0;
  while (waited < timeout_ms) {
    if (_kbhit()) {
      int c = _getch();
      if (c == 0 || c == 224) {
        int c2 = _getch();
        if (c2 == 75) return Key::SeekBack;
        if (c2 == 77) return Key::SeekForward;
        return Key::None;
      }
      return map_char(c);
    }
    Sleep(10);
    waited += 10;
  }
  return Key::None;
#else
  pollfd pfd{};
  pfd.fd = STDIN_FILENO;
  pfd.events = POLLIN;
  int r = poll(&pfd, 1, timeout_ms);
  if (r <= 0 || !(pfd.revents & POLLIN)) return Key::None;
  unsigned char buf[32];
  ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
  if (n <= 0) return Key::None;
  for (ssize_t i = 0; i < n; ++i) {
    unsigned char c = buf[i];
    if (c == 27) {
      if (i + 2 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
        unsigned char code = buf[i + 2];
        if (code == 'C') return Key::SeekForward;
        if (code == 'D') return Key::SeekBack;
        i += 2;
      } else if (i + 1 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
        i += 1;
      }
      continue;
    }
    Key k = map_char(c);
    if (k != Key::None) return k;
  }
  return Key::None;
#endif
}

int Tui::terminal_width() {
#if defined(_WIN32)
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
    int w = info.srWindow.Right - info.srWindow.Left + 1;
    if (w > 0) return w;
  }
#else
  winsize ws{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
    return ws.ws_col;
  }
#endif
  const char* cols = getenv("COLUMNS");
  if (cols && atoi(cols) > 0) return atoi(cols);
  return 80;
}

void Tui::show_status(const std::string& line) {
  if (!impl_->interactive) return;
  int width = terminal_width();
  if (width < 1) width = 80;
  std::string out = line;
  size_t max_len = (size_t)(width > 1 ? width - 1 : 1);
  if (out.size() > max_len) out = out.substr(0, max_len);
  std::string seq = "\r\x1b[K" + out;
  fwrite(seq.data(), 1, seq.size(), stdout);
  fflush(stdout);
}

void Tui::clear_status() {
  if (!impl_->interactive) return;
  const char* seq = "\r\x1b[K";
  fwrite(seq, 1, strlen(seq), stdout);
  fflush(stdout);
}
