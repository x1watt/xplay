#include "video_demux.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "mp4_parse.h"
#include "util.h"

namespace {

const uint64_t ID_EBML = 0x1A45DFA3;
const uint64_t ID_SEGMENT = 0x18538067;
const uint64_t ID_INFO = 0x1549A966;
const uint64_t ID_TRACKS = 0x1654AE6B;
const uint64_t ID_CLUSTER = 0x1F43B675;
const uint64_t ID_CUES = 0x1C53BB6B;
const uint64_t ID_TAGS = 0x1254C367;
const uint64_t ID_SEEKHEAD = 0x114D9B74;
const uint64_t ID_SEEK_ENTRY = 0x4DBB;
const uint64_t ID_SEEK_ID = 0x53AB;
const uint64_t ID_SEEK_POSITION = 0x53AC;
const uint64_t ID_CHAPTERS = 0x1043A770;
const uint64_t ID_ATTACHMENTS = 0x1941A469;

const uint64_t ID_TIMESTAMP_SCALE = 0x2AD7B1;
const uint64_t ID_DURATION = 0x4489;

const uint64_t ID_TRACK_ENTRY = 0xAE;
const uint64_t ID_TRACK_NUMBER = 0xD7;
const uint64_t ID_TRACK_TYPE = 0x83;
const uint64_t ID_CODEC_ID = 0x86;
const uint64_t ID_CODEC_PRIVATE = 0x63A2;
const uint64_t ID_VIDEO = 0xE0;
const uint64_t ID_PIXEL_WIDTH = 0xB0;
const uint64_t ID_PIXEL_HEIGHT = 0xBA;
const uint64_t ID_DISPLAY_WIDTH = 0x54B0;
const uint64_t ID_DISPLAY_HEIGHT = 0x54BA;

const uint64_t ID_CLUSTER_TIMESTAMP = 0xE7;
const uint64_t ID_SIMPLE_BLOCK = 0xA3;
const uint64_t ID_BLOCK_GROUP = 0xA0;
const uint64_t ID_BLOCK = 0xA1;

struct EbmlElement {
  uint64_t id = 0;
  uint64_t size = 0;
  int64_t data_pos = 0;
  bool unknown = false;
};

bool is_top_level(uint64_t id) {
  return id == ID_CLUSTER || id == ID_CUES || id == ID_TAGS || id == ID_SEEKHEAD ||
         id == ID_INFO || id == ID_TRACKS || id == ID_CHAPTERS ||
         id == ID_ATTACHMENTS || id == ID_EBML || id == ID_SEGMENT;
}

int read_vint_id(FILE* fp, uint64_t& value) {
  int first = fgetc(fp);
  if (first == EOF) return 0;
  if (first == 0) return -1;
  int len = 1;
  unsigned mask = 0x80;
  while (len <= 8 && !(first & mask)) {
    mask >>= 1;
    ++len;
  }
  if (len > 8) return -1;
  uint64_t v = (uint64_t)(unsigned char)first;
  for (int i = 1; i < len; ++i) {
    int b = fgetc(fp);
    if (b == EOF) return 0;
    v = (v << 8) | (uint64_t)(unsigned char)b;
  }
  value = v;
  return len;
}

int read_vint_size(FILE* fp, uint64_t& value, bool& unknown) {
  int first = fgetc(fp);
  if (first == EOF) return 0;
  if (first == 0) return -1;
  int len = 1;
  unsigned mask = 0x80;
  while (len <= 8 && !(first & mask)) {
    mask >>= 1;
    ++len;
  }
  if (len > 8) return -1;
  uint64_t v = (uint64_t)(unsigned char)first;
  for (int i = 1; i < len; ++i) {
    int b = fgetc(fp);
    if (b == EOF) return 0;
    v = (v << 8) | (uint64_t)(unsigned char)b;
  }
  v &= ~((uint64_t)1 << (7 * len));
  uint64_t all_ones = ((uint64_t)1 << (7 * len)) - 1;
  unknown = (v == all_ones);
  value = v;
  return len;
}

bool read_element(FILE* fp, EbmlElement& el, int64_t* start_pos = nullptr) {
  int64_t pos = x_ftell(fp);
  if (start_pos) *start_pos = pos;
  uint64_t id = 0;
  if (read_vint_id(fp, id) <= 0) return false;
  uint64_t size = 0;
  bool unknown = false;
  if (read_vint_size(fp, size, unknown) <= 0) return false;
  el.id = id;
  el.size = size;
  el.unknown = unknown;
  el.data_pos = x_ftell(fp);
  return true;
}

bool read_bytes(FILE* fp, size_t n, std::vector<uint8_t>& out) {
  out.resize(n);
  if (n == 0) return true;
  return fread(out.data(), 1, n, fp) == n;
}

uint64_t read_uint(FILE* fp, uint64_t size) {
  if (size == 0 || size > 8) return 0;
  uint8_t buf[8];
  if (fread(buf, 1, (size_t)size, fp) != (size_t)size) return 0;
  uint64_t v = 0;
  for (uint64_t i = 0; i < size; ++i) v = (v << 8) | buf[i];
  return v;
}

double read_float(FILE* fp, uint64_t size) {
  if (size == 4) {
    uint8_t b[4];
    if (fread(b, 1, 4, fp) != 4) return 0.0;
    uint32_t bits = rd_be32(b);
    float f = 0.0f;
    memcpy(&f, &bits, 4);
    return (double)f;
  }
  if (size == 8) {
    uint8_t b[8];
    if (fread(b, 1, 8, fp) != 8) return 0.0;
    uint64_t bits = rd_be64(b);
    double d = 0.0;
    memcpy(&d, &bits, 8);
    return d;
  }
  return 0.0;
}

std::string read_string(FILE* fp, uint64_t size) {
  if (size > 1024 * 1024) return std::string();
  std::vector<uint8_t> buf;
  if (!read_bytes(fp, (size_t)size, buf)) return std::string();
  size_t len = buf.size();
  while (len > 0 && buf[len - 1] == 0) --len;
  return std::string(reinterpret_cast<const char*>(buf.data()), len);
}

bool decode_mem_vint(const uint8_t* data, size_t size, size_t& pos, uint64_t& value,
                     int* out_len = nullptr) {
  if (pos >= size) return false;
  uint8_t first = data[pos];
  if (first == 0) return false;
  int len = 1;
  unsigned mask = 0x80;
  while (len <= 8 && !(first & mask)) {
    mask >>= 1;
    ++len;
  }
  if (len > 8 || pos + (size_t)len > size) return false;
  uint64_t v = first;
  for (int i = 1; i < len; ++i) v = (v << 8) | data[pos + (size_t)i];
  v &= ~((uint64_t)1 << (7 * len));
  pos += (size_t)len;
  value = v;
  if (out_len) *out_len = len;
  return true;
}

struct VTrack {
  uint64_t number = 0;
  int type = 0;
  std::string codec;
  std::vector<uint8_t> codec_private;
  int width = 0;
  int height = 0;
};

struct ClusterEntry {
  int64_t offset;
  int64_t timecode;
};

class MatroskaVideoDemuxer : public VideoDemuxer {
 public:
  ~MatroskaVideoDemuxer() override {
    if (fp_) fclose(fp_);
  }

