#pragma once

#include <memory>
#include <string>

class AudioOut {
 public:
  using RenderFn = void (*)(void* user, float* out, unsigned frames);

  AudioOut();
  ~AudioOut();
  AudioOut(const AudioOut&) = delete;
  AudioOut& operator=(const AudioOut&) = delete;

  bool init(int sample_rate, int channels, bool null_backend, RenderFn render,
            void* user, std::string& error);
  void uninit();
  bool active() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};
