#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "video_decode.h"

struct VideoPacket {
  std::vector<uint8_t> data;
  double pts = 0.0;
  bool keyframe = false;
};

class VideoDemuxer {
 public:
  virtual ~VideoDemuxer() = default;
  virtual VideoCodec codec() const = 0;
  virtual int width() const = 0;
  virtual int height() const = 0;
  virtual const std::vector<uint8_t>& codec_private() const = 0;
  virtual double duration() const = 0;
  virtual bool next_packet(VideoPacket& out) = 0;
  virtual bool seek(double seconds) = 0;
};

std::unique_ptr<VideoDemuxer> open_video_demuxer(const std::string& path,
                                                 std::string& error);
bool file_has_video(const std::string& path);