  bool init(const std::string& path, std::string& error) {
    fp_ = fopen(path.c_str(), "rb");
    if (!fp_) {
      error = "cannot open video file";
      return false;
    }
    if (x_fseek(fp_, 0, SEEK_END) != 0) {
      error = "cannot read video file";
      return false;
    }
    int64_t file_size = x_ftell(fp_);
    if (file_size <= 0) {
      error = "empty video file";
      return false;
    }
    x_fseek(fp_, 0, SEEK_SET);
    EbmlElement header;
    if (!read_element(fp_, header) || header.id != ID_EBML || header.unknown) {
      error = "not a Matroska/WebM file";
      return false;
    }
    if (header.size > (uint64_t)file_size) return false;
    x_fseek(fp_, header.data_pos + (int64_t)header.size, SEEK_SET);
    bool found_segment = false;
    for (;;) {
      EbmlElement el;
      if (!read_element(fp_, el)) break;
      if (el.id == ID_SEGMENT) {
        segment_start_ = el.data_pos;
        segment_end_ = el.unknown
                           ? file_size
                           : std::min<int64_t>(file_size, el.data_pos + (int64_t)el.size);
        found_segment = true;
        break;
      }
      if (el.unknown) break;
      if (x_fseek(fp_, el.data_pos + (int64_t)el.size, SEEK_SET) != 0) break;
    }
    if (!found_segment) {
      error = "no Matroska segment";
      return false;
    }

    int64_t scan = segment_start_;
    for (int guard = 0; guard < 32 && scan < segment_end_; ++guard) {
      if (x_fseek(fp_, scan, SEEK_SET) != 0) break;
      int64_t el_start = 0;
      EbmlElement el;
      if (!read_element(fp_, el, &el_start)) break;
      if (el.id == ID_SEEKHEAD) {
        parse_seekhead(el);
        break;
      }
      if (el.id == ID_CLUSTER) {
        first_cluster_offset_ = el_start;
        break;
      }
      if (el.unknown) break;
      scan = el.data_pos + (int64_t)el.size;
    }
    auto parse_at = [&](uint64_t id, bool info, bool tracks) {
      auto it = seek_positions_.find(id);
      if (it == seek_positions_.end()) return;
      if (x_fseek(fp_, it->second, SEEK_SET) != 0) return;
      EbmlElement e;
      if (!read_element(fp_, e) || e.id != id) return;
      if (info) parse_info(e);
      if (tracks) parse_tracks(e);
    };
    parse_at(ID_INFO, true, false);
    parse_at(ID_TRACKS, false, true);
    if (tracks_.empty()) {
      int64_t pos = segment_start_;
      while (pos < segment_end_) {
        if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
        int64_t el_start = 0;
        EbmlElement el;
        if (!read_element(fp_, el, &el_start)) break;
        if (el.id == ID_INFO) parse_info(el);
        else if (el.id == ID_TRACKS) parse_tracks(el);
        else if (el.id == ID_CLUSTER) {
          if (first_cluster_offset_ < 0) first_cluster_offset_ = el_start;
          break;
        }
        if (el.unknown) break;
        int64_t next = el.data_pos + (int64_t)el.size;
        if (next <= pos) break;
        pos = next;
      }
    }
    if (first_cluster_offset_ < 0) {
      int64_t pos = segment_start_;
      while (pos < segment_end_) {
        if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
        int64_t el_start = 0;
        EbmlElement el;
        if (!read_element(fp_, el, &el_start)) break;
        if (el.id == ID_CLUSTER) {
          first_cluster_offset_ = el_start;
          break;
        }
        if (el.unknown) break;
        int64_t next = el.data_pos + (int64_t)el.size;
        if (next <= pos) break;
        pos = next;
      }
    }
    if (first_cluster_offset_ < 0) {
      error = "no video clusters found";
      return false;
    }

    for (const VTrack& t : tracks_) {
      if (t.type != 1) continue;
      if (t.codec == "V_VP8") {
        codec_ = VideoCodec::VP8;
      } else if (t.codec == "V_VP9") {
        codec_ = VideoCodec::VP9;
      } else if (t.codec == "V_MPEG4/ISO/AVC") {
        codec_ = VideoCodec::H264;
      } else if (t.codec == "V_AV1") {
        codec_ = VideoCodec::AV1;
      } else {
        continue;
      }
      track_number_ = t.number;
      codec_private_ = t.codec_private;
      width_ = t.width > 0 ? t.width : 0;
      height_ = t.height > 0 ? t.height : 0;
      found_video_ = true;
      break;
    }
    if (!found_video_) {
      error = "no supported video track";
      return false;
    }
    if (width_ <= 0 || height_ <= 0) {
      width_ = 320;
      height_ = 180;
    }
    if (duration_units_ > 0.0) {
      duration_ = duration_units_ * (double)timestamp_scale_ns_ / 1e9;
    }
    if (x_fseek(fp_, first_cluster_offset_, SEEK_SET) != 0) {
      error = "cannot seek video";
      return false;
    }
    return true;
  }

