#include "tui.h"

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
  long h = total / 3600;
  long m = (total % 3600) / 60;
  long s = total % 60;
  char buf[32];
  if (h > 0) {
    snprintf(buf, sizeof(buf), "%ld:%02ld:%02ld", h, m, s);
  } else {
    snprintf(buf, sizeof(buf), "%02ld:%02ld", m, s);
  }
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
    default:
      return Key::None;
  }
}

}  // namespace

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
  std::vector<float> levels;
  std::vector<float> peaks;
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
  if (GetConsoleMode(impl_->h_in, &impl_->orig_in_mode)) {
    DWORD mode = impl_->orig_in_mode;
    mode &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT);
    SetConsoleMode(impl_->h_in, mode);
  }
  if (GetConsoleMode(impl_->h_out, &impl_->orig_out_mode)) {
    DWORD mode = impl_->orig_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(impl_->h_out, mode);
  }
  DWORD out_mode = 0;
  if (GetConsoleMode(impl_->h_out, &out_mode)) {
    SetConsoleOutputCP(CP_UTF8);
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
  const char* enter = "\x1b[?1049h\x1b[?25l\x1b[0m\x1b[2J\x1b[H";
  fwrite(enter, 1, strlen(enter), stdout);
  fflush(stdout);
  impl_->started = true;
}

void Tui::end() {
  if (!impl_->started) return;
  const char* leave = "\x1b[0m\x1b[?25h\x1b[?1049l";
  fwrite(leave, 1, strlen(leave), stdout);
  fflush(stdout);
#if defined(_WIN32)
  if (impl_->h_in && impl_->orig_in_mode) SetConsoleMode(impl_->h_in, impl_->orig_in_mode);
  if (impl_->h_out && impl_->orig_out_mode) SetConsoleMode(impl_->h_out, impl_->orig_out_mode);
#else
  tcsetattr(STDIN_FILENO, TCSANOW, &impl_->orig);
#endif
  impl_->started = false;
}

