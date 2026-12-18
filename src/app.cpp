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
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "decoder.h"
#include "player.h"
#include "playlist.h"
#include "state.h"
#include "tui.h"

namespace {

namespace fs = std::filesystem;

volatile std::sig_atomic_t g_interrupt = 0;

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

double duration_for_path(const std::string& path,
                         std::unordered_map<std::string, double>& cache) {
  std::string key = canonical_key(path);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  std::string err;
  auto dec = open_decoder(key, err);
  double d = dec ? dec->meta().duration : 0.0;
  cache[key] = d;
  return d;
}

std::vector<TuiEntry> make_tui_entries(
    const std::vector<BrowserEntry>& src,
    std::unordered_map<std::string, double>& cache) {
  std::vector<TuiEntry> out;
  out.reserve(src.size());
  for (const BrowserEntry& e : src) {
    std::string key = canonical_key(e.path);
    double dur = e.is_dir ? 0.0 : duration_for_path(key, cache);
    out.push_back({e.label, key, e.is_dir, dur});
  }
  return out;
}

bool build_root_entries(const std::vector<std::string>& inputs,
                        std::vector<TuiEntry>& out, std::string& error,
                        std::unordered_map<std::string, double>& cache) {
  out.clear();
  for (const std::string& arg : inputs) {
    std::error_code ec;
    if (fs::is_directory(arg, ec) && !ec) {
      std::string name = fs::path(arg).filename().string();
      if (name.empty()) name = arg;
      out.push_back({name, canonical_key(arg), true, 0.0});
    } else {
      std::vector<std::string> files;
      std::string e;
      if (!expand_playlist_args({arg}, files, e)) {
        error = e;
        return false;
      }
      for (const std::string& f : files) {
        std::string key = canonical_key(f);
        out.push_back({filename_title(f), key, false, duration_for_path(key, cache)});
      }
    }
  }
  return true;
}

struct ViewState {
  std::vector<TuiEntry> entries;
  size_t selected = 0;
};

bool is_within_folder(const std::string& track_key, const std::string& folder_key) {
  if (folder_key.empty() || track_key.size() <= folder_key.size()) return false;
  if (track_key.compare(0, folder_key.size(), folder_key) != 0) return false;
  char sep = track_key[folder_key.size()];
  return sep == '/' || sep == '\\';
}

void handle_signal(int) { g_interrupt = 1; }

std::string display_name(const std::string& path, const TrackMeta& meta) {
  std::string title = meta.title.empty() ? filename_title(path) : meta.title;
  if (!meta.artist.empty()) return meta.artist + " - " + title;
  return title;
}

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