  VideoCodec codec() const override { return codec_; }
  int width() const override { return width_; }
  int height() const override { return height_; }
  const std::vector<uint8_t>& codec_private() const override { return codec_private_; }
  double duration() const override { return duration_; }

  bool seek(double seconds) override {
    if (seconds < 0.0) seconds = 0.0;
    queue_.clear();
    in_cluster_ = false;
    cluster_unknown_ = false;
    file_eof_ = false;
    if (clusters_.empty() && !build_cluster_index()) return false;
    int64_t target_ns = (int64_t)(seconds * 1e9);
    size_t start_idx = 0;
    for (size_t i = 0; i < clusters_.size(); ++i) {
      int64_t c_ns = (int64_t)((double)clusters_[i].timecode * (double)timestamp_scale_ns_);
      if (c_ns <= target_ns) start_idx = i;
      else break;
    }
    if (x_fseek(fp_, clusters_[start_idx].offset, SEEK_SET) != 0) return false;
    seek_min_pts_ = -1.0;
    return true;
  }

  bool next_packet(VideoPacket& out) override {
    for (;;) {
      while (!queue_.empty()) {
        VideoPacket p = std::move(queue_.front());
        queue_.pop_front();
        if (seek_min_pts_ >= 0.0) {
          if (p.pts < seek_min_pts_) continue;
          seek_min_pts_ = -1.0;
        }
        out = std::move(p);
        return true;
      }
      if (file_eof_) return false;
      if (!pump_one_packet()) return false;
    }
  }

