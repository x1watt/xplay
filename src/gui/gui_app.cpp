#include "gui_app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "decoder.h"
#include "favorites.h"
#include "gui.h"
#include "player.h"
#include "playlist.h"
#include "probe.h"
#include "state.h"
#include "stats.h"
#include "util.h"
#include "video_frame.h"
#include "video_player.h"

namespace fs = std::filesystem;

namespace {

const GuiColor C_BG = gui_rgb(0, 0, 0);
const GuiColor C_PANEL = gui_rgb(28, 34, 48);
const GuiColor C_PANEL2 = gui_rgb(36, 44, 62);
const GuiColor C_TEXT = gui_rgb(205, 214, 226);
const GuiColor C_DIM = gui_rgb(120, 132, 150);
const GuiColor C_CYAN = gui_rgb(80, 210, 230);
const GuiColor C_GREEN = gui_rgb(100, 220, 120);
const GuiColor C_BLUE = gui_rgb(110, 160, 255);
const GuiColor C_RED = gui_rgb(240, 100, 100);
const GuiColor C_YELLOW = gui_rgb(240, 210, 100);
const GuiColor C_SEL = gui_rgb(60, 100, 150);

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

std::string format_duration(double seconds) {
  if (seconds <= 0.0) return "--:--";
  long total = (long)lround(seconds);
  if (total < 0) total = 0;
  long m = total / 60;
  long s = total % 60;
  char buf[32];
  if (m >= 100) snprintf(buf, sizeof(buf), "%ld:%02ld", m, s);
  else snprintf(buf, sizeof(buf), "%02ld:%02ld", m, s);
  return buf;
}

std::string truncate_cells(const std::string& text, int max_cells) {
  if (max_cells <= 0) return std::string();
  if ((int)text.size() <= max_cells) return text;
  return text.substr(0, (size_t)max_cells);
}

std::string canonical_key(const std::string& path) {
  std::error_code ec;
  fs::path p = fs::weakly_canonical(path, ec);
  if (ec || p.empty()) {
    ec.clear();
    p = fs::absolute(path, ec);
  }
  if (ec) return path;
  return p.lexically_normal().string();
}

bool extension_looks_video(const std::string& path) {
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string ext = lower_ascii(path.substr(dot + 1));
  return ext == "webm" || ext == "mkv" || ext == "mp4" || ext == "m4v" || ext == "mov";
}

bool is_within_folder(const std::string& track_key, const std::string& folder_key) {
  if (folder_key.empty() || track_key.size() <= folder_key.size()) return false;
  if (track_key.compare(0, folder_key.size(), folder_key) != 0) return false;
  char sep = track_key[folder_key.size()];
  return sep == '/' || sep == '\\';
}

size_t random_other_index(size_t count, size_t avoid) {
  if (count <= 1) return 0;
  static std::mt19937 rng{std::random_device{}()};
  std::uniform_int_distribution<size_t> dist(0, count - 2);
  size_t v = dist(rng);
  if (v >= avoid) ++v;
  return v;
}

struct View {
  std::vector<TuiEntry> entries;
  size_t selected = 0;
  std::string list_name;
  std::string title;
  std::string dir_path;
};

std::vector<TuiEntry> with_parent_entry(std::vector<TuiEntry> entries) {
  entries.insert(entries.begin(), TuiEntry{"..", "..", true, 0.0, false});
  return entries;
}

struct Rect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  bool valid() const { return w > 0 && h > 0; }
  bool hits(int px, int py) const {
    return valid() && px >= x && py >= y && px < x + w && py < y + h;
  }
};

class GuiApp {
 public:
  explicit GuiApp(const Options& opts) : opts_(opts) {}
  int run();

 private:
  void init_playlist();
  void init_views();
  bool start_track(size_t index, double seek_pos, bool startup_pause);
  void stop_track(bool save_position);
  void tick();
  void handle_event(const GuiEvent& ev);
  void handle_text(char c);
  void handle_key(Key k);
  bool activate_selected();
  bool activate_entry(const TuiEntry& e);
  size_t ensure_playlist_index(const std::string& path);
  void toggle_play();
  void next_track();
  void prev_track();
  void seek_relative(double delta);
  void count_play();
  void save_position(double pos);
  void reveal_current();
  void switch_tab(int tab);
  std::vector<View>& active_views();
  TuiEntry* selected_entry();
  void refresh_favorites_views();
  void refresh_stats_view();
  void refresh_find_results();
  void build_find_corpus();
  bool play_find_selected();
  void apply_probe_update(const std::string& key, const ProbeResult& res);

  std::vector<TuiEntry> make_entries(const std::vector<BrowserEntry>& src);
  std::vector<TuiEntry> build_root_entries();
  std::vector<TuiEntry> build_favorites_root_entries();
  std::vector<TuiEntry> build_favorites_list_entries(const std::string& name);
  std::vector<TuiEntry> build_stats_entries();

  void draw();
  void draw_video_area(const VideoFrame* vf, int eq_rows);
  void draw_equalizer(int eq_rows);
  void draw_progress(int row);
  void draw_control(int row);
  void draw_tabs(int row);
  void draw_list(int start_row, int list_rows, const std::vector<TuiEntry>& entries,
                 size_t selected, bool find_mode);
  void draw_find(int row, int list_rows);
  void draw_footer(const std::string& text, bool error);
  void draw_modal();
  void draw_box(int col, int row, int w_cells, int h_cells);
  void draw_text_cell(int col, int row, const std::string& text, GuiColor color,
                      bool bold_bg = false, GuiColor bg = C_PANEL);

  int cell_cols() const { return cols_; }
  int cell_rows() const { return rows_; }

  Options opts_;
  std::unique_ptr<GuiBackend> backend_;
  GuiFramebuffer fb_;
  int width_ = 1200;
  int height_ = 800;
  int scale_ = 2;
  int cell_w_ = 10;
  int cell_h_ = 20;
  int font_px_ = 18;
  int cols_ = 75;
  int rows_ = 50;
  bool dirty_ = true;

  std::vector<std::string> playlist_;
  std::unordered_map<std::string, size_t> path_index_;
  std::vector<std::string> folder_keys_;
  StateStore state_store_;
  FavoritesStore favorites_;
  PlayStatsStore stats_;
  AsyncProber prober_;
  std::unordered_map<std::string, double> duration_cache_;
  std::unordered_set<std::string> unreadable_cache_;
  std::unordered_set<std::string> video_cache_;

  std::vector<View> views_[3];
  int active_tab_ = 0;
  size_t current_idx_ = 0;
  std::unique_ptr<Player> player_;
  std::unique_ptr<VideoTrack> video_;
  std::string current_key_;
  std::string current_name_;
  bool startup_paused_active_ = false;
  bool play_counted_ = false;
  RepeatMode repeat_mode_ = RepeatMode::Off;
  double volume_ = 1.0;
  bool quit_ = false;

  bool find_open_ = false;
  std::string find_query_;
  std::vector<TuiEntry> find_corpus_;
  std::vector<TuiEntry> find_results_;
  size_t find_selected_ = 0;

  bool help_open_ = false;
  bool picker_open_ = false;
  bool prompt_open_ = false;
  std::string prompt_title_;
  std::string prompt_text_;
  int prompt_mode_ = 0;
  std::string fav_target_path_;
  std::string fav_target_label_;
  std::vector<std::string> picker_names_;

