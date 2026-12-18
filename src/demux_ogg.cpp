#include "decoder_internal.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <ogg/ogg.h>
#include <opus.h>
#include <vorbis/codec.h>

#include "metadata.h"
#include "util.h"

namespace {

enum class OggCodec { Vorbis, Opus };

struct PageEntry {
  int64_t offset;
  int64_t granule;
  long pageno;
};

class OggDecoder : public Decoder {
 public:
  ~OggDecoder() override { cleanup(); }

  bool init(const std::string& path, std::string& error) {
    fp_ = fopen(path.c_str(), "rb");
    if (!fp_) {
      error = "cannot open file";
      return false;
    }
    uint8_t hdr[27];
    if (fread(hdr, 1, 27, fp_) != 27 || memcmp(hdr, "OggS", 4) != 0) {
      error = "not an Ogg file";
      return false;
    }
    serial_ = (int)rd_le32(hdr + 14);

    std::vector<PageEntry> all_pages;
    int64_t last_granule = -1;
    scan_pages(all_pages, last_granule);
    if (all_pages.empty()) {
      error = "no Ogg pages found";
      return false;
    }

    if (fseek(fp_, 0, SEEK_SET) != 0) {
      error = "seek failed";
      return false;
    }
    ogg_sync_init(&sync_);
    sync_inited_ = true;
    ogg_sync_reset(&sync_);
    ogg_stream_init(&stream_, serial_);
    stream_inited_ = true;

    ogg_packet pkt;
    if (next_header_packet(pkt) != 1) {
      error = "truncated Ogg stream";
      return false;
    }
    if (pkt.bytes >= 7 && pkt.packet[0] == 1 &&
        memcmp(pkt.packet + 1, "vorbis", 6) == 0) {
      if (!init_vorbis(pkt, error)) return false;
    } else if (pkt.bytes >= 19 && memcmp(pkt.packet, "OpusHead", 8) == 0) {
      if (!init_opus(pkt, error)) return false;
    } else {
      error = "unsupported Ogg codec (only Vorbis and Opus are supported)";
      return false;
    }

    for (const PageEntry& p : all_pages) {
      if (p.pageno > last_header_pageno_ && p.granule >= 0) data_pages_.push_back(p);
    }
    last_granule_ = last_granule;
    output_frames_emitted_ = 0;
    if (last_granule > 0) {
      if (kind_ == OggCodec::Opus) {
        int64_t total = last_granule - (int64_t)pre_skip_;
        double d = (double)total / 48000.0;
        if (d > 0) meta_.duration = d;
        if (total > 0) total_output_frames_ = (uint64_t)total;
      } else if (spec_.sample_rate > 0) {
        meta_.duration = (double)last_granule / (double)spec_.sample_rate;
        total_output_frames_ = (uint64_t)last_granule;
      }
    }
    return true;
  }

  const char* format_name() const override {
    return kind_ == OggCodec::Vorbis ? "Ogg Vorbis" : "Ogg Opus";
  }
  AudioSpec spec() const override { return spec_; }
  TrackMeta meta() const override { return meta_; }

