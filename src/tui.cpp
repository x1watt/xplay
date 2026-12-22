#include "tui.h"

#include "video_frame.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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

namespace {

const size_t kFftSize = 1024;
const double kPi = 3.14159265358979323846;
const int kMaxEqRows = 5;

std::string format_time(double seconds) {
  if (seconds < 0.0) seconds = 0.0;
  long total = (long)seconds;
  long m = total / 60;
  long s = total % 60;
  char buf[32];
  if (m >= 100) snprintf(buf, sizeof(buf), "%ld:%02ld", m, s);
  else snprintf(buf, sizeof(buf), "%02ld:%02ld", m, s);
  return buf;
}

std::string format_duration_short(double seconds) {
  if (seconds <= 0.0) return "--:--";
  long total = (long)lround(seconds);
  if (total < 0) total = 0;
  long m = total / 60;
  long sec = total % 60;
  char buf[32];
  if (m >= 100) snprintf(buf, sizeof(buf), "%ld:%02ld", m, sec);
  else snprintf(buf, sizeof(buf), "%02ld:%02ld", m, sec);
  return buf;
}

std::string sanitize_label(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (unsigned char c : in) {
    if (c < 0x20 || c == 0x7F) out.push_back(' ');
    else out.push_back((char)c);
  }
  return out;
}

void fft_radix2(std::vector<float>& re, std::vector<float>& im) {
  size_t n = re.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    double ang = -2.0 * kPi / (double)len;
    float wr = (float)cos(ang);
    float wi = (float)sin(ang);
    for (size_t i = 0; i < n; i += len) {
      float cr = 1.0f;
      float ci = 0.0f;
      size_t half = len >> 1;
      for (size_t k = 0; k < half; ++k) {
        float ur = re[i + k];
        float ui = im[i + k];
        float xr = re[i + k + half];
        float xi = im[i + k + half];
        float vr = xr * cr - xi * ci;
        float vi = xr * ci + xi * cr;
        re[i + k] = ur + vr;
        im[i + k] = ui + vi;
        re[i + k + half] = ur - vr;
        im[i + k + half] = ui - vi;
        float ncr = cr * wr - ci * wi;
        ci = cr * wi + ci * wr;
        cr = ncr;
      }
    }
  }
}

int terminal_cols() {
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

int terminal_rows() {
#if defined(_WIN32)
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
    int h = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (h > 0) return h;
  }
#else
  winsize ws{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
    return ws.ws_row;
  }
#endif
  const char* lines = getenv("LINES");
  if (lines && atoi(lines) > 0) return atoi(lines);
  return 24;
}

Key map_char(int c) {
  switch (c) {
    case '\r':
    case '\n':
      return Key::PlaySelected;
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
    case 'k':
    case 'K':
      return Key::SelectUp;
    case 'j':
    case 'J':
      return Key::SelectDown;
    case 8:
    case 127:
    case 'h':
    case 'H':
      return Key::Back;
    case 'r':
    case 'R':
      return Key::RepeatToggle;
    case '?':
      return Key::HelpToggle;
    case '\t':
      return Key::SwitchTab;
    case 'f':
    case 'F':
      return Key::Favorite;
    case 'c':
    case 'C':
      return Key::NewList;
    case '1':
      return Key::Digit1;
    case '2':
      return Key::Digit2;
    case '3':
      return Key::Digit3;
    case '4':
      return Key::Digit4;
    case '5':
      return Key::Digit5;
    case '6':
      return Key::Digit6;
    case '7':
      return Key::Digit7;
    case '8':
      return Key::Digit8;
    case '9':
      return Key::Digit9;
    case '<':
    case ',':
      return Key::SeekBack;
    case '>':
    case '.':
      return Key::SeekForward;
    case 14:
      return Key::NewFolder;
    case 6:
      return Key::Find;
    default:
      return Key::None;
  }
}

volatile int g_tui_restore_active = 0;
#if defined(_WIN32)
HANDLE g_restore_in = nullptr;
HANDLE g_restore_out = nullptr;
DWORD g_restore_in_mode = 0;
DWORD g_restore_out_mode = 0;
#else
termios g_restore_termios{};
bool g_restore_termios_valid = false;
#endif

}  // namespace

void tui_emergency_restore() {
  if (!g_tui_restore_active) return;
  const char leave[] = "\x1b[0m\x1b[?1006l\x1b[?1000l\x1b[?25h\x1b[?1049l";
#if defined(_WIN32)
  DWORD written = 0;
  if (g_restore_out) {
    WriteFile(g_restore_out, leave, (DWORD)(sizeof(leave) - 1), &written, nullptr);
  }
  if (g_restore_in && g_restore_in_mode) SetConsoleMode(g_restore_in, g_restore_in_mode);
  if (g_restore_out && g_restore_out_mode) SetConsoleMode(g_restore_out, g_restore_out_mode);
#else
  ssize_t ignored = write(STDOUT_FILENO, leave, sizeof(leave) - 1);
  (void)ignored;
  if (g_restore_termios_valid) tcsetattr(STDIN_FILENO, TCSANOW, &g_restore_termios);
#endif
  g_tui_restore_active = 0;
}

struct Tui::Impl {
  bool interactive = false;
  bool started = false;
  bool color = true;
#if defined(_WIN32)
  DWORD orig_in_mode = 0;
  DWORD orig_out_mode = 0;
  HANDLE h_in = nullptr;
  HANDLE h_out = nullptr;
#else
  termios orig{};
#endif
  std::vector<TuiEntry> entries;
  size_t selected = 0;
  size_t scroll_top = 0;
  bool has_playing = false;
  std::string playing_path;
  std::string error;
  bool help_visible = false;
  std::string notice;
  int active_tab = 0;
  std::string tab_playlist_title = "playlist";
  std::string tab_favorites_title = "favorites";
  bool picker_open = false;
  std::string picker_track_label;
  std::vector<std::string> picker_lists;
  bool prompt_open = false;
  std::string prompt_title;
  std::string prompt_text;
  bool text_capture = false;
  bool find_mode = false;
  std::string find_query;
  std::vector<TuiEntry> find_results;
  size_t find_selected = 0;
  size_t find_scroll_top = 0;
  bool force_redraw = true;
  char pending_char = 0;
  bool char_valid = false;
  int tab_row = -1;
  int tab_playlist_x0 = 0;
  int tab_playlist_w = 0;
  int tab_favorites_x0 = 0;
  int tab_favorites_w = 0;
  int tab_stats_x0 = 0;
  int tab_stats_w = 0;
  std::vector<float> levels;
  std::vector<float> peaks;
  std::string input_buf;
  TuiClick pending_click;
  bool click_valid = false;
  int layout_cols = 80;
  int layout_rows = 24;
  int layout_control_row = -1;
  int layout_progress_row = -1;
  int layout_list_start = -1;
  int layout_list_rows = 0;
  int layout_help_row = -1;
  int btn_prev_x0 = 0;
  int btn_prev_w = 0;
  int btn_play_x0 = 0;
  int btn_play_w = 0;
  int btn_next_x0 = 0;
  int btn_next_w = 0;
  int vol_x0 = 0;
  int vol_w = 0;
  int prog_x0 = 0;
  int prog_w = 0;
  int video_off_x = -1;
  int video_off_y = -1;
  int video_cell_cols = 0;
  int video_cell_rows = 0;
  int last_video_rows = 0;
};