Key Tui::poll_key(int timeout_ms) {
  if (!impl_->interactive) return Key::None;
#if defined(_WIN32)
  int waited = 0;
  while (waited < timeout_ms) {
    if (_kbhit()) {
      int c = _getch();
      if (c == 0 || c == 224) {
        int c2 = _getch();
        if (c2 == 72) return Key::SelectUp;
        if (c2 == 80) return Key::SelectDown;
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
  unsigned char buf[64];
  ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
  if (n <= 0) return Key::None;
  for (ssize_t i = 0; i < n; ++i) {
    unsigned char c = buf[i];
    if (c == 27) {
      if (i + 2 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
        unsigned char code = buf[i + 2];
        i += 2;
        if (code == 'A') return Key::SelectUp;
        if (code == 'B') return Key::SelectDown;
        if (code == 'C') return Key::SeekForward;
        if (code == 'D') return Key::SeekBack;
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

void Tui::set_error(const std::string& msg) { impl_->error = sanitize_label(msg); }

int Tui::terminal_width() { return terminal_cols(); }

int Tui::terminal_height() { return terminal_rows(); }

void Tui::draw(const TuiStatus& status, const float* samples, size_t sample_count,
               int sample_rate) {
  if (!impl_->interactive || !impl_->started) return;
  int cols = terminal_cols();
  int rows = terminal_rows();
  if (cols < 10) cols = 10;
  if (rows < 4) return;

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

  int eq_rows = std::min(kMaxEqRows, std::max(1, rows - 5));
  int list_rows = rows - eq_rows - 4;
  if (list_rows < 1) {
    list_rows = 1;
    eq_rows = std::max(1, rows - 5);
  }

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

  if (impl_->levels.size() != (size_t)cols) {
    impl_->levels.assign((size_t)cols, 0.0f);
    impl_->peaks.assign((size_t)cols, 0.0f);
  }
  const double fmin = 30.0;
  double fmax = (double)sample_rate * 0.5;
  if (fmax > 16000.0) fmax = 16000.0;
  if (fmax < fmin * 2.0) fmax = fmin * 2.0;
  const double ratio = fmax / fmin;
  const float inv_log = 1.0f / log10f(1.0f + 60.0f);
  for (int c = 0; c < cols; ++c) {
    float target = 0.0f;
    if (!silence) {
      double f_lo = fmin * pow(ratio, (double)c / (double)cols);
      double f_hi = fmin * pow(ratio, (double)(c + 1) / (double)cols);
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
      target = log10f(1.0f + 60.0f * norm) * inv_log;
      if (target < 0.0f) target = 0.0f;
      if (target > 1.0f) target = 1.0f;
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

  std::vector<int> bar_h((size_t)cols, 0);
  std::vector<int> peak_h((size_t)cols, 0);
  for (int c = 0; c < cols; ++c) {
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
    for (int c = 0; c < cols; ++c) {
      int bh = bar_h[(size_t)c];
      int ph = peak_h[(size_t)c];
      char ch = ' ';
      if (y < bh) ch = '#';
      else if (ph > bh && y == ph - 1) ch = '*';
      frame.push_back(ch);
    }
    if (color) frame += "\x1b[0m";
    end_line();
  }

  {
    std::string prev_btn = "[|<]";
    std::string play_btn = !status.has_track ? "[ ]" : (status.paused ? "[||]" : "[>]");
    std::string next_btn = "[>|]";
    std::string transport = prev_btn + " " + play_btn + " " + next_btn;
    std::string time_str =
        format_time(status.has_track ? status.position : 0.0) + "/" +
        (status.has_track && status.duration > 0.0 ? format_time(status.duration)
                                                    : std::string("--:--"));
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
    if (status.repeat) flags += " REPEAT";
    auto compute_title_w = [&]() {
      int fixed = (int)transport.size() + 2 + (int)time_str.size() + 1 +
                  (int)vol_plain.size() + (int)flags.size();
      return cols - fixed;
    };
    int title_w = compute_title_w();
    if (title_w < 2) {
      flags.clear();
      title_w = compute_title_w();
    }
    if (title_w < 0) title_w = 0;
    std::string title = status.has_track ? sanitize_label(status.now_playing)
                                         : std::string("xplay");
    if ((int)title.size() > title_w) title.resize((size_t)title_w);
    if ((int)title.size() < title_w) {
      title.append((size_t)(title_w - (int)title.size()), ' ');
    }
    auto add = [&](const char* sty, const std::string& text) {
      if (color && sty) frame += sty;
      frame += text;
    };
    begin_line();
    if (color) frame += "\x1b[40m";
    add("\x1b[40;36m", prev_btn);
    add("\x1b[40;37m", " ");
    add(status.has_track ? (status.paused ? "\x1b[40;1;33m" : "\x1b[40;1;32m")
                         : "\x1b[40;37m",
        play_btn);
    add("\x1b[40;37m", " ");
    add("\x1b[40;36m", next_btn);
    add("\x1b[40;97m", " " + title + " ");
    add("\x1b[40;1;32m", time_str);
    add("\x1b[40;37m", " ");
    add("\x1b[40;36m", "VOL [");
    add("\x1b[40;1;32m", std::string((size_t)filled, '#'));
    add("\x1b[40;90m", std::string((size_t)(bar_cells - filled), '-'));
    add("\x1b[40;36m", "] " + pct_str);
    if (status.paused) add("\x1b[40;1;33m", " PAUSED");
    if (status.repeat) add("\x1b[40;1;36m", " REPEAT");
    if (color) frame += "\x1b[0m";
    end_line();
  }

  {
    bool has = status.has_track;
    std::string elapsed = format_time(has ? status.position : 0.0);
    std::string total = has && status.duration > 0.0 ? format_time(status.duration)
                                                       : std::string("--:--");
    int fixed = 1 + (int)elapsed.size() + 2 + 2 + (int)total.size();
    int bar_w = cols - fixed;
    if (bar_w < 5) bar_w = 5;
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
    int plain_len = 1 + (int)elapsed.size() + 2 + (int)filled_part.size() +
                    (int)knob_part.size() + (int)empty_part.size() + 2 +
                    (int)total.size();
    auto padd = [&](const char* sty, const std::string& text) {
      if (color && sty) frame += sty;
      frame += text;
    };
    begin_line();
    if (color) frame += "\x1b[40m";
    padd("\x1b[40;1;32m", " " + elapsed);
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
    std::string sep((size_t)cols, '-');
    const char* title = " playlist ";
    if (cols > (int)strlen(title) + 4) {
      int pos = (cols - (int)strlen(title)) / 2;
      sep.replace((size_t)pos, strlen(title), title);
    }
    begin_line();
    if (color) frame += "\x1b[36m";
    frame += sep;
    if (color) frame += "\x1b[0m";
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
      std::string dur_str = e.is_dir ? std::string() : format_duration_short(e.duration);
      std::string row_label = e.label + (e.is_dir ? "/" : "");
      char prefix[96];
      snprintf(prefix, sizeof(prefix), "%6s %c%3zu ", dur_str.c_str(),
               is_playing ? '>' : ' ', idx + 1);
      text = std::string(prefix) + row_label;
      if ((int)text.size() > cols) text.resize((size_t)cols);
      if ((int)text.size() < cols) text.append((size_t)(cols - (int)text.size()), ' ');
    } else if (r == 0 && count == 0) {
      text = " (empty folder)";
      if ((int)text.size() > cols) text.resize((size_t)cols);
    } else {
      text.assign((size_t)cols, ' ');
    }
    begin_line();
    if (is_selected) {
      if (color) frame += "\x1b[7m";
      frame += text;
      if (color) frame += "\x1b[0m";
    } else if (is_playing) {
      if (color) frame += "\x1b[32m";
      frame += text;
      if (color) frame += "\x1b[0m";
    } else if (is_dir) {
      if (color) frame += "\x1b[36m";
      frame += text;
      if (color) frame += "\x1b[0m";
    } else {
      frame += text;
    }
    end_line();
  }

  {
    std::string line;
    bool err = !impl_->error.empty();
    if (err) {
      line = " ERROR: " + impl_->error;
    } else {
      line = "Up/Dn sel Ent open Bksp up Spc pause <> seek +/- vol n/p next r repeat q quit";
    }
    if ((int)line.size() > cols) line.resize((size_t)cols);
    begin_line();
    if (color) frame += err ? "\x1b[31m" : "\x1b[2m";
    frame += line;
    if (color) frame += "\x1b[0m";
    end_line();
  }

  fwrite(frame.data(), 1, frame.size(), stdout);
  fflush(stdout);
}
