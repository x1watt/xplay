#pragma once

#include <memory>
#include <string>

#include "video_frame.h"

class Player;

class VideoTrack {
 public:
  static std::unique_ptr<VideoTrack> create(const std::string& path,
                                            std::string& error);
  ~VideoTrack();
  VideoTrack(const VideoTrack&) = delete;
  VideoTrack& operator=(const VideoTrack&) = delete;

  void start(Player* player);
  void stop();
  VideoFramePtr current_frame() const;
  int width() const;
  int height() const;

 private:
  VideoTrack();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