  bool seek(double seconds) override {
    if (seconds < 0) seconds = 0;
    if (meta_.duration > 0 && seconds > meta_.duration) seconds = meta_.duration;
    if (data_pages_.empty() || !fp_) return false;
    int64_t target_granule;
    if (kind_ == OggCodec::Opus) {
      target_granule = (int64_t)(seconds * 48000.0) + (int64_t)pre_skip_;
    } else {
      target_granule = (int64_t)(seconds * (double)spec_.sample_rate);
    }
    size_t start_idx = 0;
    for (size_t i = 0; i < data_pages_.size(); ++i) {
      if (data_pages_[i].granule <= target_granule) start_idx = i;
      else break;
    }

    pending_.clear();
    pending_start_ = 0;
    discard_head_frames_ = 0;
    eof_ = false;
    output_frames_emitted_ = 0;
    total_output_frames_ = 0;
    if (kind_ == OggCodec::Vorbis) {
      if (vb_inited_) {
        vorbis_block_clear(&vb_);
        vb_inited_ = false;
      }
      if (vd_inited_) {
        vorbis_dsp_clear(&vd_);
        vd_inited_ = false;
      }
      if (vorbis_synthesis_init(&vd_, &vi_) != 0) return false;
      vd_inited_ = true;
      vorbis_block_init(&vd_, &vb_);
      vb_inited_ = true;
    } else if (opus_) {
      opus_decoder_ctl(opus_, OPUS_RESET_STATE);
    }
    if (stream_inited_) {
      ogg_stream_clear(&stream_);
      stream_inited_ = false;
    }
    ogg_stream_init(&stream_, serial_);
    stream_inited_ = true;
    ogg_sync_reset(&sync_);
    if (x_fseek(fp_, (int64_t)data_pages_[start_idx].offset, SEEK_SET) != 0) return false;

    for (;;) {
      int fr = feed_next_page();
      if (fr <= 0) {
        eof_ = true;
        return true;
      }
      decode_available_packets();
      int64_t g = fed_granule_;
      if (g < 0) continue;
      if (g <= target_granule) {
        pending_.clear();
        pending_start_ = 0;
        continue;
      }
      int64_t keep = g - target_granule;
      size_t total = pending_frames();
      if ((int64_t)total > keep) drop_frames(total - (size_t)keep);
      output_frames_emitted_ = 0;
      total_output_frames_ =
          last_granule_ > target_granule ? (uint64_t)(last_granule_ - target_granule) : 0;
      break;
    }
    return true;
  }

