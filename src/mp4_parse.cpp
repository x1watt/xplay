#include "mp4_parse.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "util.h"

namespace {

struct Box {
  uint64_t start = 0;
  uint64_t data = 0;
  uint64_t end = 0;
  std::string type;
};

bool read_box(FILE* fp, uint64_t pos, uint64_t limit, Box& out) {
  if (pos > limit || limit - pos < 8) return false;
  if (fseek(fp, (long)pos, SEEK_SET) != 0) return false;
  uint8_t hdr[8];
  if (fread(hdr, 1, 8, fp) != 8) return false;
  uint64_t size = rd_be32(hdr);
  uint64_t header = 8;
  if (size == 1) {
    uint8_t ext[8];
    if (fread(ext, 1, 8, fp) != 8) return false;
    size = rd_be64(ext);
    header = 16;
  } else if (size == 0) {
    size = limit - pos;
  }
  if (size < header || size > limit - pos) return false;
  out.start = pos;
  out.data = pos + header;
  out.end = pos + size;
  out.type.assign(reinterpret_cast<const char*>(hdr + 4), 4);
  return out.end > pos;
}

bool find_child(FILE* fp, uint64_t start, uint64_t end, const char* type, Box& out) {
  uint64_t pos = start;
  while (pos < end) {
    Box b;
    if (!read_box(fp, pos, end, b)) return false;
    if (b.type == type) {
      out = b;
      return true;
    }
    pos = b.end;
  }
  return false;
}

bool read_payload(FILE* fp, const Box& b, std::vector<uint8_t>& out, uint64_t cap = 64ull * 1024ull * 1024ull) {
  uint64_t n = b.end - b.data;
  if (n > cap) return false;
  out.resize((size_t)n);
  if (n == 0) return true;
  if (fseek(fp, (long)b.data, SEEK_SET) != 0) return false;
  return fread(out.data(), 1, (size_t)n, fp) == (size_t)n;
}

uint32_t be32(const uint8_t* p) { return rd_be32(p); }
uint16_t be16(const uint8_t* p) { return rd_be16(p); }

size_t read_desc_len(const uint8_t* p, size_t size, size_t& pos) {
  size_t len = 0;
  while (pos < size && len < 4) {
    uint8_t b = p[pos++];
    len = (len << 7) | (b & 0x7f);
    if (!(b & 0x80)) break;
  }
  return len;
}

bool parse_esds(const uint8_t* p, size_t n, std::vector<uint8_t>& asc,
                uint8_t& object_type) {
  size_t pos = 4;
  bool found_asc = false;
  while (pos < n) {
    if (p[pos] != 0x03) break;
    ++pos;
    size_t es_len = read_desc_len(p, n, pos);
    size_t es_end = std::min(n, pos + es_len);
    if (pos + 3 > es_end) break;
    pos += 2;
    uint8_t flags = p[pos++];
    if (flags & 0x80) pos += 2;
    if (flags & 0x40) {
      if (pos >= es_end) break;
      pos += p[pos] + 1;
    }
    if (flags & 0x20) pos += 2;
    while (pos < es_end) {
      uint8_t tag = p[pos++];
      size_t len = read_desc_len(p, es_end, pos);
      size_t d_end = std::min(es_end, pos + len);
      if (tag == 0x04 && pos + 13 <= d_end) {
        object_type = p[pos];
        pos += 13;
        while (pos < d_end) {
          uint8_t t2 = p[pos++];
          size_t l2 = read_desc_len(p, d_end, pos);
          size_t e2 = std::min(d_end, pos + l2);
          if (t2 == 0x05) {
            asc.assign(p + pos, p + e2);
            found_asc = true;
          }
          pos = e2;
        }
      }
      pos = d_end;
    }
    pos = es_end;
  }
  return found_asc;
}

void parse_asc(const std::vector<uint8_t>& asc, int& sample_rate, int& channels) {
  sample_rate = 48000;
  channels = 2;
  if (asc.size() < 2) return;
  uint32_t bits = ((uint32_t)asc[0] << 8) | asc[1];
  int bitpos = 0;
  auto get = [&](int count) -> uint32_t {
    uint32_t v = 0;
    for (int i = 0; i < count; ++i) {
      int bytepos = bitpos / 8;
      int bit = 7 - (bitpos % 8);
      uint32_t b = bytepos < (int)asc.size() ? (asc[bytepos] >> bit) & 1 : 0;
      v = (v << 1) | b;
      ++bitpos;
    }
    return v;
  };
  int aot = (int)get(5);
  if (aot == 31) aot = 32 + (int)get(6);
  if (aot != 2) return;
  int freq_index = (int)get(4);
  static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000,
                                24000, 22050, 16000, 12000, 11025, 8000, 7350};
  if (freq_index < 13) sample_rate = rates[freq_index];
  else if (freq_index == 15) sample_rate = (int)get(24);
  int chan_cfg = (int)get(4);
  if (chan_cfg == 1) channels = 1;
  else if (chan_cfg == 2) channels = 2;
  (void)bits;
}

