#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "decoder.h"
#include "favorites.h"
#include "playlist.h"
#include "probe.h"
#include "state.h"
#include "stats.h"
#include "video_decode.h"
#include "video_demux.h"

#ifndef FIXTURE_DIR
#define FIXTURE_DIR "."
#endif

namespace {

struct Case {
  const char* file;
  const char* format;
  int sample_rate;
  int channels;
  long expected_frames;
  bool has_tags;
};

const Case kCases[] = {
    {"test.mp3", "MP3", 44100, 2, 44100, true},
    {"test.flac", "FLAC", 44100, 2, 44100, true},
    {"test.wav", "WAV", 44100, 2, 44100, false},
    {"test.ogg", "Ogg Vorbis", 44100, 2, 44100, true},
    {"test.opus", "Ogg Opus", 48000, 2, 48000, true},
    {"test_opus.webm", "Matroska", 48000, 2, 48648, true},
    {"test_vorbis.webm", "Matroska", 44100, 2, 44160, true},
    {"test_opus.mka", "Matroska", 48000, 2, 48648, true},
};

std::string fixture(const char* name) {
  return std::string(FIXTURE_DIR) + "/" + name;
}

bool decode_all(Decoder& dec, std::vector<float>& out, long& frames) {
  const AudioSpec spec = dec.spec();
  std::vector<float> buf((size_t)1024 * (size_t)spec.channels);
  frames = 0;
  out.clear();
  for (;;) {
    int n = dec.read(buf.data(), 1024);
    if (n < 0) return false;
    if (n == 0) break;
    out.insert(out.end(), buf.begin(),
               buf.begin() + (std::ptrdiff_t)((size_t)n * (size_t)spec.channels));
    frames += n;
  }
  return true;
}

double rms(const std::vector<float>& pcm) {
  if (pcm.empty()) return 0.0;
  double sum = 0.0;
  for (float v : pcm) sum += (double)v * (double)v;
  return std::sqrt(sum / (double)pcm.size());
}

bool test_case(const Case& c) {
  std::string path = fixture(c.file);
  std::string err;
  auto dec = open_decoder(path, err);
  if (!dec) {
    fprintf(stderr, "FAIL %s: open failed: %s\n", c.file, err.c_str());
    return false;
  }
  AudioSpec spec = dec->spec();
  if (spec.sample_rate != c.sample_rate || spec.channels != c.channels) {
    fprintf(stderr, "FAIL %s: spec %d/%d, want %d/%d\n", c.file, spec.sample_rate,
            spec.channels, c.sample_rate, c.channels);
    return false;
  }
  if (std::strcmp(dec->format_name(), c.format) != 0) {
    fprintf(stderr, "FAIL %s: format %s, want %s\n", c.file, dec->format_name(), c.format);
    return false;
  }
  TrackMeta meta = dec->meta();
  if (meta.duration < 0.95 || meta.duration > 1.05) {
    fprintf(stderr, "FAIL %s: duration %.3f out of range\n", c.file, meta.duration);
    return false;
  }
  if (c.has_tags) {
    if (meta.title != "Test Song" || meta.artist != "Test Artist" ||
        meta.album != "Test Album") {
      fprintf(stderr, "FAIL %s: tags title='%s' artist='%s' album='%s'\n", c.file,
              meta.title.c_str(), meta.artist.c_str(), meta.album.c_str());
      return false;
    }
  }
  std::vector<float> full;
  long frames = 0;
  if (!decode_all(*dec, full, frames)) {
    fprintf(stderr, "FAIL %s: decode error\n", c.file);
    return false;
  }
  long tol = (std::strcmp(c.format, "MP3") == 0 || std::strcmp(c.format, "FLAC") == 0 ||
              std::strcmp(c.format, "WAV") == 0 || std::strcmp(c.format, "Ogg Vorbis") == 0 ||
              std::strcmp(c.format, "Ogg Opus") == 0)
                 ? 0
                 : 2000;
  if (std::labs(frames - c.expected_frames) > tol) {
    fprintf(stderr, "FAIL %s: frames %ld, want %ld\n", c.file, frames, c.expected_frames);
    return false;
  }
  double level = rms(full);
  if (level < 0.02 || level > 1.0) {
    fprintf(stderr, "FAIL %s: unexpected signal rms %.4f\n", c.file, level);
    return false;
  }

  const double seek_time = 0.4;
  std::string err2;
  auto dec2 = open_decoder(path, err2);
  if (!dec2 || !dec2->seek(seek_time)) {
    fprintf(stderr, "FAIL %s: seek failed: %s\n", c.file, err2.c_str());
    return false;
  }
  std::vector<float> seeked;
  long seek_frames = 0;
  if (!decode_all(*dec2, seeked, seek_frames)) {
    fprintf(stderr, "FAIL %s: seek decode error\n", c.file);
    return false;
  }
  long expected_seek = frames - (long)(seek_time * (double)c.sample_rate);
  if (std::labs(seek_frames - expected_seek) > 2500) {
    fprintf(stderr, "FAIL %s: seek frames %ld, want about %ld\n", c.file, seek_frames,
            expected_seek);
    return false;
  }

  const size_t ch = (size_t)c.channels;
  long base_frame = (long)(seek_time * (double)c.sample_rate);
  long cmp_frames = std::min<long>(seek_frames, (long)(0.25 * c.sample_rate));
  if (cmp_frames < 1000) {
    fprintf(stderr, "FAIL %s: too few seeked frames for comparison\n", c.file);
    return false;
  }
  auto score = [&](long lag) -> double {
    long start = base_frame + lag;
    if (start < 0 || start + cmp_frames > frames) return -1e30;
    double dot = 0.0;
    for (long f = 0; f < cmp_frames; f += 5) {
      dot += (double)seeked[(size_t)f * ch] * (double)full[(size_t)(start + f) * ch];
    }
    return dot;
  };
  long max_lag = (long)(0.09 * c.sample_rate);
  long best_lag = 0;
  double best = -1e30;
  for (long lag = -max_lag; lag <= max_lag; lag += 4) {
    double s = score(lag);
    if (s > best) {
      best = s;
      best_lag = lag;
    }
  }
  long coarse = best_lag;
  for (long lag = coarse - 5; lag <= coarse + 5; ++lag) {
    double s = score(lag);
    if (s > best) {
      best = s;
      best_lag = lag;
    }
  }
  if (best <= 0.0) {
    fprintf(stderr, "FAIL %s: seek alignment correlation failed\n", c.file);
    return false;
  }
  long start = base_frame + best_lag;
  double err_sum = 0.0;
  double sig_sum = 0.0;
  for (long f = 0; f < cmp_frames; f += 3) {
    double a = seeked[(size_t)f * ch];
    double b = full[(size_t)(start + f) * ch];
    err_sum += (a - b) * (a - b);
    sig_sum += b * b;
  }
  double rel_err = std::sqrt(err_sum / std::max(1e-12, sig_sum));
  if (rel_err > 0.25) {
    fprintf(stderr, "FAIL %s: seek mismatch rel_err=%.3f lag=%ld\n", c.file, rel_err,
            best_lag);
    return false;
  }
  printf("ok %-18s frames=%-6ld seek=%-6ld lag=%+.1fms rel_err=%.4f\n", c.file, frames,
         seek_frames, 1000.0 * (double)best_lag / (double)c.sample_rate, rel_err);
  return true;
}

bool test_recursive_directory() {
  std::vector<std::string> out;
  std::string err;
  if (!expand_playlist_args({FIXTURE_DIR}, out, err)) {
    fprintf(stderr, "FAIL recursive scan: %s\n", err.c_str());
    return false;
  }
  bool nested_opus = false;
  bool nested_ogg = false;
  for (const std::string& p : out) {
    if (p.find("subdir/deeper/nested.opus") != std::string::npos) nested_opus = true;
    if (p.find("subdir/mid.ogg") != std::string::npos) nested_ogg = true;
  }
  if (!nested_opus || !nested_ogg) {
    fprintf(stderr, "FAIL recursive scan: nested files missing (count=%zu)\n", out.size());
    return false;
  }
  if (out.size() < 10) {
    fprintf(stderr, "FAIL recursive scan: too few files (%zu)\n", out.size());
    return false;
  }
  printf("ok recursive folder scan found %zu files\n", out.size());
  return true;
}

bool test_directory_view() {
  std::vector<BrowserEntry> entries;
  std::string err;
  std::string dir = std::string(FIXTURE_DIR) + "/subdir";
  if (!list_directory_view(dir, entries, err)) {
    fprintf(stderr, "FAIL directory view: %s\n", err.c_str());
    return false;
  }
  int dir_pos = -1;
  int file_pos = -1;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].is_dir && entries[i].label == "deeper") dir_pos = (int)i;
    if (!entries[i].is_dir && entries[i].path.find("mid.ogg") != std::string::npos) {
      file_pos = (int)i;
    }
  }
  if (dir_pos < 0 || file_pos < 0 || dir_pos >= file_pos) {
    fprintf(stderr, "FAIL directory view ordering (dir_pos=%d file_pos=%d count=%zu)\n",
            dir_pos, file_pos, entries.size());
    return false;
  }
  printf("ok directory view lists folders before files\n");
  return true;
}