  std::string message_;
  std::string error_;

  Rect video_rect_;
  Rect progress_rect_;
  Rect vol_rect_;
  Rect prev_rect_;
  Rect play_rect_;
  Rect next_rect_;
  Rect tab_rects_[3];
  std::vector<std::pair<Rect, size_t>> row_rects_;
  std::vector<std::pair<Rect, size_t>> find_row_rects_;

  std::chrono::steady_clock::time_point last_save_{};
  std::chrono::steady_clock::time_point last_click_{};
  size_t last_click_row_ = static_cast<size_t>(-1);
  bool last_click_find_ = false;

  std::vector<float> viz_samples_;
  std::vector<float> eq_levels_;
};

std::vector<TuiEntry> GuiApp::make_entries(const std::vector<BrowserEntry>& src) {
  std::vector<TuiEntry> out;
  out.reserve(src.size());
  for (const BrowserEntry& e : src) {
    std::string key = canonical_key(e.path);
    if (e.is_dir) {
      out.push_back({e.label, key, true, 0.0, false, false});
      continue;
    }
    double dur = 0.0;
    bool unr = false;
    bool vid = extension_looks_video(e.path);
    auto dit = duration_cache_.find(key);
    if (dit != duration_cache_.end()) {
      dur = dit->second;
      vid = video_cache_.find(key) != video_cache_.end();
    } else {
      prober_.request(key);
    }
    unr = unreadable_cache_.find(key) != unreadable_cache_.end();
    out.push_back({e.label, key, false, dur, unr, vid});
  }
  return out;
}

std::vector<TuiEntry> GuiApp::build_root_entries() {
  std::vector<TuiEntry> out;
  for (const std::string& arg : opts_.inputs) {
    std::error_code ec;
    if (fs::is_directory(arg, ec) && !ec) {
      std::string name = fs::path(arg).filename().string();
      if (name.empty()) name = arg;
      out.push_back({name, canonical_key(arg), true, 0.0, false, false});
    } else {
      std::vector<std::string> files;
      std::string err;
      if (!expand_playlist_args({arg}, files, err)) continue;
      for (const std::string& f : files) {
        std::string key = canonical_key(f);
        double dur = 0.0;
        bool unr = unreadable_cache_.find(key) != unreadable_cache_.end();
        bool vid = video_cache_.find(key) != video_cache_.end();
        auto dit = duration_cache_.find(key);
        if (dit != duration_cache_.end()) dur = dit->second;
        else prober_.request(key);
        out.push_back({filename_title(f), key, false, dur, unr, vid});
      }
    }
  }
  return out;
}

std::vector<TuiEntry> GuiApp::build_favorites_root_entries() {
  std::vector<TuiEntry> out;
  for (const FavoriteList& l : favorites_.lists()) {
    out.push_back({l.name, l.name, true, 0.0, false, false});
  }
  return out;
}

std::vector<TuiEntry> GuiApp::build_favorites_list_entries(const std::string& name) {
  std::vector<TuiEntry> out;
  for (const FavoriteList& l : favorites_.lists()) {
    if (l.name != name) continue;
    for (const FavoriteItem& it : l.items) {
      std::string key = canonical_key(it.path);
      double dur = 0.0;
      bool unr = unreadable_cache_.find(key) != unreadable_cache_.end();
      bool vid = video_cache_.find(key) != video_cache_.end();
      auto dit = duration_cache_.find(key);
      if (dit != duration_cache_.end()) dur = dit->second;
      else prober_.request(key);
      std::string label = it.label.empty() ? filename_title(key) : it.label;
      out.push_back({label, key, false, dur, unr, vid});
    }
    break;
  }
  return out;
}

std::vector<TuiEntry> GuiApp::build_stats_entries() {
  std::vector<TuiEntry> out;
  for (const PlayStat& ps : stats_.sorted()) {
    std::string key = canonical_key(ps.path);
    double dur = 0.0;
    bool unr = unreadable_cache_.find(key) != unreadable_cache_.end();
    bool vid = video_cache_.find(key) != video_cache_.end();
    auto dit = duration_cache_.find(key);
    if (dit != duration_cache_.end()) dur = dit->second;
    else prober_.request(key);
    std::string label = ps.label.empty() ? filename_title(key) : ps.label;
    std::string fname = fs::path(key).filename().string();
    if (!fname.empty() && label.find(fname) == std::string::npos) {
      label += " (" + fname + ")";
    }
    out.push_back({std::to_string(ps.count) + "x " + label, key, false, dur, unr, vid});
  }
  return out;
}

void GuiApp::init_playlist() {
  std::string err;
  if (!expand_playlist_args(opts_.inputs, playlist_, err)) {
    error_ = err;
    return;
  }
  for (size_t i = 0; i < playlist_.size(); ++i) {
    path_index_[canonical_key(playlist_[i])] = i;
  }
  for (const std::string& arg : opts_.inputs) {
    std::error_code ec;
    if (fs::is_directory(arg, ec) && !ec) folder_keys_.push_back(canonical_key(arg));
  }
}

void GuiApp::init_views() {
  views_[0].push_back({build_root_entries(), 0, "", "playlist", ""});
  if (opts_.inputs.size() == 1) {
    std::error_code ec;
    if (fs::is_directory(opts_.inputs[0], ec) && !ec) {
      std::vector<BrowserEntry> sub;
      std::string lerr;
      if (list_directory_view(opts_.inputs[0], sub, lerr)) {
        std::vector<TuiEntry> entries = with_parent_entry(make_entries(sub));
        size_t sel = entries.size() > 1 ? 1 : 0;
        std::string title = fs::path(opts_.inputs[0]).filename().string();
        if (title.empty()) title = "playlist";
        views_[0].push_back({entries, sel, "", title, canonical_key(opts_.inputs[0])});
      }
    }
  }
  views_[1].push_back({build_favorites_root_entries(), 0, "", "favorites", ""});
  views_[2].push_back({build_stats_entries(), 0, "", "stats", ""});
}

std::vector<View>& GuiApp::active_views() { return views_[active_tab_]; }

TuiEntry* GuiApp::selected_entry() {
  auto& vs = active_views();
  if (vs.empty()) return nullptr;
  if (vs.back().selected >= vs.back().entries.size()) return nullptr;
  return &vs.back().entries[vs.back().selected];
}

void GuiApp::switch_tab(int tab) {
  tab = ((tab % 3) + 3) % 3;
  active_tab_ = tab;
  if (tab == 2) refresh_stats_view();
  dirty_ = true;
}

void GuiApp::refresh_favorites_views() {
  if (views_[1].empty()) views_[1].push_back({build_favorites_root_entries(), 0, "", "favorites", ""});
  views_[1][0].entries = build_favorites_root_entries();
  for (size_t i = 1; i < views_[1].size(); ++i) {
    views_[1][i].entries = with_parent_entry(build_favorites_list_entries(views_[1][i].list_name));
  }
  dirty_ = true;
}

void GuiApp::refresh_stats_view() {
  if (views_[2].empty()) views_[2].push_back({build_stats_entries(), 0, "", "stats", ""});
  views_[2][0].entries = build_stats_entries();
  if (views_[2][0].selected >= views_[2][0].entries.size()) {
    views_[2][0].selected = views_[2][0].entries.empty() ? 0 : views_[2][0].entries.size() - 1;
  }
  dirty_ = true;
}

