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
  MouseClick,
  Cancel,
  SwitchTab,
  SwitchPrev,
  Favorite,
  NewList,
  Digit1,
  Digit2,
  Digit3,
  Digit4,
  Digit5,
  Digit6,
  Digit7,
  Digit8,
  Digit9,
  TextInput,
  ScrollUp,
  ScrollDown,
  NewFolder,
  Find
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
  std::string repeat_text;
};

struct VideoFrame;

struct TuiEntry {
  std::string label;
  std::string path;
  bool is_dir = false;
  double duration = 0.0;
  bool unreadable = false;
  bool is_video = false;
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
  Footer,
  TabPlaylist,
  TabFavorites,
  TabStats,
  Video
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
  void update_entry_status(const std::string& path, double duration,
                           bool unreadable, bool is_video);
  size_t selected() const;
  void set_selected(size_t index);
  void select_relative(int delta);
  void set_playing_path(const std::string& path);
  void clear_playing();
  void set_error(const std::string& msg);
  void set_notice(const std::string& msg);

  void set_active_tab(int tab);
  int active_tab() const;
  void set_text_capture(bool enabled);
  void set_find_mode(bool active);
  void update_find(const std::string& query, const std::vector<TuiEntry>& results,
                   size_t selected);
  void set_tab_titles(const std::string& playlist_title,
                      const std::string& favorites_title);

  void toggle_help();
  bool help_visible() const;

  void open_favorite_picker(const std::string& track_label,
                            const std::vector<std::string>& list_names);
  void close_favorite_picker();
  bool favorite_picker_open() const;

  void open_input_prompt(const std::string& title);
  void close_input_prompt();
  bool input_prompt_open() const;
  const std::string& input_prompt_text() const;
  void input_prompt_append(char c);
  void input_prompt_backspace();
  bool take_text_char(char& c);

  bool take_click(TuiClick& click);
  TuiHit hit_test(int x, int y) const;

  void draw(const TuiStatus& status, const float* samples, size_t sample_count,
            int sample_rate, const VideoFrame* video = nullptr,
            bool video_expected = false);
  void set_color_enabled(bool enabled);

  static int terminal_width();
  static int terminal_height();

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

void tui_emergency_restore();