bool test_state_store() {
  namespace fs = std::filesystem;
  std::string path =
      (fs::temp_directory_path() /
       ("xplay_state_test_" +
        std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count()) +
        ".state"))
          .string();
  {
    StateStore s(path);
    s.save("/music/a", "/music/a/track one.mp3", 42.5);
    s.save("/music/b", "/music/b/t\track%20.ogg", 0.25);
  }
  StateStore loaded(path);
  loaded.load();
  ResumeInfo info;
  if (!loaded.lookup("/music/a", info) || info.track != "/music/a/track one.mp3" ||
      std::fabs(info.position - 42.5) > 0.01) {
    fprintf(stderr, "FAIL state store lookup a\n");
    fs::remove(path);
    return false;
  }
  if (!loaded.lookup("/music/b", info) || info.track != "/music/b/t\track%20.ogg" ||
      std::fabs(info.position - 0.25) > 0.01) {
    fprintf(stderr, "FAIL state store lookup b (escaping)\n");
    fs::remove(path);
    return false;
  }
  loaded.save("/music/a", "/music/a/other.flac", 7.0);
  loaded.remove("/music/b");
  StateStore reloaded(path);
  reloaded.load();
  if (!reloaded.lookup("/music/a", info) || info.track != "/music/a/other.flac" ||
      std::fabs(info.position - 7.0) > 0.01) {
    fprintf(stderr, "FAIL state store overwrite\n");
    fs::remove(path);
    return false;
  }
  if (reloaded.lookup("/music/b", info)) {
    fprintf(stderr, "FAIL state store remove\n");
    fs::remove(path);
    return false;
  }
  fs::remove(path);
  printf("ok state store save/load/resume lookup\n");
  return true;
}