Tui::Tui() : impl_(std::make_unique<Impl>()) {
#if defined(_WIN32)
  impl_->interactive = _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
  impl_->interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
#endif
  const char* term = getenv("TERM");
  if (term && strcmp(term, "dumb") == 0) impl_->interactive = false;
  if (getenv("NO_COLOR") != nullptr) impl_->color = false;
}

Tui::~Tui() { end(); }

bool Tui::interactive() const { return impl_->interactive; }

void Tui::begin() {
  if (!impl_->interactive || impl_->started) return;
#if defined(_WIN32)
  impl_->h_in = GetStdHandle(STD_INPUT_HANDLE);
  impl_->h_out = GetStdHandle(STD_OUTPUT_HANDLE);
  g_restore_in = impl_->h_in;
  g_restore_out = impl_->h_out;
  if (GetConsoleMode(impl_->h_in, &impl_->orig_in_mode)) {
    g_restore_in_mode = impl_->orig_in_mode;
    DWORD mode = impl_->orig_in_mode;
    mode &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_QUICK_EDIT_MODE);
    mode |= ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS;
    SetConsoleMode(impl_->h_in, mode);
  }
  if (GetConsoleMode(impl_->h_out, &impl_->orig_out_mode)) {
    g_restore_out_mode = impl_->orig_out_mode;
    DWORD mode = impl_->orig_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(impl_->h_out, mode);
  }
  DWORD out_mode = 0;
  if (GetConsoleMode(impl_->h_out, &out_mode)) {
    SetConsoleOutputCP(CP_UTF8);
  }
#else
  if (tcgetattr(STDIN_FILENO, &impl_->orig) == 0) {
    g_restore_termios = impl_->orig;
    g_restore_termios_valid = true;
    termios raw = impl_->orig;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  }
#endif
  const char* enter = "\x1b[?1049h\x1b[?25l\x1b[?1000h\x1b[?1006h\x1b[0m\x1b[2J\x1b[H";
  fwrite(enter, 1, strlen(enter), stdout);
  fflush(stdout);
  impl_->started = true;
  g_tui_restore_active = 1;
}

void Tui::end() {
  if (!impl_->started) return;
  const char* leave = "\x1b[0m\x1b[?1006l\x1b[?1000l\x1b[?25h\x1b[?1049l";
  fwrite(leave, 1, strlen(leave), stdout);
  fflush(stdout);
#if defined(_WIN32)
  if (impl_->h_in && impl_->orig_in_mode) SetConsoleMode(impl_->h_in, impl_->orig_in_mode);
  if (impl_->h_out && impl_->orig_out_mode) SetConsoleMode(impl_->h_out, impl_->orig_out_mode);
#else
  tcsetattr(STDIN_FILENO, TCSANOW, &impl_->orig);
#endif
  impl_->started = false;
  g_tui_restore_active = 0;
}

Key Tui::poll_key(int timeout_ms) {
  if (!impl_->interactive) return Key::None;
#if defined(_WIN32)
  HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
  int waited = 0;
  for (;;) {
    DWORD avail = 0;
    if (GetNumberOfConsoleInputEvents(hin, &avail) && avail > 0) {
      INPUT_RECORD rec{};
      DWORD got = 0;
      if (ReadConsoleInputW(hin, &rec, 1, &got) && got > 0) {
        if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown) {
          WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
          if (vk == VK_UP) return Key::SelectUp;
          if (vk == VK_DOWN) return Key::SelectDown;
          if (vk == VK_LEFT) return Key::SwitchPrev;
          if (vk == VK_RIGHT) return Key::SwitchTab;
          if (vk == VK_RETURN) return Key::PlaySelected;
          if (vk == VK_BACK) return Key::Back;
          if (vk == VK_ESCAPE) return Key::Cancel;
          if (vk == VK_TAB) {
            return (rec.Event.KeyEvent.dwControlKeyState & SHIFT_PRESSED)
                       ? Key::SwitchPrev
                       : Key::SwitchTab;
          }
          WCHAR ch = rec.Event.KeyEvent.uChar.UnicodeChar;
          if (ch != 0) {
            if ((impl_->prompt_open || impl_->text_capture) && ch >= 0x20 && ch != 0x7F) {
              impl_->pending_char = (char)ch;
              impl_->char_valid = true;
              return Key::TextInput;
            }
            Key k = map_char((int)ch);
            if (k != Key::None) return k;
          }
          continue;
        }
        if (rec.EventType == MOUSE_EVENT) {
          MOUSE_EVENT_RECORD m = rec.Event.MouseEvent;
          if ((m.dwEventFlags & MOUSE_WHEELED) != 0) {
            short delta = (short)HIWORD(m.dwButtonState);
            if (delta > 0) return Key::ScrollUp;
            if (delta < 0) return Key::ScrollDown;
            continue;
          }
          if ((m.dwEventFlags & MOUSE_MOVED) == 0 &&
              (m.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED) != 0) {
            impl_->pending_click.x = m.dwMousePosition.X;
            impl_->pending_click.y = m.dwMousePosition.Y;
            impl_->click_valid = true;
            return Key::MouseClick;
          }
          continue;
        }
        continue;
      }
    }
    if (waited >= timeout_ms) return Key::None;
    Sleep(5);
    waited += 5;
  }