 private:
  void parse_seekhead(const EbmlElement& el) {
    if (el.unknown) return;
    int64_t end = el.data_pos + (int64_t)el.size;
    int64_t pos = el.data_pos;
    while (pos < end) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      EbmlElement c;
      if (!read_element(fp_, c)) break;
      if (c.id == ID_SEEK_ENTRY && !c.unknown) {
        uint64_t sid = 0;
        int64_t spos = -1;
        int64_t cend = c.data_pos + (int64_t)c.size;
        int64_t cpos = c.data_pos;
        while (cpos < cend) {
          if (x_fseek(fp_, cpos, SEEK_SET) != 0) break;
          EbmlElement d;
          if (!read_element(fp_, d)) break;
          if (d.id == ID_SEEK_ID && !d.unknown && d.size >= 1 && d.size <= 4) {
            std::vector<uint8_t> buf;
            if (read_bytes(fp_, (size_t)d.size, buf)) {
              for (uint8_t b : buf) sid = (sid << 8) | b;
            }
          } else if (d.id == ID_SEEK_POSITION && !d.unknown) {
            spos = (int64_t)read_uint(fp_, d.size);
          }
          if (d.unknown) break;
          cpos = d.data_pos + (int64_t)d.size;
        }
        if (spos >= 0) seek_positions_[sid] = segment_start_ + spos;
      }
      if (c.unknown) break;
      pos = c.data_pos + (int64_t)c.size;
    }
  }