void GuiApp::apply_probe_update(const std::string& key, const ProbeResult& res) {
  duration_cache_[key] = res.duration;
  if (res.unreadable) unreadable_cache_.insert(key);
  else unreadable_cache_.erase(key);
  if (res.has_video) video_cache_.insert(key);
  else video_cache_.erase(key);
  for (int t = 0; t < 3; ++t) {
    for (View& v : views_[t]) {
      for (TuiEntry& e : v.entries) {
        if (!e.is_dir && e.path == key) {
          e.duration = res.duration;
          e.unreadable = res.unreadable;
          e.is_video = res.has_video;
        }
      }
    }
  }
  for (TuiEntry& e : find_results_) {
    if (!e.is_dir && e.path == key) {
      e.duration = res.duration;
      e.unreadable = res.unreadable;
      e.is_video = res.has_video;
    }
  }
  if (find_open_ && !find_results_.empty()) refresh_find_results();
  dirty_ = true;
}

size_t GuiApp::ensure_playlist_index(const std::string& path) {
  std::string key = canonical_key(path);
  auto it = path_index_.find(key);
  if (it != path_index_.end()) return it->second;
  size_t new_idx = playlist_.size();
  playlist_.push_back(key);
  path_index_[key] = new_idx;
  prober_.request(key);
  return new_idx;
}

void GuiApp::save_position(double pos) {
  if (current_key_.empty()) return;
  std::string folder;
  for (const std::string& fk : folder_keys_) {
    if (is_within_folder(current_key_, fk) && fk.size() >= folder.size()) folder = fk;
  }
  if (!folder.empty()) state_store_.save(folder, current_key_, pos < 0 ? 0 : pos);
}

void GuiApp::stop_track(bool save) {
  if (save && player_) save_position(player_->position());
  if (video_) {
    video_->stop();
    video_.reset();
  }
  if (player_) {
    player_->stop();
    player_.reset();
  }
}

bool GuiApp::start_track(size_t index, double seek_pos, bool startup_pause) {
  if (index >= playlist_.size()) return false;
  if (player_) stop_track(true);
  const std::string& path = playlist_[index];
  std::string err;
  auto dec = open_decoder(path, err);
  if (!dec) {
    error_ = path + ": " + err;
    return false;
  }
  TrackMeta meta = dec->meta();
  std::string name = meta.title.empty() ? filename_title(path) : meta.title;
  if (!meta.artist.empty()) name = meta.artist + " - " + name;
  auto player = std::make_unique<Player>(std::move(dec), opts_.null_backend);
  if (!player->start(err)) {
    error_ = path + ": " + err;
    return false;
  }
  player_ = std::move(player);
  current_idx_ = index;
  current_key_ = canonical_key(path);
  current_name_ = name;
  player_->set_volume(volume_);
  if (seek_pos >= 0.0) player_->request_seek(seek_pos);
  apply_probe_update(current_key_, ProbeResult{meta.duration, false,
                                               video_cache_.find(current_key_) != video_cache_.end() ||
                                                   extension_looks_video(path)});
  std::string verr;
  video_ = VideoTrack::create(path, verr);
  if (video_) video_->start(player_.get());
  startup_paused_active_ = startup_pause;
  play_counted_ = false;
  if (startup_pause) {
    player_->set_paused(true);
    message_ = "Press space to play";
  } else {
    message_.clear();
    count_play();
  }
  last_save_ = std::chrono::steady_clock::now();
  dirty_ = true;
  return true;
}

void GuiApp::toggle_play() {
  if (!player_) return;
  if (startup_paused_active_) {
    startup_paused_active_ = false;
    message_.clear();
  }
  player_->toggle_pause();
  if (!player_->paused()) count_play();
  dirty_ = true;
}

void GuiApp::count_play() {
  if (play_counted_ || !player_ || player_->paused() || current_key_.empty()) return;
  play_counted_ = true;
  std::string label = current_name_;
  stats_.record_play(current_key_, label);
  refresh_stats_view();
}

void GuiApp::next_track() {
  if (playlist_.empty()) return;
  size_t n = 0;
  if (repeat_mode_ == RepeatMode::Random) {
    n = random_other_index(playlist_.size(), current_idx_);
  } else {
    n = current_idx_ + 1;
    if (n >= playlist_.size()) {
      if (opts_.loop || repeat_mode_ == RepeatMode::All) n = 0;
      else return;
    }
  }
  start_track(n, -1.0, false);
  reveal_current();
}

void GuiApp::prev_track() {
  if (playlist_.empty()) return;
  size_t n = current_idx_ > 0 ? current_idx_ - 1 : playlist_.size() - 1;
  start_track(n, -1.0, false);
  reveal_current();
}

void GuiApp::seek_relative(double delta) {
  if (!player_) return;
  double dur = player_->duration();
  double target = player_->position() + delta;
  if (target < 0) target = 0;
  if (dur > 0 && target > dur) target = dur;
  player_->request_seek(target);
}

void GuiApp::reveal_current() {
  if (current_key_.empty()) return;
  active_tab_ = 0;
  std::vector<View> new_stack;
  if (views_[0].empty()) return;
  new_stack.push_back(views_[0].front());
  for (size_t i = 0; i < new_stack[0].entries.size(); ++i) {
    if (new_stack[0].entries[i].path == current_key_) {
      new_stack[0].selected = i;
      views_[0] = std::move(new_stack);
      dirty_ = true;
      return;
    }
  }
  std::string folder_key;
  for (const std::string& fk : folder_keys_) {
    if (is_within_folder(current_key_, fk) && fk.size() >= folder_key.size()) folder_key = fk;
  }
  if (folder_key.empty()) return;
  size_t root_idx = static_cast<size_t>(-1);
  std::string folder_label = "playlist";
  for (size_t i = 0; i < new_stack[0].entries.size(); ++i) {
    if (new_stack[0].entries[i].is_dir && new_stack[0].entries[i].path == folder_key) {
      root_idx = i;
      folder_label = new_stack[0].entries[i].label;
      break;
    }
  }
  if (root_idx == static_cast<size_t>(-1)) return;
  new_stack[0].selected = root_idx;
  std::string rel = current_key_.substr(folder_key.size());
  while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(rel.begin());
  std::vector<std::string> comps;
  std::string cur;
  for (char c : rel) {
    if (c == '/' || c == '\\') {
      if (!cur.empty()) { comps.push_back(cur); cur.clear(); }
    } else cur.push_back(c);
  }
  if (!cur.empty()) comps.push_back(cur);
  if (comps.empty()) return;
  std::string dir = folder_key;
  std::vector<BrowserEntry> sub;
  std::string lerr;
  if (!list_directory_view(dir, sub, lerr)) return;
  std::vector<TuiEntry> entries = with_parent_entry(make_entries(sub));
  std::string target = comps.size() == 1 ? current_key_ : canonical_key((fs::path(dir) / comps[0]).string());
  size_t sel = static_cast<size_t>(-1);
  for (size_t i = 0; i < entries.size(); ++i) if (entries[i].path == target) { sel = i; break; }
  if (sel == static_cast<size_t>(-1)) return;
  new_stack.push_back({entries, sel, "", folder_label, dir});
  for (size_t ci = 0; ci + 1 < comps.size(); ++ci) {
    dir = (fs::path(dir) / comps[ci]).string();
    sub.clear();
    if (!list_directory_view(dir, sub, lerr)) return;
    entries = with_parent_entry(make_entries(sub));
    std::string tgt = (ci + 2 == comps.size()) ? current_key_ : canonical_key((fs::path(dir) / comps[ci + 1]).string());
    sel = static_cast<size_t>(-1);
    for (size_t i = 0; i < entries.size(); ++i) if (entries[i].path == tgt) { sel = i; break; }
    if (sel == static_cast<size_t>(-1)) return;
    new_stack.push_back({entries, sel, "", comps[ci], dir});
  }
  views_[0] = std::move(new_stack);
  dirty_ = true;
}

