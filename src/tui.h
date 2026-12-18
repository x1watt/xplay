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
  PlaySelected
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

  void set_playlist(const std::vector<std::string>& labels);
  void update_track_label(size_t index, const std::string& label);
  size_t selected() const;
  void set_selected(size_t index);
  void select_relative(int delta);
  void set_playing(size_t index);
  void clear_playing();
  void set_error(const std::string& msg);

  void draw(const TuiStatus& status, const float* samples, size_t sample_count,
            int sample_rate);

  static int terminal_width();
  static int terminal_height();

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};
