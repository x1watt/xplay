#include "player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>

#include "audio_out.h"

Player::Player(std::unique_ptr<Decoder> decoder, bool null_backend)
    : decoder_(std::move(decoder)), null_backend_(null_backend) {
  rs_cur_.resize(2, 0.0f);
  rs_next_.resize(2, 0.0f);
}

Player::~Player() { stop(); }

bool Player::start(std::string& error) {
  if (!decoder_) {
    error = "no decoder";
    return false;
  }
  meta_ = decoder_->meta();
  native_ = decoder_->spec();
  if (native_.sample_rate <= 0 || native_.channels <= 0) {
    error = "invalid audio format";
    return false;
  }
  ring_capacity_frames_ = (size_t)std::max(4096, native_.sample_rate * 2);
  ring_.assign(ring_capacity_frames_ * (size_t)native_.channels, 0.0f);
  ring_read_ = ring_write_ = ring_count_ = 0;
  rs_cur_.assign((size_t)native_.channels, 0.0f);
  rs_next_.assign((size_t)native_.channels, 0.0f);
  viz_ring_.assign(4096, 0.0f);
  viz_write_ = 0;
  viz_count_ = 0;
  reset_resampler_unlocked();
  finished_.store(false);
  decode_eof_ = false;
  stop_ = false;

  audio_out_ = std::make_unique<AudioOut>();
  std::string err1;
  const char* force_mix = getenv("XPLAY_FORCE_MIX");
  bool try_native = !(force_mix && force_mix[0] == '1');
  if (try_native &&
      audio_out_->init(native_.sample_rate, native_.channels, null_backend_,
                       &Player::render_trampoline, this, err1)) {
    device_ = native_;
    need_convert_ = false;
  } else {
    device_.sample_rate = 48000;
    device_.channels = 2;
    need_convert_ = !(device_.sample_rate == native_.sample_rate &&
                      device_.channels == native_.channels);
    std::string err2;
    if (!audio_out_->init(device_.sample_rate, device_.channels, null_backend_,
                          &Player::render_trampoline, this, err2)) {
      error = err1 + "; " + err2;
      audio_out_.reset();
      return false;
    }
  }

  thread_ = std::thread(&Player::decode_loop, this);
  return true;
}