void parse_stsd(FILE* fp, const Box& box, Mp4Track& track) {
  std::vector<uint8_t> d;
  if (!read_payload(fp, box, d, 32ull * 1024ull * 1024ull)) return;
  if (d.size() < 16) return;
  size_t entry = 8;
  if (entry + 8 > d.size()) return;
  std::string format(reinterpret_cast<const char*>(d.data() + entry + 4), 4);
  track.codec = format;
  const uint8_t* payload = d.data() + entry + 8;
  size_t payload_len = d.size() - (entry + 8);
  if (track.handler == "vide") {
    if (payload_len >= 78) {
      track.width = be16(payload + 24);
      track.height = be16(payload + 26);
    }
    size_t pos = 78;
    while (pos + 8 <= payload_len) {
      uint32_t sz = be32(payload + pos);
      if (sz < 8 || pos + sz > payload_len) break;
      std::string type(reinterpret_cast<const char*>(payload + pos + 4), 4);
      if (type == "avcC") {
        track.codec_private.assign(payload + pos + 8, payload + pos + sz);
      }
      pos += sz;
    }
  } else if (track.handler == "soun") {
    if (payload_len >= 28) {
      track.channels = be16(payload + 16);
      track.sample_rate = (int)(be32(payload + 24) >> 16);
    }
    size_t pos = 28;
    if (payload_len >= 36) {
      uint16_t version = be16(payload + 8);
      if (version == 1) pos = 44;
      else if (version == 2) pos = 64;
    }
    while (pos + 8 <= payload_len) {
      uint32_t sz = be32(payload + pos);
      if (sz < 8 || pos + sz > payload_len) break;
      std::string type(reinterpret_cast<const char*>(payload + pos + 4), 4);
      if (type == "esds") {
        std::vector<uint8_t> asc;
        uint8_t otype = 0;
        if (parse_esds(payload + pos + 8, sz - 8, asc, otype)) {
          track.codec_private = asc;
        }
      }
      pos += sz;
    }
    if (!track.codec_private.empty()) {
      int sr = track.sample_rate, ch = track.channels;
      parse_asc(track.codec_private, sr, ch);
      if (sr > 0) track.sample_rate = sr;
      if (ch > 0) track.channels = ch;
    }
  }
}

