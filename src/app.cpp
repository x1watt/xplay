#include "app.h"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "decoder.h"
#include "favorites.h"
#include "player.h"
#include "playlist.h"
#include "probe.h"
#include "state.h"
#include "stats.h"
#include "tui.h"
#include "util.h"
#include "gui/gui_app.h"
#include "video_player.h"

namespace {

namespace fs = std::filesystem;

volatile std::sig_atomic_t g_interrupt = 0;

#if !defined(_WIN32)
int g_signal_pipe[2] = {-1, -1};
#endif

void handle_signal(int) {
  g_interrupt = 1;
#if !defined(_WIN32)
  if (g_signal_pipe[1] >= 0) {
    char b = 1;
    ssize_t r = write(g_signal_pipe[1], &b, 1);
    (void)r;
  }
#endif
}

void handle_fatal_signal(int sig) {
  tui_emergency_restore();
  _exit(128 + sig);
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

void fill_entry_probe(const std::string& key, AsyncProber& prober,
                      const std::unordered_map<std::string, double>& durations,
                      const std::unordered_set<std::string>& unreadable,
                      const std::unordered_set<std::string>& videos,
                      double& out_duration, bool& out_unreadable, bool& out_video,
                      bool fallback_video_hint) {
  out_unreadable = unreadable.find(key) != unreadable.end();
  auto it = durations.find(key);
  if (it != durations.end()) {
    out_duration = it->second;
    out_video = videos.find(key) != videos.end();
    return;
  }
  out_duration = 0.0;
  out_video = fallback_video_hint;
  prober.request(key);
}

std::vector<TuiEntry> make_tui_entries(
    const std::vector<BrowserEntry>& src, AsyncProber& prober,
    const std::unordered_map<std::string, double>& durations,
    const std::unordered_set<std::string>& unreadable,
    const std::unordered_set<std::string>& videos) {
  std::vector<TuiEntry> out;
  out.reserve(src.size());
  for (const BrowserEntry& e : src) {
    std::string key = canonical_key(e.path);
    double dur = 0.0;
    bool unr = false;
    bool vid = false;
    if (!e.is_dir) {
      fill_entry_probe(key, prober, durations, unreadable, videos, dur, unr, vid,
                       extension_looks_video(e.path));
    }
    out.push_back({e.label, key, e.is_dir, dur, unr, vid});
  }
  return out;
}

bool build_root_entries(const std::vector<std::string>& inputs,
                        std::vector<TuiEntry>& out, std::string& error,
                        AsyncProber& prober,
                        const std::unordered_map<std::string, double>& durations,
                        const std::unordered_set<std::string>& unreadable,
                        const std::unordered_set<std::string>& videos) {
  out.clear();
  for (const std::string& arg : inputs) {
    std::error_code ec;
    if (fs::is_directory(arg, ec) && !ec) {
      std::string name = fs::path(arg).filename().string();
      if (name.empty()) name = arg;
      out.push_back({name, canonical_key(arg), true, 0.0, false});
    } else {
      std::vector<std::string> files;
      std::string e;
      if (!expand_playlist_args({arg}, files, e)) {
        error = e;
        return false;
      }
      for (const std::string& f : files) {
        std::string key = canonical_key(f);
        double dur = 0.0;
        bool unr = false;
        bool vid = false;
        fill_entry_probe(key, prober, durations, unreadable, videos, dur, unr, vid,
                         extension_looks_video(f));
        out.push_back({filename_title(f), key, false, dur, unr, vid});
      }
    }
  }
  return true;
}

std::vector<TuiEntry> with_parent_entry(std::vector<TuiEntry> entries) {
  entries.insert(entries.begin(), TuiEntry{"..", "..", true, 0.0, false});
  return entries;
}

struct ViewState {
  std::vector<TuiEntry> entries;
  size_t selected = 0;
  std::string list_name;
  std::string title;
  std::string dir_path;
};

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

std::string display_name(const std::string& path, const TrackMeta& meta) {
  std::string title = meta.title.empty() ? filename_title(path) : meta.title;
  if (!meta.artist.empty()) return meta.artist + " - " + title;
  return title;
}

#if !defined(_WIN32)
void start_signal_watchdog() {
  if (g_signal_pipe[0] >= 0) return;
  if (pipe(g_signal_pipe) != 0) {
    g_signal_pipe[0] = g_signal_pipe[1] = -1;
    return;
  }
  std::thread([]() {
    char b = 0;
    ssize_t r = read(g_signal_pipe[0], &b, 1);
    if (r <= 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    tui_emergency_restore();
    _exit(130);
  }).detach();
}
#endif

int run_info(const Options& opts) {
  int rc = 0;
  for (const std::string& path : opts.inputs) {
    std::string err;
    auto dec = open_decoder(path, err);
    if (!dec) {
      fprintf(stderr, "xplay: %s: %s\n", path.c_str(), err.c_str());
      rc = 1;
      continue;
    }
    AudioSpec spec = dec->spec();
    TrackMeta meta = dec->meta();
    printf("file: %s\n", path.c_str());
    printf("format: %s\n", dec->format_name());
    printf("title: %s\n", meta.title.c_str());
    printf("artist: %s\n", meta.artist.c_str());
    printf("album: %s\n", meta.album.c_str());
    printf("duration: %.3f\n", meta.duration);
    printf("sample_rate: %d\n", spec.sample_rate);
    printf("channels: %d\n", spec.channels);
  }
  return rc;
}

int run_decode_raw(const Options& opts) {
  if (opts.inputs.empty()) {
    fprintf(stderr, "xplay: no input file for --decode-raw\n");
    return 1;
  }
  const std::string& path = opts.inputs[0];
  std::string err;
  auto dec = open_decoder(path, err);
  if (!dec) {
    fprintf(stderr, "xplay: %s: %s\n", path.c_str(), err.c_str());
    return 1;
  }
  FILE* out = fopen(opts.decode_raw_path.c_str(), "wb");
  if (!out) {
    fprintf(stderr, "xplay: cannot open output file: %s\n", opts.decode_raw_path.c_str());
    return 1;
  }
  AudioSpec spec = dec->spec();
  if (opts.start_seek > 0.0) dec->seek(opts.start_seek);
  std::vector<float> buf((size_t)1024 * (size_t)spec.channels);
  int rc = 0;
  for (;;) {
    int n = dec->read(buf.data(), 1024);
    if (n < 0) {
      fprintf(stderr, "xplay: %s: decode error\n", path.c_str());
      rc = 1;
      break;
    }
    if (n == 0) break;
    size_t samples = (size_t)n * (size_t)spec.channels;
    if (fwrite(buf.data(), sizeof(float), samples, out) != samples) {
      fprintf(stderr, "xplay: write error\n");
      rc = 1;
      break;
    }
  }
  fclose(out);
  return rc;
}

struct TuiGuard {
  Tui* tui = nullptr;
  bool active = false;
  ~TuiGuard() {
    if (tui && active) tui->end();
  }
};

}  // namespace

int run_app(const Options& opts) {
  if (opts.info_mode) return run_info(opts);
  if (opts.decode_raw) return run_decode_raw(opts);
  if (opts.gui_mode) return run_gui(opts);

  g_interrupt = 0;
#if defined(_WIN32)
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);
#else
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);
  std::signal(SIGHUP, handle_signal);
  std::signal(SIGSEGV, handle_fatal_signal);
  std::signal(SIGABRT, handle_fatal_signal);
  std::signal(SIGBUS, handle_fatal_signal);
  std::signal(SIGFPE, handle_fatal_signal);
  start_signal_watchdog();
#endif