  g_interrupt = 0;
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);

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
  TuiGuard guard;
  std::vector<ViewState> view_stack;
  if (use_tui) {
    std::vector<TuiEntry> root_entries;
    std::string rerr;
    if (!build_root_entries(opts.inputs, root_entries, rerr, duration_cache)) {
      fprintf(stderr, "xplay: %s\n", rerr.c_str());
      return 1;
    }
    view_stack.push_back({root_entries, 0});
    if (opts.inputs.size() == 1) {
      std::error_code ec;
      if (fs::is_directory(opts.inputs[0], ec) && !ec) {
        std::vector<BrowserEntry> sub;
        std::string lerr;
        if (list_directory_view(opts.inputs[0], sub, lerr)) {
          view_stack.push_back({make_tui_entries(sub, duration_cache), 0});
        }
      }
    }
    tui.begin();
    guard.tui = &tui;
    guard.active = true;
    tui.set_view(view_stack.back().entries);
    tui.set_selected(view_stack.back().selected);
    if (!resume_track.empty()) {
      const auto& entries = view_stack.back().entries;
      for (size_t j = 0; j < entries.size(); ++j) {
        if (!entries[j].is_dir && entries[j].path == resume_track) {
          view_stack.back().selected = j;
          tui.set_selected(j);
          break;
        }
      }
    }
    TuiStatus st;
    st.count = playlist.size();
    st.has_track = false;
    tui.draw(st, nullptr, 0, 48000);
  }

  size_t played_count = 0;
  int exit_code = 0;
  bool quit = false;
  bool repeat_single = false;
  std::vector<float> viz(2048, 0.0f);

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
    player->set_volume(opts.volume);
    if (seek_for_track >= 0.0) player->request_seek(seek_for_track);
    std::string track_key = canonical_key(path);
    duration_cache[track_key] = meta.duration;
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
      tui.set_error("");
      tui.update_track_label(track_key, name);
      tui.set_playing_path(track_key);
    }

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
      auto request_next = [&]() -> bool {
        if (idx + 1 < playlist.size()) {
          idx = idx + 1;
          return true;
        }
        if (opts.loop && !playlist.empty()) {
          idx = 0;
          return true;
        }
        return false;
      };
      auto request_prev = [&]() -> bool {
        if (idx > 0) {
          --idx;
          return true;
        }
        if (opts.loop && !playlist.empty()) {
          idx = playlist.size() - 1;
          return true;
        }
        return false;
      };
      auto activate_selected = [&]() -> bool {
        if (view_stack.empty()) return false;
        size_t sel = tui.selected();
        if (sel >= view_stack.back().entries.size()) return false;
        TuiEntry e = view_stack.back().entries[sel];
        if (e.is_dir) {
          std::vector<BrowserEntry> sub;
          std::string lerr;
          if (list_directory_view(e.path, sub, lerr)) {
            view_stack.back().selected = sel;
            view_stack.push_back({make_tui_entries(sub, duration_cache), 0});
            tui.set_view(view_stack.back().entries);
            tui.set_selected(0);
            tui.set_error("");
          } else {
            tui.set_error(lerr);
          }
          return false;
        }
        auto it = path_index.find(e.path);
        if (it == path_index.end()) {
          tui.set_error("track not found in playlist: " + e.path);
          return false;
        }
        if (it->second != idx) {
          idx = it->second;
          return true;
        }
        return false;
      };
      auto last_click_time = std::chrono::steady_clock::time_point::min();
      size_t last_click_row = static_cast<size_t>(-1);
      while (!player->finished() && !g_interrupt) {
        Key k = tui.poll_key(60);
        if (k == Key::Quit) {
          quit = true;
          break;
        } else if (k == Key::Pause) {
          player->toggle_pause();
        } else if (k == Key::VolumeUp) {
          player->set_volume(player->volume() + 0.05);
        } else if (k == Key::VolumeDown) {
          player->set_volume(player->volume() - 0.05);
        } else if (k == Key::SeekForward) {
          player->seek_relative(5.0);
        } else if (k == Key::SeekBack) {
          player->seek_relative(-5.0);
        } else if (k == Key::SelectUp) {
          tui.select_relative(-1);
          if (!view_stack.empty()) view_stack.back().selected = tui.selected();
        } else if (k == Key::SelectDown) {
          tui.select_relative(1);
          if (!view_stack.empty()) view_stack.back().selected = tui.selected();
        } else if (k == Key::Back) {
          if (view_stack.size() > 1) {
            view_stack.pop_back();
            tui.set_view(view_stack.back().entries);
            tui.set_selected(view_stack.back().selected);
            tui.set_error("");
          }
        } else if (k == Key::RepeatToggle) {
          repeat_single = !repeat_single;
        } else if (k == Key::HelpToggle) {
          tui.toggle_help();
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
        } else if (k == Key::MouseClick) {
          TuiClick click;
          if (tui.take_click(click)) {
            if (tui.help_visible()) {
              tui.toggle_help();
            } else {
              TuiHit hit = tui.hit_test(click.x, click.y);
              if (hit.target == TuiTarget::Prev) {
                if (request_prev()) {
                  change_track = true;
                  break;
                }
              } else if (hit.target == TuiTarget::PlayPause) {
                player->toggle_pause();
              } else if (hit.target == TuiTarget::Next) {
                if (request_next()) {
                  change_track = true;
                  break;
                }
              } else if (hit.target == TuiTarget::Progress) {
                double dur = player->duration();
                if (dur > 0.0) player->request_seek(hit.fraction * dur);
              } else if (hit.target == TuiTarget::Volume) {
                player->set_volume(hit.fraction);
              } else if (hit.target == TuiTarget::PlaylistRow) {
                if (!view_stack.empty() &&
                    hit.row < view_stack.back().entries.size()) {
                  tui.set_selected(hit.row);
                  view_stack.back().selected = hit.row;
                  auto now = std::chrono::steady_clock::now();
                  if (hit.row == last_click_row &&
                      now - last_click_time < std::chrono::milliseconds(500)) {
                    last_click_row = static_cast<size_t>(-1);
                    if (activate_selected()) {
                      change_track = true;
                      break;
                    }
                  } else {
                    last_click_row = hit.row;
                    last_click_time = now;
                  }
                }
              } else if (hit.target == TuiTarget::Footer) {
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
        st.repeat = repeat_single;
        size_t got = player->copy_recent_samples(viz.data(), viz.size());
        tui.draw(st, viz.data(), got, player->output_sample_rate());
        maybe_periodic_save();
      }
      finished = player->finished();
    }

    save_progress(finished ? 0.0 : player->position());
    player->stop();
    player.reset();
    if (use_tui) tui.clear_playing();
    if (quit || g_interrupt) break;
    if (change_track) continue;
    if (finished) {
      if (!repeat_single) ++idx;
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
          "Plays music from MP3, FLAC, WAV, Ogg Vorbis/Opus and WebM/MKA files\n"
          "(audio tracks only).\n"
          "\n"
          "Options:\n"
          "  -h, --help          show this help and exit\n"
          "  -V, --version       show version and exit\n"
          "      --null          use the null audio backend (no sound)\n"
          "      --no-tui        plain output, no interactive status line\n"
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
          "  left / right        seek back/forward 5 seconds\n"
          "  + / -               volume up/down\n"
          "  n / p               next/previous track\n"
          "  r                   repeat current track\n"
          "  ?                   show/hide key help\n"
          "  q                   quit\n"
          "\n"
          "Mouse clicks work on the control buttons, volume and progress bars,\n"
          "playlist rows (double-click to open/play), and the footer help hint.\n");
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
