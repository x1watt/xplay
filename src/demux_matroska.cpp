#include "decoder_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include <opus.h>
#include <vorbis/codec.h>

#include "metadata.h"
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
const uint64_t ID_TITLE = 0x7BA9;

const uint64_t ID_TRACK_ENTRY = 0xAE;
const uint64_t ID_TRACK_NUMBER = 0xD7;
const uint64_t ID_TRACK_TYPE = 0x83;
const uint64_t ID_CODEC_ID = 0x86;
const uint64_t ID_CODEC_PRIVATE = 0x63A2;
const uint64_t ID_CODEC_DELAY = 0x56AA;
const uint64_t ID_SEEK_PRE_ROLL = 0x56BB;
const uint64_t ID_AUDIO = 0xE1;
const uint64_t ID_SAMPLING_FREQ = 0xB5;
const uint64_t ID_CHANNELS = 0x9F;
const uint64_t ID_BIT_DEPTH = 0x6264;

const uint64_t ID_CLUSTER_TIMESTAMP = 0xE7;
const uint64_t ID_SIMPLE_BLOCK = 0xA3;
const uint64_t ID_BLOCK_GROUP = 0xA0;
const uint64_t ID_BLOCK = 0xA1;
const uint64_t ID_BLOCK_DURATION = 0x9B;
const uint64_t ID_REFERENCE_BLOCK = 0xFB;
const uint64_t ID_DISCARD_PADDING = 0x75A2;

const uint64_t ID_TAG = 0x7373;
const uint64_t ID_SIMPLE_TAG = 0x67C8;
const uint64_t ID_TAG_NAME = 0x45A3;
const uint64_t ID_TAG_STRING = 0x4487;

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

struct MtTrack {
  uint64_t number = 0;
  int type = 0;
  std::string codec;
  std::vector<uint8_t> codec_private;
  int channels = 0;
  double sample_rate = 0.0;
  int bit_depth = 0;
  uint64_t codec_delay = 0;
  uint64_t seek_pre_roll = 0;
};

struct ClusterEntry {
  int64_t offset;
  int64_t timecode;
};

struct Packet {
  std::vector<uint8_t> data;
  int64_t timestamp_ns;
  bool keyframe;
};

class MatroskaDecoder : public Decoder {
 public:
  ~MatroskaDecoder() override { cleanup(); }

  bool init(const std::string& path, std::string& error);

  const char* format_name() const override {
    if (is_webm_style_) return "WebM/Matroska";
    return "Matroska";
  }
  AudioSpec spec() const override { return spec_; }
  TrackMeta meta() const override { return meta_; }
  bool seek(double seconds) override;
  int read(float* out, size_t max_frames) override;

 private:
  void cleanup();
  bool parse_info(const EbmlElement& el);
  void parse_seekhead(const EbmlElement& el);
  bool build_cluster_index();
  bool parse_tracks(const EbmlElement& el);
  bool parse_tags(const EbmlElement& el);
  bool parse_tag(const EbmlElement& el);
  bool parse_track_entry(const EbmlElement& el, MtTrack& track);
  bool parse_audio(const EbmlElement& el, MtTrack& track);
  bool parse_tag_simple(const EbmlElement& el, std::string& name, std::string& value);
  bool init_codec(std::string& error);
  bool init_vorbis_codec(std::string& error);
  bool init_opus_codec(std::string& error);
  bool next_queued_packet();
  bool pump_one_packet();
  bool parse_block(const uint8_t* data, size_t size, int64_t block_ts_units);
  void append_pcm(const float* src, size_t frames);
  size_t pending_frames() const;
  void decode_packet(const Packet& pkt);
  void decode_vorbis_packet(const Packet& pkt);
  void decode_opus_packet(const Packet& pkt);

