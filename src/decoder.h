#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct AudioSpec {
  int sample_rate = 0;
  int channels = 0;
};

struct TrackMeta {
  std::string title;
  std::string artist;
  std::string album;
  double duration = 0.0;
};

class Decoder {
 public:
  virtual ~Decoder() = default;
  virtual const char* format_name() const = 0;
  virtual AudioSpec spec() const = 0;
  virtual TrackMeta meta() const = 0;
  virtual bool seek(double seconds) = 0;

  // Decodes interleaved float frames at spec().sample_rate / spec().channels.
  // Returns number of frames decoded, 0 on end of stream, -1 on error.
  virtual int read(float* out, size_t max_frames) = 0;
};

std::unique_ptr<Decoder> open_decoder(const std::string& path, std::string& error);
std::string filename_title(const std::string& path);
