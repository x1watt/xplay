#include "metadata.h"

#include <cstdio>
#include <cstring>
#include <vector>

#include "util.h"

namespace {

void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back((char)cp);
  } else if (cp <= 0x7FF) {
    out.push_back((char)(0xC0 | (cp >> 6)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back((char)(0xE0 | (cp >> 12)));
    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  } else {
    out.push_back((char)(0xF0 | (cp >> 18)));
    out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  }
}

std::string latin1_to_utf8(const uint8_t* p, size_t n) {
  std::string out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    if (p[i] == 0) break;
    append_utf8(out, p[i]);
  }
  return out;
}

std::string utf16_to_utf8(const uint8_t* p, size_t n, bool big_endian) {
  std::string out;
  size_t i = 0;
  while (i + 1 < n) {
    uint16_t unit = big_endian ? rd_be16(p + i) : rd_le16(p + i);
    i += 2;
    if (unit == 0) break;
    uint32_t cp = unit;
    if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < n) {
      uint16_t low = big_endian ? rd_be16(p + i) : rd_le16(p + i);
      if (low >= 0xDC00 && low <= 0xDFFF) {
        i += 2;
        cp = 0x10000 + ((uint32_t)(unit - 0xD800) << 10) + (low - 0xDC00);
      }
    }
    append_utf8(out, cp);
  }
  return out;
}

std::string decode_text_frame(const uint8_t* data, size_t len) {
  if (len == 0) return std::string();
  uint8_t enc = data[0];
  const uint8_t* p = data + 1;
  size_t n = len - 1;
  switch (enc) {
    case 0:
      return latin1_to_utf8(p, n);
    case 1: {
      if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) return utf16_to_utf8(p + 2, n - 2, true);
      if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) return utf16_to_utf8(p + 2, n - 2, false);
      return utf16_to_utf8(p, n, false);
    }
    case 2:
      return utf16_to_utf8(p, n, true);
    default:
      return std::string(reinterpret_cast<const char*>(p), n);
  }
}

std::string strip_trailing(const std::string& s) {
  size_t b = s.size();
  while (b > 0 && (s[b - 1] == '\0' || s[b - 1] == ' ')) --b;
  return s.substr(0, b);
}

uint32_t syncsafe32(const uint8_t* p) {
  return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
         ((uint32_t)(p[2] & 0x7F) << 7) | (uint32_t)(p[3] & 0x7F);
}

void read_id3v2(FILE* fp, TrackMeta& meta) {
  uint8_t hdr[10];
  if (fseek(fp, 0, SEEK_SET) != 0) return;
  if (fread(hdr, 1, 10, fp) != 10) return;
  if (memcmp(hdr, "ID3", 3) != 0) return;
  int version = hdr[3];
  uint8_t flags = hdr[5];
  uint32_t tag_size = syncsafe32(hdr + 6);
  if (tag_size > 32u * 1024u * 1024u) return;
  std::vector<uint8_t> tag(tag_size);
  if (fread(tag.data(), 1, tag_size, fp) != tag_size) return;

  size_t pos = 0;
  if ((flags & 0x40) && version >= 3 && tag_size >= 4) {
    if (version == 3) {
      uint32_t ext = rd_be32(tag.data());
      if (ext + 4 <= tag_size) pos = 4 + ext;
    } else {
      uint32_t ext = syncsafe32(tag.data());
      if (ext <= tag_size) pos = ext;
    }
  }

  bool have_title = false, have_artist = false, have_album = false;
  while (pos < tag_size) {
    if (version == 2) {
      if (pos + 6 > tag_size) break;
      const uint8_t* h = tag.data() + pos;
      if (h[0] == 0) break;
      std::string id(reinterpret_cast<const char*>(h), 3);
      uint32_t size = ((uint32_t)h[3] << 16) | ((uint32_t)h[4] << 8) | h[5];
      pos += 6;
      if (pos + size > tag_size) break;
      const uint8_t* data = tag.data() + pos;
      if (id == "TT2" && !have_title) {
        meta.title = strip_trailing(decode_text_frame(data, size));
        have_title = true;
      } else if (id == "TP1" && !have_artist) {
        meta.artist = strip_trailing(decode_text_frame(data, size));
        have_artist = true;
      } else if (id == "TAL" && !have_album) {
        meta.album = strip_trailing(decode_text_frame(data, size));
        have_album = true;
      }
      pos += size;
    } else {
      if (pos + 10 > tag_size) break;
      const uint8_t* h = tag.data() + pos;
      if (h[0] == 0) break;
      std::string id(reinterpret_cast<const char*>(h), 4);
      uint32_t size = (version >= 4) ? syncsafe32(h + 4) : rd_be32(h + 4);
      pos += 10;
      if (size == 0 || pos + size > tag_size) break;
      const uint8_t* data = tag.data() + pos;
      if (id == "TIT2" && !have_title) {
        meta.title = strip_trailing(decode_text_frame(data, size));
        have_title = true;
      } else if (id == "TPE1" && !have_artist) {
        meta.artist = strip_trailing(decode_text_frame(data, size));
        have_artist = true;
      } else if (id == "TALB" && !have_album) {
        meta.album = strip_trailing(decode_text_frame(data, size));
        have_album = true;
      }
      pos += size;
    }
    if (have_title && have_artist && have_album) break;
  }
}