  FILE* fp_ = nullptr;
  bool is_webm_style_ = false;
  int64_t segment_start_ = 0;
  int64_t segment_end_ = 0;
  int64_t timestamp_scale_ns_ = 1000000;
  double info_duration_units_ = 0.0;
  bool have_duration_ = false;
  std::string info_title_;
  std::vector<MtTrack> tracks_;
  std::vector<ClusterEntry> clusters_;
  std::unordered_map<uint64_t, int64_t> seek_positions_;
  int64_t first_cluster_offset_ = -1;
  uint64_t selected_track_ = 0;
  int audio_codec_found_ = 0;
  std::string unsupported_audio_codec_;

  AudioSpec spec_;
  TrackMeta meta_;
  bool vorbis_mode_ = false;

  vorbis_info vi_{};
  vorbis_comment vc_{};
  vorbis_dsp_state vd_{};
  vorbis_block vb_{};
  bool vi_inited_ = false;
  bool vc_inited_ = false;
  bool vd_inited_ = false;
  bool vb_inited_ = false;

  OpusDecoder* opus_ = nullptr;
  uint64_t packet_counter_ = 0;

  bool in_cluster_ = false;
  bool cluster_unknown_ = false;
  int64_t cluster_end_ = 0;
  int64_t cluster_tc_ = 0;

  std::deque<Packet> queue_;
  bool file_eof_ = false;
  bool pending_seek_ = false;
  int64_t seek_target_ns_ = 0;
  size_t discard_head_frames_ = 0;
  bool eof_ = false;

  std::vector<float> pending_;
  std::vector<float> temp_;
  size_t pending_start_ = 0;
};

bool MatroskaDecoder::parse_info(const EbmlElement& el) {
  if (el.unknown) return true;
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
      info_duration_units_ = read_float(fp_, c.size);
      have_duration_ = info_duration_units_ > 0;
    } else if (c.id == ID_TITLE && !c.unknown) {
      info_title_ = read_string(fp_, c.size);
    }
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_audio(const EbmlElement& el, MtTrack& track) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_SAMPLING_FREQ && !c.unknown) {
      track.sample_rate = read_float(fp_, c.size);
    } else if (c.id == ID_CHANNELS && !c.unknown) {
      track.channels = (int)read_uint(fp_, c.size);
    } else if (c.id == ID_BIT_DEPTH && !c.unknown) {
      track.bit_depth = (int)read_uint(fp_, c.size);
    }
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_track_entry(const EbmlElement& el, MtTrack& track) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_TRACK_NUMBER && !c.unknown) {
      track.number = read_uint(fp_, c.size);
    } else if (c.id == ID_TRACK_TYPE && !c.unknown) {
      track.type = (int)read_uint(fp_, c.size);
    } else if (c.id == ID_CODEC_ID && !c.unknown) {
      track.codec = read_string(fp_, c.size);
    } else if (c.id == ID_CODEC_PRIVATE && !c.unknown) {
      if (c.size <= 16u * 1024u * 1024u) read_bytes(fp_, (size_t)c.size, track.codec_private);
    } else if (c.id == ID_CODEC_DELAY && !c.unknown) {
      track.codec_delay = read_uint(fp_, c.size);
    } else if (c.id == ID_SEEK_PRE_ROLL && !c.unknown) {
      track.seek_pre_roll = read_uint(fp_, c.size);
    } else if (c.id == ID_AUDIO) {
      parse_audio(c, track);
    }
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_tracks(const EbmlElement& el) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_TRACK_ENTRY) {
      MtTrack t;
      parse_track_entry(c, t);
      tracks_.push_back(t);
    }
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_tag_simple(const EbmlElement& el, std::string& name,
                                       std::string& value) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_TAG_NAME && !c.unknown) name = read_string(fp_, c.size);
    else if (c.id == ID_TAG_STRING && !c.unknown) value = read_string(fp_, c.size);
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_tag(const EbmlElement& el) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_SIMPLE_TAG) {
      std::string name, value;
      parse_tag_simple(c, name, value);
      if (!name.empty() && !value.empty()) set_meta_field(meta_, name, value);
    }
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