bool GuiApp::activate_entry(const TuiEntry& e) {
  if (e.is_dir && e.path == "..") {
    auto& vs = active_views();
    if (vs.size() > 1) {
      vs.pop_back();
      dirty_ = true;
    }
    return false;
  }
  if (e.is_dir) {
    if (active_tab_ == 1) {
      std::vector<TuiEntry> items = with_parent_entry(build_favorites_list_entries(e.path));
      size_t new_sel = items.size() > 1 ? 1 : 0;
      views_[1].push_back({items, new_sel, e.path, e.label, ""});
    } else if (active_tab_ == 0) {
      std::vector<BrowserEntry> sub;
      std::string lerr;
      if (!list_directory_view(e.path, sub, lerr)) {
        error_ = lerr;
        return false;
      }
      std::vector<TuiEntry> entries = with_parent_entry(make_entries(sub));
      size_t new_sel = entries.size() > 1 ? 1 : 0;
      views_[0].push_back({entries, new_sel, "", e.label, e.path});
    }
    dirty_ = true;
    return false;
  }
  std::string key = canonical_key(e.path);
  ProbeResult pr;
  if (!prober_.lookup(key, pr)) {
    prober_.request(key);
    message_ = "checking file...";
    return false;
  }
  if (pr.unreadable) {
    error_ = "unreadable: " + e.label;
    return false;
  }
  size_t target = ensure_playlist_index(e.path);
  if (target != current_idx_ || !player_) {
    start_track(target, -1.0, false);
    return true;
  }
  toggle_play();
  return false;
}

bool GuiApp::activate_selected() {
  TuiEntry* e = selected_entry();
  if (!e) return false;
  TuiEntry copy = *e;
  return activate_entry(copy);
}

void GuiApp::build_find_corpus() {
  find_corpus_.clear();
  std::unordered_set<std::string> seen;
  auto add = [&](const std::string& p) {
    std::string key = canonical_key(p);
    if (!seen.insert(key).second) return;
    if (unreadable_cache_.find(key) != unreadable_cache_.end()) return;
    double dur = 0.0;
    bool unr = false;
    bool vid = video_cache_.find(key) != video_cache_.end();
    auto dit = duration_cache_.find(key);
    if (dit != duration_cache_.end()) dur = dit->second;
    else prober_.request(key);
    unr = unreadable_cache_.find(key) != unreadable_cache_.end();
    std::string label = key;
    const char* home = getenv("HOME");
    if (home && *home && key.compare(0, strlen(home), home) == 0) label = "~" + key.substr(strlen(home));
    find_corpus_.push_back({label, key, false, dur, unr, vid});
  };
  for (const std::string& p : playlist_) add(p);
  for (const FavoriteList& l : favorites_.lists()) for (const FavoriteItem& it : l.items) add(it.path);
  for (const PlayStat& ps : stats_.entries()) add(ps.path);
}

void GuiApp::refresh_find_results() {
  std::string q = lower_ascii(find_query_);
  find_results_.clear();
  for (const TuiEntry& e : find_corpus_) {
    if (unreadable_cache_.find(e.path) != unreadable_cache_.end()) continue;
    if (!q.empty() && lower_ascii(e.label).find(q) == std::string::npos) continue;
    find_results_.push_back(e);
    if (find_results_.size() >= 1000) break;
  }
  if (find_results_.empty()) find_selected_ = 0;
  else if (find_selected_ >= find_results_.size()) find_selected_ = find_results_.size() - 1;
  dirty_ = true;
}

bool GuiApp::play_find_selected() {
  if (!find_open_ || find_results_.empty() || find_selected_ >= find_results_.size()) return false;
  TuiEntry e = find_results_[find_selected_];
  std::string key = canonical_key(e.path);
  ProbeResult pr;
  if (!prober_.lookup(key, pr)) {
    prober_.request(key);
    message_ = "checking file...";
    return false;
  }
  if (pr.unreadable) {
    error_ = "unreadable: " + e.label;
    return false;
  }
  size_t target = ensure_playlist_index(e.path);
  if (target != current_idx_ || !player_) {
    start_track(target, -1.0, false);
    return true;
  }
  toggle_play();
  return false;
}

void GuiApp::handle_text(char c) {
  if (prompt_open_) {
    if (prompt_text_.size() < 64) prompt_text_.push_back(c);
    dirty_ = true;
    return;
  }
  if (picker_open_) {
    if (c >= '1' && c <= '9') {
      size_t n = (size_t)(c - '1');
      picker_open_ = false;
      if (n < picker_names_.size()) {
        std::string ferr;
        if (!favorites_.add_item(n, fav_target_path_, fav_target_label_, ferr)) error_ = ferr;
        else { refresh_favorites_views(); message_ = "Added to '" + picker_names_[n] + "'"; }
      } else error_ = "no favorite list number " + std::string(1, c);
      dirty_ = true;
    }
    return;
  }
  if (help_open_) {
    if (c == '?') help_open_ = false;
    dirty_ = true;
    return;
  }
  if (find_open_) {
    if (c == ' ') {
      play_find_selected();
      return;
    }
    if (find_query_.size() < 128) {
      find_query_.push_back(c);
      find_selected_ = 0;
      refresh_find_results();
    }
    return;
  }
  switch (c) {
    case ' ':
      toggle_play();
      break;
    case 'q':
    case 'Q':
      quit_ = true;
      break;
    case 'n':
    case 'N':
      next_track();
      break;
    case 'p':
    case 'P':
      prev_track();
      break;
    case 'r':
    case 'R':
      repeat_mode_ = next_repeat_mode(repeat_mode_);
      dirty_ = true;
      break;
    case '+':
    case '=':
      volume_ = std::min(1.0, volume_ + 0.10);
      if (player_) player_->set_volume(volume_);
      dirty_ = true;
      break;
    case '-':
    case '_':
      volume_ = std::max(0.0, volume_ - 0.10);
      if (player_) player_->set_volume(volume_);
      dirty_ = true;
      break;
    case 'f':
    case 'F': {
      TuiEntry target;
      bool have = false;
      if (TuiEntry* e = selected_entry()) {
        if (!e->is_dir) { target = *e; have = true; }
      }
      if (!have && !current_key_.empty()) {
        target.label = current_name_;
        target.path = current_key_;
        have = true;
      }
      if (!have) { error_ = "select a music or play a track first"; break; }
      fav_target_path_ = target.path;
      fav_target_label_ = target.label;
      picker_names_.clear();
      for (const FavoriteList& l : favorites_.lists()) picker_names_.push_back(l.name);
      picker_open_ = true;
      dirty_ = true;
      break;
    }
    case 'c':
    case 'C':
      if (active_tab_ != 1) error_ = "switch to Favorites tab to create a list";
      else { prompt_open_ = true; prompt_mode_ = 1; prompt_title_ = "New favorite list"; prompt_text_.clear(); }
      dirty_ = true;
      break;
    case '?':
      help_open_ = !help_open_;
      dirty_ = true;
      break;
    case '<':
    case ',':
      seek_relative(-5.0);
      break;
    case '>':
    case '.':
      seek_relative(5.0);
      break;
    default:
      break;
  }
}

