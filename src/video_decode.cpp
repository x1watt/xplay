#include "video_decode.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

#include "codec_api.h"
#include <dav1d/dav1d.h>
#include <cerrno>

#include "video_decode.h"

namespace {

VideoFramePtr convert_vpx_image(const vpx_image_t* img, double pts) {
  if (!img || !img->planes[0] || !img->planes[1] || !img->planes[2]) return nullptr;
  if (img->d_w == 0 || img->d_h == 0) return nullptr;
  auto f = std::make_shared<VideoFrame>();
  f->width = (int)img->d_w;
  f->height = (int)img->d_h;
  f->chroma_width = (f->width + 1) / 2;
  f->chroma_height = (f->height + 1) / 2;
  f->pts = pts;
  f->y.resize((size_t)f->width * (size_t)f->height);
  f->u.resize((size_t)f->chroma_width * (size_t)f->chroma_height);
  f->v.resize((size_t)f->chroma_width * (size_t)f->chroma_height);
  for (int row = 0; row < f->height; ++row) {
    const uint8_t* src = img->planes[0] + (size_t)row * img->stride[0];
    memcpy(&f->y[(size_t)row * (size_t)f->width], src, (size_t)f->width);
  }
  for (int row = 0; row < f->chroma_height; ++row) {
    int src_row = row;
    if (src_row >= (int)((img->d_h + 1) / 2)) src_row = (int)((img->d_h - 1) / 2);
    const uint8_t* su = img->planes[1] + (size_t)src_row * img->stride[1];
    const uint8_t* sv = img->planes[2] + (size_t)src_row * img->stride[2];
    int copy_w = f->chroma_width;
    if (copy_w > (int)((img->d_w + 1) / 2)) copy_w = (int)((img->d_w + 1) / 2);
    memcpy(&f->u[(size_t)row * (size_t)f->chroma_width], su, (size_t)copy_w);
    memcpy(&f->v[(size_t)row * (size_t)f->chroma_width], sv, (size_t)copy_w);
  }
  return f;
}

class VpxVideoDecoder : public VideoDecoder {
 public:
  ~VpxVideoDecoder() override { destroy(); }

  bool init(VideoCodec codec, int width, int height,
            const std::vector<uint8_t>& /*codec_private*/, std::string& error) override {
    codec_ = codec;
    if (codec != VideoCodec::VP8 && codec != VideoCodec::VP9) {
      error = "not a VP8/VP9 stream";
      return false;
    }
    iface_ = codec == VideoCodec::VP8 ? vpx_codec_vp8_dx() : vpx_codec_vp9_dx();
    memset(&cfg_, 0, sizeof(cfg_));
    cfg_.threads = 1;
    cfg_.w = (unsigned int)width;
    cfg_.h = (unsigned int)height;
    if (!create()) {
      error = "cannot initialize VP8/VP9 decoder";
      return false;
    }
    return true;
  }

  bool decode(const uint8_t* data, size_t size, double pts,
              std::vector<VideoFramePtr>& out) override {
    if (!ctx_inited_) return false;
    vpx_codec_err_t r =
        vpx_codec_decode(&ctx_, data, (unsigned int)size, nullptr, 0);
    if (r != VPX_CODEC_OK) {
      return false;
    }
    vpx_codec_iter_t iter = nullptr;
    while (const vpx_image_t* img = vpx_codec_get_frame(&ctx_, &iter)) {
      VideoFramePtr f = convert_vpx_image(img, pts);
      if (f) out.push_back(std::move(f));
    }
    return true;
  }

  void reset() override {
    destroy();
    create();
  }

 private:
  bool create() {
    vpx_codec_dec_init(&ctx_, iface_, &cfg_, 0);
    ctx_inited_ = true;
    return true;
  }
  void destroy() {
    if (ctx_inited_) {
      vpx_codec_destroy(&ctx_);
      ctx_inited_ = false;
    }
  }