void read_id3v1(FILE* fp, TrackMeta& meta) {
  uint8_t buf[128];
  if (fseek(fp, -128, SEEK_END) != 0) return;
  if (fread(buf, 1, 128, fp) != 128) return;
  if (memcmp(buf, "TAG", 3) != 0) return;
  auto field = [&](int off, int len) {
    return strip_trailing(latin1_to_utf8(buf + off, (size_t)len));
  };
  if (meta.title.empty()) meta.title = field(3, 30);
  if (meta.artist.empty()) meta.artist = field(33, 30);
  if (meta.album.empty()) meta.album = field(63, 30);
}

}  // namespace

void set_meta_field(TrackMeta& meta, const std::string& key, const std::string& value) {
  std::string k = upper_ascii(key);
  if (k == "TITLE" && meta.title.empty()) meta.title = value;
  else if (k == "ARTIST" && meta.artist.empty()) meta.artist = value;
  else if (k == "ALBUM" && meta.album.empty()) meta.album = value;
}

bool parse_vorbis_comments(const uint8_t* p, size_t n, size_t start, TrackMeta& meta) {
  if (start + 4 > n) return false;
  uint32_t vendor_len = rd_le32(p + start);
  size_t pos = start + 4;
  if (vendor_len > n - pos) return false;
  pos += vendor_len;
  if (pos + 4 > n) return false;
  uint32_t count = rd_le32(p + pos);
  pos += 4;
  for (uint32_t i = 0; i < count; ++i) {
    if (pos + 4 > n) return false;
    uint32_t len = rd_le32(p + pos);
    pos += 4;
    if (len > n - pos) return false;
    std::string entry(reinterpret_cast<const char*>(p + pos), len);
    pos += len;
    size_t eq = entry.find('=');
    if (eq == std::string::npos) continue;
    set_meta_field(meta, entry.substr(0, eq), entry.substr(eq + 1));
  }
  return true;
}

bool parse_opus_tags(const uint8_t* p, size_t n, TrackMeta& meta) {
  if (n < 8 || memcmp(p, "OpusTags", 8) != 0) return false;
  return parse_vorbis_comments(p, n, 8, meta);
}

void read_mp3_metadata(const std::string& path, TrackMeta& meta) {
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) return;
  read_id3v2(fp, meta);
  bool any = !meta.title.empty() || !meta.artist.empty() || !meta.album.empty();
  if (!any) read_id3v1(fp, meta);
  fclose(fp);
}

void read_flac_metadata(const std::string& path, TrackMeta& meta) {
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) return;
  if (fseek(fp, 0, SEEK_SET) != 0) {
    fclose(fp);
    return;
  }
  uint8_t magic[4];
  if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "fLaC", 4) != 0) {
    fclose(fp);
    return;
  }
  for (;;) {
    uint8_t hdr[4];
    if (fread(hdr, 1, 4, fp) != 4) break;
    bool last = (hdr[0] & 0x80) != 0;
    uint8_t type = hdr[0] & 0x7F;
    uint32_t size = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
    if (type == 4) {
      if (size > 16u * 1024u * 1024u) break;
      std::vector<uint8_t> block(size);
      if (fread(block.data(), 1, size, fp) != size) break;
      parse_vorbis_comments(block.data(), block.size(), 0, meta);
      if (last) break;
    } else {
      if (fseek(fp, (long)size, SEEK_CUR) != 0) break;
      if (last) break;
    }
  }
  fclose(fp);
}