  std::vector<std::string> playlist;
  std::string perr;
  if (!expand_playlist_args(opts.inputs, playlist, perr)) {
    fprintf(stderr, "xplay: %s\n", perr.c_str());
    return 1;
  }
  if (playlist.empty()) {
    fprintf(stderr, "xplay: no audio files found\n");
    return 1;
  }

  std::unordered_map<std::string, size_t> path_index;
  std::unordered_map<std::string, double> duration_cache;
  std::unordered_set<std::string> unreadable_cache;
  std::unordered_set<std::string> video_cache;
  AsyncProber prober;
  for (size_t i = 0; i < playlist.size(); ++i) {
    path_index[canonical_key(playlist[i])] = i;
  }
  std::vector<std::string> folder_keys;
  for (const std::string& arg : opts.inputs) {
    std::error_code ec;
    if (fs::is_directory(arg, ec) && !ec) folder_keys.push_back(canonical_key(arg));
  }
  StateStore state_store;
  state_store.load();
  FavoritesStore favorites;
  favorites.load();

  auto build_favorites_root_entries = [&]() -> std::vector<TuiEntry> {
    std::vector<TuiEntry> out;
    for (const FavoriteList& l : favorites.lists()) {
      out.push_back({l.name, l.name, true, 0.0, false});
    }
    return out;
  };
  auto build_favorites_list_entries =
      [&](const std::string& list_name) -> std::vector<TuiEntry> {
    std::vector<TuiEntry> out;
    for (const FavoriteList& l : favorites.lists()) {
      if (l.name != list_name) continue;
      for (const FavoriteItem& item : l.items) {
        std::string key = canonical_key(item.path);
        std::string label = item.label.empty() ? filename_title(key) : item.label;
        double dur = 0.0;
        bool unr = false;
        bool vid = false;
        fill_entry_probe(key, prober, duration_cache, unreadable_cache, video_cache,
                         dur, unr, vid, extension_looks_video(item.path));
        out.push_back({label, key, false, dur, unr, vid});
      }
      break;
    }
    return out;
  };
  PlayStatsStore stats;
  stats.load();
  auto build_stats_entries = [&]() -> std::vector<TuiEntry> {
    std::vector<TuiEntry> out;
    for (const PlayStat& ps : stats.sorted()) {
      std::string key = canonical_key(ps.path);
      double dur = 0.0;
      bool unr = false;
      bool vid = false;
      fill_entry_probe(key, prober, duration_cache, unreadable_cache, video_cache,
                       dur, unr, vid, extension_looks_video(ps.path));
      std::string label = ps.label.empty() ? filename_title(key) : ps.label;
      std::string fname = fs::path(key).filename().string();
      if (!fname.empty() && label.find(fname) == std::string::npos) {
        label += " (" + fname + ")";
      }
      label = std::to_string(ps.count) + "x " + label;
      out.push_back({label, key, false, dur, unr, vid});
    }
    return out;
  };

  size_t idx = 0;
  double pending_seek = -1.0;
  std::string resume_track;
  if (opts.start_seek > 0.0) {
    pending_seek = opts.start_seek;
  } else {
    for (const std::string& fk : folder_keys) {
      ResumeInfo info;
      if (!state_store.lookup(fk, info)) continue;
      auto it = path_index.find(info.track);
      if (it != path_index.end()) {
        idx = it->second;
        pending_seek = info.position;
        resume_track = info.track;
        break;
      }
    }
  }