void GuiApp::handle_key(Key k) {
  if (prompt_open_) {
    if (k == Key::Back) {
      if (!prompt_text_.empty()) prompt_text_.pop_back();
    } else if (k == Key::PlaySelected) {
      std::string nm = trim_ascii(prompt_text_);
      int mode = prompt_mode_;
      prompt_mode_ = 0;
      prompt_open_ = false;
      if (mode == 1 && !nm.empty()) {
        std::string ferr;
        if (!favorites_.add_list(nm, ferr)) error_ = ferr;
        else { refresh_favorites_views(); message_ = "Created list '" + nm + "'"; }
      } else if (mode == 2 && !nm.empty()) {
        std::string dir = views_[0].empty() ? std::string() : views_[0].back().dir_path;
        if (dir.empty()) {
          error_ = "navigate into a folder first";
        } else {
          bool bad = nm == "." || nm == "..";
          for (char ch : nm) if (ch == '/' || ch == '\\' || (unsigned char)ch < 0x20) bad = true;
          std::error_code ec;
          if (bad) error_ = "invalid folder name";
          else if (!fs::create_directory(fs::path(dir) / nm, ec) || ec) error_ = "cannot create folder";
          else {
            message_ = "Created folder '" + nm + "'";
            views_[0].back().entries = with_parent_entry(make_entries([&]() {
              std::vector<BrowserEntry> sub;
              std::string lerr;
              list_directory_view(dir, sub, lerr);
              return sub;
            }()));
          }
        }
      }
    } else if (k == Key::Cancel) {
      prompt_mode_ = 0;
      prompt_open_ = false;
    }
    dirty_ = true;
    return;
  }
  if (picker_open_) {
    if (k == Key::Cancel) picker_open_ = false;
    dirty_ = true;
    return;
  }
  if (help_open_) {
    if (k == Key::Cancel || k == Key::HelpToggle) help_open_ = false;
    dirty_ = true;
    return;
  }
  if (find_open_) {
    if (k == Key::SelectUp) {
      if (find_selected_ > 0) --find_selected_;
    } else if (k == Key::SelectDown) {
      if (find_selected_ + 1 < find_results_.size()) ++find_selected_;
    } else if (k == Key::PlaySelected) {
      play_find_selected();
    } else if (k == Key::Back) {
      if (!find_query_.empty()) { find_query_.pop_back(); find_selected_ = 0; refresh_find_results(); }
    } else if (k == Key::Cancel) {
      find_open_ = false;
      reveal_current();
    }
    dirty_ = true;
    return;
  }
  switch (k) {
    case Key::SelectUp:
      if (auto& vs = active_views(); !vs.empty()) {
        if (vs.back().selected > 0) --vs.back().selected;
      }
      break;
    case Key::SelectDown:
      if (auto& vs = active_views(); !vs.empty()) {
        if (vs.back().selected + 1 < vs.back().entries.size()) ++vs.back().selected;
      }
      break;
    case Key::PlaySelected:
      activate_selected();
      break;
    case Key::Back:
      if (auto& vs = active_views(); vs.size() > 1) vs.pop_back();
      break;
    case Key::SwitchTab:
      switch_tab(active_tab_ + 1);
      break;
    case Key::SwitchPrev:
      switch_tab(active_tab_ - 1);
      break;
    case Key::NewFolder:
      if (active_tab_ != 0) error_ = "Ctrl+N creates folders on the Playlist tab";
      else if (views_[0].empty() || views_[0].back().dir_path.empty()) error_ = "navigate into a folder first";
      else { prompt_open_ = true; prompt_mode_ = 2; prompt_title_ = "New folder name"; prompt_text_.clear(); }
      break;
    case Key::Find:
      if (!find_open_) {
        find_open_ = true;
        find_query_.clear();
        find_selected_ = 0;
        build_find_corpus();
        refresh_find_results();
        error_.clear();
      }
      break;
    case Key::Cancel:
      if (find_open_) find_open_ = false;
      break;
    default:
      break;
  }
  dirty_ = true;
}

void GuiApp::handle_event(const GuiEvent& ev) {
  switch (ev.type) {
    case GuiEventType::Text:
      handle_text(ev.text);
      break;
    case GuiEventType::Key:
      handle_key(ev.key);
      break;
    case GuiEventType::MouseDown:
      if (help_open_ || prompt_open_ || picker_open_) {
        break;
      }
      if (prev_rect_.hits(ev.x, ev.y)) { prev_track(); break; }
      if (play_rect_.hits(ev.x, ev.y)) { toggle_play(); break; }
      if (next_rect_.hits(ev.x, ev.y)) { next_track(); break; }
      if (vol_rect_.hits(ev.x, ev.y)) {
        int idx = (ev.x - vol_rect_.x) * 10 / std::max(1, vol_rect_.w);
        volume_ = std::min(1.0, std::max(0.0, (idx + 0.5) / 10.0));
        if (player_) player_->set_volume(volume_);
        dirty_ = true;
        break;
      }
      if (progress_rect_.hits(ev.x, ev.y)) {
        if (player_ && player_->duration() > 0) {
          double f = (double)(ev.x - progress_rect_.x) / (double)std::max(1, progress_rect_.w);
          f = std::min(1.0, std::max(0.0, f));
          player_->request_seek(f * player_->duration());
        }
        break;
      }
      if (video_rect_.hits(ev.x, ev.y)) { toggle_play(); break; }
      if (!find_open_) {
        for (int t = 0; t < 3; ++t) {
          if (tab_rects_[t].hits(ev.x, ev.y)) { switch_tab(t); break; }
        }
      }
      if (find_open_) {
        for (auto& rr : find_row_rects_) {
          if (rr.first.hits(ev.x, ev.y)) {
            find_selected_ = rr.second;
            auto now = std::chrono::steady_clock::now();
            if (last_click_find_ && rr.second == last_click_row_ &&
                now - last_click_ < std::chrono::milliseconds(500)) {
              play_find_selected();
              last_click_row_ = static_cast<size_t>(-1);
            } else {
              last_click_row_ = rr.second;
              last_click_ = now;
              last_click_find_ = true;
            }
            dirty_ = true;
            break;
          }
        }
      } else {
        for (auto& rr : row_rects_) {
          if (rr.first.hits(ev.x, ev.y)) {
            active_views().back().selected = rr.second;
            auto now = std::chrono::steady_clock::now();
            if (!last_click_find_ && rr.second == last_click_row_ &&
                now - last_click_ < std::chrono::milliseconds(500)) {
              activate_selected();
              last_click_row_ = static_cast<size_t>(-1);
            } else {
              last_click_row_ = rr.second;
              last_click_ = now;
              last_click_find_ = false;
            }
            dirty_ = true;
            break;
          }
        }
      }
      break;
    case GuiEventType::MouseWheel: {
      int dir = ev.wheel;
      if (find_open_) {
        if (dir > 0 && find_selected_ > 0) --find_selected_;
        if (dir < 0 && find_selected_ + 1 < find_results_.size()) ++find_selected_;
      } else if (auto& vs = active_views(); !vs.empty()) {
        int delta = dir > 0 ? -3 : 3;
        long sel = (long)vs.back().selected + delta;
        if (sel < 0) sel = 0;
        if (sel >= (long)vs.back().entries.size()) sel = (long)vs.back().entries.size() - 1;
        vs.back().selected = (size_t)sel;
      }
      dirty_ = true;
      break;
    }
    case GuiEventType::Resize:
      width_ = ev.width;
      height_ = ev.height;
      dirty_ = true;
      break;
    case GuiEventType::Close:
      quit_ = true;
      break;
    default:
      break;
  }
}

