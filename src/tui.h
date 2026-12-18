#pragma once

#include <memory>
#include <string>

enum class Key {
  None,
  Quit,
  Pause,
  SeekForward,
  SeekBack,
  VolumeUp,
  VolumeDown,
  Next,
  Prev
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
  void show_status(const std::string& line);
  void clear_status();
  static int terminal_width();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