  int read(float* out, size_t max_frames) override {
    size_t total = 0;
    const size_t ch = (size_t)spec_.channels;
    while (total < max_frames) {
      if (pending_frames() == 0) {
        if (eof_) break;
        decode_available_packets();
        if (pending_frames() == 0) {
          int fr = feed_next_page();
          if (fr <= 0) {
            decode_available_packets();
            eof_ = true;
            if (pending_frames() == 0) break;
          }
          continue;
        }
      }
      size_t avail = pending_frames();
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
  void cleanup() {
    if (vb_inited_) {
      vorbis_block_clear(&vb_);
      vb_inited_ = false;
    }
    if (vd_inited_) {
      vorbis_dsp_clear(&vd_);
      vd_inited_ = false;
    }
    if (vc_inited_) {
      vorbis_comment_clear(&vc_);
      vc_inited_ = false;
    }
    if (vi_inited_) {
      vorbis_info_clear(&vi_);
      vi_inited_ = false;
    }
    if (opus_) {
      opus_decoder_destroy(opus_);
      opus_ = nullptr;
    }
    if (stream_inited_) {
      ogg_stream_clear(&stream_);
      stream_inited_ = false;
    }
    if (sync_inited_) {
      ogg_sync_clear(&sync_);
      sync_inited_ = false;
    }
    if (fp_) {
      fclose(fp_);
      fp_ = nullptr;
    }
  }

  void scan_pages(std::vector<PageEntry>& out, int64_t& last_granule) {
    fseek(fp_, 0, SEEK_SET);
    uint8_t hdr[27];
    int64_t offset = 0;
    last_granule = -1;
    while (fread(hdr, 1, 27, fp_) == 27) {
      if (memcmp(hdr, "OggS", 4) != 0) break;
      uint8_t segs = hdr[26];
      uint8_t lace[255];
      if (fread(lace, 1, segs, fp_) != segs) break;
      long body = 0;
      for (int i = 0; i < segs; ++i) body += lace[i];
      int64_t granule = (int64_t)rd_le64(hdr + 6);
      int ser = (int)rd_le32(hdr + 14);
      long pageno = (long)rd_le32(hdr + 18);
      if (ser == serial_) {
        out.push_back({offset, granule, pageno});
        if (granule >= 0) last_granule = granule;
      }
      if (fseek(fp_, body, SEEK_CUR) != 0) break;
      offset += 27 + segs + body;
    }
  }

  int next_matching_page(ogg_page& pg) {
    for (;;) {
      int r = ogg_sync_pageout(&sync_, &pg);
      if (r == 1) {
        if (ogg_page_serialno(&pg) != serial_) continue;
        return 1;
      }
      if (r < 0) continue;
      char* buf = ogg_sync_buffer(&sync_, 8192);
      if (!buf) return -1;
      size_t n = fread(buf, 1, 8192, fp_);
      ogg_sync_wrote(&sync_, (long)n);
      if (n == 0) return 0;
    }
  }

  int feed_next_page() {
    ogg_page pg;
    int pr = next_matching_page(pg);
    if (pr <= 0) return pr;
    fed_granule_ = (int64_t)ogg_page_granulepos(&pg);
    ogg_stream_pagein(&stream_, &pg);
    return 1;
  }

  int next_header_packet(ogg_packet& pkt) {
    for (;;) {
      int r = ogg_stream_packetout(&stream_, &pkt);
      if (r == 1) return 1;
      if (r == -1) continue;
      ogg_page pg;
      int pr = next_matching_page(pg);
      if (pr <= 0) return pr;
      last_header_pageno_ = (long)ogg_page_pageno(&pg);
      ogg_stream_pagein(&stream_, &pg);
    }
  }

  bool init_vorbis(const ogg_packet& first, std::string& error) {
    kind_ = OggCodec::Vorbis;
    vorbis_info_init(&vi_);
    vi_inited_ = true;
    vorbis_comment_init(&vc_);
    vc_inited_ = true;
    ogg_packet pkt = first;
    for (int i = 0; i < 3; ++i) {
      if (i > 0) {
        if (next_header_packet(pkt) != 1) {
          error = "truncated Vorbis headers";
          return false;
        }
      }
      if (vorbis_synthesis_headerin(&vi_, &vc_, &pkt) < 0) {
        error = "invalid Vorbis headers";
        return false;
      }
    }
    if (vi_.channels < 1 || vi_.channels > 8 || vi_.rate <= 0) {
      error = "unsupported Vorbis channel count or sample rate";
      return false;
    }
    spec_.channels = vi_.channels;
    spec_.sample_rate = (int)vi_.rate;
    if (vorbis_synthesis_init(&vd_, &vi_) != 0) {
      error = "cannot initialize Vorbis decoder";
      return false;
    }
    vd_inited_ = true;
    vorbis_block_init(&vd_, &vb_);
    vb_inited_ = true;
    const char* s = vorbis_comment_query(&vc_, "TITLE", 0);
    if (s) meta_.title = s;
    s = vorbis_comment_query(&vc_, "ARTIST", 0);
    if (s) meta_.artist = s;
    s = vorbis_comment_query(&vc_, "ALBUM", 0);
    if (s) meta_.album = s;
    return true;
  }

  bool init_opus(const ogg_packet& first, std::string& error) {
    kind_ = OggCodec::Opus;
    const unsigned char* p = first.packet;
    int channels = p[9];
    pre_skip_ = rd_le16(p + 10);
    if (channels < 1 || channels > 2) {
      error = "multichannel Opus is not supported";
      return false;
    }
    int err = 0;
    opus_ = opus_decoder_create(48000, channels, &err);
    if (!opus_ || err != OPUS_OK) {
      error = "cannot initialize Opus decoder";
      return false;
    }
    spec_.channels = channels;
    spec_.sample_rate = 48000;
    ogg_packet pkt;
    if (next_header_packet(pkt) != 1) {
      error = "truncated Opus headers";
      return false;
    }
    if (pkt.bytes >= 8 && memcmp(pkt.packet, "OpusTags", 8) == 0) {
      parse_opus_tags(pkt.packet, (size_t)pkt.bytes, meta_);
    }
    discard_head_frames_ = pre_skip_;
    return true;
  }

  void append_pcm(const float* src, size_t frames) {
    if (frames == 0) return;
    const size_t ch = (size_t)spec_.channels;
    if (discard_head_frames_ > 0) {
      size_t skip = std::min(frames, discard_head_frames_);
      discard_head_frames_ -= skip;
      src += skip * ch;
      frames -= skip;
      if (frames == 0) return;
    }
    if (total_output_frames_ > 0) {
      if (output_frames_emitted_ >= total_output_frames_) return;
      uint64_t room = total_output_frames_ - output_frames_emitted_;
      if ((uint64_t)frames > room) frames = (size_t)room;
    }
    output_frames_emitted_ += frames;
    if (pending_start_ > 0 && pending_start_ * 2 >= pending_.size()) {
      pending_.erase(pending_.begin(), pending_.begin() + (std::ptrdiff_t)pending_start_);
      pending_start_ = 0;
    }
    pending_.insert(pending_.end(), src, src + frames * ch);
  }

  size_t pending_frames() const {
    return (pending_.size() - pending_start_) / (size_t)spec_.channels;
  }

  void drop_frames(size_t frames) {
    size_t samples = frames * (size_t)spec_.channels;
    size_t avail = pending_.size() - pending_start_;
    if (samples >= avail) {
      pending_.clear();
      pending_start_ = 0;
    } else {
      pending_start_ += samples;
    }
  }

  void decode_available_packets() {
    ogg_packet pkt;
    for (;;) {
      int r = ogg_stream_packetout(&stream_, &pkt);
      if (r == 0) break;
      if (r < 0) continue;
      if (kind_ == OggCodec::Vorbis) decode_vorbis_packet(pkt);
      else decode_opus_packet(pkt);
    }
  }

  void decode_vorbis_packet(const ogg_packet& pkt) {
    if (vorbis_synthesis(&vb_, const_cast<ogg_packet*>(&pkt)) != 0) return;
    if (vorbis_synthesis_blockin(&vd_, &vb_) != 0) return;
    float** pcm = nullptr;
    int n = 0;
    const int ch = spec_.channels;
    while ((n = vorbis_synthesis_pcmout(&vd_, &pcm)) > 0) {
      temp_.resize((size_t)n * (size_t)ch);
      for (int c = 0; c < ch; ++c) {
        const float* src = pcm[c];
        for (int i = 0; i < n; ++i) temp_[(size_t)i * ch + c] = src[i];
      }
      append_pcm(temp_.data(), (size_t)n);
      vorbis_synthesis_read(&vd_, n);
    }
  }

  void decode_opus_packet(const ogg_packet& pkt) {
    if (!opus_) return;
    const int ch = spec_.channels;
    opus_tmp_.resize((size_t)5760 * (size_t)ch);
    int n = opus_decode_float(opus_, pkt.packet, (opus_int32)pkt.bytes,
                              opus_tmp_.data(), 5760, 0);
    if (n > 0) append_pcm(opus_tmp_.data(), (size_t)n);
  }

  FILE* fp_ = nullptr;
  ogg_sync_state sync_{};
  ogg_stream_state stream_{};
  bool sync_inited_ = false;
  bool stream_inited_ = false;
  int serial_ = 0;
  OggCodec kind_ = OggCodec::Vorbis;
  AudioSpec spec_;
  TrackMeta meta_;
  std::vector<PageEntry> data_pages_;
  long last_header_pageno_ = -1;
  int64_t fed_granule_ = -1;
  int64_t last_granule_ = -1;
  bool eof_ = false;
  uint64_t total_output_frames_ = 0;
  uint64_t output_frames_emitted_ = 0;

  vorbis_info vi_{};
  vorbis_comment vc_{};
  vorbis_dsp_state vd_{};
  vorbis_block vb_{};
  bool vi_inited_ = false;
  bool vc_inited_ = false;
  bool vd_inited_ = false;
  bool vb_inited_ = false;

  OpusDecoder* opus_ = nullptr;
  uint16_t pre_skip_ = 0;
  std::vector<float> opus_tmp_;

  std::vector<float> pending_;
  std::vector<float> temp_;
  size_t pending_start_ = 0;
  size_t discard_head_frames_ = 0;
};

}  // namespace

std::unique_ptr<Decoder> make_ogg_decoder(const std::string& path,
                                          const unsigned char* /*header*/,
                                          size_t /*header_len*/,
                                          std::string& error) {
  auto d = std::make_unique<OggDecoder>();
  if (!d->init(path, error)) return nullptr;
  return d;
}
