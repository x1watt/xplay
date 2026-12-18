#include "audio_out.h"

#include "miniaudio.h"

struct AudioOut::Impl {
  ma_context context{};
  bool context_inited = false;
  ma_device device{};
  bool device_inited = false;
  RenderFn render = nullptr;
  void* user = nullptr;
};

namespace {

void audio_data_callback(ma_device* device, void* output, const void* input,
                         ma_uint32 frames) {
  (void)input;
  auto* impl = static_cast<AudioOut::Impl*>(device->pUserData);
  if (!impl) return;
  if (impl->render) {
    impl->render(impl->user, static_cast<float*>(output), (unsigned)frames);
  } else {
    float* out = static_cast<float*>(output);
    for (ma_uint32 i = 0; i < frames * device->playback.channels; ++i) out[i] = 0.0f;
  }
}

}  // namespace

AudioOut::AudioOut() = default;
AudioOut::~AudioOut() { uninit(); }

bool AudioOut::init(int sample_rate, int channels, bool null_backend,
                    RenderFn render, void* user, std::string& error) {
  uninit();
  impl_ = std::make_unique<Impl>();
  impl_->render = render;
  impl_->user = user;

  ma_result r = MA_SUCCESS;
  if (null_backend) {
    ma_backend backends[1] = {ma_backend_null};
    r = ma_context_init(backends, 1, nullptr, &impl_->context);
  } else {
    r = ma_context_init(nullptr, 0, nullptr, &impl_->context);
  }
  if (r != MA_SUCCESS) {
    error = std::string("cannot initialize audio subsystem: ") + ma_result_description(r);
    impl_.reset();
    return false;
  }
  impl_->context_inited = true;

  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.format = ma_format_f32;
  cfg.playback.channels = (ma_uint32)channels;
  cfg.sampleRate = (ma_uint32)sample_rate;
  cfg.dataCallback = audio_data_callback;
  cfg.pUserData = impl_.get();

  r = ma_device_init(&impl_->context, &cfg, &impl_->device);
  if (r != MA_SUCCESS) {
    error = std::string("cannot open audio device: ") + ma_result_description(r);
    uninit();
    return false;
  }
  impl_->device_inited = true;

  r = ma_device_start(&impl_->device);
  if (r != MA_SUCCESS) {
    error = std::string("cannot start audio device: ") + ma_result_description(r);
    uninit();
    return false;
  }
  return true;
}

void AudioOut::uninit() {
  if (!impl_) return;
  if (impl_->device_inited) {
    ma_device_uninit(&impl_->device);
    impl_->device_inited = false;
  }
  if (impl_->context_inited) {
    ma_context_uninit(&impl_->context);
    impl_->context_inited = false;
  }
  impl_.reset();
}

bool AudioOut::active() const { return impl_ != nullptr && impl_->device_inited; }
