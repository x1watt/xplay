#include "decoder.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "decoder_internal.h"
#include "util.h"

std::string filename_title(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
  size_t dot = base.find_last_of('.');
  if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
  return base;
}

namespace {

std::string extension_of(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return std::string();
  if (slash != std::string::npos && dot < slash) return std::string();
  return lower_ascii(path.substr(dot + 1));
}

bool is_aac_adts(const unsigned char* h, size_t n) {
  if (n < 2) return false;
  if (h[0] != 0xFF || (h[1] & 0xF0) != 0xF0) return false;
  return (h[1] & 0x06) == 0;
}

}  // namespace

std::unique_ptr<Decoder> open_decoder(const std::string& path, std::string& error) {
  unsigned char head[16] = {0};
  size_t head_len = 0;
  FILE* fp = fopen(path.c_str(), "rb");
  if (!fp) {
    error = "cannot open file";
    return nullptr;
  }
  head_len = fread(head, 1, sizeof(head), fp);
  fclose(fp);
  if (head_len == 0) {
    error = "empty file";
    return nullptr;
  }

  if (head_len >= 4 && memcmp(head, "OggS", 4) == 0) {
    return make_ogg_decoder(path, head, head_len, error);
  }
  if (head_len >= 4 && memcmp(head, "\x1A\x45\xDF\xA3", 4) == 0) {
    return make_matroska_decoder(path, error);
  }
  if (head_len >= 4 && memcmp(head, "fLaC", 4) == 0) {
    return make_miniaudio_decoder(path, "FLAC", error);
  }
  if (head_len >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WAVE", 4) == 0) {
    return make_miniaudio_decoder(path, "WAV", error);
  }
  if (head_len >= 8 && memcmp(head + 4, "ftyp", 4) == 0) {
    error = probe_mp4_error(path);
    return nullptr;
  }
  if (head_len >= 3 && memcmp(head, "ID3", 3) == 0) {
    return make_miniaudio_decoder(path, "MP3", error);
  }
  if (head_len >= 2 && head[0] == 0xFF && (head[1] & 0xF0) == 0xF0) {
    if (is_aac_adts(head, head_len)) {
      error = "AAC (ADTS) audio is not supported in this build";
      return nullptr;
    }
    return make_miniaudio_decoder(path, "MP3", error);
  }

  std::string ext = extension_of(path);
  if (ext == "ogg" || ext == "oga" || ext == "opus") {
    return make_ogg_decoder(path, head, head_len, error);
  }
  if (ext == "webm" || ext == "mkv" || ext == "mka") {
    return make_matroska_decoder(path, error);
  }
  if (ext == "mp4" || ext == "m4a" || ext == "m4v" || ext == "mov") {
    error = probe_mp4_error(path);
    return nullptr;
  }
  if (ext == "aac") {
    error = "AAC audio is not supported in this build";
    return nullptr;
  }
  if (ext == "mp3") return make_miniaudio_decoder(path, "MP3", error);
  if (ext == "flac") return make_miniaudio_decoder(path, "FLAC", error);
  if (ext == "wav") return make_miniaudio_decoder(path, "WAV", error);
  return make_miniaudio_decoder(path, nullptr, error);
}