  bool build_cluster_index() {
    clusters_.clear();
    int64_t pos = first_cluster_offset_ >= 0 ? first_cluster_offset_ : segment_start_;
    while (pos < segment_end_) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      int64_t el_start = 0;
      EbmlElement el;
      if (!read_element(fp_, el, &el_start)) break;
      if (el.id == ID_CLUSTER) {
        int64_t cluster_tc = 0;
        int64_t next_pos = 0;
        bool have_next = false;
        if (el.unknown) {
          int64_t cpos = el.data_pos;
          while (cpos < segment_end_) {
            if (x_fseek(fp_, cpos, SEEK_SET) != 0) break;
            int64_t child_start = 0;
            EbmlElement c;
            if (!read_element(fp_, c, &child_start)) {
              cpos = segment_end_;
              break;
            }
            if (is_top_level(c.id)) {
              next_pos = child_start;
              have_next = true;
              break;
            }
            if (c.id == ID_CLUSTER_TIMESTAMP && !c.unknown) {
              cluster_tc = (int64_t)read_uint(fp_, c.size);
              cpos = c.data_pos + (int64_t)c.size;
            } else {
              if (c.unknown) {
                cpos = segment_end_;
                break;
              }
              cpos = c.data_pos + (int64_t)c.size;
            }
          }
          clusters_.push_back({el_start, cluster_tc});
          if (!have_next) break;
          pos = next_pos;
          continue;
        } else {
          int64_t cend = std::min<int64_t>(segment_end_, el.data_pos + (int64_t)el.size);
          int64_t cpos = el.data_pos;
          while (cpos < cend) {
            if (x_fseek(fp_, cpos, SEEK_SET) != 0) break;
            EbmlElement c;
            if (!read_element(fp_, c)) break;
            if (c.id == ID_CLUSTER_TIMESTAMP && !c.unknown) {
              cluster_tc = (int64_t)read_uint(fp_, c.size);
              break;
            }
            if (c.unknown) break;
            cpos = c.data_pos + (int64_t)c.size;
          }
          clusters_.push_back({el_start, cluster_tc});
          pos = cend;
          continue;
        }
      }
      if (el.unknown) break;
      int64_t next = el.data_pos + (int64_t)el.size;
      if (next <= pos) break;
      pos = next;
    }
    return !clusters_.empty();
  }

  void parse_info(const EbmlElement& el) {
    if (el.unknown) return;
    int64_t end = el.data_pos + (int64_t)el.size;
    int64_t pos = el.data_pos;
    while (pos < end) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      EbmlElement c;
      if (!read_element(fp_, c)) break;
      if (c.id == ID_TIMESTAMP_SCALE && !c.unknown) {
        uint64_t v = read_uint(fp_, c.size);
        if (v > 0) timestamp_scale_ns_ = (int64_t)v;
      } else if (c.id == ID_DURATION && !c.unknown) {
        duration_units_ = read_float(fp_, c.size);
      }
      if (c.unknown) break;
      pos = c.data_pos + (int64_t)c.size;
    }
  }

  void parse_video(const EbmlElement& el, VTrack& t) {
    if (el.unknown) return;
    int64_t end = el.data_pos + (int64_t)el.size;
    int64_t pos = el.data_pos;
    while (pos < end) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      EbmlElement c;
      if (!read_element(fp_, c)) break;
      if (c.id == ID_PIXEL_WIDTH && !c.unknown) {
        t.width = (int)read_uint(fp_, c.size);
      } else if (c.id == ID_PIXEL_HEIGHT && !c.unknown) {
        t.height = (int)read_uint(fp_, c.size);
      } else if (c.id == ID_DISPLAY_WIDTH && !c.unknown) {
        int v = (int)read_uint(fp_, c.size);
        if (t.width <= 0) t.width = v;
      } else if (c.id == ID_DISPLAY_HEIGHT && !c.unknown) {
        int v = (int)read_uint(fp_, c.size);
        if (t.height <= 0) t.height = v;
      }
      if (c.unknown) break;
      pos = c.data_pos + (int64_t)c.size;
    }
  }

  void parse_track_entry(const EbmlElement& el, VTrack& t) {
    if (el.unknown) return;
    int64_t end = el.data_pos + (int64_t)el.size;
    int64_t pos = el.data_pos;
    while (pos < end) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      EbmlElement c;
      if (!read_element(fp_, c)) break;
      if (c.id == ID_TRACK_NUMBER && !c.unknown) {
        t.number = read_uint(fp_, c.size);
      } else if (c.id == ID_TRACK_TYPE && !c.unknown) {
        t.type = (int)read_uint(fp_, c.size);
      } else if (c.id == ID_CODEC_ID && !c.unknown) {
        t.codec = read_string(fp_, c.size);
      } else if (c.id == ID_CODEC_PRIVATE && !c.unknown) {
        if (c.size <= 16u * 1024u * 1024u) read_bytes(fp_, (size_t)c.size, t.codec_private);
      } else if (c.id == ID_VIDEO) {
        parse_video(c, t);
      }
      if (c.unknown) break;
      pos = c.data_pos + (int64_t)c.size;
    }
  }

  void parse_tracks(const EbmlElement& el) {
    if (el.unknown) return;
    int64_t end = el.data_pos + (int64_t)el.size;
    int64_t pos = el.data_pos;
    while (pos < end) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      EbmlElement c;
      if (!read_element(fp_, c)) break;
      if (c.id == ID_TRACK_ENTRY) {
        VTrack t;
        parse_track_entry(c, t);
        tracks_.push_back(t);
      }
      if (c.unknown) break;
      pos = c.data_pos + (int64_t)c.size;
    }
  }

  bool parse_block(const uint8_t* data, size_t size, int64_t block_ts_units) {
    size_t pos = 0;
    uint64_t track_num = 0;
    if (!decode_mem_vint(data, size, pos, track_num)) return false;
    if (pos + 3 > size) return false;
    int16_t rel = (int16_t)rd_be16(data + pos);
    pos += 2;
    uint8_t flags = data[pos++];
    int lacing = (flags >> 1) & 0x03;
    bool keyframe = (flags & 0x80) != 0;
    int frames = 1;
    std::vector<uint32_t> sizes;
    if (lacing == 0) {
      if (pos > size) return false;
      sizes.push_back((uint32_t)(size - pos));
    } else if (lacing == 1) {
      if (pos >= size) return false;
      frames = data[pos++] + 1;
      uint64_t total = 0;
      for (int i = 0; i < frames - 1; ++i) {
        uint64_t sz = 0;
        for (;;) {
          if (pos >= size) return false;
          uint8_t b = data[pos++];
          sz += b;
          if (b < 255) break;
        }
        if (sz > size - pos) return false;
        sizes.push_back((uint32_t)sz);
        total += sz;
      }
      if (total > size - pos) return false;
      sizes.push_back((uint32_t)((size - pos) - total));
    } else if (lacing == 2) {
      if (pos >= size) return false;
      frames = data[pos++] + 1;
      size_t rem = size - pos;
      if (frames <= 0 || rem % (size_t)frames != 0) return false;
      uint32_t each = (uint32_t)(rem / (size_t)frames);
      for (int i = 0; i < frames; ++i) sizes.push_back(each);
    } else {
      if (pos >= size) return false;
      frames = data[pos++] + 1;
      uint64_t prev = 0;
      uint64_t total = 0;
      for (int i = 0; i < frames - 1; ++i) {
        uint64_t raw = 0;
        int len = 0;
        if (!decode_mem_vint(data, size, pos, raw, &len)) return false;
        if (i == 0) {
          prev = raw;
        } else {
          int64_t bias = ((int64_t)1 << (7 * len - 1)) - 1;
          int64_t diff = (int64_t)raw - bias;
          int64_t next = (int64_t)prev + diff;
          if (next < 0) return false;
          prev = (uint64_t)next;
        }
        if (prev > size - pos) return false;
        sizes.push_back((uint32_t)prev);
        total += prev;
      }
      if (total > size - pos) return false;
      sizes.push_back((uint32_t)((size - pos) - total));
    }
    double ts = ((double)block_ts_units + (double)rel) * (double)timestamp_scale_ns_ / 1e9;
    for (uint32_t sz : sizes) {
      if (pos + (size_t)sz > size) return false;
      if (track_num == track_number_ && sz > 0) {
        VideoPacket p;
        p.data.assign(data + pos, data + pos + sz);
        p.pts = ts;
        p.keyframe = keyframe;
        queue_.push_back(std::move(p));
      }
      pos += (size_t)sz;
    }
    return true;
  }

  bool pump_one_packet() {
    std::vector<uint8_t> block_buf;
    for (;;) {
      if (file_eof_) return false;
      if (!in_cluster_) {
        int64_t pos = x_ftell(fp_);
        if (pos < 0 || pos >= segment_end_) {
          file_eof_ = true;
          return false;
        }
        int64_t start = 0;
        EbmlElement el;
        if (!read_element(fp_, el, &start)) {
          file_eof_ = true;
          return false;
        }
        if (el.id == ID_CLUSTER) {
          in_cluster_ = true;
          cluster_unknown_ = el.unknown;
          cluster_end_ = el.unknown
                            ? segment_end_
                            : std::min<int64_t>(segment_end_, el.data_pos + (int64_t)el.size);
          cluster_tc_ = 0;
          continue;
        }
        if (el.unknown) {
          file_eof_ = true;
          return false;
        }
        int64_t next = el.data_pos + (int64_t)el.size;
        if (next <= pos) {
          file_eof_ = true;
          return false;
        }
        if (x_fseek(fp_, next, SEEK_SET) != 0) {
          file_eof_ = true;
          return false;
        }
        continue;
      }

      int64_t pos = x_ftell(fp_);
      if (!cluster_unknown_ && pos >= cluster_end_) {
        in_cluster_ = false;
        continue;
      }
      if (pos < 0 || pos >= segment_end_) {
        file_eof_ = true;
        return false;
      }
      int64_t start = 0;
      EbmlElement el;
      if (!read_element(fp_, el, &start)) {
        file_eof_ = true;
        return false;
      }
      if (cluster_unknown_ && is_top_level(el.id)) {
        in_cluster_ = false;
        if (x_fseek(fp_, start, SEEK_SET) != 0) {
          file_eof_ = true;
          return false;
        }
        continue;
      }
      if (el.id == ID_CLUSTER_TIMESTAMP && !el.unknown) {
        cluster_tc_ = (int64_t)read_uint(fp_, el.size);
      } else if (el.id == ID_SIMPLE_BLOCK && !el.unknown) {
        if (el.size > 64u * 1024u * 1024u) {
          file_eof_ = true;
          return false;
        }
        if (!read_bytes(fp_, (size_t)el.size, block_buf)) {
          file_eof_ = true;
          return false;
        }
        size_t before = queue_.size();
        parse_block(block_buf.data(), block_buf.size(), cluster_tc_);
        if (queue_.size() > before) return true;
      } else if (el.id == ID_BLOCK_GROUP) {
        if (el.unknown) {
          file_eof_ = true;
          return false;
        }
        int64_t gend = std::min<int64_t>(cluster_end_, el.data_pos + (int64_t)el.size);
        int64_t gpos = el.data_pos;
        bool have_block = false;
        while (gpos < gend) {
          if (x_fseek(fp_, gpos, SEEK_SET) != 0) break;
          EbmlElement c;
          if (!read_element(fp_, c)) break;
          if (c.id == ID_BLOCK && !c.unknown) {
            if (c.size <= 64u * 1024u * 1024u && read_bytes(fp_, (size_t)c.size, block_buf)) {
              have_block = true;
            }
          }
          if (c.unknown) break;
          gpos = c.data_pos + (int64_t)c.size;
        }
        if (have_block) {
          size_t before = queue_.size();
          parse_block(block_buf.data(), block_buf.size(), cluster_tc_);
          if (queue_.size() > before) return true;
        }
      }
      if (el.unknown) {
        file_eof_ = true;
        return false;
      }
      int64_t next = el.data_pos + (int64_t)el.size;
      if (next <= pos) {
        file_eof_ = true;
        return false;
      }
      if (x_fseek(fp_, next, SEEK_SET) != 0) {
        file_eof_ = true;
        return false;
      }
    }
  }

  FILE* fp_ = nullptr;
  int64_t segment_start_ = 0;
  int64_t segment_end_ = 0;
  int64_t timestamp_scale_ns_ = 1000000;
  double duration_units_ = 0.0;
  double duration_ = 0.0;
  std::vector<VTrack> tracks_;
  std::vector<ClusterEntry> clusters_;
  std::unordered_map<uint64_t, int64_t> seek_positions_;
  int64_t first_cluster_offset_ = -1;
  bool found_video_ = false;
  VideoCodec codec_ = VideoCodec::VP8;
  uint64_t track_number_ = 0;
  std::vector<uint8_t> codec_private_;
  int width_ = 0;
  int height_ = 0;
  bool in_cluster_ = false;
  bool cluster_unknown_ = false;
  int64_t cluster_end_ = 0;
  int64_t cluster_tc_ = 0;
  std::deque<VideoPacket> queue_;
  bool file_eof_ = false;
  double seek_min_pts_ = -1.0;
};