  VideoCodec codec_ = VideoCodec::VP8;
  const vpx_codec_iface_t* iface_ = nullptr;
  vpx_codec_dec_cfg_t cfg_{};
  vpx_codec_ctx_t ctx_{};
  bool ctx_inited_ = false;
};

VideoFramePtr convert_h264_frame(SBufferInfo& info, unsigned char* pData[3],
                                  double pts) {
  if (info.iBufferStatus != 1 || !pData[0] || !pData[1] || !pData[2]) return nullptr;
  int w = info.UsrData.sSystemBuffer.iWidth;
  int h = info.UsrData.sSystemBuffer.iHeight;
  int stride_y = info.UsrData.sSystemBuffer.iStride[0];
  int stride_uv = info.UsrData.sSystemBuffer.iStride[1];
  if (w <= 0 || h <= 0 || stride_y < w || stride_uv <= 0) return nullptr;
  auto f = std::make_shared<VideoFrame>();
  f->width = w;
  f->height = h;
  f->chroma_width = (w + 1) / 2;
  f->chroma_height = (h + 1) / 2;
  f->pts = pts;
  f->y.resize((size_t)w * (size_t)h);
  f->u.resize((size_t)f->chroma_width * (size_t)f->chroma_height);
  f->v.resize((size_t)f->chroma_width * (size_t)f->chroma_height);
  for (int row = 0; row < h; ++row) {
    memcpy(&f->y[(size_t)row * (size_t)w], pData[0] + (size_t)row * (size_t)stride_y,
           (size_t)w);
  }
  for (int row = 0; row < f->chroma_height; ++row) {
    memcpy(&f->u[(size_t)row * (size_t)f->chroma_width],
           pData[1] + (size_t)row * (size_t)stride_uv, (size_t)f->chroma_width);
    memcpy(&f->v[(size_t)row * (size_t)f->chroma_width],
           pData[2] + (size_t)row * (size_t)stride_uv, (size_t)f->chroma_width);
  }
  return f;
}

class H264VideoDecoder : public VideoDecoder {
 public:
  ~H264VideoDecoder() override { cleanup(); }

  bool init(VideoCodec codec, int /*width*/, int /*height*/,
            const std::vector<uint8_t>& codec_private, std::string& error) override {
    if (codec != VideoCodec::H264) {
      error = "not an H.264 stream";
      return false;
    }
    parse_avcc(codec_private);
    if (!create()) {
      error = "cannot initialize H.264 decoder";
      return false;
    }
    return true;
  }