void GuiApp::tick() {
  std::vector<std::pair<std::string, ProbeResult>> updates;
  prober_.poll(updates);
  for (auto& u : updates) apply_probe_update(u.first, u.second);
  if (!player_) return;
  if (player_->finished()) {
    save_position(0.0);
    stop_track(false);
    size_t next = current_idx_ + 1;
    if (repeat_mode_ == RepeatMode::One) {
      next = current_idx_;
    } else if (repeat_mode_ == RepeatMode::Random) {
      next = random_other_index(playlist_.size(), current_idx_);
    } else if (next >= playlist_.size()) {
      if (opts_.loop || repeat_mode_ == RepeatMode::All) next = 0;
      else { quit_ = true; return; }
    }
    start_track(next, -1.0, false);
    reveal_current();
    return;
  }
  auto now = std::chrono::steady_clock::now();
  if (now - last_save_ > std::chrono::seconds(1)) {
    last_save_ = now;
    save_position(player_->position());
  }
}

int GuiApp::run() {
  std::string backend_error;
  backend_ = create_gui_backend();
  if (!backend_) {
    fprintf(stderr, "xplay: no GUI backend available\n");
    return 1;
  }
  if (!backend_->init("xplay", width_, height_, backend_error)) {
    fprintf(stderr, "xplay: %s\n", backend_error.c_str());
    return 1;
  }
  backend_->get_size(width_, height_);
  fb_.resize(width_, height_);

  init_playlist();
  if (playlist_.empty()) {
    fprintf(stderr, "xplay: no audio files found\n");
    backend_->shutdown();
    return 1;
  }
  state_store_.load();
  favorites_.load();
  stats_.load();
  init_views();

  size_t start_idx = 0;
  double start_seek = opts_.start_seek > 0 ? opts_.start_seek : -1.0;
  for (const std::string& fk : folder_keys_) {
    ResumeInfo info;
    if (!state_store_.lookup(fk, info)) continue;
    auto it = path_index_.find(info.track);
    if (it != path_index_.end()) {
      start_idx = it->second;
      if (opts_.start_seek <= 0) start_seek = info.position;
      break;
    }
  }
  volume_ = opts_.volume;
  start_track(start_idx, start_seek, false);
  reveal_current();

  auto last_draw = std::chrono::steady_clock::time_point{};
  while (!quit_) {
    GuiEvent ev;
    while (backend_->poll(ev, 8)) {
      handle_event(ev);
      if (quit_) break;
    }
    if (quit_) break;
    tick();
    auto now = std::chrono::steady_clock::now();
    bool animating = player_ && !player_->paused();
    if (dirty_ || animating || now - last_draw > std::chrono::milliseconds(500)) {
      if (now - last_draw > std::chrono::milliseconds(33) || dirty_) {
        backend_->get_size(width_, height_);
        fb_.resize(width_, height_);
        draw();
        backend_->present(fb_);
        dirty_ = false;
        last_draw = now;
      }
    }
  }

  stop_track(true);
  backend_->shutdown();
  return 0;
}

void GuiApp::draw_text_cell(int col, int row, const std::string& text, GuiColor color,
                            bool bold_bg, GuiColor bg) {
  int px = col * cell_w_;
  int py = row * cell_h_;
  if (bold_bg) fb_.fill_rect(px, py, cols_ * cell_w_, cell_h_, bg);
  fb_.draw_text(px, py, text, color, font_px_);
}

void GuiApp::draw_box(int col, int row, int w_cells, int h_cells) {
  int x = col * cell_w_;
  int y = row * cell_h_;
  fb_.fill_rect(x, y, w_cells * cell_w_, h_cells * cell_h_, C_PANEL);
  GuiColor border = C_CYAN;
  fb_.fill_rect(x, y, w_cells * cell_w_, scale_, border);
  fb_.fill_rect(x, y + h_cells * cell_h_ - scale_, w_cells * cell_w_, scale_, border);
  fb_.fill_rect(x, y, scale_, h_cells * cell_h_, border);
  fb_.fill_rect(x + w_cells * cell_w_ - scale_, y, scale_, h_cells * cell_h_, border);
}