#else
  auto parse_buffer = [&]() -> Key {
    std::string& b = impl_->input_buf;
    for (;;) {
      if (b.empty()) return Key::None;
      unsigned char c = (unsigned char)b[0];
      if (c == 27) {
        if (b.size() < 2) return Key::None;
        if (b[1] != '[' && b[1] != 'O') {
          b.erase(0, 1);
          return Key::Cancel;
        }
        if (b.size() < 3) return Key::None;
        if (b[1] == '[' && b[2] == '<') {
          size_t end = b.find_first_of("Mm", 3);
          if (end == std::string::npos) {
            if (b.size() > 64) b.erase(0, 3);
            return Key::None;
          }
          std::string params = b.substr(3, end - 3);
          char term = b[end];
          b.erase(0, end + 1);
          int btn = 0, mx = 0, my = 0;
          if (sscanf(params.c_str(), "%d;%d;%d", &btn, &mx, &my) == 3) {
            if (term == 'M' && (btn & 64) != 0) {
              return (btn & 1) ? Key::ScrollDown : Key::ScrollUp;
            }
            if (term == 'M' && (btn & 3) == 0 && (btn & (32 | 128)) == 0) {
              impl_->pending_click.x = mx - 1;
              impl_->pending_click.y = my - 1;
              impl_->click_valid = true;
              return Key::MouseClick;
            }
          }
          continue;
        }
        unsigned char code = (unsigned char)b[2];
        b.erase(0, 3);
        if (code == 'A') return Key::SelectUp;
        if (code == 'B') return Key::SelectDown;
        if (code == 'C') return Key::SwitchTab;
        if (code == 'D' || code == 'Z') return Key::SwitchPrev;
        continue;
      }
      unsigned char ch = (unsigned char)b[0];
      b.erase(0, 1);
      if ((impl_->prompt_open || impl_->text_capture) && ch >= 0x20 && ch != 0x7F) {
        impl_->pending_char = (char)ch;
        impl_->char_valid = true;
        return Key::TextInput;
      }
      Key k = map_char(ch);
      if (k != Key::None) return k;
    }
  };
  for (;;) {
    Key k = parse_buffer();
    if (k != Key::None) return k;
    pollfd pfd{};
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    int r = poll(&pfd, 1, timeout_ms);
    if (r <= 0 || !(pfd.revents & POLLIN)) {
      if (r == 0 && impl_->input_buf == "\x1b") {
        impl_->input_buf.clear();
        return Key::Cancel;
      }
      return Key::None;
    }
    unsigned char buf[128];
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) return Key::None;
    impl_->input_buf.append(reinterpret_cast<const char*>(buf), (size_t)n);
  }
#endif
}

void Tui::set_view(const std::vector<TuiEntry>& entries) {
  impl_->entries.clear();
  impl_->entries.reserve(entries.size());
  for (const TuiEntry& e : entries) {
    TuiEntry c = e;
    c.label = sanitize_label(e.label);
    impl_->entries.push_back(c);
  }
  if (impl_->entries.empty()) {
    impl_->selected = 0;
    impl_->scroll_top = 0;
  } else if (impl_->selected >= impl_->entries.size()) {
    impl_->selected = impl_->entries.size() - 1;
    impl_->scroll_top = 0;
  }
}

void Tui::update_track_label(const std::string& path, const std::string& label) {
  std::string clean = sanitize_label(label);
  for (TuiEntry& e : impl_->entries) {
    if (!e.is_dir && e.path == path) {
      e.label = clean;
          return;
    }
  }
}

void Tui::update_entry_status(const std::string& path, double duration,
                              bool unreadable, bool is_video) {
  for (TuiEntry& e : impl_->entries) {
    if (!e.is_dir && e.path == path) {
      e.duration = duration;
      e.unreadable = unreadable;
      e.is_video = is_video;
    }
  }
  for (TuiEntry& e : impl_->find_results) {
    if (!e.is_dir && e.path == path) {
      e.duration = duration;
      e.unreadable = unreadable;
      e.is_video = is_video;
    }
  }
}

size_t Tui::selected() const { return impl_->selected; }

void Tui::set_selected(size_t index) {
  if (impl_->entries.empty()) {
    impl_->selected = 0;
    return;
  }
  if (index >= impl_->entries.size()) index = impl_->entries.size() - 1;
  impl_->selected = index;
}

void Tui::select_relative(int delta) {
  if (impl_->entries.empty()) return;
  long s = (long)impl_->selected + (long)delta;
  if (s < 0) s = 0;
  if (s >= (long)impl_->entries.size()) s = (long)impl_->entries.size() - 1;
  impl_->selected = (size_t)s;
}

void Tui::set_playing_path(const std::string& path) {
  impl_->playing_path = path;
  impl_->has_playing = true;
}

void Tui::clear_playing() {
  impl_->has_playing = false;
  impl_->playing_path.clear();
}

void Tui::set_error(const std::string& msg) {
  if (msg.empty()) {
    impl_->error.clear();
    impl_->notice.clear();
  } else {
    impl_->error = sanitize_label(msg);
    impl_->notice.clear();
  }
  impl_->force_redraw = true;
}

void Tui::set_notice(const std::string& msg) {
  impl_->notice = sanitize_label(msg);
  impl_->error.clear();
  impl_->force_redraw = true;
}

void Tui::set_active_tab(int tab) {
  impl_->active_tab = tab;
  impl_->force_redraw = true;
}

int Tui::active_tab() const { return impl_->active_tab; }

void Tui::set_tab_titles(const std::string& playlist_title,
                         const std::string& favorites_title) {
  impl_->tab_playlist_title = sanitize_label(playlist_title);
  impl_->tab_favorites_title = sanitize_label(favorites_title);
  if (impl_->tab_playlist_title.size() > 20) impl_->tab_playlist_title.resize(20);
  if (impl_->tab_favorites_title.size() > 20) impl_->tab_favorites_title.resize(20);
  if (impl_->tab_playlist_title.empty()) impl_->tab_playlist_title = "playlist";
  if (impl_->tab_favorites_title.empty()) impl_->tab_favorites_title = "favorites";
}

void Tui::set_color_enabled(bool enabled) {
  impl_->color = enabled;
  impl_->force_redraw = true;
}

void Tui::set_text_capture(bool enabled) { impl_->text_capture = enabled; }

void Tui::set_find_mode(bool active) {
  impl_->find_mode = active;
  if (active) impl_->find_scroll_top = 0;
  impl_->force_redraw = true;
}

void Tui::update_find(const std::string& query, const std::vector<TuiEntry>& results,
                      size_t selected) {
  impl_->find_query = query;
  impl_->find_results = results;
  impl_->find_selected = selected;
}

void Tui::toggle_help() {
  impl_->help_visible = !impl_->help_visible;
  impl_->force_redraw = true;
}

bool Tui::help_visible() const { return impl_->help_visible; }

void Tui::open_favorite_picker(const std::string& track_label,
                               const std::vector<std::string>& list_names) {
  impl_->picker_open = true;
  impl_->picker_track_label = sanitize_label(track_label);
  impl_->picker_lists = list_names;
  impl_->force_redraw = true;
}

void Tui::close_favorite_picker() {
  impl_->picker_open = false;
  impl_->force_redraw = true;
}

bool Tui::favorite_picker_open() const { return impl_->picker_open; }

void Tui::open_input_prompt(const std::string& title) {
  impl_->prompt_open = true;
  impl_->prompt_title = sanitize_label(title);
  impl_->prompt_text.clear();
  impl_->force_redraw = true;
}