class Mp4VideoDemuxer : public VideoDemuxer {
 public:
  ~Mp4VideoDemuxer() override {
    if (fp_) fclose(fp_);
  }

  bool init(const std::string& path, std::string& error) {
    std::vector<Mp4Track> tracks;
    if (!parse_mp4(path, tracks, error)) return false;
    const Mp4Track* chosen = nullptr;
    for (const Mp4Track& t : tracks) {
      if (t.handler == "vide" &&
          (t.codec == "avc1" || t.codec == "avc3") &&
          !t.codec_private.empty() && !t.samples.empty()) {
        chosen = &t;
        break;
      }
    }
    if (!chosen) {
      error = "MP4 video requires an H.264 (avc1) video track";
      return false;
    }
    track_ = *chosen;
    fp_ = fopen(path.c_str(), "rb");
    if (!fp_) {
      error = "cannot open MP4 file";
      return false;
    }
    width_ = track_.width > 0 ? track_.width : 640;
    height_ = track_.height > 0 ? track_.height : 360;
    duration_ = track_.duration;
    codec_ = VideoCodec::H264;
    index_ = 0;
    return true;
  }

  VideoCodec codec() const override { return codec_; }
  int width() const override { return width_; }
  int height() const override { return height_; }
  const std::vector<uint8_t>& codec_private() const override { return track_.codec_private; }
  double duration() const override { return duration_; }

