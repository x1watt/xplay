#pragma once

#include <cstdint>
#include <memory>
#include <vector>

struct VideoFrame {
  int width = 0;
  int height = 0;
  int chroma_width = 0;
  int chroma_height = 0;
  std::vector<uint8_t> y;
  std::vector<uint8_t> u;
  std::vector<uint8_t> v;
  double pts = 0.0;
};

using VideoFramePtr = std::shared_ptr<const VideoFrame>;
