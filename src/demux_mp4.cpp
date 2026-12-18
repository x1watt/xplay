#include "decoder_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ahaac.h"
#include "mp4_parse.h"

namespace {

class Mp4AacDecoder : public Decoder {
 public:
  ~Mp4AacDecoder() override {
    if (dec_) ahaac_decoder_free(dec_);
    if (fp_) fclose(fp_);
  }

  bool init(const std::string& path, std::string& error) {
    std::vector<Mp4Track> tracks;
    std::string perr;
    if (!parse_mp4(path, tracks, perr)) {
      error = perr;
      return false;
    }
    const Mp4Track* chosen = nullptr;
    for (const Mp4Track& t : tracks) {
      if (t.handler == "soun" && t.codec == "mp4a" && !t.codec_private.empty() &&
          !t.samples.empty()) {
        chosen = &t;
        break;
      }
    }
    if (!chosen) {
      error = "MP4/M4A audio requires an AAC audio track (not found)";
      return false;
    }
    track_ = *chosen;
    fp_ = fopen(path.c_str(), "rb");
    if (!fp_) {
      error = "cannot open MP4 file";
      return false;
    }
    dec_ = ahaac_decoder_new();
    if (!dec_) {
      error = "cannot initialize AAC decoder";
      return false;
    }
    if (!ahaac_decoder_configure(dec_, track_.codec_private.data(),
                                 track_.codec_private.size())) {
      const char* e = ahaac_decoder_error(dec_);
      error = e ? e : "unsupported AAC configuration";
      return false;
    }
    spec_.channels = track_.channels == 1 ? 1 : 2;
    spec_.sample_rate = track_.sample_rate > 0 ? track_.sample_rate : 48000;
    trim_remaining_ = 0;
    if (track_.trim_start_ticks > 0 && track_.timescale > 0) {
      double sec = (double)track_.trim_start_ticks / (double)track_.timescale;
      trim_remaining_ = (uint64_t)llround(sec * (double)spec_.sample_rate);
    }
    meta_.duration = track_.duration;
    if (meta_.duration <= 0.0 && !track_.samples.empty()) {
      double last = track_.samples.back().pts;
      double step = track_.samples.size() > 1
                        ? last - track_.samples[track_.samples.size() - 2].pts
                        : 0.02;
      if (step < 0.0) step = 0.0;
      meta_.duration = last + step;
    }
    return true;
  }

  const char* format_name() const override { return "MP4 AAC"; }
  AudioSpec spec() const override { return spec_; }
  TrackMeta meta() const override { return meta_; }

  bool seek(double seconds) override {
    if (seconds < 0.0) seconds = 0.0;
    size_t lo = 0, hi = track_.samples.size();
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      if (track_.samples[mid].pts < seconds - 0.001) lo = mid + 1;
      else hi = mid;
    }
    sample_index_ = lo;
    trim_remaining_ = 0;
    pending_.clear();
    pending_start_ = 0;
    eof_ = false;
    if (dec_) ahaac_decoder_reset(dec_);
    return true;
  }

  int read(float* out, size_t max_frames) override {
    size_t total = 0;
    const size_t ch = (size_t)spec_.channels;
    while (total < max_frames) {
      if (pending_frames() == 0) {
        if (eof_) break;
        if (!decode_one_frame()) {
          eof_ = true;
          break;
        }
        if (pending_frames() == 0) continue;
      }
      size_t avail = pending_frames();
      if (trim_remaining_ > 0) {
        size_t skip = std::min(avail, (size_t)trim_remaining_);
        pending_start_ += skip * ch;
        trim_remaining_ -= skip;
        if (pending_start_ >= pending_.size()) {
          pending_.clear();
          pending_start_ = 0;
        }
        continue;
      }
      size_t take = std::min(avail, max_frames - total);
      memcpy(out + total * ch, pending_.data() + pending_start_,
             take * ch * sizeof(float));
      pending_start_ += take * ch;
      total += take;
      if (pending_start_ >= pending_.size()) {
        pending_.clear();
        pending_start_ = 0;
      }
    }
    return (int)total;
  }

 private:
  size_t pending_frames() const {
    size_t ch = (size_t)spec_.channels;
    return (pending_.size() - pending_start_) / ch;
  }

  bool decode_one_frame() {
    std::vector<uint8_t> pkt;
    for (int tries = 0; tries < 8 && sample_index_ < track_.samples.size(); ++tries) {
      const Mp4Sample& s = track_.samples[sample_index_++];
      if (!read_mp4_sample(fp_, s, pkt)) continue;
      float pcm[AHAAC_MAX_SAMPLES * AHAAC_MAX_CHANNELS];
      int ns = 0;
      ahaac_frame fr{};
      if (ahaac_decode_packet(dec_, pkt.data(), pkt.size(), pcm, &ns, &fr) && ns > 0) {
        int fch = fr.channels > 0 ? fr.channels : spec_.channels;
        int och = spec_.channels;
        pending_.reserve(pending_.size() + (size_t)ns * (size_t)och);
        for (int i = 0; i < ns; ++i) {
          if (fch == och) {
            for (int c = 0; c < och; ++c) {
              pending_.push_back(pcm[(size_t)i * (size_t)fch + (size_t)c]);
            }
          } else if (fch == 1 && och == 2) {
            float v = pcm[i];
            pending_.push_back(v);
            pending_.push_back(v);
          } else {
            float v = 0.0f;
            for (int c = 0; c < fch; ++c) v += pcm[(size_t)i * (size_t)fch + (size_t)c];
            if (fch > 0) v /= (float)fch;
            for (int c = 0; c < och; ++c) pending_.push_back(v);
          }
        }
        pending_start_ = 0;
        return true;
      }
    }
    return false;
  }

  FILE* fp_ = nullptr;
  ahaac_decoder* dec_ = nullptr;
  Mp4Track track_;
  AudioSpec spec_;
  TrackMeta meta_;
  size_t sample_index_ = 0;
  std::vector<float> pending_;
  size_t pending_start_ = 0;
  uint64_t trim_remaining_ = 0;
  bool eof_ = false;
};

}  // namespace

std::unique_ptr<Decoder> make_mp4_audio_decoder(const std::string& path,
                                                std::string& error) {
  auto d = std::make_unique<Mp4AacDecoder>();
  if (!d->init(path, error)) return nullptr;
  return d;
}