  bool seek(double seconds) override {
    if (track_.samples.empty()) return false;
    size_t best = 0;
    bool found = false;
    for (size_t i = 0; i < track_.samples.size(); ++i) {
      if (track_.samples[i].key && track_.samples[i].pts <= seconds + 0.001) {
        best = i;
        found = true;
      } else if (track_.samples[i].pts > seconds + 0.001) {
        if (found) break;
      }
    }
    if (!found) {
      for (size_t i = 0; i < track_.samples.size(); ++i) {
        if (track_.samples[i].key) {
          best = i;
          found = true;
          break;
        }
      }
      if (!found) best = 0;
    }
    index_ = best;
    return true;
  }

  bool next_packet(VideoPacket& out) override {
    if (index_ >= track_.samples.size()) return false;
    const Mp4Sample& s = track_.samples[index_++];
    if (!read_mp4_sample(fp_, s, buf_)) return false;
    out.data = buf_;
    out.pts = s.pts;
    out.keyframe = s.key;
    return true;
  }

 private:
  FILE* fp_ = nullptr;
  Mp4Track track_;
  VideoCodec codec_ = VideoCodec::H264;
  int width_ = 0;
  int height_ = 0;
  double duration_ = 0.0;
  size_t index_ = 0;
  std::vector<uint8_t> buf_;
};