void Tui::close_input_prompt() {
  impl_->prompt_open = false;
  impl_->force_redraw = true;
}

bool Tui::input_prompt_open() const { return impl_->prompt_open; }

const std::string& Tui::input_prompt_text() const { return impl_->prompt_text; }

void Tui::input_prompt_append(char c) {
  if (!impl_->prompt_open) return;
  if (impl_->prompt_text.size() >= 64) return;
  impl_->prompt_text.push_back(c);
  impl_->force_redraw = true;
}

void Tui::input_prompt_backspace() {
  if (!impl_->prompt_open || impl_->prompt_text.empty()) return;
  impl_->prompt_text.pop_back();
  impl_->force_redraw = true;
}

bool Tui::take_text_char(char& c) {
  if (!impl_->char_valid) return false;
  c = impl_->pending_char;
  impl_->char_valid = false;
  return true;
}

bool Tui::take_click(TuiClick& click) {
  if (!impl_->click_valid) return false;
  click = impl_->pending_click;
  impl_->click_valid = false;
  return true;
}

TuiHit Tui::hit_test(int x, int y) const {
  TuiHit hit;
  const Impl& im = *impl_;
  if (x < 0 || y < 0 || x >= im.layout_cols || y >= im.layout_rows) return hit;
  if (im.layout_progress_row > 0 && y < im.layout_progress_row) {
    hit.target = TuiTarget::Video;
    return hit;
  }
  if (!im.find_mode && im.tab_row >= 0 && y == im.tab_row) {
    if (x >= im.tab_playlist_x0 && x < im.tab_playlist_x0 + im.tab_playlist_w) {
      hit.target = TuiTarget::TabPlaylist;
      return hit;
    }
    if (x >= im.tab_favorites_x0 && x < im.tab_favorites_x0 + im.tab_favorites_w) {
      hit.target = TuiTarget::TabFavorites;
      return hit;
    }
    if (x >= im.tab_stats_x0 && x < im.tab_stats_x0 + im.tab_stats_w) {
      hit.target = TuiTarget::TabStats;
      return hit;
    }
    return hit;
  }
  if (y == im.layout_control_row) {
    if (x >= im.btn_prev_x0 && x < im.btn_prev_x0 + im.btn_prev_w) {
      hit.target = TuiTarget::Prev;
      return hit;
    }
    if (x >= im.btn_play_x0 && x < im.btn_play_x0 + im.btn_play_w) {
      hit.target = TuiTarget::PlayPause;
      return hit;
    }
    if (x >= im.btn_next_x0 && x < im.btn_next_x0 + im.btn_next_w) {
      hit.target = TuiTarget::Next;
      return hit;
    }
    if (im.vol_w > 0 && x >= im.vol_x0 && x < im.vol_x0 + im.vol_w) {
      hit.target = TuiTarget::Volume;
      double f = ((double)(x - im.vol_x0) + 0.5) / (double)im.vol_w;
      if (f < 0.0) f = 0.0;
      if (f > 1.0) f = 1.0;
      hit.fraction = f;
      return hit;
    }
    return hit;
  }
  if (y == im.layout_progress_row) {
    if (im.prog_w > 0) {
      hit.target = TuiTarget::Progress;
      double f = ((double)(x - im.prog_x0) + 0.5) / (double)im.prog_w;
      if (f < 0.0) f = 0.0;
      if (f > 1.0) f = 1.0;
      hit.fraction = f;
      return hit;
    }
    return hit;
  }
  if (!im.find_mode && y >= im.layout_list_start &&
      y < im.layout_list_start + im.layout_list_rows) {
    size_t slot = (size_t)(y - im.layout_list_start);
    size_t row = im.scroll_top + slot;
    if (row < im.entries.size()) {
      hit.target = TuiTarget::PlaylistRow;
      hit.row = row;
    }
    return hit;
  }
  if (!im.find_mode && y == im.layout_help_row) {
    hit.target = TuiTarget::Footer;
    return hit;
  }
  return hit;
}

int Tui::terminal_width() { return terminal_cols(); }

int Tui::terminal_height() { return terminal_rows(); }

