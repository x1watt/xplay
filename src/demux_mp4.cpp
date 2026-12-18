#include "decoder_internal.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "util.h"

namespace {

struct Box {
  uint64_t data = 0;
  uint64_t end = 0;
  std::string type;
};

bool read_box_header(FILE* fp, uint64_t pos, uint64_t limit, Box& out) {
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
  out.type.assign(reinterpret_cast<const char*>(hdr + 4), 4);
  out.data = pos + header;
  out.end = pos + size;
  if (out.end <= pos) return false;
  return true;
}

void collect_trak(FILE* fp, const Box& box, std::string& handler, std::string& codec,
                  int depth) {
  if (depth > 8) return;
  uint64_t pos = box.data;
  while (pos < box.end) {
    Box b;
    if (!read_box_header(fp, pos, box.end, b)) break;
    if (b.type == "mdia" || b.type == "minf" || b.type == "stbl") {
      collect_trak(fp, b, handler, codec, depth + 1);
    } else if (b.type == "hdlr") {
      if (b.data + 12 <= b.end && fseek(fp, (long)(b.data + 8), SEEK_SET) == 0) {
        char h[4];
        if (fread(h, 1, 4, fp) == 4) handler.assign(h, 4);
      }
    } else if (b.type == "stsd") {
      if (b.data + 16 <= b.end && fseek(fp, (long)(b.data + 8), SEEK_SET) == 0) {
        uint8_t entry[8];
        if (fread(entry, 1, 8, fp) == 8) codec.assign(reinterpret_cast<const char*>(entry + 4), 4);
      }
    }
    pos = b.end;
  }
}

std::string printable_fourcc(const std::string& s) {
  std::string out;
  for (char c : s) {
    if ((unsigned char)c >= 0x20 && (unsigned char)c < 0x7F) out.push_back(c);
    else out.push_back('?');
  }
  return out;
}

}  // namespace

std::string probe_mp4_error(const std::string& path) {
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) return "cannot open file";
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return "cannot read file";
  }
  long fsize = ftell(fp);
  if (fsize <= 0) {
    fclose(fp);
    return "empty file";
  }
  uint64_t limit = (uint64_t)fsize;
  std::string codec;
  bool have_audio = false;
  uint64_t pos = 0;
  while (pos < limit) {
    Box b;
    if (!read_box_header(fp, pos, limit, b)) break;
    if (b.type == "moov") {
      uint64_t p = b.data;
      while (p < b.end) {
        Box cb;
        if (!read_box_header(fp, p, b.end, cb)) break;
        if (cb.type == "trak") {
          std::string handler, c;
          collect_trak(fp, cb, handler, c, 0);
          if (handler == "soun") {
            have_audio = true;
            if (!c.empty()) {
              codec = c;
              break;
            }
          }
        }
        p = cb.end;
      }
      if (have_audio && !codec.empty()) break;
    }
    pos = b.end;
  }
  fclose(fp);
  if (!have_audio) return "no audio track found in MP4 file";
  std::string name = printable_fourcc(codec);
  if (codec == "mp4a") {
    return "MP4/M4A audio (AAC/mp4a) is not supported in this build";
  }
  return "MP4/M4A audio codec '" + name + "' is not supported in this build";
}