bool parse_trak(FILE* fp, const Box& trak, Mp4Track& track) {
  Box tkhd;
  if (find_child(fp, trak.data, trak.end, "tkhd", tkhd)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, tkhd, d, 1024 * 1024) && d.size() >= 24) {
      int version = d[0];
      if (version == 1 && d.size() >= 24) track.id = be32(d.data() + 20);
      else track.id = be32(d.data() + 12);
    }
  }
  Box edts;
  if (find_child(fp, trak.data, trak.end, "edts", edts)) {
    Box elst;
    if (find_child(fp, edts.data, edts.end, "elst", elst)) {
      std::vector<uint8_t> d;
      if (read_payload(fp, elst, d, 1024 * 1024) && d.size() >= 8) {
        int version = d[0];
        uint32_t n = be32(d.data() + 4);
        size_t off = 8;
        if (n > 0) {
          if (version == 1 && off + 20 <= d.size()) {
            int64_t mt = (int64_t)rd_be64(d.data() + off + 8);
            if (mt > 0) track.trim_start_ticks = (uint64_t)mt;
          } else if (version == 0 && off + 12 <= d.size()) {
            int32_t mt = (int32_t)be32(d.data() + off + 4);
            if (mt > 0) track.trim_start_ticks = (uint64_t)mt;
          }
        }
      }
    }
  }
  Box mdia;
  if (!find_child(fp, trak.data, trak.end, "mdia", mdia)) return false;
  Box hdlr;
  if (find_child(fp, mdia.data, mdia.end, "hdlr", hdlr)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, hdlr, d, 1024 * 1024) && d.size() >= 12) {
      track.handler.assign(reinterpret_cast<const char*>(d.data() + 8), 4);
    }
  }
  Box mdhd;
  if (find_child(fp, mdia.data, mdia.end, "mdhd", mdhd)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, mdhd, d, 1024 * 1024) && d.size() >= 20) {
      int version = d[0];
      uint32_t timescale = 0;
      uint64_t duration = 0;
      if (version == 1 && d.size() >= 32) {
        timescale = be32(d.data() + 20);
        duration = rd_be64(d.data() + 24);
      } else if (d.size() >= 20) {
        timescale = be32(d.data() + 12);
        duration = be32(d.data() + 16);
      }
      track.timescale = timescale;
      if (timescale > 0 && duration > 0) {
        track.duration = (double)duration / (double)timescale;
      }
    }
  }
  Box minf;
  if (!find_child(fp, mdia.data, mdia.end, "minf", minf)) return false;
  Box stbl;
  if (!find_child(fp, minf.data, minf.end, "stbl", stbl)) return false;

  Box b;
  if (find_child(fp, stbl.data, stbl.end, "stsd", b)) parse_stsd(fp, b, track);

  std::vector<uint32_t> sample_sizes;
  uint32_t fixed_size = 0;
  uint32_t sample_count = 0;
  if (find_child(fp, stbl.data, stbl.end, "stsz", b)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, b, d, 128ull * 1024ull * 1024ull) && d.size() >= 12) {
      fixed_size = be32(d.data() + 4);
      sample_count = be32(d.data() + 8);
      if (fixed_size == 0) {
        if ((uint64_t)12 + (uint64_t)sample_count * 4 <= d.size()) {
          sample_sizes.resize(sample_count);
          const uint8_t* p = d.data() + 12;
          for (uint32_t i = 0; i < sample_count; ++i) {
            sample_sizes[i] = be32(p + (size_t)i * 4);
          }
        }
      } else {
        sample_sizes.assign(sample_count, fixed_size);
      }
    }
  }
  if (sample_count == 0 || sample_sizes.size() != sample_count) return false;

  std::vector<uint64_t> chunk_offsets;
  if (find_child(fp, stbl.data, stbl.end, "stco", b)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
      uint32_t n = be32(d.data() + 4);
      if ((uint64_t)8 + (uint64_t)n * 4 <= d.size()) {
        chunk_offsets.resize(n);
        for (uint32_t i = 0; i < n; ++i) chunk_offsets[i] = be32(d.data() + 8 + (size_t)i * 4);
      }
    }
  } else if (find_child(fp, stbl.data, stbl.end, "co64", b)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
      uint32_t n = be32(d.data() + 4);
      if ((uint64_t)8 + (uint64_t)n * 8 <= d.size()) {
        chunk_offsets.resize(n);
        for (uint32_t i = 0; i < n; ++i) chunk_offsets[i] = rd_be64(d.data() + 8 + (size_t)i * 8);
      }
    }
  }
  if (chunk_offsets.empty()) return false;

  struct StscEntry {
    uint32_t first_chunk;
    uint32_t samples_per_chunk;
  };
  std::vector<StscEntry> stsc;
  if (find_child(fp, stbl.data, stbl.end, "stsc", b)) {
    std::vector<uint8_t> d;
    if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
      uint32_t n = be32(d.data() + 4);
      if ((uint64_t)8 + (uint64_t)n * 12 <= d.size()) {
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = d.data() + 8 + (size_t)i * 12;
          stsc.push_back({be32(p), be32(p + 4)});
        }
      }
    }
  }
  if (stsc.empty()) return false;

  std::vector<double> dts_ticks(sample_count, 0.0);
  {
    if (find_child(fp, stbl.data, stbl.end, "stts", b)) {
      std::vector<uint8_t> d;
      if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
        uint32_t n = be32(d.data() + 4);
        uint32_t sample = 0;
        uint64_t ticks = 0;
        for (uint32_t i = 0; i < n && (uint64_t)8 + (uint64_t)(i + 1) * 8 <= d.size(); ++i) {
          const uint8_t* p = d.data() + 8 + (size_t)i * 8;
          uint32_t count = be32(p);
          uint32_t delta = be32(p + 4);
          for (uint32_t j = 0; j < count && sample < sample_count; ++j) {
            dts_ticks[sample] = (double)ticks;
            ticks += delta;
            ++sample;
          }
        }
      }
    }
  }
  std::vector<double> ctts_offsets(sample_count, 0.0);
  {
    if (find_child(fp, stbl.data, stbl.end, "ctts", b)) {
      std::vector<uint8_t> d;
      if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
        int version = d[0];
        uint32_t n = be32(d.data() + 4);
        uint32_t sample = 0;
        for (uint32_t i = 0; i < n && (uint64_t)8 + (uint64_t)(i + 1) * 8 <= d.size(); ++i) {
          const uint8_t* p = d.data() + 8 + (size_t)i * 8;
          uint32_t count = be32(p);
          int32_t off = (int32_t)be32(p + 4);
          if (version == 0) {
            for (uint32_t j = 0; j < count && sample < sample_count; ++j) {
              ctts_offsets[sample++] = (double)(uint32_t)off;
            }
          } else {
            for (uint32_t j = 0; j < count && sample < sample_count; ++j) {
              ctts_offsets[sample++] = (double)off;
            }
          }
        }
      }
    }
  }
  std::vector<bool> keyframes(sample_count, true);
  {
    if (find_child(fp, stbl.data, stbl.end, "stss", b)) {
      std::vector<uint8_t> d;
      if (read_payload(fp, b, d, 64ull * 1024ull * 1024ull) && d.size() >= 8) {
        keyframes.assign(sample_count, false);
        uint32_t n = be32(d.data() + 4);
        for (uint32_t i = 0; i < n && (uint64_t)8 + (uint64_t)(i + 1) * 4 <= d.size(); ++i) {
          uint32_t sn = be32(d.data() + 8 + (size_t)i * 4);
          if (sn >= 1 && sn <= sample_count) keyframes[sn - 1] = true;
        }
      }
    }
  }

  size_t stsc_idx = 0;
  uint32_t sample_idx = 0;
  track.samples.reserve(sample_count);
  for (size_t chunk = 0; chunk < chunk_offsets.size() && sample_idx < sample_count; ++chunk) {
    uint32_t chunk_num = (uint32_t)(chunk + 1);
    while (stsc_idx + 1 < stsc.size() && stsc[stsc_idx + 1].first_chunk <= chunk_num) {
      ++stsc_idx;
    }
    uint32_t per_chunk = stsc[stsc_idx].samples_per_chunk;
    uint64_t off = chunk_offsets[chunk];
    for (uint32_t j = 0; j < per_chunk && sample_idx < sample_count; ++j) {
      Mp4Sample s;
      s.offset = off;
      s.size = sample_sizes[sample_idx];
      double pts_ticks = dts_ticks[sample_idx] + ctts_offsets[sample_idx];
      if (pts_ticks < 0.0) pts_ticks = 0.0;
      s.pts = track.timescale > 0 ? pts_ticks / (double)track.timescale : 0.0;
      s.key = keyframes[sample_idx];
      track.samples.push_back(s);
      off += s.size;
      ++sample_idx;
    }
  }
  return !track.samples.empty();
}

}  // namespace

