#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "video_frame.h"

enum class VideoCodec {
  VP8,
  VP9,
  H264,
  AV1,
};

class VideoDecoder {
 public:
  virtual ~VideoDecoder() = default;
  virtual bool init(VideoCodec codec, int width, int height,
                    const std::vector<uint8_t>& codec_private,
                    std::string& error) = 0;
  virtual bool decode(const uint8_t* data, size_t size, double pts,
                      std::vector<VideoFramePtr>& out) = 0;
  virtual void reset() = 0;
};

std::unique_ptr<VideoDecoder> make_video_decoder();