  Tui tui;
  bool use_tui = tui.interactive() && !opts.no_tui;
  if (opts.no_color) tui.set_color_enabled(false);
  TuiGuard guard;
  std::vector<ViewState> view_stack;
  std::vector<ViewState> fav_view_stack;
  std::vector<ViewState> stats_view_stack;
  bool favorites_tab = false;
  bool stats_tab = false;
  auto refresh_stats_view = [&]() {
    if (stats_view_stack.empty()) {
      stats_view_stack.push_back({build_stats_entries(), 0, "", "stats", ""});
    } else {
      stats_view_stack[0].entries = build_stats_entries();
    }
    if (stats_tab && !stats_view_stack.empty()) {
      size_t sel = stats_view_stack[0].selected;
      tui.set_view(stats_view_stack[0].entries);
      tui.set_selected(sel);
      stats_view_stack[0].selected = tui.selected();
    }
  };
  auto apply_probe_update = [&](const std::string& key, const ProbeResult& res) {
    duration_cache[key] = res.duration;
    if (res.unreadable) unreadable_cache.insert(key);
    else unreadable_cache.erase(key);
    if (res.has_video) video_cache.insert(key);
    else video_cache.erase(key);
    auto update_stack = [&](std::vector<ViewState>& stack) {
      for (ViewState& v : stack) {
        for (TuiEntry& e : v.entries) {
          if (!e.is_dir && e.path == key) {
            e.duration = res.duration;
            e.unreadable = res.unreadable;
            e.is_video = res.has_video;
          }
        }
      }
    };
    update_stack(view_stack);
    update_stack(fav_view_stack);
    if (use_tui) {
      tui.update_entry_status(key, res.duration, res.unreadable, res.has_video);
    }
  };
  auto reveal_track_in_playlist = [&](const std::string& key) -> bool {
    if (!use_tui || view_stack.empty()) return false;
    std::vector<ViewState> new_stack;
    new_stack.push_back(view_stack.front());
    size_t root_file_idx = static_cast<size_t>(-1);
    for (size_t i = 0; i < new_stack[0].entries.size(); ++i) {
      const TuiEntry& e = new_stack[0].entries[i];
      if (!e.is_dir && e.path == key) {
        root_file_idx = i;
        break;
      }
    }
    if (root_file_idx != static_cast<size_t>(-1)) {
      new_stack[0].selected = root_file_idx;
      view_stack = std::move(new_stack);
      favorites_tab = false;
      stats_tab = false;
      tui.set_active_tab(0);
      tui.set_view(view_stack.back().entries);
      tui.set_selected(view_stack.back().selected);
      tui.set_error("");
      return true;
    }
    std::string folder_key;
    for (const std::string& fk : folder_keys) {
      if (is_within_folder(key, fk) && fk.size() >= folder_key.size()) folder_key = fk;
    }
    if (folder_key.empty()) return false;
    size_t root_idx = static_cast<size_t>(-1);
    std::string folder_label = "playlist";
    for (size_t i = 0; i < new_stack[0].entries.size(); ++i) {
      const TuiEntry& e = new_stack[0].entries[i];
      if (e.is_dir && e.path == folder_key) {
        root_idx = i;
        folder_label = e.label;
        break;
      }
    }
    if (root_idx == static_cast<size_t>(-1)) return false;
    new_stack[0].selected = root_idx;
    std::string rel = key.substr(folder_key.size());
    while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(rel.begin());
    std::vector<std::string> comps;
    std::string cur;
    for (char c : rel) {
      if (c == '/' || c == '\\') {
        if (!cur.empty()) {
          comps.push_back(cur);
          cur.clear();
        }
      } else {
        cur.push_back(c);
      }
    }
    if (!cur.empty()) comps.push_back(cur);
    if (comps.empty()) return false;
    std::string current_dir = folder_key;
    std::vector<BrowserEntry> sub;
    std::string lerr;
    if (!list_directory_view(current_dir, sub, lerr)) return false;
    std::vector<TuiEntry> entries = with_parent_entry(
        make_tui_entries(sub, prober, duration_cache, unreadable_cache, video_cache));
    std::string target = comps.size() == 1
                             ? key
                             : canonical_key((fs::path(current_dir) / comps[0]).string());
    size_t sel = static_cast<size_t>(-1);
    for (size_t i = 0; i < entries.size(); ++i) {
      if (entries[i].path == target) {
        sel = i;
        break;
      }
    }
    if (sel == static_cast<size_t>(-1)) return false;
    new_stack.push_back({entries, sel, "", folder_label, folder_key});
    for (size_t ci = 0; ci + 1 < comps.size(); ++ci) {
      current_dir = (fs::path(current_dir) / comps[ci]).string();
      sub.clear();
      if (!list_directory_view(current_dir, sub, lerr)) return false;
      entries = with_parent_entry(
          make_tui_entries(sub, prober, duration_cache, unreadable_cache, video_cache));
      std::string tgt = (ci + 2 == comps.size())
                            ? key
                            : canonical_key((fs::path(current_dir) / comps[ci + 1]).string());
      sel = static_cast<size_t>(-1);
      for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].path == tgt) {
          sel = i;
          break;
        }
      }
      if (sel == static_cast<size_t>(-1)) return false;
      new_stack.push_back({entries, sel, "", comps[ci], current_dir});
    }
    view_stack = std::move(new_stack);
    favorites_tab = false;
    stats_tab = false;
    tui.set_active_tab(0);
    tui.set_view(view_stack.back().entries);
    tui.set_selected(view_stack.back().selected);
    tui.set_error("");
    return true;
  };


  if (use_tui) {
    std::vector<TuiEntry> root_entries;
    std::string rerr;
    if (!build_root_entries(opts.inputs, root_entries, rerr, prober, duration_cache,
                            unreadable_cache, video_cache)) {
      fprintf(stderr, "xplay: %s\n", rerr.c_str());
      return 1;
    }
    view_stack.push_back({root_entries, 0, "", "playlist", ""});
    if (opts.inputs.size() == 1) {
      std::error_code ec;
      if (fs::is_directory(opts.inputs[0], ec) && !ec) {
        std::vector<BrowserEntry> sub;
        std::string lerr;
        if (list_directory_view(opts.inputs[0], sub, lerr)) {
          std::vector<TuiEntry> entries = with_parent_entry(
              make_tui_entries(sub, prober, duration_cache, unreadable_cache, video_cache));
          size_t sel = entries.size() > 1 ? 1 : 0;
          std::string dir_title = fs::path(opts.inputs[0]).filename().string();
          if (dir_title.empty()) dir_title = "playlist";
          view_stack.push_back({entries, sel, "", dir_title, canonical_key(opts.inputs[0])});
        }
      }
    }
    fav_view_stack.push_back({build_favorites_root_entries(), 0, "", "favorites", ""});
    stats_view_stack.push_back({build_stats_entries(), 0, "", "stats", ""});
    for (const std::string& p : playlist) prober.request(canonical_key(p));
    tui.begin();
    guard.tui = &tui;
    guard.active = true;
    tui.set_active_tab(0);
    tui.set_view(view_stack.back().entries);
    tui.set_selected(view_stack.back().selected);
    if (!resume_track.empty()) {
      if (!reveal_track_in_playlist(resume_track)) {
        const auto& entries = view_stack.back().entries;
        for (size_t j = 0; j < entries.size(); ++j) {
          if (!entries[j].is_dir && entries[j].path == resume_track) {
            view_stack.back().selected = j;
            tui.set_selected(j);
            break;
          }
        }
      }
    }
    std::string pl_title = view_stack.empty() || view_stack.back().title.empty()
                               ? std::string("playlist")
                               : view_stack.back().title;
    tui.set_tab_titles(pl_title, "favorites");
    TuiStatus st;
    st.count = playlist.size();
    st.has_track = false;
    tui.draw(st, nullptr, 0, 48000);
  }


  size_t played_count = 0;
  int exit_code = 0;
  bool quit = false;
  RepeatMode repeat_mode = RepeatMode::Off;
  int prompt_mode = 0;
  bool first_tui_startup = false;
  bool startup_paused_active = false;
  bool reveal_next_track = false;
  bool find_active = false;
  std::string find_query;
  std::vector<TuiEntry> find_corpus;
  std::vector<TuiEntry> find_results;
  size_t find_selected = 0;

  auto refresh_find_results = [&]() {
    std::string q = lower_ascii(find_query);
    find_results.clear();
    for (const TuiEntry& e : find_corpus) {
      if (unreadable_cache.find(e.path) != unreadable_cache.end()) continue;
      if (!q.empty() && lower_ascii(e.label).find(q) == std::string::npos) continue;
      find_results.push_back(e);
      if (find_results.size() >= 1000) break;
    }
    if (find_results.empty()) {
      find_selected = 0;
    } else if (find_selected >= find_results.size()) {
      find_selected = find_results.size() - 1;
    }
    if (use_tui) tui.update_find(find_query, find_results, find_selected);
  };

  auto build_find_corpus = [&]() {
    find_corpus.clear();
    std::unordered_set<std::string> seen;
    auto add = [&](const std::string& p, const std::string& hint) {
      (void)hint;
      std::string key = canonical_key(p);
      if (!seen.insert(key).second) return;
      if (unreadable_cache.find(key) != unreadable_cache.end()) return;
      double dur = 0.0;
      bool unr = false;
      bool vid = false;
      fill_entry_probe(key, prober, duration_cache, unreadable_cache, video_cache,
                       dur, unr, vid, extension_looks_video(p));
      std::string label = key;
      const char* home = getenv("HOME");
      if (home && *home && key.compare(0, strlen(home), home) == 0) {
        label = "~" + key.substr(strlen(home));
      }
      find_corpus.push_back({label, key, false, dur, unr, vid});
    };
    for (const std::string& p : playlist) add(p, filename_title(p));
    for (const FavoriteList& l : favorites.lists()) {
      for (const FavoriteItem& it : l.items) add(it.path, it.label);
    }
    for (const PlayStat& ps : stats.entries()) add(ps.path, ps.label);
  };

  std::vector<float> viz(2048, 0.0f);

  double current_volume = opts.volume;

  while (!quit && !g_interrupt) {
    if (idx >= playlist.size()) {
      if (opts.loop && played_count > 0) {
        idx = 0;
      } else {
        break;
      }
    }
    const std::string& path = playlist[idx];
    std::string err;
    double seek_for_track = pending_seek;
    pending_seek = -1.0;
    std::string pre_key = canonical_key(path);
    if (use_tui && unreadable_cache.find(pre_key) != unreadable_cache.end()) {
      tui.set_error("unreadable: " + path);
      exit_code = 1;
      ++idx;
      continue;
    }
    auto dec = open_decoder(path, err);
    if (!dec) {
      if (use_tui) {
        tui.set_error(path + ": " + err);
      } else {
        fprintf(stderr, "xplay: %s: %s\n", path.c_str(), err.c_str());
      }
      exit_code = 1;
      ++idx;
      continue;
    }
    TrackMeta meta = dec->meta();
    std::string name = display_name(path, meta);
    auto player = std::make_unique<Player>(std::move(dec), opts.null_backend);
    if (!player->start(err)) {
      if (use_tui) {
        tui.set_error(path + ": " + err);
      } else {
        fprintf(stderr, "xplay: %s: %s\n", path.c_str(), err.c_str());
      }
      exit_code = 1;
      ++idx;
      continue;
    }
    played_count++;
    player->set_volume(current_volume);
    if (seek_for_track >= 0.0) player->request_seek(seek_for_track);
    std::string track_key = pre_key;
    bool known_before = duration_cache.find(track_key) != duration_cache.end();
    bool vhint = known_before ? (video_cache.find(track_key) != video_cache.end())
                              : extension_looks_video(path);
    apply_probe_update(track_key, ProbeResult{meta.duration, false, vhint});
    std::string save_folder;
    for (const std::string& fk : folder_keys) {
      if (is_within_folder(track_key, fk)) {
        save_folder = fk;
        break;
      }
    }
    auto save_progress = [&](double pos) {
      if (!save_folder.empty()) state_store.save(save_folder, track_key, pos);
    };
    save_progress(seek_for_track >= 0.0 ? seek_for_track : 0.0);
    auto last_save = std::chrono::steady_clock::now();
    auto maybe_periodic_save = [&]() {
      auto now = std::chrono::steady_clock::now();
      if (now - last_save >= std::chrono::seconds(1)) {
        last_save = now;
        save_progress(player->position());
      }
    };
    if (use_tui) {
      if (first_tui_startup) {
        first_tui_startup = false;
        startup_paused_active = true;
        player->set_paused(true);
        tui.set_error("");
        tui.set_notice("Press space to play");
      } else {
        startup_paused_active = false;
        tui.set_error("");
      }
      if (reveal_next_track) {
        reveal_track_in_playlist(track_key);
        reveal_next_track = false;
      }
      tui.update_track_label(track_key, name);
      tui.set_playing_path(track_key);
    }
    std::unique_ptr<VideoTrack> video_track;
    if (use_tui) {
      std::string video_err;
      video_track = VideoTrack::create(path, video_err);
      if (video_track) {
        apply_probe_update(track_key, ProbeResult{meta.duration, false, true});
        video_track->start(player.get());
      }
    }

    bool play_counted = false;
    auto count_play = [&]() {
      if (play_counted || player->paused()) return;
      stats.record_play(track_key, name);
      play_counted = true;
      if (use_tui) refresh_stats_view();
    };
    if (!startup_paused_active) count_play();

    bool change_track = false;
    bool finished = false;
    if (!use_tui) {
      printf("Playing [%zu/%zu]: %s\n", idx + 1, playlist.size(), name.c_str());
      fflush(stdout);
      while (!player->finished() && !g_interrupt) {
        maybe_periodic_save();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      finished = player->finished();
    } else {
      auto active_stack = [&]() -> std::vector<ViewState>& {
        if (stats_tab) return stats_view_stack;
        return favorites_tab ? fav_view_stack : view_stack;
      };
      auto current_tab_index = [&]() -> int {
        return stats_tab ? 2 : (favorites_tab ? 1 : 0);
      };
      auto request_next = [&]() -> bool {
        if (playlist.empty()) return false;
        if (repeat_mode == RepeatMode::Random) {
          idx = random_other_index(playlist.size(), idx);
          reveal_next_track = true;
          return true;
        }
        if (idx + 1 < playlist.size()) {
          idx = idx + 1;
          reveal_next_track = true;
          return true;
        }
        if (opts.loop || repeat_mode == RepeatMode::All) {
          idx = 0;
          reveal_next_track = true;
          return true;
        }
        return false;
      };
      auto request_prev = [&]() -> bool {
        if (idx > 0) {
          --idx;
          reveal_next_track = true;
          return true;
        }
        if ((opts.loop || repeat_mode == RepeatMode::All) && !playlist.empty()) {
          idx = playlist.size() - 1;
          reveal_next_track = true;
          return true;
        }
        return false;
      };
      auto ensure_playlist_index = [&](const std::string& path) -> size_t {
        std::string key = canonical_key(path);
        auto it = path_index.find(key);
        if (it != path_index.end()) return it->second;
        size_t new_idx = playlist.size();
        playlist.push_back(key);
        path_index[key] = new_idx;
        if (duration_cache.find(key) == duration_cache.end()) {
          prober.request(key);
        }
        return new_idx;
      };
      auto refresh_favorites_views = [&]() {
        if (fav_view_stack.empty()) {
          fav_view_stack.push_back({build_favorites_root_entries(), 0, "", "favorites", ""});
        } else {
          fav_view_stack[0].entries = build_favorites_root_entries();
          for (size_t i = 1; i < fav_view_stack.size(); ++i) {
            fav_view_stack[i].entries = with_parent_entry(
                build_favorites_list_entries(fav_view_stack[i].list_name));
          }
        }
        if (favorites_tab && !fav_view_stack.empty()) {
          size_t sel = fav_view_stack.back().selected;
          tui.set_view(fav_view_stack.back().entries);
          tui.set_selected(sel);
          fav_view_stack.back().selected = tui.selected();
        }
      };
      auto switch_tab = [&](int tab) {
        tab = ((tab % 3) + 3) % 3;
        favorites_tab = (tab == 1);
        stats_tab = (tab == 2);
        tui.set_active_tab(tab);
        if (tab == 2) refresh_stats_view();
        auto& st = active_stack();
        if (!st.empty()) {
          tui.set_view(st.back().entries);
          tui.set_selected(st.back().selected);
        }
        if (tab == 1 && fav_view_stack.size() == 1 && favorites.lists().empty()) {
          tui.set_notice("Press c to create a favorite list");
        } else {
          tui.set_error("");
        }
      };
      auto activate_entry = [&](const TuiEntry& e) -> bool {
        if (e.is_dir && e.path == "..") {
          auto& st = active_stack();
          if (st.size() > 1) {
            st.pop_back();
            tui.set_view(st.back().entries);
            tui.set_selected(st.back().selected);
            tui.set_error("");
          }
          return false;
        }
        if (e.is_dir) {
          if (favorites_tab) {
            std::vector<TuiEntry> items =
                with_parent_entry(build_favorites_list_entries(e.path));
            size_t sel = tui.selected();
            fav_view_stack.back().selected = sel;
            size_t new_sel = items.size() > 1 ? 1 : 0;
            fav_view_stack.push_back({items, new_sel, e.path, e.label, ""});
            tui.set_view(fav_view_stack.back().entries);
            tui.set_selected(new_sel);
            tui.set_error("");
          } else {
            std::vector<BrowserEntry> sub;
            std::string lerr;
            if (list_directory_view(e.path, sub, lerr)) {
              std::vector<TuiEntry> entries = with_parent_entry(
                  make_tui_entries(sub, prober, duration_cache, unreadable_cache, video_cache));
              size_t sel = tui.selected();
              view_stack.back().selected = sel;
              size_t new_sel = entries.size() > 1 ? 1 : 0;
              view_stack.push_back({entries, new_sel, "", e.label, e.path});
              tui.set_view(view_stack.back().entries);
              tui.set_selected(new_sel);
              tui.set_error("");
            } else {
              tui.set_error(lerr);
            }
          }
          return false;
        }
        std::string key = canonical_key(e.path);
        ProbeResult pr;
        if (!prober.lookup(key, pr)) {
          prober.request(key);
          tui.set_notice("checking file...");
          return false;
        }
        if (pr.unreadable) {
          tui.set_error("unreadable: " + e.label);
          return false;
        }
        size_t target = ensure_playlist_index(e.path);
        if (target != idx) {
          idx = target;
          reveal_next_track = false;
          return true;
        }
        if (startup_paused_active) {
          startup_paused_active = false;
          tui.set_error("");
        }
        player->toggle_pause();
        return false;
      };
      auto activate_selected = [&]() -> bool {
        auto& st = active_stack();
        if (st.empty()) return false;
        size_t sel = tui.selected();
        if (sel >= st.back().entries.size()) return false;
        TuiEntry e = st.back().entries[sel];
        return activate_entry(e);
      };
      auto favorite_target = [&](TuiEntry& out) -> bool {
        auto& st = active_stack();
        if (!st.empty()) {
          size_t sel = tui.selected();
          if (sel < st.back().entries.size()) {
            const TuiEntry& e = st.back().entries[sel];
            if (!e.is_dir) {
              out = e;
              return true;
            }
          }
        }
        if (!track_key.empty()) {
          out.label = name;
          out.path = track_key;
          out.is_dir = false;
          out.duration = player->duration();
          return true;
        }
        return false;
      };
      auto any_modal_open = [&]() -> bool {
        return tui.help_visible() || tui.favorite_picker_open() ||
               tui.input_prompt_open();
      };
      bool modal_auto_paused = false;
      auto ensure_modal_pause = [&]() {
        if (!player->paused()) {
          player->set_paused(true);
          modal_auto_paused = true;
        }
      };
      auto restore_modal_pause = [&]() {
        if (!any_modal_open() && modal_auto_paused) {
          player->set_paused(false);
          modal_auto_paused = false;
        }
      };
      auto digit_from_key = [](Key k) -> int {
        switch (k) {
          case Key::Digit1: return 1;
          case Key::Digit2: return 2;
          case Key::Digit3: return 3;
          case Key::Digit4: return 4;
          case Key::Digit5: return 5;
          case Key::Digit6: return 6;
          case Key::Digit7: return 7;
          case Key::Digit8: return 8;
          case Key::Digit9: return 9;
          default: return 0;
        }
      };
      std::string fav_target_path;
      std::string fav_target_label;
      auto last_click_time = std::chrono::steady_clock::time_point::min();
      size_t last_click_row = static_cast<size_t>(-1);

      auto play_find_selected = [&]() -> bool {
        if (!find_active || find_results.empty() || find_selected >= find_results.size()) {
          return false;
        }
        TuiEntry e = find_results[find_selected];
        std::string key = canonical_key(e.path);
        ProbeResult pr;
        if (!prober.lookup(key, pr)) {
          prober.request(key);
          tui.set_notice("checking file...");
          return false;
        }
        if (pr.unreadable) {
          tui.set_error("unreadable: " + e.label);
          return false;
        }
        size_t target = ensure_playlist_index(e.path);
        if (target != idx) {
          idx = target;
          reveal_next_track = false;
          return true;
        }
        if (startup_paused_active) {
          startup_paused_active = false;
          tui.set_error("");
        }
        player->toggle_pause();
        return false;
      };

      while (!player->finished() && !g_interrupt) {
        std::vector<std::pair<std::string, ProbeResult>> probe_updates;
        prober.poll(probe_updates);
        for (auto& pu : probe_updates) apply_probe_update(pu.first, pu.second);
        if (find_active && !probe_updates.empty()) refresh_find_results();
        int poll_ms = video_track ? 30 : 60;
        Key k = tui.poll_key(poll_ms);
        bool modal_handled = false;
        if (tui.input_prompt_open()) {
          modal_handled = true;
          if (k == Key::TextInput) {
            char c = 0;
            if (tui.take_text_char(c)) tui.input_prompt_append(c);
          } else if (k == Key::Back) {
            tui.input_prompt_backspace();
          } else if (k == Key::PlaySelected) {
            std::string nm = trim_ascii(tui.input_prompt_text());
            int mode = prompt_mode;
            prompt_mode = 0;
            tui.close_input_prompt();
            if (mode == 1) {
              if (!nm.empty()) {
                std::string ferr;
                if (!favorites.add_list(nm, ferr)) {
                  tui.set_error(ferr);
                } else {
                  refresh_favorites_views();
                  if (favorites_tab && fav_view_stack.size() == 1) {
                    size_t new_index = favorites.lists().size() - 1;
                    tui.set_view(fav_view_stack[0].entries);
                    tui.set_selected(new_index);
                    fav_view_stack[0].selected = tui.selected();
                  }
                  tui.set_notice("Created list '" + nm + "'");
                }
              }
            } else if (mode == 2) {
              std::string dir = view_stack.empty() ? std::string()
                                                    : view_stack.back().dir_path;
              if (!nm.empty() && !dir.empty()) {
                bool bad = (nm == "." || nm == "..");
                for (char ch : nm) {
                  if (ch == '/' || ch == '\\') bad = true;
                  if ((unsigned char)ch < 0x20) bad = true;
                }
                if (bad) {
                  tui.set_error("invalid folder name");
                } else {
                  std::error_code ec;
                  fs::path target = fs::path(dir) / nm;
                  bool made = fs::create_directory(target, ec);
                  if (ec) {
                    tui.set_error("cannot create folder: " + ec.message());
                  } else if (!made) {
                    tui.set_error("folder already exists: " + nm);
                  } else {
                    std::vector<BrowserEntry> sub;
                    std::string lerr;
                    if (list_directory_view(dir, sub, lerr)) {
                      auto entries = with_parent_entry(make_tui_entries(
                          sub, prober, duration_cache, unreadable_cache, video_cache));
                      view_stack.back().entries = entries;
                      std::string newkey = canonical_key(target.string());
                      size_t sel = 0;
                      for (size_t i = 0; i < entries.size(); ++i) {
                        if (entries[i].path == newkey) {
                          sel = i;
                          break;
                        }
                      }
                      view_stack.back().selected = sel;
                      tui.set_view(entries);
                      tui.set_selected(sel);
                      tui.set_notice("Created folder '" + nm + "'");
                    } else {
                      tui.set_error(lerr);
                    }
                  }
                }
              }
            }
          } else if (k == Key::Cancel) {
            prompt_mode = 0;
            tui.close_input_prompt();
          }
          restore_modal_pause();
        } else if (tui.favorite_picker_open()) {
          modal_handled = true;
          int digit = digit_from_key(k);
          if (k == Key::Cancel) {
            tui.close_favorite_picker();
          } else if (digit >= 1 && digit <= 9) {
            tui.close_favorite_picker();
            const auto& lists = favorites.lists();
            if ((size_t)digit <= lists.size()) {
              std::string lname = lists[(size_t)digit - 1].name;
              std::string ferr;
              if (!favorites.add_item((size_t)digit - 1, fav_target_path,
                                      fav_target_label, ferr)) {
                tui.set_error(ferr);
              } else {
                refresh_favorites_views();
                tui.set_notice("Added to '" + lname + "'");
              }
            } else {
              tui.set_error("no favorite list number " + std::to_string(digit));
            }
          }
          restore_modal_pause();
        } else if (tui.help_visible()) {
          modal_handled = true;
          if (k == Key::HelpToggle || k == Key::Cancel) {
            tui.toggle_help();
            restore_modal_pause();
          } else if (k == Key::MouseClick) {
            TuiClick c;
            if (tui.take_click(c)) {
              tui.toggle_help();
              restore_modal_pause();
            }
          }
        }

        bool find_handled = false;
        if (!modal_handled && find_active) {
          find_handled = true;
          if (k == Key::TextInput) {
            char c = 0;
            if (tui.take_text_char(c)) {
              if (c == ' ') {
                if (play_find_selected()) {
                  change_track = true;
                  break;
                }
                count_play();
              } else if (find_query.size() < 128) {
                find_query.push_back(c);
                find_selected = 0;
                refresh_find_results();
              }
            }
          } else if (k == Key::Back) {
            if (!find_query.empty()) {
              find_query.pop_back();
              find_selected = 0;
              refresh_find_results();
            }
          } else if (k == Key::SelectUp) {
            if (find_selected > 0) --find_selected;
            tui.update_find(find_query, find_results, find_selected);
          } else if (k == Key::SelectDown) {
            if (find_selected + 1 < find_results.size()) ++find_selected;
            tui.update_find(find_query, find_results, find_selected);
          } else if (k == Key::PlaySelected) {
            if (play_find_selected()) {
              change_track = true;
              break;
            }
            count_play();
          } else if (k == Key::Cancel) {
            find_active = false;
            tui.set_find_mode(false);
            tui.set_text_capture(false);
            tui.set_error("");
            if (!track_key.empty()) reveal_track_in_playlist(track_key);
          } else if (k == Key::MouseClick) {
            find_handled = false;
          }
        }

        if (!modal_handled && !find_handled) {
          if (k == Key::Quit) {
            quit = true;
            break;
          } else if (k == Key::Pause) {
            if (startup_paused_active) {
              startup_paused_active = false;
              tui.set_error("");
            }
            player->toggle_pause();
            count_play();
          } else if (k == Key::VolumeUp) {
            current_volume = std::min(1.0, current_volume + 0.10);
            player->set_volume(current_volume);
          } else if (k == Key::VolumeDown) {
            current_volume = std::max(0.0, current_volume - 0.10);
            player->set_volume(current_volume);
          } else if (k == Key::SeekForward) {
            player->seek_relative(5.0);
          } else if (k == Key::SeekBack) {
            player->seek_relative(-5.0);
          } else if (k == Key::SelectUp) {
            tui.select_relative(-1);
            auto& st = active_stack();
            if (!st.empty()) st.back().selected = tui.selected();
          } else if (k == Key::SelectDown) {
            tui.select_relative(1);
            auto& st = active_stack();
            if (!st.empty()) st.back().selected = tui.selected();
          } else if (k == Key::Back) {
            auto& st = active_stack();
            if (st.size() > 1) {
              st.pop_back();
              tui.set_view(st.back().entries);
              tui.set_selected(st.back().selected);
              tui.set_error("");
            }
          } else if (k == Key::RepeatToggle) {
            repeat_mode = next_repeat_mode(repeat_mode);
          } else if (k == Key::SwitchTab) {
            switch_tab(current_tab_index() + 1);
          } else if (k == Key::SwitchPrev) {
            switch_tab(current_tab_index() - 1);
          } else if (k == Key::HelpToggle) {
            ensure_modal_pause();
            tui.toggle_help();
          } else if (k == Key::Favorite) {
            TuiEntry target;
            if (!favorite_target(target)) {
              tui.set_error("select a music or play a track first");
            } else {
              fav_target_path = target.path;
              fav_target_label = target.label;
              std::vector<std::string> names;
              for (const FavoriteList& l : favorites.lists()) names.push_back(l.name);
              ensure_modal_pause();
              tui.open_favorite_picker(target.label, names);
            }
          } else if (k == Key::NewList) {
            if (current_tab_index() != 1) {
              tui.set_error("switch to Favorites tab to create a list");
            } else {
              ensure_modal_pause();
              prompt_mode = 1;
              tui.set_error("");
              tui.open_input_prompt("New favorite list");
            }
          } else if (k == Key::NewFolder) {
            if (current_tab_index() != 0) {
              tui.set_error("Ctrl+N creates folders on the Playlist tab");
            } else if (view_stack.empty() || view_stack.back().dir_path.empty()) {
              tui.set_error("navigate into a folder first");
            } else {
              ensure_modal_pause();
              prompt_mode = 2;
              tui.set_error("");
              tui.open_input_prompt("New folder name");
            }
          } else if (k == Key::Find) {
            if (!find_active) {
              find_active = true;
              find_query.clear();
              find_selected = 0;
              tui.set_text_capture(true);
              tui.set_find_mode(true);
              build_find_corpus();
              refresh_find_results();
              tui.set_error("");
            }
          } else if (k == Key::Next) {
            if (request_next()) {
              change_track = true;
              break;
            }
          } else if (k == Key::Prev) {
            if (request_prev()) {
              change_track = true;
              break;
            }
          } else if (k == Key::PlaySelected) {
            if (activate_selected()) {
              change_track = true;
              break;
            }
            count_play();
          } else if (k == Key::ScrollUp || k == Key::ScrollDown) {
            int delta = (k == Key::ScrollUp) ? -3 : 3;
            tui.select_relative(delta);
            auto& st = active_stack();
            if (!st.empty()) st.back().selected = tui.selected();
          } else if (k == Key::MouseClick) {
            TuiClick click;
            if (tui.take_click(click)) {
              TuiHit hit = tui.hit_test(click.x, click.y);
              if (hit.target == TuiTarget::Prev) {
                if (request_prev()) {
                  change_track = true;
                  break;
                }
              } else if (hit.target == TuiTarget::PlayPause) {
                if (startup_paused_active) {
                  startup_paused_active = false;
                  tui.set_error("");
                }
                player->toggle_pause();
                count_play();
              } else if (hit.target == TuiTarget::Next) {
                if (request_next()) {
                  change_track = true;
                  break;
                }
              } else if (hit.target == TuiTarget::Progress) {
                double dur = player->duration();
                if (dur > 0.0) player->request_seek(hit.fraction * dur);
              } else if (hit.target == TuiTarget::Volume) {
                current_volume = hit.fraction;
                player->set_volume(current_volume);
              } else if (hit.target == TuiTarget::TabPlaylist) {
                switch_tab(0);
              } else if (hit.target == TuiTarget::TabFavorites) {
                switch_tab(1);
              } else if (hit.target == TuiTarget::TabStats) {
                switch_tab(2);
              } else if (hit.target == TuiTarget::Video) {
                if (startup_paused_active) {
                  startup_paused_active = false;
                  tui.set_error("");
                }
                player->toggle_pause();
                count_play();
              } else if (hit.target == TuiTarget::PlaylistRow) {
                auto& st = active_stack();
                if (!st.empty() && hit.row < st.back().entries.size()) {
                  tui.set_selected(hit.row);
                  st.back().selected = hit.row;
                  auto now = std::chrono::steady_clock::now();
                  if (hit.row == last_click_row &&
                      now - last_click_time < std::chrono::milliseconds(500)) {
                    last_click_row = static_cast<size_t>(-1);
                    if (activate_selected()) {
                      change_track = true;
                      break;
                    }
                    count_play();
                  } else {
                    last_click_row = hit.row;
                    last_click_time = now;
                  }
                }
              } else if (hit.target == TuiTarget::Footer) {
                ensure_modal_pause();
                tui.toggle_help();
              }
            }
          }
        }
        TuiStatus st;
        st.has_track = true;
        st.index = idx;
        st.count = playlist.size();
        st.now_playing = name;
        st.position = player->position();
        st.duration = player->duration();
        st.volume = player->volume();
        st.paused = player->paused();
        st.repeat_text = repeat_mode_label(repeat_mode);
        std::string pl_title = view_stack.empty() || view_stack.back().title.empty()
                                   ? std::string("playlist")
                                   : view_stack.back().title;
        std::string fav_title =
            fav_view_stack.empty() || fav_view_stack.back().list_name.empty()
                ? std::string("favorites")
                : fav_view_stack.back().list_name;
        tui.set_tab_titles(pl_title, fav_title);
        size_t got = player->copy_recent_samples(viz.data(), viz.size());
        VideoFramePtr vframe = video_track ? video_track->current_frame() : nullptr;
        tui.draw(st, viz.data(), got, player->output_sample_rate(),
                 vframe.get(), video_track != nullptr);
        maybe_periodic_save();
      }
      finished = player->finished();
    }

    if (video_track) {
      video_track->stop();
      video_track.reset();
    }
    save_progress(finished ? 0.0 : player->position());
    player->stop();
    player.reset();
    if (use_tui) tui.clear_playing();
    if (quit || g_interrupt) break;
    if (change_track) continue;
    if (finished) {
      if (repeat_mode == RepeatMode::One) {
        reveal_next_track = false;
      } else if (repeat_mode == RepeatMode::Random) {
        idx = random_other_index(playlist.size(), idx);
        reveal_next_track = true;
      } else {
        ++idx;
        if (repeat_mode == RepeatMode::All && !playlist.empty() &&
            idx >= playlist.size()) {
          idx = 0;
        }
        reveal_next_track = true;
      }
    } else {
      ++idx;
    }
  }

  if (use_tui) {
    tui.end();
    guard.active = false;
  }
  return exit_code;
}