bool MatroskaDecoder::parse_tags(const EbmlElement& el) {
  if (el.unknown) return true;
  int64_t end = el.data_pos + (int64_t)el.size;
  int64_t pos = el.data_pos;
  while (pos < end) {
    if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
    EbmlElement c;
    if (!read_element(fp_, c)) break;
    if (c.id == ID_TAG) parse_tag(c);
    if (c.unknown) break;
    pos = c.data_pos + (int64_t)c.size;
  }
  return true;
}

void MatroskaDecoder::parse_seekhead(const EbmlElement& el) {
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

bool MatroskaDecoder::build_cluster_index() {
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

bool MatroskaDecoder::init(const std::string& path, std::string& error) {
  fp_ = fopen(path.c_str(), "rb");
  if (!fp_) {
    error = "cannot open file";
    return false;
  }
  if (x_fseek(fp_, 0, SEEK_END) != 0) {
    error = "cannot read file";
    return false;
  }
  int64_t file_size = x_ftell(fp_);
  if (file_size <= 0) {
    error = "empty file";
    return false;
  }
  if (x_fseek(fp_, 0, SEEK_SET) != 0) {
    error = "seek failed";
    return false;
  }

  EbmlElement header;
  if (!read_element(fp_, header) || header.id != ID_EBML || header.unknown) {
    error = "invalid EBML header";
    return false;
  }
  if (header.size > (uint64_t)file_size) {
    error = "invalid EBML header size";
    return false;
  }
  if (x_fseek(fp_, header.data_pos + (int64_t)header.size, SEEK_SET) != 0) {
    error = "seek failed";
    return false;
  }

  bool found_segment = false;
  for (;;) {
    int64_t pos = x_ftell(fp_);
    EbmlElement el;
    if (!read_element(fp_, el)) break;
    if (el.id == ID_SEGMENT) {
      segment_start_ = el.data_pos;
      segment_end_ = el.unknown ? file_size : std::min<int64_t>(file_size, el.data_pos + (int64_t)el.size);
      found_segment = true;
      break;
    }
    if (el.unknown) break;
    if (x_fseek(fp_, el.data_pos + (int64_t)el.size, SEEK_SET) != 0) break;
    if (x_ftell(fp_) <= pos) break;
  }
  if (!found_segment) {
    error = "no Matroska segment found";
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
  auto parse_at = [&](uint64_t id, bool info, bool tracks, bool tags) {
    auto it = seek_positions_.find(id);
    if (it == seek_positions_.end()) return;
    if (x_fseek(fp_, it->second, SEEK_SET) != 0) return;
    EbmlElement e;
    if (!read_element(fp_, e) || e.id != id) return;
    if (info) parse_info(e);
    if (tracks) parse_tracks(e);
    if (tags) parse_tags(e);
  };
  parse_at(ID_INFO, true, false, false);
  parse_at(ID_TRACKS, false, true, false);
  parse_at(ID_TAGS, false, false, true);
  if (tracks_.empty()) {
    int64_t pos = segment_start_;
    while (pos < segment_end_) {
      if (x_fseek(fp_, pos, SEEK_SET) != 0) break;
      int64_t el_start = 0;
      EbmlElement el;
      if (!read_element(fp_, el, &el_start)) break;
      if (el.id == ID_INFO) parse_info(el);
      else if (el.id == ID_TRACKS) parse_tracks(el);
      else if (el.id == ID_TAGS) parse_tags(el);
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
    error = "no Matroska clusters found";
    return false;
  }

  for (const MtTrack& t : tracks_) {
    if (t.type != 2) continue;
    audio_codec_found_ = 1;
    if (t.codec == "A_OPUS" || t.codec == "A_VORBIS") {
      selected_track_ = t.number;
      if (t.codec == "A_OPUS") vorbis_mode_ = false;
      else vorbis_mode_ = true;
      break;
    }
    if (unsupported_audio_codec_.empty()) unsupported_audio_codec_ = t.codec;
  }
  if (selected_track_ == 0) {
    if (!unsupported_audio_codec_.empty()) {
      error = "unsupported Matroska audio codec '" + unsupported_audio_codec_ +
              "' (supported: A_OPUS, A_VORBIS)";
    } else {
      error = "no supported audio track found in Matroska file";
    }
    return false;
  }

  if (!init_codec(error)) return false;

  if (!info_title_.empty() && meta_.title.empty()) meta_.title = info_title_;
  if (have_duration_) {
    meta_.duration = info_duration_units_ * (double)timestamp_scale_ns_ / 1e9;
  }

  if (x_fseek(fp_, first_cluster_offset_, SEEK_SET) != 0) {
    error = "seek failed";
    return false;
  }
  return true;
}

bool MatroskaDecoder::init_vorbis_codec(std::string& error) {
  const MtTrack* track = nullptr;
  for (const MtTrack& t : tracks_) {
    if (t.number == selected_track_) track = &t;
  }
  if (!track) {
    error = "missing track";
    return false;
  }
  const std::vector<uint8_t>& priv = track->codec_private;
  if (priv.size() < 3) {
    error = "missing Vorbis codec private data";
    return false;
  }
  size_t p = 0;
  int header_count = priv[p++] + 1;
  if (header_count != 3) {
    error = "invalid Vorbis codec private data";
    return false;
  }
  std::vector<uint32_t> sizes;
  for (int i = 0; i < header_count - 1; ++i) {
    uint32_t sz = 0;
    for (;;) {
      if (p >= priv.size()) {
        error = "truncated Vorbis codec private data";
        return false;
      }
      uint8_t b = priv[p++];
      sz += b;
      if (b < 255) break;
      if (sz > 64u * 1024u * 1024u) {
        error = "invalid Vorbis header size";
        return false;
      }
    }
    sizes.push_back(sz);
  }
  std::vector<uint8_t> h1, h2, h3;
  auto take = [&](uint32_t sz, std::vector<uint8_t>& out) -> bool {
    if (sz > priv.size() - p) return false;
    out.assign(priv.begin() + (std::ptrdiff_t)p, priv.begin() + (std::ptrdiff_t)(p + sz));
    p += sz;
    return true;
  };
  if (!take(sizes[0], h1) || !take(sizes[1], h2)) {
    error = "truncated Vorbis codec private data";
    return false;
  }
  h3.assign(priv.begin() + (std::ptrdiff_t)p, priv.end());

  vorbis_info_init(&vi_);
  vi_inited_ = true;
  vorbis_comment_init(&vc_);
  vc_inited_ = true;
  std::vector<uint8_t>* hs[3] = {&h1, &h2, &h3};
  for (int i = 0; i < 3; ++i) {
    ogg_packet op{};
    op.packet = hs[i]->data();
    op.bytes = (long)hs[i]->size();
    op.b_o_s = (i == 0) ? 1 : 0;
    op.packetno = i;
    op.granulepos = 0;
    if (vorbis_synthesis_headerin(&vi_, &vc_, &op) < 0) {
      error = "invalid Vorbis headers in Matroska track";
      return false;
    }
  }
  spec_.channels = vi_.channels;
  spec_.sample_rate = (int)vi_.rate;
  if (spec_.channels < 1 || spec_.channels > 8 || spec_.sample_rate <= 0) {
    error = "unsupported Vorbis channel count or sample rate";
    return false;
  }
  if (vorbis_synthesis_init(&vd_, &vi_) != 0) {
    error = "cannot initialize Vorbis decoder";
    return false;
  }
  vd_inited_ = true;
  vorbis_block_init(&vd_, &vb_);
  vb_inited_ = true;
  const char* s = vorbis_comment_query(&vc_, "TITLE", 0);
  if (s && meta_.title.empty()) meta_.title = s;
  s = vorbis_comment_query(&vc_, "ARTIST", 0);
  if (s && meta_.artist.empty()) meta_.artist = s;
  s = vorbis_comment_query(&vc_, "ALBUM", 0);
  if (s && meta_.album.empty()) meta_.album = s;
  return true;
}

bool MatroskaDecoder::init_opus_codec(std::string& error) {
  const MtTrack* track = nullptr;
  for (const MtTrack& t : tracks_) {
    if (t.number == selected_track_) track = &t;
  }
  if (!track) {
    error = "missing track";
    return false;
  }
  int channels = track->channels > 0 ? track->channels : 2;
  if (channels < 1 || channels > 2) {
    error = "multichannel Opus is not supported";
    return false;
  }
  int err = 0;
  opus_ = opus_decoder_create(48000, channels, &err);
  if (!opus_ || err != OPUS_OK) {
    error = "cannot initialize Opus decoder";
    return false;
  }
  spec_.channels = channels;
  spec_.sample_rate = 48000;
  discard_head_frames_ = (size_t)llround((double)track->codec_delay * 48000.0 / 1e9);
  return true;
}

bool MatroskaDecoder::init_codec(std::string& error) {
  if (vorbis_mode_) return init_vorbis_codec(error);
  return init_opus_codec(error);
}

bool MatroskaDecoder::seek(double seconds) {
  if (seconds < 0) seconds = 0;
  if (meta_.duration > 0 && seconds > meta_.duration) seconds = meta_.duration;
  if (!fp_) return false;
  if (clusters_.empty() && !build_cluster_index()) return false;
  int64_t target_ns = (int64_t)(seconds * 1e9);
  size_t start_idx = 0;
  for (size_t i = 0; i < clusters_.size(); ++i) {
    int64_t c_ns = (int64_t)((double)clusters_[i].timecode * (double)timestamp_scale_ns_);
    if (c_ns <= target_ns) start_idx = i;
    else break;
  }
  queue_.clear();
  pending_.clear();
  pending_start_ = 0;
  discard_head_frames_ = 0;
  eof_ = false;
  file_eof_ = false;
  in_cluster_ = false;
  cluster_unknown_ = false;
  if (vorbis_mode_) {
    if (vb_inited_) {
      vorbis_block_clear(&vb_);
      vb_inited_ = false;
    }
    if (vd_inited_) {
      vorbis_dsp_clear(&vd_);
      vd_inited_ = false;
    }
    if (vorbis_synthesis_init(&vd_, &vi_) != 0) return false;
    vd_inited_ = true;
    vorbis_block_init(&vd_, &vb_);
    vb_inited_ = true;
  } else if (opus_) {
    opus_decoder_ctl(opus_, OPUS_RESET_STATE);
  }
  if (x_fseek(fp_, clusters_[start_idx].offset, SEEK_SET) != 0) return false;
  pending_seek_ = true;
  seek_target_ns_ = target_ns;
  return true;
}

bool MatroskaDecoder::parse_block(const uint8_t* data, size_t size, int64_t block_ts_units) {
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
  int64_t rel_ns = (int64_t)((double)rel * (double)timestamp_scale_ns_);
  int64_t base_ns = (int64_t)((double)block_ts_units * (double)timestamp_scale_ns_);
  for (uint32_t sz : sizes) {
    if (pos + (size_t)sz > size) return false;
    if (track_num == selected_track_ && sz > 0) {
      Packet p;
      p.data.assign(data + pos, data + pos + sz);
      p.timestamp_ns = base_ns + rel_ns;
      p.keyframe = keyframe;
      queue_.push_back(std::move(p));
    }
    pos += (size_t)sz;
  }
  return true;
}

bool MatroskaDecoder::pump_one_packet() {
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
        cluster_end_ = el.unknown ? segment_end_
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

bool MatroskaDecoder::next_queued_packet() {
  for (;;) {
    if (!queue_.empty()) {
      if (pending_seek_) {
        if (queue_.front().timestamp_ns < seek_target_ns_) {
          queue_.pop_front();
          continue;
        }
        pending_seek_ = false;
      }
      return true;
    }
    if (file_eof_) return false;
    if (!pump_one_packet()) {
      pending_seek_ = false;
      return false;
    }
  }
}

void MatroskaDecoder::append_pcm(const float* src, size_t frames) {
  if (frames == 0) return;
  const size_t ch = (size_t)spec_.channels;
  if (discard_head_frames_ > 0) {
    size_t skip = std::min(frames, discard_head_frames_);
    discard_head_frames_ -= skip;
    src += skip * ch;
    frames -= skip;
    if (frames == 0) return;
  }
  if (pending_start_ > 0 && pending_start_ * 2 >= pending_.size()) {
    pending_.erase(pending_.begin(), pending_.begin() + (std::ptrdiff_t)pending_start_);
    pending_start_ = 0;
  }
  pending_.insert(pending_.end(), src, src + frames * ch);
}

size_t MatroskaDecoder::pending_frames() const {
  return (pending_.size() - pending_start_) / (size_t)spec_.channels;
}

void MatroskaDecoder::decode_vorbis_packet(const Packet& pkt) {
  ogg_packet op{};
  op.packet = const_cast<unsigned char*>(pkt.data.data());
  op.bytes = (long)pkt.data.size();
  op.b_o_s = 0;
  op.e_o_s = 0;
  op.granulepos = -1;
  op.packetno = (ogg_int64_t)packet_counter_++;
  if (vorbis_synthesis(&vb_, &op) != 0) return;
  if (vorbis_synthesis_blockin(&vd_, &vb_) != 0) return;
  float** pcm = nullptr;
  int n = 0;
  const int ch = spec_.channels;
  while ((n = vorbis_synthesis_pcmout(&vd_, &pcm)) > 0) {
    temp_.resize((size_t)n * (size_t)ch);
    for (int c = 0; c < ch; ++c) {
      const float* src = pcm[c];
      for (int i = 0; i < n; ++i) temp_[(size_t)i * ch + c] = src[i];
    }
    append_pcm(temp_.data(), (size_t)n);
    vorbis_synthesis_read(&vd_, n);
  }
}

void MatroskaDecoder::decode_opus_packet(const Packet& pkt) {
  if (!opus_) return;
  const int ch = spec_.channels;
  temp_.resize((size_t)5760 * (size_t)ch);
  int n = opus_decode_float(opus_, pkt.data.data(), (opus_int32)pkt.data.size(),
                            temp_.data(), 5760, 0);
  if (n > 0) append_pcm(temp_.data(), (size_t)n);
}

void MatroskaDecoder::decode_packet(const Packet& pkt) {
  if (vorbis_mode_) decode_vorbis_packet(pkt);
  else decode_opus_packet(pkt);
}

int MatroskaDecoder::read(float* out, size_t max_frames) {
  size_t total = 0;
  const size_t ch = (size_t)spec_.channels;
  while (total < max_frames) {
    if (pending_frames() == 0) {
      if (eof_) break;
      if (!next_queued_packet()) {
        eof_ = true;
        break;
      }
      Packet p = std::move(queue_.front());
      queue_.pop_front();
      decode_packet(p);
      if (pending_frames() == 0) continue;
    }
    size_t avail = pending_frames();
    size_t take = std::min(avail, max_frames - total);
    memcpy(out + total * ch, pending_.data() + pending_start_,
           take * ch * sizeof(float));
    pending_start_ += take * ch;
    total += take;
    if (pending_start_ >= pending_.size()) {
      pending_.clear();
      pending_start_ = 0;
    }
  }
  return (int)total;
}

void MatroskaDecoder::cleanup() {
  if (vb_inited_) {
    vorbis_block_clear(&vb_);
    vb_inited_ = false;
  }
  if (vd_inited_) {
    vorbis_dsp_clear(&vd_);
    vd_inited_ = false;
  }
  if (vc_inited_) {
    vorbis_comment_clear(&vc_);
    vc_inited_ = false;
  }
  if (vi_inited_) {
    vorbis_info_clear(&vi_);
    vi_inited_ = false;
  }
  if (opus_) {
    opus_decoder_destroy(opus_);
    opus_ = nullptr;
  }
  if (fp_) {
    fclose(fp_);
    fp_ = nullptr;
  }
}

}  // namespace

std::unique_ptr<Decoder> make_matroska_decoder(const std::string& path,
                                               std::string& error) {
  auto d = std::make_unique<MatroskaDecoder>();
  if (!d->init(path, error)) return nullptr;
  return d;
}