void GuiApp::draw_video_area(const VideoFrame* vf, int eq_rows) {
  int region_w = cols_ * cell_w_;
  int region_h = eq_rows * cell_h_;
  if (!vf || vf->width <= 0 || vf->height <= 0 || vf->y.empty()) {
    draw_equalizer(eq_rows);
    return;
  }
  int draw_w = region_w;
  int draw_h = (int)std::lround((double)region_w * vf->height / vf->width);
  if (draw_h > region_h) {
    draw_h = region_h;
    draw_w = (int)std::lround((double)region_h * vf->width / vf->height);
  }
  if (draw_w < 1) draw_w = 1;
  if (draw_h < 1) draw_h = 1;
  int off_x = (region_w - draw_w) / 2;
  int off_y = (region_h - draw_h) / 2;
  video_rect_ = Rect{off_x, off_y, draw_w, draw_h};
  int cw = vf->chroma_width > 0 ? vf->chroma_width : (vf->width + 1) / 2;
  int ch = vf->chroma_height > 0 ? vf->chroma_height : (vf->height + 1) / 2;
  bool have_uv = vf->u.size() >= (size_t)cw * ch && vf->v.size() >= (size_t)cw * ch;
  for (int y = 0; y < draw_h; ++y) {
    int sy = y * vf->height / draw_h;
    int cy = std::min(ch - 1, sy * ch / vf->height);
    uint32_t* row = fb_.pixels.data() + (size_t)(off_y + y) * (size_t)fb_.width + off_x;
    for (int x = 0; x < draw_w; ++x) {
      int sx = x * vf->width / draw_w;
      int cx = std::min(cw - 1, sx * cw / vf->width);
      int Y = vf->y[(size_t)sy * vf->width + sx];
      int U = have_uv ? vf->u[(size_t)cy * cw + cx] : 128;
      int V = have_uv ? vf->v[(size_t)cy * cw + cx] : 128;
      int d = U - 128, e = V - 128;
      int r = Y + (91881 * e) / 65536;
      int g = Y - (22554 * d + 46802 * e) / 65536;
      int bb = Y + (116130 * d) / 65536;
      r = std::min(255, std::max(0, r));
      g = std::min(255, std::max(0, g));
      bb = std::min(255, std::max(0, bb));
      row[x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bb;
    }
  }
}

void GuiApp::draw_equalizer(int eq_rows) {
  video_rect_ = Rect{};
  size_t got = 0;
  if (player_) {
    viz_samples_.resize(2048);
    got = player_->copy_recent_samples(viz_samples_.data(), viz_samples_.size());
  }
  int bands = std::max(8, std::min(48, cols_ / 2));
  if (eq_levels_.size() != (size_t)bands) eq_levels_.assign((size_t)bands, 0.0f);
  int row_px = eq_rows * cell_h_;
  for (int b = 0; b < bands; ++b) {
    float target = 0.0f;
    if (got > 0) {
      size_t lo = (size_t)b * got / (size_t)bands;
      size_t hi = (size_t)(b + 1) * got / (size_t)bands;
      if (hi <= lo) hi = lo + 1;
      double sum = 0.0;
      for (size_t i = lo; i < hi && i < got; ++i) sum += (double)viz_samples_[i] * viz_samples_[i];
      double rms = std::sqrt(sum / (double)std::max<size_t>(1, hi - lo));
      target = (float)std::min(1.0, std::sqrt(rms * 1.8));
    }
    float lvl = eq_levels_[(size_t)b];
    lvl = target > lvl ? target : lvl * 0.86f + target * 0.14f;
    eq_levels_[(size_t)b] = lvl;
    int h = (int)std::lround((double)lvl * (double)row_px);
    if (h < 0) h = 0;
    int x = b * 2 * cell_w_;
    if (b % 2) x += cell_w_;
    int bar_w = cell_w_;
    if (x + bar_w > cols_ * cell_w_) bar_w = cols_ * cell_w_ - x;
    if (bar_w <= 0) continue;
    for (int yy = 0; yy < h; ++yy) {
      int py = row_px - 1 - yy;
      double frac = (double)yy / (double)std::max(1, row_px);
      GuiColor c = frac < 0.5 ? C_GREEN : (frac < 0.8 ? C_YELLOW : C_RED);
      fb_.fill_rect(x, py, bar_w, 1, c);
    }
  }
}

void GuiApp::draw_progress(int row) {
  int py = row * cell_h_;
  int dur = player_ ? (int)std::lround(player_->duration()) : 0;
  int pos = player_ ? (int)std::lround(player_->position()) : 0;
  std::string left = format_time(pos) + "/" + (dur > 0 ? format_time(dur) : "--:--");
  draw_text_cell(0, row, left, C_GREEN);
  int label_w = (int)left.size() * cell_w_;
  int bar_x = label_w + 2 * cell_w_;
  int bar_w = cols_ * cell_w_ - bar_x;
  if (bar_w < 4) bar_w = 4;
  progress_rect_ = Rect{bar_x, py, bar_w, cell_h_};
  fb_.fill_rect(bar_x, py + cell_h_ / 2 - scale_, bar_w, 2 * scale_, C_PANEL2);
  double f = 0.0;
  if (player_ && player_->duration() > 0) f = player_->position() / player_->duration();
  f = std::min(1.0, std::max(0.0, f));
  int fill_w = (int)std::lround(f * (double)bar_w);
  fb_.fill_rect(bar_x, py + cell_h_ / 2 - scale_, fill_w, 2 * scale_, C_GREEN);
  if (fill_w > 3) fb_.fill_rect(bar_x + fill_w - 2 * scale_, py + cell_h_ / 2 - 2 * scale_, 2 * scale_, 4 * scale_, C_YELLOW);
}

void GuiApp::draw_control(int row) {
  int py = row * cell_h_;
  int pct = (int)std::lround(volume_ * 100.0);
  std::string vol = "VOL [" + std::string((size_t)(pct / 10), '#') +
                    std::string((size_t)(10 - pct / 10), '-') + "] " +
                    std::to_string(pct) + "%";
  std::string rep = repeat_mode_label(repeat_mode_);
  if (!rep.empty()) vol += "  " + rep;
  draw_text_cell(0, row, vol, C_CYAN);
  int bar_start = 5; // "VOL ["
  vol_rect_ = Rect{bar_start * cell_w_, py, 10 * cell_w_, cell_h_};

  std::string prev = "[ Prev ]";
  std::string play = (!player_ || player_->paused()) ? "[ Play ]" : "[ Pause ]";
  std::string next = "[ Next ]";
  int total_cells = cols_;
  int next_w = (int)next.size();
  int play_w = (int)play.size();
  int prev_w = (int)prev.size();
  int next_col = total_cells - next_w;
  int play_col = next_col - 1 - play_w;
  int prev_col = play_col - 1 - prev_w;
  if (prev_col < (int)vol.size() + 2) prev_col = (int)vol.size() + 2;
  draw_text_cell(prev_col, row, prev, C_CYAN);
  draw_text_cell(play_col, row, play, player_ && !player_->paused() ? C_GREEN : C_YELLOW);
  draw_text_cell(next_col, row, next, C_CYAN);
  prev_rect_ = Rect{prev_col * cell_w_, py, prev_w * cell_w_, cell_h_};
  play_rect_ = Rect{play_col * cell_w_, py, play_w * cell_w_, cell_h_};
  next_rect_ = Rect{next_col * cell_w_, py, next_w * cell_w_, cell_h_};
}

void GuiApp::draw_tabs(int row) {
  const char* labels[3] = {"[ playlist ]", "[ favorites ]", "[ stats ]"};
  int col = 0;
  for (int i = 0; i < 3; ++i) {
    std::string label = labels[i];
    bool active = i == active_tab_;
    if (active) {
      fb_.fill_rect(col * cell_w_, row * cell_h_, (int)label.size() * cell_w_, cell_h_, C_CYAN);
      draw_text_cell(col, row, label, C_BG);
    } else {
      draw_text_cell(col, row, label, C_DIM);
    }
    tab_rects_[i] = Rect{col * cell_w_, row * cell_h_, (int)label.size() * cell_w_, cell_h_};
    col += (int)label.size() + 1;
  }
}

void GuiApp::draw_list(int start_row, int list_rows, const std::vector<TuiEntry>& entries,
                       size_t selected, bool find_mode) {
  row_rects_.clear();
  if (find_mode) find_row_rects_.clear();
  if (entries.empty()) {
    draw_text_cell(1, start_row, find_mode ? "(no matches)" : "(empty folder)", C_DIM);
    return;
  }
  size_t top = 0;
  if (selected >= (size_t)list_rows) top = selected - (size_t)list_rows + 1;
  size_t max_top = entries.size() > (size_t)list_rows ? entries.size() - (size_t)list_rows : 0;
  if (top > max_top) top = max_top;
  for (int r = 0; r < list_rows; ++r) {
    size_t idx = top + (size_t)r;
    if (idx >= entries.size()) break;
    const TuiEntry& e = entries[idx];
    bool sel = idx == selected;
    bool playing = !current_key_.empty() && e.path == current_key_;
    std::string dur = e.is_dir ? "[folder]" : format_duration(e.duration);
    std::string label = e.label;
    if (e.is_dir && e.label != "..") label += "/";
    if (e.unreadable) label += " [unreadable]";
    char prefix[96];
    snprintf(prefix, sizeof(prefix), "%8s %c ", dur.c_str(), playing ? '>' : ' ');
    std::string text = std::string(prefix) + label;
    GuiColor fg = C_TEXT;
    if (e.unreadable) fg = C_RED;
    else if (e.is_dir) fg = C_CYAN;
    else if (playing) fg = e.is_video ? C_GREEN : C_BLUE;
    else fg = e.is_video ? C_GREEN : C_BLUE;
    int py = (start_row + r) * cell_h_;
    if (sel) fb_.fill_rect(0, py, cols_ * cell_w_, cell_h_, C_SEL);
    draw_text_cell(0, start_row + r, truncate_cells(text, cols_), fg);
    Rect rr{0, py, cols_ * cell_w_, cell_h_};
    if (find_mode) find_row_rects_.push_back({rr, idx});
    else row_rects_.push_back({rr, idx});
  }
}

void GuiApp::draw_find(int row, int list_rows) {
  std::string line = " Find: " + find_query_ + "_";
  draw_text_cell(0, row, truncate_cells(line, cols_), C_CYAN);
  std::string count = std::to_string(find_results_.size()) + " results";
  int col = cols_ - (int)count.size();
  if (col > (int)line.size() + 2) draw_text_cell(col, row, count, C_DIM);
  draw_list(row + 1, list_rows, find_results_, find_selected_, true);
}

void GuiApp::draw_footer(const std::string& text, bool error) {
  int row = rows_ - 1;
  fb_.fill_rect(0, row * cell_h_, cols_ * cell_w_, cell_h_, C_PANEL);
  draw_text_cell(0, row, truncate_cells(text, cols_), error ? C_RED : C_DIM);
}

void GuiApp::draw_modal() {
  if (!help_open_ && !picker_open_ && !prompt_open_) return;
  std::vector<std::string> lines;
  if (prompt_open_) {
    lines.push_back(prompt_title_);
    lines.push_back("");
    lines.push_back("Name: " + prompt_text_ + "_");
    lines.push_back("");
    lines.push_back("Enter: save   Esc: cancel");
  } else if (picker_open_) {
    lines.push_back("Favorite: " + fav_target_label_);
    lines.push_back("");
    if (picker_names_.empty()) {
      lines.push_back("No favorite lists. Press c on Favorites to create one.");
    } else {
      for (size_t i = 0; i < picker_names_.size(); ++i) {
        lines.push_back("  " + std::to_string(i + 1) + ". " + picker_names_[i]);
      }
    }
    lines.push_back("");
    lines.push_back("Press 1-9 to add   Esc: cancel");
  } else {
    lines = {
        "Up/Down or j/k   move selection",
        "Enter            open folder / play or pause track",
        "Backspace or h   go up a folder",
        "Tab / Left/Right switch tabs",
        "Space            pause / resume",
        "< / > or , / .   seek 5 seconds",
        "+ / -            volume up / down",
        "n / p            next / previous track",
        "r                cycle repeat/one all/random/off",
        "F                favorite selected/playing track",
        "c                create favorite list (Favorites tab)",
        "Ctrl+N           create folder (Playlist tab)",
        "Ctrl+F           find files",
        "?                toggle this help",
        "q                quit"};
  }
  int max_w = 0;
  for (const auto& l : lines) max_w = std::max(max_w, (int)l.size());
  int box_w = std::min(cols_ - 2, max_w + 4);
  int box_h = std::min(rows_ - 2, (int)lines.size() + 4);
  int col = (cols_ - box_w) / 2;
  int row = (rows_ - box_h) / 2;
  draw_box(col, row, box_w, box_h);
  for (size_t i = 0; i < lines.size() && (int)i + 2 < box_h; ++i) {
    draw_text_cell(col + 2, row + 2 + (int)i, truncate_cells(lines[i], box_w - 4), C_TEXT);
  }
}

void GuiApp::draw() {
  scale_ = width_ >= 900 ? 2 : 1;
  font_px_ = width_ >= 900 ? 18 : 14;
  cell_w_ = gui_font_advance(font_px_);
  cell_h_ = gui_font_height(font_px_);
  if (cell_w_ < 1) cell_w_ = 8;
  if (cell_h_ < 1) cell_h_ = 16;
  cols_ = std::max(20, width_ / cell_w_);
  rows_ = std::max(10, height_ / cell_h_);
  fb_.clear(C_BG);

  VideoFramePtr vfp = video_ ? video_->current_frame() : nullptr;
  const VideoFrame* vf = vfp.get();

  int eq_rows = 0;
  int list_rows = 0;
  int avail = rows_ - 4;
  if (vf && vf->width > 0 && vf->height > 0) {
    int min_playlist = std::min(8, std::max(3, rows_ / 5));
    min_playlist = std::min(min_playlist, std::max(1, avail - 3));
    int max_video = avail - min_playlist;
    int desired = (int)std::lround((double)cols_ * vf->height / vf->width);
    int vrows = std::min(std::max(desired, 3), max_video);
    if (vrows < 1) vrows = 1;
    eq_rows = vrows;
    list_rows = avail - eq_rows;
    if (list_rows < 1) {
      list_rows = 1;
      eq_rows = std::max(1, avail - 1);
    }
  } else {
    eq_rows = std::min(5, std::max(1, avail - 1));
    list_rows = avail - eq_rows;
    if (list_rows < 1) {
      list_rows = 1;
      eq_rows = std::max(1, avail - 1);
    }
  }
  int progress_row = eq_rows;
  int control_row = eq_rows + 1;
  int tab_row = eq_rows + 2;
  int list_start = eq_rows + 3;

  if (vf) draw_video_area(vf, eq_rows);
  else draw_equalizer(eq_rows);
  draw_progress(progress_row);
  draw_control(control_row);

  if (find_open_) {
    draw_find(tab_row, list_rows);
  } else {
    draw_tabs(tab_row);
    auto& vs = active_views();
    if (!vs.empty()) {
      draw_list(list_start, list_rows, vs.back().entries, vs.back().selected, false);
    }
  }

  std::string footer;
  bool ferr = !error_.empty();
  if (find_open_) footer = "ESC: exit find   Enter/Space: play   Up/Down: select   Type: filter";
  else if (ferr) footer = "ERROR: " + error_;
  else if (!message_.empty()) footer = message_;
  else footer = "? for keys";
  draw_footer(footer, ferr);
  if (!error_.empty()) draw_footer("ERROR: " + error_, true);

  draw_modal();

  if (opts_.no_color) {
    // Color is already limited by the fixed palette; --no-color keeps the
    // layout readable by drawing text in neutral tones.
    for (uint32_t& px : fb_.pixels) {
      uint8_t r = (px >> 16) & 0xFF, g = (px >> 8) & 0xFF, b = px & 0xFF;
      uint8_t lum = (uint8_t)((r * 30 + g * 59 + b * 11) / 100);
      px = 0xFF000000u | ((uint32_t)lum << 16) | ((uint32_t)lum << 8) | lum;
    }
  }
}

}  // namespace

int run_gui(const Options& opts) {
  GuiApp app(opts);
  return app.run();
}