  bool decode(const uint8_t* data, size_t size, double pts,
              std::vector<VideoFramePtr>& out) override {
    if (!dec_) return false;
    if (need_headers_ && !headers_.empty()) {
      feed_headers();
      need_headers_ = false;
    }
    std::vector<unsigned char> annexb;
    if (avcc_) {
      size_t pos = 0;
      while (pos + (size_t)length_size_ <= size) {
        size_t nal_len = 0;
        for (int i = 0; i < length_size_; ++i) {
          nal_len = (nal_len << 8) | data[pos + (size_t)i];
        }
        pos += (size_t)length_size_;
        if (nal_len == 0 || pos + nal_len > size) break;
        annexb.insert(annexb.end(), {0, 0, 0, 1});
        annexb.insert(annexb.end(), data + pos, data + pos + nal_len);
        pos += nal_len;
      }
    } else {
      if (size >= 4 && data[0] == 0 && data[1] == 0 &&
          (data[2] == 1 || (data[2] == 0 && data[3] == 1))) {
        annexb.assign(data, data + size);
      } else {
        annexb.insert(annexb.end(), {0, 0, 0, 1});
        annexb.insert(annexb.end(), data, data + size);
      }
    }
    if (annexb.empty()) return false;
    unsigned char* pData[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info;
    memset(&info, 0, sizeof(info));
    dec_->DecodeFrame2(annexb.data(), (int)annexb.size(), pData, &info);
    emit(info, pData, pts, out);
    for (int i = 0; i < 4; ++i) {
      memset(&info, 0, sizeof(info));
      pData[0] = pData[1] = pData[2] = nullptr;
      dec_->DecodeFrame2(nullptr, 0, pData, &info);
      size_t before = out.size();
      emit(info, pData, pts, out);
      if (out.size() == before) break;
    }
    return true;
  }

  void reset() override {
    cleanup();
    create();
  }

 private:
  void parse_avcc(const std::vector<uint8_t>& priv) {
    headers_.clear();
    length_size_ = 4;
    avcc_ = false;
    if (priv.size() < 7 || priv[0] != 1) return;
    avcc_ = true;
    length_size_ = (priv[4] & 3) + 1;
    if (length_size_ < 1 || length_size_ > 4) length_size_ = 4;
    size_t p = 5;
    if (p >= priv.size()) return;
    int num_sps = priv[p++] & 0x1f;
    for (int i = 0; i < num_sps; ++i) {
      if (p + 2 > priv.size()) break;
      size_t len = ((size_t)priv[p] << 8) | priv[p + 1];
      p += 2;
      if (p + len > priv.size()) break;
      headers_.insert(headers_.end(), {0, 0, 0, 1});
      headers_.insert(headers_.end(), priv.begin() + (std::ptrdiff_t)p,
                      priv.begin() + (std::ptrdiff_t)(p + len));
      p += len;
    }
    if (p >= priv.size()) return;
    int num_pps = priv[p++];
    for (int i = 0; i < num_pps; ++i) {
      if (p + 2 > priv.size()) break;
      size_t len = ((size_t)priv[p] << 8) | priv[p + 1];
      p += 2;
      if (p + len > priv.size()) break;
      headers_.insert(headers_.end(), {0, 0, 0, 1});
      headers_.insert(headers_.end(), priv.begin() + (std::ptrdiff_t)p,
                      priv.begin() + (std::ptrdiff_t)(p + len));
      p += len;
    }
  }

  void feed_headers() {
    if (!dec_ || headers_.empty()) return;
    unsigned char* pData[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info;
    memset(&info, 0, sizeof(info));
    dec_->DecodeFrame2(headers_.data(), (int)headers_.size(), pData, &info);
  }

  void emit(SBufferInfo& info, unsigned char* pData[3], double pts,
            std::vector<VideoFramePtr>& out) {
    VideoFramePtr f = convert_h264_frame(info, pData, pts);
    if (f) out.push_back(std::move(f));
  }

  bool create() {
    if (WelsCreateDecoder(&dec_) != 0 || !dec_) {
      dec_ = nullptr;
      return false;
    }
    SDecodingParam param;
    memset(&param, 0, sizeof(param));
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_DEFAULT;
    param.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    param.uiTargetDqLayer = (uint8_t)-1;
    if (dec_->Initialize(&param) != 0) {
      cleanup();
      return false;
    }
    need_headers_ = true;
    return true;
  }

  void cleanup() {
    if (dec_) {
      dec_->Uninitialize();
      WelsDestroyDecoder(dec_);
      dec_ = nullptr;
    }
  }

  ISVCDecoder* dec_ = nullptr;
  bool avcc_ = false;
  int length_size_ = 4;
  bool need_headers_ = true;
  std::vector<uint8_t> headers_;
};

class Dav1dVideoDecoder : public VideoDecoder {
 public:
  ~Dav1dVideoDecoder() override { close_decoder(); }

  bool init(VideoCodec codec, int /*width*/, int /*height*/,
            const std::vector<uint8_t>& /*codec_private*/, std::string& error) override {
    if (codec != VideoCodec::AV1) {
      error = "not an AV1 stream";
      return false;
    }
    dav1d_default_settings(&settings_);
    settings_.n_threads = 1;
    settings_.max_frame_delay = 1;
    if (dav1d_open(&ctx_, &settings_) != 0 || !ctx_) {
      ctx_ = nullptr;
      error = "cannot initialize AV1 decoder";
      return false;
    }
    return true;
  }

  bool decode(const uint8_t* data, size_t size, double pts,
              std::vector<VideoFramePtr>& out) override {
    if (!ctx_) return false;
    Dav1dData d;
    memset(&d, 0, sizeof(d));
    uint8_t* buf = dav1d_data_create(&d, size);
    if (!buf) return false;
    memcpy(buf, data, size);
    int r = dav1d_send_data(ctx_, &d);
    if (r < 0 && r != DAV1D_ERR(EAGAIN)) {
      dav1d_data_unref(&d);
      return false;
    }
    if (r == DAV1D_ERR(EAGAIN)) {
      Dav1dPicture pic;
      memset(&pic, 0, sizeof(pic));
      while (dav1d_get_picture(ctx_, &pic) == 0) {
        emit(pic, pts, out);
        dav1d_picture_unref(&pic);
        memset(&pic, 0, sizeof(pic));
      }
      r = dav1d_send_data(ctx_, &d);
      if (r < 0) {
        dav1d_data_unref(&d);
        return false;
      }
    }
    for (;;) {
      Dav1dPicture pic;
      memset(&pic, 0, sizeof(pic));
      if (dav1d_get_picture(ctx_, &pic) != 0) break;
      emit(pic, pts, out);
      dav1d_picture_unref(&pic);
    }
    return true;
  }

  void reset() override {
    if (ctx_) dav1d_flush(ctx_);
  }

 private:
  void emit(Dav1dPicture& pic, double pts, std::vector<VideoFramePtr>& out) {
    if (!pic.data[0] || pic.p.bpc != 8) return;
    if (pic.p.layout != DAV1D_PIXEL_LAYOUT_I420 &&
        pic.p.layout != DAV1D_PIXEL_LAYOUT_I400) {
      return;
    }
    auto f = std::make_shared<VideoFrame>();
    f->width = pic.p.w;
    f->height = pic.p.h;
    f->chroma_width = (f->width + 1) / 2;
    f->chroma_height = (f->height + 1) / 2;
    f->pts = pts;
    f->y.resize((size_t)f->width * (size_t)f->height);
    f->u.assign((size_t)f->chroma_width * (size_t)f->chroma_height, 128);
    f->v.assign((size_t)f->chroma_width * (size_t)f->chroma_height, 128);
    const uint8_t* ysrc = static_cast<const uint8_t*>(pic.data[0]);
    for (int row = 0; row < f->height; ++row) {
      memcpy(&f->y[(size_t)row * (size_t)f->width],
             ysrc + (size_t)row * (size_t)pic.stride[0], (size_t)f->width);
    }
    if (pic.p.layout == DAV1D_PIXEL_LAYOUT_I420 && pic.data[1] && pic.data[2]) {
      const uint8_t* usrc = static_cast<const uint8_t*>(pic.data[1]);
      const uint8_t* vsrc = static_cast<const uint8_t*>(pic.data[2]);
      for (int row = 0; row < f->chroma_height; ++row) {
        memcpy(&f->u[(size_t)row * (size_t)f->chroma_width],
               usrc + (size_t)row * (size_t)pic.stride[1],
               (size_t)f->chroma_width);
        memcpy(&f->v[(size_t)row * (size_t)f->chroma_width],
               vsrc + (size_t)row * (size_t)pic.stride[1],
               (size_t)f->chroma_width);
      }
    }
    out.push_back(std::move(f));
  }
  void close_decoder() {
    if (ctx_) {
      dav1d_close(&ctx_);
      ctx_ = nullptr;
    }
  }

  Dav1dSettings settings_{};
  Dav1dContext* ctx_ = nullptr;
};

class UniversalVideoDecoder : public VideoDecoder {
 public:
  ~UniversalVideoDecoder() override = default;
  bool init(VideoCodec codec, int width, int height,
            const std::vector<uint8_t>& priv, std::string& error) override {
    if (codec == VideoCodec::H264) impl_ = std::make_unique<H264VideoDecoder>();
    else if (codec == VideoCodec::AV1) impl_ = std::make_unique<Dav1dVideoDecoder>();
    else impl_ = std::make_unique<VpxVideoDecoder>();
    return impl_->init(codec, width, height, priv, error);
  }
  bool decode(const uint8_t* data, size_t size, double pts,
              std::vector<VideoFramePtr>& out) override {
    return impl_ && impl_->decode(data, size, pts, out);
  }
  void reset() override {
    if (impl_) impl_->reset();
  }

 private:
  std::unique_ptr<VideoDecoder> impl_;
};

}  // namespace

std::unique_ptr<VideoDecoder> make_video_decoder() {
  return std::make_unique<UniversalVideoDecoder>();
}
