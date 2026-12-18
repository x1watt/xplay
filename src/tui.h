#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

enum class Key {
  None,
  Quit,
  Pause,
  SeekForward,
  SeekBack,
  VolumeUp,
  VolumeDown,
  Next,
  Prev,
  SelectUp,
  SelectDown,
  PlaySelected,
  Back,
  RepeatToggle,
  HelpToggle,
  MouseClick
};

struct TuiStatus {
  bool has_track = false;
  size_t index = 0;
  size_t count = 0;
  std::string now_playing;
  double position = 0.0;
  double duration = 0.0;
  double volume = 1.0;
  bool paused = false;
  bool repeat = false;
};

struct TuiEntry {
  std::string label;
  std::string path;
  bool is_dir = false;
  double duration = 0.0;
};

struct TuiClick {
  int x = 0;
  int y = 0;
};

enum class TuiTarget {
  None,
  Prev,
  PlayPause,
  Next,
  Progress,
  Volume,
  PlaylistRow,
  Footer
};

struct TuiHit {
  TuiTarget target = TuiTarget::None;
  size_t row = 0;
  double fraction = 0.0;
};

class Tui {
 public:
  Tui();
  ~Tui();
  Tui(const Tui&) = delete;
  Tui& operator=(const Tui&) = delete;

  bool interactive() const;
  void begin();
  void end();
  Key poll_key(int timeout_ms);

  void set_view(const std::vector<TuiEntry>& entries);
  void update_track_label(const std::string& path, const std::string& label);
  size_t selected() const;
  void set_selected(size_t index);
  void select_relative(int delta);
  void set_playing_path(const std::string& path);
  void clear_playing();
  void set_error(const std::string& msg);

  void toggle_help();
  bool help_visible() const;
  bool take_click(TuiClick& click);
  TuiHit hit_test(int x, int y) const;

  void draw(const TuiStatus& status, const float* samples, size_t sample_count,
            int sample_rate);

  static int terminal_width();
  static int terminal_height();

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};