bool test_favorites_store() {
  namespace fs = std::filesystem;
  std::string path =
      (fs::temp_directory_path() /
       ("xplay_favorites_test_" +
        std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count()) +
        ".fav"))
          .string();
  std::string err;
  {
    FavoritesStore s(path);
    for (int i = 1; i <= 9; ++i) {
      if (!s.add_list("List" + std::to_string(i), err)) {
        fprintf(stderr, "FAIL favorites add list %d: %s\n", i, err.c_str());
        fs::remove(path);
        return false;
      }
    }
    if (s.add_list("List10", err) || err.find("9") == std::string::npos) {
      fprintf(stderr, "FAIL favorites max 9 lists not enforced: %s\n", err.c_str());
      fs::remove(path);
      return false;
    }
    if (s.add_list("list1", err)) {
      fprintf(stderr, "FAIL favorites duplicate list accepted\n");
      fs::remove(path);
      return false;
    }
    if (!s.add_item(0, "/music/a.mp3", "Track A", err)) {
      fprintf(stderr, "FAIL favorites add item: %s\n", err.c_str());
      fs::remove(path);
      return false;
    }
    if (s.add_item(0, "/music/a.mp3", "Track A", err)) {
      fprintf(stderr, "FAIL favorites duplicate item accepted\n");
      fs::remove(path);
      return false;
    }
  }
  FavoritesStore loaded(path);
  loaded.load();
  if (loaded.lists().size() != 9 || loaded.lists()[0].name != "List1" ||
      loaded.lists()[0].items.size() != 1 ||
      loaded.lists()[0].items[0].path != "/music/a.mp3" ||
      loaded.lists()[0].items[0].label != "Track A") {
    fprintf(stderr, "FAIL favorites reload mismatch\n");
    fs::remove(path);
    return false;
  }
  fs::remove(path);
  printf("ok favorites store lists/items/max 9/reload\n");
  return true;
}

