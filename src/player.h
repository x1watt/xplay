#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "decoder.h"

class AudioOut;

class Player {
 public:
  Player(std::unique_ptr<Decoder> decoder, bool null_backend);
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  bool start(std::string& error);
  void stop();

  void toggle_pause();
  void set_paused(bool p);
  bool paused() const;

  void set_volume(double v);
  double volume() const;

  void request_seek(double seconds);
  void seek_relative(double delta);

  double position() const;
  double duration() const;
  int output_sample_rate() const;
  size_t copy_recent_samples(float* out, size_t max_samples) const;
  bool finished() const;
  const TrackMeta& meta() const { return meta_; }
  const AudioSpec& spec() const { return native_; }

 private:
  void decode_loop();
  void render_audio(float* out, unsigned frames);
  static void render_trampoline(void* user, float* out, unsigned frames);

  void push_frames_unlocked(const float* src, size_t frames);
  void append_viz_unlocked(float sample);
  bool pull_frame_unlocked(float* dst);
  size_t ring_free_frames_unlocked() const;
  void reset_resampler_unlocked();

  std::unique_ptr<Decoder> decoder_;
  TrackMeta meta_;
  AudioSpec native_;
  AudioSpec device_;
  bool null_backend_ = false;
  bool need_convert_ = false;

  std::unique_ptr<AudioOut> audio_out_;
  std::thread thread_;

  mutable std::mutex mtx_;
  std::condition_variable cv_;
  std::vector<float> ring_;
  size_t ring_capacity_frames_ = 0;
  size_t ring_read_ = 0;
  size_t ring_write_ = 0;
  size_t ring_count_ = 0;

  double base_seconds_ = 0.0;
  uint64_t device_frames_played_ = 0;
  bool decode_eof_ = false;
  bool seeking_ = false;
  bool stop_ = false;

  std::atomic<bool> paused_{false};
  std::atomic<float> volume_{1.0f};
  std::atomic<bool> finished_{false};
  std::atomic<bool> seek_pending_{false};
  std::atomic<double> seek_target_{0.0};

  std::vector<float> rs_cur_;
  std::vector<float> rs_next_;
  bool rs_have_cur_ = false;
  bool rs_have_next_ = false;
  double rs_pos_ = 0.0;

  std::vector<float> viz_ring_;
  size_t viz_write_ = 0;
  size_t viz_count_ = 0;
};
