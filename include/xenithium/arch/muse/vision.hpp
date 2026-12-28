// Xenithium · muse arch: Muse-Glimmer-1.5-30B multimodal Vision Encoder (GPU + zero-VRAM CPU offload),
// host-RAM VisionStore, and OpenAI / Anthropic MediaHook for TP1 / TP2 / TP4.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "xenithium/core/lazy_media_store.hpp"
#include "xenithium/server/server.hpp"
#include "xenithium/util/video.hpp"
#include "xenithium/util/image.hpp"

namespace xenithium {
class Fabric;
}

namespace xenithium::arch::muse {

struct VisionPackConfig {
  int hidden = 1536;
  int intermediate = 8960;
  int heads = 16;
  int layers = 50;
  int patch_size = 14;
  int patch_temporal = 2;
  int merge_size = 2;
  int pos_emb_h = 32;
  int pos_emb_w = 32;
  float ln_eps = 1e-5f;
  float rope_theta = 10000.0f;
  std::vector<uint8_t> is_full_attn;  // [layers]: 1 = full_attention, 0 = window_attention
  int out_hidden = 6144;
  int projector_hidden = 4096;
  int text_hidden = 6656;
  float text_rms_eps = 1e-5f;
  int32_t image_token_id = 200092;
  int32_t image_start_id = 200080;
  int32_t image_end_id = 200081;
  int32_t video_token_id = 200091;

  int head_dim() const { return hidden / heads; }
  int patch_dim() const { return patch_temporal * 3 * patch_size * patch_size; }
  int window_patches() const { return pos_emb_h; }  // 32 patches = 448 px
};

struct VisionStats {
  bool cpu_offload = false;
  double load_seconds = 0.0;
  size_t gpu_bytes = 0;   // 0 in CPU offload mode
  size_t host_bytes = 0;
  int layers = 0;
};

// One contiguous span of virtual image rows to copy into S.res during EngineModel::prefill().
struct ImageEmbedSpan {
  int row0 = 0;
  int len = 0;
  const uint16_t *data = nullptr;  // [len][text_hidden] bf16 on host
  std::shared_ptr<const void> hold;  // keeps data valid
};

class MuseVisionEncoder {
 public:
  // fab may be nullptr when cpu_offload == true (0.00 GiB GPU VRAM).
  MuseVisionEncoder(Fabric *fab, const std::string &pack_dir, bool cpu_offload, int threads = 16);
  ~MuseVisionEncoder();
  MuseVisionEncoder(const MuseVisionEncoder &) = delete;
  MuseVisionEncoder &operator=(const MuseVisionEncoder &) = delete;

  const VisionPackConfig &config() const;
  const VisionStats &stats() const;

  // Preprocess + encode one RGB image into [n_merged][text_hidden] bf16 (perception_emb_norm applied).
  bool encode_image(const util::Image &img, int64_t max_pixels, std::vector<uint16_t> &out_bf16, int &n_merged,
                    double &encode_ms, std::string &err);

  // The rows encode_image makes of an image of this size.
  int tokens_for(int w, int h, int64_t max_pixels) const;

  // Direct patch-input forward (for exact PyTorch golden parity verification): pv is [gh * gw][1176] fp32.
  void encode_patches(const float *pv, int gh, int gw, std::vector<uint16_t> &out_bf16, double &encode_ms);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// The images of live requests, in host RAM (0.00 GiB GPU VRAM), shared across TP1 / TP2 / TP4 ranks. An image is encoded when
// it arrives or, past max_images full-size images waiting that way, when prompt processing reaches it (core::LazyMediaStore):
// a request can carry as many images as its context holds.
class MuseVisionStore {
 public:
  MuseVisionStore(std::unique_ptr<MuseVisionEncoder> enc, int64_t vocab, int64_t max_pixels, int max_images);
  MuseVisionStore(const MuseVisionStore &) = delete;
  MuseVisionStore &operator=(const MuseVisionStore &) = delete;