bool read_magic(const std::string& path, unsigned char* buf, size_t n, size_t& got) {
  got = 0;
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) return false;
  got = fread(buf, 1, n, fp);
  fclose(fp);
  return true;
}

}  // namespace

std::unique_ptr<VideoDemuxer> open_video_demuxer(const std::string& path,
                                                 std::string& error) {
  unsigned char head[16] = {0};
  size_t got = 0;
  if (!read_magic(path, head, sizeof(head), got)) {
    error = "cannot open file";
    return nullptr;
  }
  if (got >= 4 && memcmp(head, "\x1A\x45\xDF\xA3", 4) == 0) {
    auto d = std::make_unique<MatroskaVideoDemuxer>();
    if (!d->init(path, error)) return nullptr;
    return d;
  }
  if (got >= 8 && memcmp(head + 4, "ftyp", 4) == 0) {
    auto d = std::make_unique<Mp4VideoDemuxer>();
    if (!d->init(path, error)) return nullptr;
    return d;
  }
  error = "no video track";
  return nullptr;
}

bool file_has_video(const std::string& path) {
  unsigned char head[16] = {0};
  size_t got = 0;
  if (!read_magic(path, head, sizeof(head), got)) return false;
  if (got >= 4 && memcmp(head, "\x1A\x45\xDF\xA3", 4) == 0) return true;
  if (got >= 8 && memcmp(head + 4, "ftyp", 4) == 0) return true;
  return false;
}