void Player::stop() {
  {
    std::lock_guard<std::mutex> lk(mtx_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
  if (audio_out_) {
    audio_out_->uninit();
    audio_out_.reset();
  }
}

void Player::toggle_pause() {
  bool p = !paused_.load();
  paused_.store(p);
}

void Player::set_paused(bool p) { paused_.store(p); }

bool Player::paused() const { return paused_.load(); }

void Player::set_volume(double v) {
  if (v < 0.0) v = 0.0;
  if (v > 1.0) v = 1.0;
  volume_.store((float)v);
}

double Player::volume() const { return (double)volume_.load(); }

void Player::request_seek(double seconds) {
  if (seconds < 0.0) seconds = 0.0;
  if (meta_.duration > 0.0 && seconds > meta_.duration) seconds = meta_.duration;
  seek_target_.store(seconds);
  seek_pending_.store(true);
  cv_.notify_all();
}

void Player::seek_relative(double delta) {
  double pos = position();
  request_seek(pos + delta);
}

double Player::position() const {
  std::lock_guard<std::mutex> lk(mtx_);
  if (device_.sample_rate <= 0) return 0.0;
  double p = base_seconds_ + (double)device_frames_played_ / (double)device_.sample_rate;
  if (meta_.duration > 0.0 && p > meta_.duration) p = meta_.duration;
  if (p < 0.0) p = 0.0;
  return p;
}

double Player::duration() const { return meta_.duration; }

int Player::output_sample_rate() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return device_.sample_rate > 0 ? device_.sample_rate : native_.sample_rate;
}

size_t Player::copy_recent_samples(float* out, size_t max_samples) const {
  if (!out || max_samples == 0 || viz_ring_.empty()) return 0;
  std::lock_guard<std::mutex> lk(mtx_);
  size_t n = std::min(max_samples, viz_count_);
  if (n == 0) return 0;
  size_t cap = viz_ring_.size();
  size_t start = (viz_write_ + cap - n) % cap;
  size_t first = std::min(n, cap - start);
  memcpy(out, viz_ring_.data() + start, first * sizeof(float));
  if (n > first) memcpy(out + first, viz_ring_.data(), (n - first) * sizeof(float));
  return n;
}

bool Player::finished() const { return finished_.load(); }

void Player::render_trampoline(void* user, float* out, unsigned frames) {
  static_cast<Player*>(user)->render_audio(out, frames);
}

size_t Player::ring_free_frames_unlocked() const {
  return ring_capacity_frames_ - ring_count_;
}

void Player::push_frames_unlocked(const float* src, size_t frames) {
  const size_t ch = (size_t)native_.channels;
  size_t freef = ring_capacity_frames_ - ring_count_;
  if (frames > freef) frames = freef;
  if (frames == 0) return;
  size_t first = std::min(frames, ring_capacity_frames_ - ring_write_);
  memcpy(&ring_[ring_write_ * ch], src, first * ch * sizeof(float));
  if (frames > first) {
    memcpy(&ring_[0], src + first * ch, (frames - first) * ch * sizeof(float));
  }
  ring_write_ = (ring_write_ + frames) % ring_capacity_frames_;
  ring_count_ += frames;
}

void Player::append_viz_unlocked(float sample) {
  if (viz_ring_.empty()) return;
  viz_ring_[viz_write_] = sample;
  viz_write_ = (viz_write_ + 1) % viz_ring_.size();
  if (viz_count_ < viz_ring_.size()) ++viz_count_;
}

bool Player::pull_frame_unlocked(float* dst) {
  if (ring_count_ == 0) return false;
  const size_t ch = (size_t)native_.channels;
  memcpy(dst, &ring_[ring_read_ * ch], ch * sizeof(float));
  ring_read_ = (ring_read_ + 1) % ring_capacity_frames_;
  --ring_count_;
  return true;
}

void Player::reset_resampler_unlocked() {
  rs_have_cur_ = false;
  rs_have_next_ = false;
  rs_pos_ = 0.0;
}

void Player::decode_loop() {
  const size_t chunk_frames = 1024;
  const size_t ch = (size_t)native_.channels;
  std::vector<float> tmp(chunk_frames * ch);
  for (;;) {
    {
      std::unique_lock<std::mutex> lk(mtx_);
      cv_.wait(lk, [&] {
        return stop_ || seek_pending_.load() ||
               (!decode_eof_ && ring_free_frames_unlocked() >= chunk_frames);
      });
      if (stop_) break;
      if (seek_pending_.exchange(false)) {
        double target = seek_target_.load();
        seeking_ = true;
        ring_read_ = ring_write_ = ring_count_ = 0;
        decode_eof_ = false;
        viz_write_ = 0;
        viz_count_ = 0;
        reset_resampler_unlocked();
        cv_.notify_all();
        lk.unlock();
        bool ok = decoder_->seek(target);
        lk.lock();
        if (ok) base_seconds_ = target;
        device_frames_played_ = 0;
        seeking_ = false;
        finished_.store(false);
        cv_.notify_all();
        continue;
      }
      if (decode_eof_) continue;
      if (ring_free_frames_unlocked() < chunk_frames) continue;
    }
    int n = decoder_->read(tmp.data(), chunk_frames);
    if (n < 0) n = 0;
    {
      std::lock_guard<std::mutex> lk(mtx_);
      if (n <= 0) {
        decode_eof_ = true;
        cv_.notify_all();
      } else {
        push_frames_unlocked(tmp.data(), (size_t)n);
      }
    }
  }
}

void Player::render_audio(float* out, unsigned frames) {
  const size_t n = (size_t)frames;
  const size_t out_ch = (size_t)device_.channels;
  const float vol = volume_.load();
  bool popped = false;
  std::unique_lock<std::mutex> lk(mtx_);
  if (paused_.load() || seeking_) {
    memset(out, 0, n * out_ch * sizeof(float));
    if (paused_.load() && decode_eof_ && ring_count_ == 0 &&
        (!need_convert_ || (!rs_have_cur_ && !rs_have_next_))) {
      finished_.store(true);
    }
    return;
  }
  if (!need_convert_) {
    const size_t ch = (size_t)native_.channels;
    size_t take = std::min(n, ring_count_);
    size_t first = std::min(take, ring_capacity_frames_ - ring_read_);
    float* dst = out;
    const float* src = ring_.data() + ring_read_ * ch;
    if (first > 0) memcpy(dst, src, first * ch * sizeof(float));
    if (take > first) {
      memcpy(dst + first * ch, ring_.data(), (take - first) * ch * sizeof(float));
    }
    ring_read_ = (ring_read_ + take) % ring_capacity_frames_;
    ring_count_ -= take;
    if (take < n) {
      memset(dst + take * ch, 0, (n - take) * ch * sizeof(float));
    }
    for (size_t f = 0; f < n; ++f) {
      float mono = 0.0f;
      for (size_t c = 0; c < ch; ++c) mono += dst[f * ch + c];
      append_viz_unlocked(mono / (float)ch);
      for (size_t c = 0; c < ch; ++c) dst[f * ch + c] *= vol;
    }
    device_frames_played_ += take;
    if (take > 0) popped = true;
    if (decode_eof_ && ring_count_ == 0) finished_.store(true);
  } else {
    const double step = (double)native_.sample_rate / (double)device_.sample_rate;
    const size_t src_ch = (size_t)native_.channels;
    bool starved_eof = false;
    for (size_t i = 0; i < n; ++i) {
      if (!rs_have_cur_) {
        if (!pull_frame_unlocked(rs_cur_.data())) {
          if (decode_eof_ && ring_count_ == 0) starved_eof = true;
          for (size_t c = 0; c < out_ch; ++c) out[i * out_ch + c] = 0.0f;
          continue;
        }
        popped = true;
        rs_have_cur_ = true;
        rs_have_next_ = false;
        rs_pos_ = 0.0;
      }
      if (rs_pos_ >= 1.0) {
        int advance = (int)rs_pos_;
        rs_pos_ -= (double)advance;
        for (int k = 0; k < advance; ++k) {
          if (rs_have_next_) {
            rs_cur_.swap(rs_next_);
            rs_have_cur_ = true;
            rs_have_next_ = false;
          } else {
            if (pull_frame_unlocked(rs_cur_.data())) {
              popped = true;
            } else {
              rs_have_cur_ = false;
              break;
            }
          }
        }
        if (!rs_have_cur_) {
          if (decode_eof_ && ring_count_ == 0) starved_eof = true;
          for (size_t c = 0; c < out_ch; ++c) out[i * out_ch + c] = 0.0f;
          continue;
        }
      }
      if (!rs_have_next_) {
        if (pull_frame_unlocked(rs_next_.data())) {
          popped = true;
          rs_have_next_ = true;
        }
      }
      const double frac = rs_pos_;
      float mono_sum = 0.0f;
      for (size_t c = 0; c < out_ch; ++c) {
        float s0 = 0.0f;
        float s1 = 0.0f;
        if (src_ch == 1) {
          s0 = rs_cur_[0];
          s1 = rs_have_next_ ? rs_next_[0] : s0;
        } else if (out_ch == 1) {
          size_t cnt = std::min<size_t>(src_ch, 2);
          float a0 = 0.0f, a1 = 0.0f;
          for (size_t k = 0; k < cnt; ++k) {
            a0 += rs_cur_[k];
            a1 += rs_have_next_ ? rs_next_[k] : rs_cur_[k];
          }
          s0 = a0 / (float)cnt;
          s1 = a1 / (float)cnt;
        } else {
          size_t sc = std::min(c, src_ch - 1);
          s0 = rs_cur_[sc];
          s1 = rs_have_next_ ? rs_next_[sc] : s0;
        }
        float v = s0 + (s1 - s0) * (float)frac;
        mono_sum += v;
        out[i * out_ch + c] = v * vol;
      }
      append_viz_unlocked(mono_sum / (float)out_ch);
      device_frames_played_ += 1;
      rs_pos_ += step;
    }
    if (starved_eof && ring_count_ == 0) finished_.store(true);
  }
  if (popped) cv_.notify_one();
}