void print_usage(FILE* out) {
  fprintf(out,
          "Usage: xplay [options] <file|directory|playlist.m3u>...\n"
          "\n"
          "Plays audio and video: MP3, FLAC, WAV, Ogg Vorbis/Opus, WebM/MKV\n"
          "(VP8/VP9/AV1 video + Opus/Vorbis audio) and MP4/M4A/MOV (H.264 + AAC).\n"
          "Video is rendered as ASCII/ANSI art in the TUI.\n"
          "\n"
          "Options:\n"
          "  -h, --help          show this help and exit\n"
          "  -V, --version       show version and exit\n"
          "      --null          use the null audio backend (no sound)\n"
          "      --no-tui        plain output, no interactive status line\n"
          "  -g, -gui, --gui     native GUI window instead of the terminal TUI\n"
          "      --no-color      disable ANSI colors in the TUI\n"
          "      --loop          repeat the playlist when it ends\n"
          "  -v, --volume N      initial volume, 0-100 (default 100)\n"
          "      --seek SEC      start playback at SEC seconds (first track)\n"
          "      --info          print track metadata as key: value lines\n"
          "      --decode-raw F  decode first file to raw float32 PCM file F\n"
          "\n"
          "Interactive keys (full-screen TUI unless --no-tui):\n"
          "  up / down           move playlist selection\n"
          "  enter               enter folder or play selected track\n"
          "  backspace           go up to parent folder\n"
          "  space               pause/resume\n"
          "  left / right        switch tabs (playlist, favorites, stats)\n"
          "  < / > (or , / .)    seek back/forward 5 seconds\n"
          "  + / -               volume up/down\n"
          "  n / p               next/previous track\n"
          "  r                   cycle repeat one / repeat all / random / off\n"
          "  tab                 switch tabs\n"
          "  F                   favorite selected or playing track\n"
          "  c                   create a favorite list (Favorites tab)\n"
          "  Ctrl+N              create a folder (Playlist tab)\n"
          "  Ctrl+F              find files (ESC exits)\n"
          "  ?                   show/hide key help\n"
          "  q                   quit\n"
          "\n"
          "Mouse clicks work on the control buttons, volume and progress bars,\n"
          "tabs, playlist rows (double-click to open/play), footer help hint;\n"
          "the mouse wheel scrolls the playlist up and down.\n");
}