  int64_t vocab() const { return vocab_; }
  int64_t id_space() const { return lazy_.id_space(); }      // image token ids are vocab() .. vocab() + id_space() - 1
  int64_t ahead_rows() const { return lazy_.ahead_rows(); }  // rows encoded ahead of prompt processing at most
  // #166-C: deprecated alias kept for callers that sized a prompt from the old row-pool capacity. The pool is gone; the
  // id space is now the only bound, so this returns it.
  [[deprecated("use id_space()")]] int64_t capacity_rows() const { return lazy_.id_space(); }
  int text_hidden() const { return enc_->config().text_hidden; }
  int64_t max_pixels() const { return max_pixels_; }
  const VisionPackConfig &config() const { return enc_->config(); }
  const VisionStats &stats() const { return enc_->stats(); }

  // Names the image: virtual token IDs [base, base + count) + RAII lease.
  bool add_image(util::Image &&img, server::MediaHook::Source &&src, server::MediaHook::Tokens &out, int &status, std::string &err);
  // The same for an image the store already holds: no pixels are copied and no source is kept (#166-D).
  bool add_image_ref(const util::Image &img, server::MediaHook::Source &&src, server::MediaHook::Tokens &out, int &status,
                     std::string &err);
  // Whether a live request already names this image (its rows are cached, pinned or still to be encoded).
  bool has_hash(const core::MediaHash128 &hash) const { return lazy_.has_hash(hash); }

  // The embeddings of image token `row` (id - vocab()) and up to want - 1 after it. The caller holds the request's lease and
  // keeps the view's hold until the rows are copied. Throws util::MediaRowsError.
  core::LazyMediaStore::View view(int64_t row, int want) { return lazy_.view(row, want); }

 private:
  std::unique_ptr<MuseVisionEncoder> enc_;
  int64_t vocab_ = 0;
  int64_t max_pixels_ = 1048576;
  core::LazyMediaStore lazy_;
};

// OpenAI / Anthropic MediaHook backed by MuseVisionStore.
class MuseMediaHook final : public server::MediaHook {
 public:
  explicit MuseMediaHook(MuseVisionStore &store, const std::string &vision_ffmpeg = {}) : store_(store) {
    if (!vision_ffmpeg.empty()) {
      std::string why;
      (void)util::find_video_tools(vision_ffmpeg, tools_, why);
    }
  }
  bool add_image(const util::Image &img, Tokens &out, int &status, std::string &err, uint64_t owner = 0) override {
    (void)owner;
    Source src;
    src.hash = core::media_image_hash_128(img.rgb.data(), img.rgb.size(), img.w, img.h, "muse-emb-v1", store_.max_pixels());
    // #166-D: hash first and only copy the RGB buffer when the store does not already hold this image. The old code
    // copied ~3 MiB of pixels on every request, including cache hits. The server's own path (add_image_source) already
    // hands the pixels over by move, so this copy only ever happens for a caller that has no bytes to give.
    if (store_.has_hash(src.hash)) return store_.add_image_ref(img, std::move(src), out, status, err);
    util::Image copy = img;
    return store_.add_image(std::move(copy), std::move(src), out, status, err);
  }
  bool add_image_source(util::Image &&img, Source &&src, Tokens &out, int &status, std::string &err, uint64_t owner = 0) override {
    (void)owner;
    return store_.add_image(std::move(img), std::move(src), out, status, err);
  }
  bool decode_image_aux(const std::string &bytes, util::Image &out, std::string &err) override {
    if (tools_.ffmpeg.empty()) return false;
    return util::decode_image_ffmpeg(bytes, tools_, 120.0, out, err);
  }
  int32_t image_token() const override { return store_.config().image_token_id; }
  int32_t image_start() const override { return store_.config().image_start_id; }
  int32_t image_end() const override { return store_.config().image_end_id; }
  int64_t max_pixels() const override { return store_.max_pixels(); }
  int32_t pad_token(int64_t) const override { return store_.config().image_token_id; }
  std::string media_tag() const override { return "muse"; }

 private:
  MuseVisionStore &store_;
  util::VideoTools tools_;
};

// Locate pack directory containing muse_vision_q8g128.safetensors (explicit dir, or <model_dir>/vision-pack, or <model_dir>).
std::string resolve_vision_pack_dir(const std::string &vision_model_opt, const std::string &model_dir);

}  // namespace xenithium::arch::muse
