#include "video_player.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "player.h"
#include "video_decode.h"
#include "video_demux.h"

struct VideoTrack::Impl {
  std::unique_ptr<VideoDemuxer> demux;
  std::unique_ptr<VideoDecoder> decoder;
  mutable std::mutex frame_mtx;
  VideoFramePtr frame;
  std::thread thread;
  std::atomic<bool> stop{false};
  Player* player = nullptr;
  int width = 0;
  int height = 0;

  void run() {
    double last_pos = -1e9;
    bool have_pending = false;
    VideoFramePtr pending;
    bool force_publish = true;
    std::vector<VideoFramePtr> frames;

    auto reset_to = [&](double target) {
      demux->seek(target);
      decoder->reset();
      have_pending = false;
      pending.reset();
      force_publish = true;
      std::lock_guard<std::mutex> lk(frame_mtx);
      frame.reset();
    };

    auto decode_next = [&]() -> bool {
      VideoPacket pkt;
      while (demux->next_packet(pkt)) {
        frames.clear();
        if (decoder->decode(pkt.data.data(), pkt.data.size(), pkt.pts, frames)) {
          if (!frames.empty()) {
            pending = frames.back();
            have_pending = true;
            return true;
          }
        }
      }
      return false;
    };

    for (;;) {
      if (stop.load()) break;
      double pos = player ? player->position() : 0.0;
      bool paused = player ? player->paused() : false;
      bool seeked = false;
      if (last_pos < -1e8) {
        seeked = true;
      } else if (paused && std::fabs(pos - last_pos) > 0.01) {
        seeked = true;
      } else if (std::fabs(pos - last_pos) > 1.0 || pos < last_pos - 0.25) {
        seeked = true;
      }
      if (seeked) {
        reset_to(pos);
        last_pos = pos;
      } else {
        last_pos = pos;
      }

      if (!have_pending) {
        if (!decode_next()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
          continue;
        }
      }

      if (force_publish) {
        if (pending->pts < pos - 0.05) {
          have_pending = false;
          pending.reset();
          continue;
        }
      } else if (pending->pts < pos - 0.25) {
        have_pending = false;
        pending.reset();
        continue;
      }

      bool due = pending->pts <= pos + 0.04;
      if (!due && !(paused && force_publish)) {
        int ms = 10;
        if (!paused && pending->pts > pos + 0.04) {
          double diff = pending->pts - pos;
          ms = (int)(diff * 1000.0);
          if (ms < 2) ms = 2;
          if (ms > 20) ms = 20;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        continue;
      }

      {
        std::lock_guard<std::mutex> lk(frame_mtx);
        frame = pending;
      }
      force_publish = false;
      have_pending = false;
      pending.reset();
      if (paused) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
  }
};

VideoTrack::VideoTrack() : impl_(std::make_unique<Impl>()) {}

VideoTrack::~VideoTrack() { stop(); }

std::unique_ptr<VideoTrack> VideoTrack::create(const std::string& path,
                                               std::string& error) {
  std::string err;
  auto demux = open_video_demuxer(path, err);
  if (!demux) {
    error = err;
    return nullptr;
  }
  auto decoder = make_video_decoder();
  if (!decoder ||
      !decoder->init(demux->codec(), demux->width(), demux->height(),
                     demux->codec_private(), err)) {
    error = err.empty() ? "cannot initialize video decoder" : err;
    return nullptr;
  }
  auto vt = std::unique_ptr<VideoTrack>(new VideoTrack());
  vt->impl_->demux = std::move(demux);
  vt->impl_->decoder = std::move(decoder);
  vt->impl_->width = vt->impl_->demux->width();
  vt->impl_->height = vt->impl_->demux->height();
  return vt;
}

void VideoTrack::start(Player* player) {
  impl_->player = player;
  impl_->stop.store(false);
  if (!impl_->thread.joinable()) {
    impl_->thread = std::thread([this]() { impl_->run(); });
  }
}

void VideoTrack::stop() {
  impl_->stop.store(true);
  if (impl_->thread.joinable()) impl_->thread.join();
}

VideoFramePtr VideoTrack::current_frame() const {
  std::lock_guard<std::mutex> lk(impl_->frame_mtx);
  return impl_->frame;
}

int VideoTrack::width() const { return impl_->width; }
int VideoTrack::height() const { return impl_->height; }