void Tui::draw(const TuiStatus& status, const float* samples, size_t sample_count,
               int sample_rate, const VideoFrame* video, bool video_expected) {
  if (!impl_->interactive || !impl_->started) return;
  int cols = terminal_cols();
  int rows = terminal_rows();
  if (cols < 10) cols = 10;
  if (rows < 4) return;

  bool modal = impl_->help_visible || impl_->picker_open || impl_->prompt_open;
  if (modal && !impl_->force_redraw && cols == impl_->layout_cols &&
      rows == impl_->layout_rows) {
    return;
  }
  impl_->force_redraw = false;

  impl_->layout_cols = cols;
  impl_->layout_rows = rows;
  impl_->layout_control_row = -1;
  impl_->layout_progress_row = -1;
  impl_->layout_list_start = -1;
  impl_->layout_list_rows = 0;
  impl_->layout_help_row = -1;
  impl_->tab_row = -1;
  impl_->video_off_x = -1;
  impl_->video_off_y = -1;
  impl_->video_cell_cols = 0;
  impl_->video_cell_rows = 0;

  const bool color = impl_->color;
  std::string frame;
  frame.reserve((size_t)rows * ((size_t)cols + 24) + 64);
  frame += "\x1b[H";
  int line_no = 0;
  auto begin_line = [&]() {
    if (line_no > 0) frame += "\r\n";
    ++line_no;
  };
  auto end_line = [&]() { frame += "\x1b[K"; };

  if (rows < 6) {
    std::string line = status.has_track
                           ? (sanitize_label(status.now_playing) + " " +
                              format_time(status.position))
                           : std::string("xplay");
    if ((int)line.size() > cols) line.resize((size_t)cols);
    begin_line();
    frame += line;
    end_line();
    fwrite(frame.data(), 1, frame.size(), stdout);
    fflush(stdout);
    return;
  }

  int eq_rows = 0;
  int list_rows = 0;
  int avail = rows - 4;
  int min_playlist = std::min(8, std::max(3, rows / 5));
  min_playlist = std::min(min_playlist, std::max(1, avail - 3));
  int max_video = avail - min_playlist;
  if (max_video < 1) max_video = 1;
  if (video && video->width > 0 && video->height > 0) {
    double desired = (double)cols * (double)video->height /
                     ((double)video->width * 2.0);
    int vrows = (int)std::lround(desired);
    if (vrows < 3) vrows = 3;
    if (vrows > max_video) vrows = max_video;
    if (vrows < 1) vrows = 1;
    eq_rows = vrows;
    list_rows = avail - eq_rows;
    if (list_rows < 1) {
      list_rows = 1;
      eq_rows = std::max(1, avail - 1);
    }
    impl_->last_video_rows = eq_rows;
  } else if (video_expected && impl_->last_video_rows > 0) {
    eq_rows = impl_->last_video_rows;
    if (eq_rows > max_video) eq_rows = max_video;
    if (eq_rows < 1) eq_rows = 1;
    list_rows = avail - eq_rows;
    if (list_rows < 1) {
      list_rows = 1;
      eq_rows = std::max(1, avail - 1);
    }
  } else {
    eq_rows = std::min(kMaxEqRows, std::max(1, rows - 5));
    list_rows = rows - eq_rows - 4;
    if (list_rows < 1) {
      list_rows = 1;
      eq_rows = std::max(1, rows - 5);
    }
  }
  impl_->layout_progress_row = eq_rows;
  impl_->layout_control_row = eq_rows + 1;
  impl_->tab_row = eq_rows + 2;
  impl_->layout_list_start = eq_rows + 3;
  impl_->layout_list_rows = list_rows;
  impl_->layout_help_row = rows - 1;

  bool video_rendered = false;
  if (video && video->width > 0 && video->height > 0 &&
      video->y.size() >= (size_t)video->width * (size_t)video->height) {
    video_rendered = true;
    const double cell_aspect = 2.0;
    double video_aspect = (double)video->width / (double)video->height;
    double region_aspect = (double)cols / ((double)eq_rows * cell_aspect);
    int cell_cols = 1;
    int cell_rows = 1;
    if (region_aspect > video_aspect) {
      cell_rows = eq_rows;
      cell_cols = (int)lround((double)eq_rows * cell_aspect * video_aspect);
    } else {
      cell_cols = cols;
      cell_rows = (int)lround((double)cols / (cell_aspect * video_aspect));
    }
    if (cell_cols < 1) cell_cols = 1;
    if (cell_cols > cols) cell_cols = cols;
    if (cell_rows < 1) cell_rows = 1;
    if (cell_rows > eq_rows) cell_rows = eq_rows;
    int off_x = (cols - cell_cols) / 2;
    int off_y = (eq_rows - cell_rows) / 2;
    impl_->video_off_x = off_x;
    impl_->video_off_y = off_y;
    impl_->video_cell_cols = cell_cols;
    impl_->video_cell_rows = cell_rows;
    const std::string ramp = " .:-=+*#%@";
    int cw = video->chroma_width > 0 ? video->chroma_width : (video->width + 1) / 2;
    int ch = video->chroma_height > 0 ? video->chroma_height : (video->height + 1) / 2;
    bool have_chroma = video->u.size() >= (size_t)cw * (size_t)ch &&
                       video->v.size() >= (size_t)cw * (size_t)ch;
    for (int r = 0; r < eq_rows; ++r) {
      begin_line();
      int vy = r - off_y;
      bool in_row = vy >= 0 && vy < cell_rows;
      for (int x = 0; x < cols; ++x) {
        int vx = x - off_x;
        if (!in_row || vx < 0 || vx >= cell_cols) {
          frame.push_back(' ');
          continue;
        }
        int sx0 = (int)((int64_t)vx * video->width / cell_cols);
        int sx1 = (int)((int64_t)(vx + 1) * video->width / cell_cols);
        int sy0 = (int)((int64_t)vy * video->height / cell_rows);
        int sy1 = (int)((int64_t)(vy + 1) * video->height / cell_rows);
        if (sx1 <= sx0) sx1 = sx0 + 1;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sx1 > video->width) sx1 = video->width;
        if (sy1 > video->height) sy1 = video->height;
        int step_x = std::max(1, (sx1 - sx0) / 8);
        int step_y = std::max(1, (sy1 - sy0) / 8);
        int sum_y = 0, sum_u = 0, sum_v = 0, cnt = 0;
        for (int sy = sy0; sy < sy1; sy += step_y) {
          int cy = (int)((int64_t)sy * ch / video->height);
          if (cy >= ch) cy = ch - 1;
          for (int sx = sx0; sx < sx1; sx += step_x) {
            int cx = (int)((int64_t)sx * cw / video->width);
            if (cx >= cw) cx = cw - 1;
            sum_y += video->y[(size_t)sy * (size_t)video->width + (size_t)sx];
            if (have_chroma) {
              sum_u += video->u[(size_t)cy * (size_t)cw + (size_t)cx];
              sum_v += video->v[(size_t)cy * (size_t)cw + (size_t)cx];
            }
            ++cnt;
          }
        }
        int yv = cnt > 0 ? sum_y / cnt : 0;
        int uv = cnt > 0 ? sum_u / cnt : 128;
        int vv = cnt > 0 ? sum_v / cnt : 128;
        char ch_ascii = ramp[(size_t)((yv * ((int)ramp.size() - 1)) / 255)];
        if (color) {
          int cc = yv;
          int d = uv - 128;
          int e = vv - 128;
          int rr = cc + (91881 * e) / 65536;
          int gg = cc - (22554 * d + 46802 * e) / 65536;
          int bb = cc + (116130 * d) / 65536;
          if (rr < 0) rr = 0;
          if (rr > 255) rr = 255;
          if (gg < 0) gg = 0;
          if (gg > 255) gg = 255;
          if (bb < 0) bb = 0;
          if (bb > 255) bb = 255;
          int cr = (rr * 5 + 127) / 255;
          int cg = (gg * 5 + 127) / 255;
          int cb = (bb * 5 + 127) / 255;
          int idx = 16 + 36 * cr + 6 * cg + cb;
          char buf[24];
          snprintf(buf, sizeof(buf), "\x1b[38;5;%dm", idx);
          frame += buf;
        }
        frame.push_back(ch_ascii);
      }
      if (color) frame += "\x1b[0m";
      end_line();
    }
  }

  if (!video_rendered) {
  const size_t n = kFftSize;
  std::vector<float> re(n, 0.0f);
  std::vector<float> im(n, 0.0f);
  const bool silence = status.paused || !status.has_track || samples == nullptr ||
                       sample_count == 0 || sample_rate <= 0;
  if (!silence) {
    size_t take = std::min(sample_count, n);
    const float* src = samples + (sample_count - take);
    size_t offset = n - take;
    for (size_t i = 0; i < take; ++i) {
      float w = 0.5f - 0.5f * (float)cos(2.0 * kPi * (double)(offset + i) / (double)(n - 1));
      re[offset + i] = src[i] * w;
    }
    fft_radix2(re, im);
  }

  const size_t bins = n / 2;
  std::vector<float> mags(bins, 0.0f);
  if (!silence) {
    for (size_t b = 1; b < bins; ++b) {
      mags[b] = sqrtf(re[b] * re[b] + im[b] * im[b]);
    }
  }

  const int band_gap = cols >= 24 ? 1 : 0;
  const int band_cols = band_gap ? (cols + 1) / 2 : cols;
  if (impl_->levels.size() != (size_t)band_cols) {
    impl_->levels.assign((size_t)band_cols, 0.0f);
    impl_->peaks.assign((size_t)band_cols, 0.0f);
  }
  const double fmin = 30.0;
  double fmax = (double)sample_rate * 0.5;
  if (fmax > 16000.0) fmax = 16000.0;
  if (fmax < fmin * 2.0) fmax = fmin * 2.0;
  const double ratio = fmax / fmin;
  const float inv_log = 1.0f / log10f(1.0f + 80.0f);
  for (int c = 0; c < band_cols; ++c) {
    float target = 0.0f;
    if (!silence) {
      double f_lo = fmin * pow(ratio, (double)c / (double)band_cols);
      double f_hi = fmin * pow(ratio, (double)(c + 1) / (double)band_cols);
      int b_lo = (int)floor(f_lo * (double)n / (double)sample_rate);
      int b_hi = (int)ceil(f_hi * (double)n / (double)sample_rate);
      if (b_lo < 1) b_lo = 1;
      if (b_hi >= (int)bins) b_hi = (int)bins - 1;
      if (b_hi < b_lo) b_hi = b_lo;
      float mag = 0.0f;
      for (int b = b_lo; b <= b_hi; ++b) {
        if (mags[(size_t)b] > mag) mag = mags[(size_t)b];
      }
      float norm = 4.0f * mag / (float)n;
      float raw = log10f(1.0f + 80.0f * norm) * inv_log;
      if (raw < 0.0f) raw = 0.0f;
      if (raw > 1.0f) raw = 1.0f;
      target = powf(raw, 0.65f);
    }
    float level = impl_->levels[(size_t)c];
    if (target > level) level = target;
    else level = level * 0.86f + target * 0.14f;
    if (level < 0.002f) level = 0.0f;
    impl_->levels[(size_t)c] = level;
    float peak = impl_->peaks[(size_t)c];
    if (level > peak) peak = level;
    else peak = std::max(level, peak - 0.012f);
    impl_->peaks[(size_t)c] = peak;
  }

  std::vector<int> bar_h((size_t)band_cols, 0);
  std::vector<int> peak_h((size_t)band_cols, 0);
  for (int c = 0; c < band_cols; ++c) {
    int h = (int)lround((double)impl_->levels[(size_t)c] * (double)eq_rows);
    if (h < 0) h = 0;
    if (h > eq_rows) h = eq_rows;
    bar_h[(size_t)c] = h;
    int p = (int)lround((double)impl_->peaks[(size_t)c] * (double)eq_rows);
    if (p < 0) p = 0;
    if (p > eq_rows) p = eq_rows;
    peak_h[(size_t)c] = p;
  }

  for (int r = 0; r < eq_rows; ++r) {
    int y = eq_rows - 1 - r;
    double frac = eq_rows > 1 ? (double)y / (double)(eq_rows - 1) : 0.0;
    const char* color_seq = "";
    if (color) {
      if (frac < 0.5) color_seq = "\x1b[32m";
      else if (frac < 0.8) color_seq = "\x1b[33m";
      else color_seq = "\x1b[31m";
    }
    begin_line();
    frame += color_seq;
    for (int c = 0; c < band_cols; ++c) {
      int bh = bar_h[(size_t)c];
      int ph = peak_h[(size_t)c];
      char ch = ' ';
      if (y < bh) ch = '#';
      else if (ph > bh && y == ph - 1) ch = '*';
      frame.push_back(ch);
      if (band_gap && c + 1 < band_cols) frame.push_back(' ');
    }
    int written = band_cols + (band_gap ? band_cols - 1 : 0);
    if (written < cols) frame.append((size_t)(cols - written), ' ');
    if (color) frame += "\x1b[0m";
    end_line();
  }
  }

  {
    bool has = status.has_track;
    std::string elapsed = format_time(has ? status.position : 0.0);
    std::string total = has && status.duration > 0.0 ? format_time(status.duration)
                                                       : std::string("--:--");
    int fixed = (int)elapsed.size() + 2 + 2 + (int)total.size();
    int bar_w = cols - fixed;
    if (bar_w < 5) bar_w = 5;
    impl_->prog_x0 = (int)elapsed.size() + 2;
    impl_->prog_w = bar_w;
    double progress = 0.0;
    if (has && status.duration > 0.0) {
      progress = status.position / status.duration;
      if (progress < 0.0) progress = 0.0;
      if (progress > 1.0) progress = 1.0;
    }
    int f = has ? (int)lround(progress * (double)bar_w) : 0;
    if (f < 0) f = 0;
    if (f > bar_w) f = bar_w;
    std::string filled_part;
    std::string knob_part;
    std::string empty_part;
    if (has) {
      if (f > 0) {
        filled_part.assign((size_t)(f - 1), '#');
        knob_part = ">";
        empty_part.assign((size_t)(bar_w - f), '-');
      } else {
        knob_part = ">";
        empty_part.assign((size_t)(bar_w - 1), '-');
      }
    } else {
      empty_part.assign((size_t)bar_w, '-');
    }
    int plain_len = (int)elapsed.size() + 2 + (int)filled_part.size() +
                    (int)knob_part.size() + (int)empty_part.size() + 2 +
                    (int)total.size();
    auto padd = [&](const char* sty, const std::string& text) {
      if (color && sty) frame += sty;
      frame += text;
    };
    begin_line();
    if (color) frame += "\x1b[40m";
    padd("\x1b[40;1;32m", elapsed);
    padd("\x1b[40;36m", " [");
    if (!filled_part.empty()) padd("\x1b[40;1;32m", filled_part);
    if (!knob_part.empty()) padd("\x1b[40;1;33m", knob_part);
    if (!empty_part.empty()) padd("\x1b[40;90m", empty_part);
    padd("\x1b[40;36m", "] ");
    padd("\x1b[40;1;32m", total);
    if (plain_len < cols) {
      padd("\x1b[40;37m", std::string((size_t)(cols - plain_len), ' '));
    }
    if (color) frame += "\x1b[0m";
    end_line();
  }


  {
    std::string prev_btn = "[ Prev ]";
    std::string play_btn = !status.has_track ? "[ Play ]" : (status.paused ? "[ Play ]" : "[ Pause ]");
    std::string next_btn = "[ Next ]";
    std::string transport = prev_btn + " " + play_btn + " " + next_btn;
    int pct = (int)lround(status.volume * 100.0);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    const int bar_cells = 10;
    int filled = (int)lround((double)pct * (double)bar_cells / 100.0);
    if (filled < 0) filled = 0;
    if (filled > bar_cells) filled = bar_cells;
    std::string pct_str = std::to_string(pct) + "%";
    std::string vol_plain =
        "VOL [" + std::string((size_t)bar_cells, '#') + "] " + pct_str;
    std::string flags;
    if (status.paused) flags += " PAUSED";
    if (!status.repeat_text.empty()) flags += " " + status.repeat_text;
    std::string left_part = vol_plain + flags;
    int gap = 2;
    if ((int)(left_part.size() + gap + transport.size()) > cols && !flags.empty()) {
      flags.clear();
      left_part = vol_plain;
    }
    if ((int)(left_part.size() + gap + transport.size()) > cols) gap = 1;
    int total_len = (int)left_part.size() + gap + (int)transport.size();
    int left_pad = cols - total_len;
    if (left_pad < 0) left_pad = 0;
    impl_->btn_prev_x0 = left_pad + (int)left_part.size() + gap;
    impl_->btn_prev_w = (int)prev_btn.size();
    impl_->btn_play_x0 = impl_->btn_prev_x0 + impl_->btn_prev_w + 1;
    impl_->btn_play_w = (int)play_btn.size();
    impl_->btn_next_x0 = impl_->btn_play_x0 + impl_->btn_play_w + 1;
    impl_->btn_next_w = (int)next_btn.size();
    impl_->vol_x0 = left_pad + 5;
    impl_->vol_w = bar_cells;
    auto add = [&](const char* sty, const std::string& text) {
      if (color && sty) frame += sty;
      frame += text;
    };
    begin_line();
    if (color) frame += "\x1b[40m";
    if (left_pad > 0) add("\x1b[40;37m", std::string((size_t)left_pad, ' '));
    add("\x1b[40;36m", "VOL [");
    add("\x1b[40;1;32m", std::string((size_t)filled, '#'));
    add("\x1b[40;90m", std::string((size_t)(bar_cells - filled), '-'));
    add("\x1b[40;36m", "] " + pct_str);
    if (status.paused) add("\x1b[40;1;33m", " PAUSED");
    if (!status.repeat_text.empty()) add("\x1b[40;1;36m", " " + status.repeat_text);
    add("\x1b[40;37m", std::string((size_t)gap, ' '));
    add("\x1b[40;36m", prev_btn);
    add("\x1b[40;37m", " ");
    add(status.has_track ? (status.paused ? "\x1b[40;1;33m" : "\x1b[40;1;32m")
                         : "\x1b[40;37m",
        play_btn);
    add("\x1b[40;37m", " ");
    add("\x1b[40;36m", next_btn);
    if (color) frame += "\x1b[0m";
    end_line();
  }

  if (impl_->find_mode) {
    begin_line();
    if (color) frame += "\x1b[1;36m";
    frame += " Find: ";
    if (color) frame += "\x1b[0;97m";
    frame += impl_->find_query;
    frame += "_";
    if (color) frame += "\x1b[2;37m";
    std::string count = "  " + std::to_string(impl_->find_results.size()) + " results";
    if ((int)(impl_->find_query.size() + 8 + count.size()) < cols) frame += count;
    if (color) frame += "\x1b[0m";
    end_line();

    int find_rows = impl_->layout_list_rows;
    if (find_rows < 1) find_rows = 1;
    if (impl_->find_selected < impl_->find_scroll_top) {
      impl_->find_scroll_top = impl_->find_selected;
    }
    if (impl_->find_selected >= impl_->find_scroll_top + (size_t)find_rows) {
      impl_->find_scroll_top = impl_->find_selected - (size_t)find_rows + 1;
    }
    size_t max_top = impl_->find_results.size() > (size_t)find_rows
                         ? impl_->find_results.size() - (size_t)find_rows
                         : 0;
    if (impl_->find_scroll_top > max_top) impl_->find_scroll_top = max_top;
    for (int r = 0; r < find_rows; ++r) {
      size_t ridx = impl_->find_scroll_top + (size_t)r;
      std::string text;
      bool sel = ridx == impl_->find_selected;
      bool playing = false;
      bool unr = false;
      bool vid = false;
      if (ridx < impl_->find_results.size()) {
        const TuiEntry& e = impl_->find_results[ridx];
        playing = impl_->has_playing && e.path == impl_->playing_path;
        unr = e.unreadable;
        vid = e.is_video;
        std::string dur = format_duration_short(e.duration);
        char prefix_buf[96];
        snprintf(prefix_buf, sizeof(prefix_buf), "%8s %c ", dur.c_str(),
                 playing ? '>' : ' ');
        text = std::string(prefix_buf) + e.label;
        if ((int)text.size() > cols) text.resize((size_t)cols);
        if ((int)text.size() < cols) {
          text.append((size_t)(cols - (int)text.size()), ' ');
        }
      } else {
        text.assign((size_t)cols, ' ');
      }
      const char* style = nullptr;
      if (sel) {
        if (unr) style = "\x1b[7;31m";
        else if (playing) style = vid ? "\x1b[1;7;92m" : "\x1b[1;7;94m";
        else style = "\x1b[7m";
      } else if (unr) {
        style = "\x1b[31m";
      } else if (playing) {
        style = vid ? "\x1b[1;92m" : "\x1b[1;94m";
      } else {
        style = vid ? "\x1b[92m" : "\x1b[94m";
      }
      begin_line();
      if (color && style) frame += style;
      frame += text;
      if (color && style) frame += "\x1b[0m";
      end_line();
    }
  } else {
  {
    const std::string tab0 = "[ playlist ]";
    const std::string tab1 = "[ favorites ]";
    const std::string tab2 = "[ stats ]";
    impl_->tab_playlist_x0 = 0;
    impl_->tab_playlist_w = (int)tab0.size();
    impl_->tab_favorites_x0 = (int)tab0.size() + 1;
    impl_->tab_favorites_w = (int)tab1.size();
    impl_->tab_stats_x0 = impl_->tab_favorites_x0 + impl_->tab_favorites_w + 1;
    impl_->tab_stats_w = (int)tab2.size();
    begin_line();
    auto draw_tab = [&](int index, const std::string& text) {
      if (color) frame += index == impl_->active_tab ? "\x1b[1;7;36m" : "\x1b[2;37m";
      frame += text;
      if (color) frame += "\x1b[0m";
    };
    draw_tab(0, tab0);
    frame += " ";
    draw_tab(1, tab1);
    frame += " ";
    draw_tab(2, tab2);
    end_line();
  }

  size_t count = impl_->entries.size();
  if (count > 0) {
    if (impl_->selected < impl_->scroll_top) impl_->scroll_top = impl_->selected;
    if (impl_->selected >= impl_->scroll_top + (size_t)list_rows) {
      impl_->scroll_top = impl_->selected - (size_t)list_rows + 1;
    }
    size_t max_top = count > (size_t)list_rows ? count - (size_t)list_rows : 0;
    if (impl_->scroll_top > max_top) impl_->scroll_top = max_top;
  } else {
    impl_->scroll_top = 0;
  }
  for (int r = 0; r < list_rows; ++r) {
    size_t idx = impl_->scroll_top + (size_t)r;
    std::string text;
    bool is_selected = false;
    bool is_playing = false;
    bool is_dir = false;
    if (idx < count) {
      const TuiEntry& e = impl_->entries[idx];
      is_selected = (idx == impl_->selected);
      is_playing = impl_->has_playing && !e.is_dir && e.path == impl_->playing_path;
      is_dir = e.is_dir;
      std::string dur_str = e.is_dir ? std::string("[folder]")
                                     : format_duration_short(e.duration);
      std::string row_label = e.label;
      if (e.is_dir && e.label != "..") row_label += "/";
      if (e.unreadable) row_label += " [unreadable]";
      char prefix_buf[96];
      snprintf(prefix_buf, sizeof(prefix_buf), "%8s %c ", dur_str.c_str(),
               is_playing ? '>' : ' ');
      std::string prefix = prefix_buf;
      text = prefix + row_label;
      if ((int)text.size() > cols) text.resize((size_t)cols);
      if ((int)text.size() < cols) text.append((size_t)(cols - (int)text.size()), ' ');
    } else if (r == 0 && count == 0) {
      text = " (empty folder)";
      if ((int)text.size() > cols) text.resize((size_t)cols);
    } else {
      text.assign((size_t)cols, ' ');
    }
    bool is_unreadable = false;
    bool is_video_row = false;
    if (idx < count) {
      is_unreadable = impl_->entries[idx].unreadable;
      is_video_row = impl_->entries[idx].is_video;
    }
    const char* row_style = nullptr;
    if (is_selected) {
      if (is_unreadable) row_style = "\x1b[7;31m";
      else if (is_playing) row_style = is_video_row ? "\x1b[1;7;92m" : "\x1b[1;7;94m";
      else row_style = "\x1b[7m";
    } else if (is_unreadable) {
      row_style = "\x1b[31m";
    } else if (is_dir) {
      row_style = "\x1b[36m";
    } else if (is_playing) {
      row_style = is_video_row ? "\x1b[1;92m" : "\x1b[1;94m";
    } else {
      row_style = is_video_row ? "\x1b[92m" : "\x1b[94m";
    }
    begin_line();
    if (color && row_style) frame += row_style;
    frame += text;
    if (color && row_style) frame += "\x1b[0m";
    end_line();
  }

  }

  {
    std::string line;
    bool err = !impl_->error.empty();
    bool notice = !err && !impl_->notice.empty();
    bool find = impl_->find_mode;
    if (find) {
      line = "ESC: exit find   Enter/Space: play   Up/Down: select   Type: filter";
      if (err) line = "ERROR: " + impl_->error + "   " + line;
    } else if (err) {
      line = " ERROR: " + impl_->error;
    } else if (notice) {
      line = " " + impl_->notice;
    } else {
      line = "? for keys";
    }
    if ((int)line.size() > cols) line.resize((size_t)cols);
    begin_line();
    if (color) {
      frame += find ? (err ? "\x1b[31m" : "\x1b[36m")
                    : (err ? "\x1b[31m" : (notice ? "\x1b[32m" : "\x1b[2m"));
    }
    frame += line;
    if (color) frame += "\x1b[0m";
    end_line();
  }

  if (impl_->help_visible || impl_->picker_open || impl_->prompt_open) {
    std::vector<std::string> contents;
    if (impl_->prompt_open) {
      contents.push_back(impl_->prompt_title.empty() ? std::string("New favorite list")
                                                     : impl_->prompt_title);
      contents.push_back("");
      contents.push_back("Name: " + impl_->prompt_text + "_");
      contents.push_back("");
      contents.push_back("Enter: create   Esc: cancel");
    } else if (impl_->picker_open) {
      contents.push_back("Favorite: " + impl_->picker_track_label);
      contents.push_back("");
      if (impl_->picker_lists.empty()) {
        contents.push_back("No favorite lists yet.");
        contents.push_back("Switch to Favorites tab and press c to create one.");
      } else {
        for (size_t i = 0; i < impl_->picker_lists.size(); ++i) {
          contents.push_back("  " + std::to_string(i + 1) + ". " + impl_->picker_lists[i]);
        }
      }
      contents.push_back("");
      contents.push_back("Press 1-9 to add   Esc to cancel");
    } else {
      contents = {
          "Up/Down or k/j   move selection",
          "Enter            open folder, play/pause track",
          "Backspace or h   go up a folder",
          "Tab / Shift+Tab  switch tabs",
          "< / > or , / .   seek 5 seconds",
          "Space            pause / resume",
          "Left / Right     switch tabs",
          "+ / -            volume up / down",
          "n / p            next / previous track",
          "r                cycle repeat one / repeat all / random / off",
          "F                favorite selected/playing track",
          "c                create favorite list (Favorites tab)",
          "Ctrl+N           create folder (Playlist tab)",
          "Ctrl+F           find files",
          "?                toggle this help",
          "q                quit",
          "Mouse            click buttons, bars, tabs and rows",
          "                 click video area to pause/resume",
          "                 double-click a row to open/play",
          "Mouse wheel      scroll the playlist up/down"};
    }
    int max_inner = cols - 6;
    if (max_inner < 10) max_inner = 10;
    for (std::string& line : contents) {
      if ((int)line.size() > max_inner) line.resize((size_t)max_inner);
    }
    size_t inner = 0;
    for (const std::string& c : contents) inner = std::max(inner, c.size());
    int box_w = (int)inner + 4;
    int box_h = (int)contents.size() + 2;
    if (box_w <= cols && box_h <= rows) {
      int top = (rows - box_h) / 2 + 1;
      int left = (cols - box_w) / 2 + 1;
      std::string border = "+" + std::string(inner + 2, '-') + "+";
      auto put_line = [&](int row1, const std::string& text) {
        char buf[32];
        snprintf(buf, sizeof(buf), "\x1b[%d;%dH", row1, left);
        frame += buf;
        if (color) frame += "\x1b[40;97m";
        frame += text;
        if (color) frame += "\x1b[0m";
      };
      put_line(top, border);
      for (size_t i = 0; i < contents.size(); ++i) {
        std::string line = "| " + contents[i];
        line.append(inner - contents[i].size(), ' ');
        line += " |";
        put_line(top + 1 + (int)i, line);
      }
      put_line(top + box_h - 1, border);
    }
  }

  fwrite(frame.data(), 1, frame.size(), stdout);
  fflush(stdout);
}