bool parse_mp4(const std::string& path, std::vector<Mp4Track>& tracks,
               std::string& error) {
  tracks.clear();
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) {
    error = "cannot open MP4 file";
    return false;
  }
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    error = "cannot read MP4 file";
    return false;
  }
  long fsize = ftell(fp);
  if (fsize <= 0) {
    fclose(fp);
    error = "empty MP4 file";
    return false;
  }
  uint64_t limit = (uint64_t)fsize;
  Box moov;
  bool found = false;
  uint64_t pos = 0;
  while (pos < limit) {
    Box b;
    if (!read_box(fp, pos, limit, b)) break;
    if (b.type == "moov") {
      moov = b;
      found = true;
      break;
    }
    pos = b.end;
  }
  if (!found) {
    fclose(fp);
    error = "no moov box in MP4 file";
    return false;
  }
  uint64_t p = moov.data;
  while (p < moov.end) {
    Box b;
    if (!read_box(fp, p, moov.end, b)) break;
    if (b.type == "trak") {
      Mp4Track t;
      if (parse_trak(fp, b, t)) tracks.push_back(std::move(t));
    }
    p = b.end;
  }
  fclose(fp);
  if (tracks.empty()) {
    error = "no readable tracks in MP4 file";
    return false;
  }
  return true;
}

bool read_mp4_sample(FILE* fp, const Mp4Sample& sample, std::vector<uint8_t>& out) {
  if (!fp || sample.size == 0) return false;
  if (sample.size > 64u * 1024u * 1024u) return false;
  out.resize(sample.size);
  if (fseek(fp, (long)sample.offset, SEEK_SET) != 0) return false;
  return fread(out.data(), 1, sample.size, fp) == sample.size;
}