bool parse_args(int argc, char** argv, Options& opts, std::string& error) {
  bool end_opts = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (!end_opts && a == "--") {
      end_opts = true;
      continue;
    }
    if (!end_opts && a.size() > 1 && a[0] == '-') {
      if (a == "-h" || a == "--help") {
        opts.show_help = true;
      } else if (a == "-V" || a == "--version") {
        opts.show_version = true;
      } else if (a == "--null") {
        opts.null_backend = true;
      } else if (a == "--no-tui") {
        opts.no_tui = true;
      } else if (a == "-g" || a == "-gui" || a == "--gui") {
        opts.gui_mode = true;
      } else if (a == "--no-color") {
        opts.no_color = true;
      } else if (a == "--loop") {
        opts.loop = true;
      } else if (a == "--info") {
        opts.info_mode = true;
      } else if (a == "-v" || a == "--volume") {
        if (i + 1 >= argc) {
          error = "missing value for " + a;
          return false;
        }
        try {
          double v = std::stod(argv[++i]);
          if (v > 1.0) v /= 100.0;
          if (v < 0.0) v = 0.0;
          if (v > 1.0) v = 1.0;
          opts.volume = v;
        } catch (...) {
          error = "invalid volume value";
          return false;
        }
      } else if (a == "--seek") {
        if (i + 1 >= argc) {
          error = "missing value for " + a;
          return false;
        }
        try {
          double v = std::stod(argv[++i]);
          if (v < 0.0) v = 0.0;
          opts.start_seek = v;
        } catch (...) {
          error = "invalid seek value";
          return false;
        }
      } else if (a == "--decode-raw") {
        if (i + 1 >= argc) {
          error = "missing value for " + a;
          return false;
        }
        opts.decode_raw = true;
        opts.decode_raw_path = argv[++i];
      } else {
        error = "unknown option: " + a;
        return false;
      }
    } else {
      opts.inputs.push_back(a);
    }
  }
  if (!opts.show_help && !opts.show_version && opts.inputs.empty()) {
    error = "no input files";
    return false;
  }
  return true;
}