bool test_async_prober() {
  AsyncProber prober;
  std::string good = std::string(FIXTURE_DIR) + "/test.ogg";
  std::string bad = std::string(FIXTURE_DIR) + "/does_not_exist.ogg";
  prober.request(good);
  prober.request(bad);
  ProbeResult rg;
  ProbeResult rb;
  bool got_g = false;
  bool got_b = false;
  for (int i = 0; i < 150 && !(got_g && got_b); ++i) {
    std::vector<std::pair<std::string, ProbeResult>> updates;
    prober.poll(updates);
    for (auto& u : updates) {
      if (u.first == good) {
        rg = u.second;
        got_g = true;
      }
      if (u.first == bad) {
        rb = u.second;
        got_b = true;
      }
    }
    if (!(got_g && got_b)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (!got_g || rg.unreadable || std::fabs(rg.duration - 1.0) > 0.05) {
    fprintf(stderr, "FAIL async prober good file\n");
    return false;
  }
  if (!got_b || !rb.unreadable) {
    fprintf(stderr, "FAIL async prober unreadable file\n");
    return false;
  }
  printf("ok async prober durations and unreadable detection\n");
  return true;
}

bool test_mp4_aac() {
  const char* files[] = {"test_aac.m4a", "test_aac.mp4", "test_h264.mp4"};
  for (const char* f : files) {
    std::string err;
    auto dec = open_decoder(fixture(f), err);
    if (!dec) {
      fprintf(stderr, "FAIL %s: open failed: %s\n", f, err.c_str());
      return false;
    }
    if (std::strcmp(dec->format_name(), "MP4 AAC") != 0) {
      fprintf(stderr, "FAIL %s: format %s\n", f, dec->format_name());
      return false;
    }
    std::vector<float> full;
    long frames = 0;
    if (!decode_all(*dec, full, frames) || frames < 1000 || rms(full) < 0.01) {
      fprintf(stderr, "FAIL %s: AAC decode failed (frames=%ld)\n", f, frames);
      return false;
    }
    std::string err2;
    auto dec2 = open_decoder(fixture(f), err2);
    if (!dec2 || !dec2->seek(0.4)) {
      fprintf(stderr, "FAIL %s: AAC seek failed\n", f);
      return false;
    }
    std::vector<float> seeked;
    long seek_frames = 0;
    if (!decode_all(*dec2, seeked, seek_frames) || seek_frames < 1000) {
      fprintf(stderr, "FAIL %s: AAC seek decode failed\n", f);
      return false;
    }
    printf("ok %-18s MP4 AAC frames=%ld\n", f, frames);
  }
  return true;
}

bool test_video_file(const char* file, VideoCodec expected, int w, int h) {
  std::string err;
  auto demux = open_video_demuxer(fixture(file), err);
  if (!demux) {
    fprintf(stderr, "FAIL %s: video demux: %s\n", file, err.c_str());
    return false;
  }
  if (demux->codec() != expected || demux->width() != w || demux->height() != h) {
    fprintf(stderr, "FAIL %s: codec/dims mismatch\n", file);
    return false;
  }
  auto dec = make_video_decoder();
  if (!dec || !dec->init(demux->codec(), demux->width(), demux->height(),
                         demux->codec_private(), err)) {
    fprintf(stderr, "FAIL %s: video decoder init: %s\n", file, err.c_str());
    return false;
  }
  VideoPacket pkt;
  std::vector<VideoFramePtr> out;
  int frames = 0;
  bool varied = false;
  while (demux->next_packet(pkt)) {
    out.clear();
    if (!dec->decode(pkt.data.data(), pkt.data.size(), pkt.pts, out)) {
      fprintf(stderr, "FAIL %s: video decode error\n", file);
      return false;
    }
    for (const VideoFramePtr& f : out) {
      if (!f || f->width != w || f->height != h || f->y.empty()) continue;
      ++frames;
      uint8_t mn = 255, mx = 0;
      for (size_t i = 0; i < f->y.size(); i += 97) {
        if (f->y[i] < mn) mn = f->y[i];
        if (f->y[i] > mx) mx = f->y[i];
      }
      if (mx > mn + 10) varied = true;
    }
  }
  if (frames < 5 || !varied) {
    fprintf(stderr, "FAIL %s: too few/varied video frames (%d)\n", file, frames);
    return false;
  }
  if (!demux->seek(0.4)) {
    fprintf(stderr, "FAIL %s: video seek failed\n", file);
    return false;
  }
  dec->reset();
  bool after_seek = false;
  while (demux->next_packet(pkt)) {
    out.clear();
    if (!dec->decode(pkt.data.data(), pkt.data.size(), pkt.pts, out)) break;
    if (!out.empty()) {
      after_seek = true;
      break;
    }
  }
  if (!after_seek) {
    fprintf(stderr, "FAIL %s: no frame after seek\n", file);
    return false;
  }
  printf("ok %-18s video frames=%d\n", file, frames);
  return true;
}

bool test_videos() {
  bool ok = true;
  if (!test_video_file("test_vp8.webm", VideoCodec::VP8, 160, 90)) ok = false;
  if (!test_video_file("test_vp9.webm", VideoCodec::VP9, 160, 90)) ok = false;
  if (!test_video_file("test_h264.mp4", VideoCodec::H264, 160, 90)) ok = false;
  if (!test_video_file("test_av1.webm", VideoCodec::AV1, 160, 90)) ok = false;
  return ok;
}

bool test_stats_store() {
  namespace fs = std::filesystem;
  std::string path =
      (fs::temp_directory_path() /
       ("xplay_stats_test_" +
        std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count()) +
        ".stats"))
          .string();
  {
    PlayStatsStore s(path);
    s.record_play("/music/a.mp3", "Track A");
    s.record_play("/music/b.mp3", "Track B");
    s.record_play("/music/a.mp3", "Track A better");
  }
  PlayStatsStore loaded(path);
  loaded.load();
  auto sorted = loaded.sorted();
  if (sorted.size() != 2 || sorted[0].path != "/music/a.mp3" ||
      sorted[0].count != 2 || sorted[0].label != "Track A better" ||
      sorted[1].count != 1) {
    fprintf(stderr, "FAIL stats store counts/order/reload\n");
    fs::remove(path);
    return false;
  }
  fs::remove(path);
  printf("ok stats store counts, sorting and reload\n");
  return true;
}

}  // namespace

int main() {
  bool ok = true;
  for (const Case& c : kCases) {
    if (!test_case(c)) ok = false;
  }
  if (!test_mp4_aac()) ok = false;
  if (!test_videos()) ok = false;
  if (!test_recursive_directory()) ok = false;
  if (!test_directory_view()) ok = false;
  if (!test_state_store()) ok = false;
  if (!test_favorites_store()) ok = false;
  if (!test_async_prober()) ok = false;
  if (!test_stats_store()) ok = false;
  return ok ? 0 : 1;
}
