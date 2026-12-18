#include "decoder.h"

#include <algorithm>
#include <cstdio>

#include "decoder_internal.h"
#include "metadata.h"
#include "util.h"
#include "miniaudio.h"

namespace {

class MiniaudioDecoder : public Decoder {
 public:
  MiniaudioDecoder() = default;
  ~MiniaudioDecoder() override {
    if (inited_) ma_decoder_uninit(&dec_);
  }

  bool init(const std::string& path, const char* format, std::string& error) {
    format_ = format;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_result r = ma_decoder_init_file(path.c_str(), &cfg, &dec_);
    if (r != MA_SUCCESS) {
      error = "cannot open audio file";
      return false;
    }
    inited_ = true;
    ma_format fmt = ma_format_unknown;
    ma_uint32 ch = 0, sr = 0;
    r = ma_decoder_get_data_format(&dec_, &fmt, &ch, &sr, nullptr, 0);
    if (r != MA_SUCCESS || ch == 0 || sr == 0) {
      error = "cannot determine audio format";
      return false;
    }
    spec_.channels = (int)ch;
    spec_.sample_rate = (int)sr;
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec_, &length) == MA_SUCCESS &&
        length > 0) {
      meta_.duration = (double)length / (double)sr;
    }
    if (format_ && std::string(format_) == "MP3") {
      read_mp3_metadata(path, meta_);
    } else if (format_ && std::string(format_) == "FLAC") {
      read_flac_metadata(path, meta_);
    } else if (format_ == nullptr) {
      read_mp3_metadata(path, meta_);
      read_flac_metadata(path, meta_);
    }
    return true;
  }

  const char* format_name() const override { return format_; }
  AudioSpec spec() const override { return spec_; }
  TrackMeta meta() const override { return meta_; }

  bool seek(double seconds) override {
    if (seconds < 0) seconds = 0;
    if (meta_.duration > 0 && seconds > meta_.duration) seconds = meta_.duration;
    ma_uint64 frame = (ma_uint64)(seconds * (double)spec_.sample_rate);
    return ma_decoder_seek_to_pcm_frame(&dec_, frame) == MA_SUCCESS;
  }

  int read(float* out, size_t max_frames) override {
    ma_uint64 got = 0;
    ma_result r = ma_decoder_read_pcm_frames(&dec_, out, (ma_uint64)max_frames, &got);
    if (r != MA_SUCCESS && r != MA_AT_END) {
      if (r == MA_AT_END || got > 0) return (int)got;
      return -1;
    }
    return (int)got;
  }

 private:
  ma_decoder dec_{};
  bool inited_ = false;
  const char* format_ = "audio";
  AudioSpec spec_;
  TrackMeta meta_;
};

}  // namespace

std::unique_ptr<Decoder> make_miniaudio_decoder(const std::string& path,
                                                const char* format,
                                                std::string& error) {
  auto d = std::make_unique<MiniaudioDecoder>();
  if (!d->init(path, format, error)) return nullptr;
  return d;
}
