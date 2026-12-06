// Xenithium · qwen38 routed experts: the on-card blob layout and its packer.
//
// One expert = one contiguous blob, so placement (hot / cold / lent) moves whole blobs:
//
//   [gate|up codes]  W4 tiles, k = hidden, n = 2 x inter (gate columns, then up columns)
//   [down codes]     W4 tiles, k = inter,  n = hidden
//   [gate|up scales] fp16 [hidden / 128][2 x inter]  (row g = gate scales | up scales)
//   [down scales]    fp16 [inter / 128][hidden]
//
// Codes first keeps every tile block 4 KiB-aligned inside the blob for this model's dims;
// the stride between blobs is rounded up to 4 KiB. The checkpoint's qzeros are not stored:
// the packer checks that every qzeros word is the symmetric zero and throws otherwise.
// int8-row experts (Config::wfmt w8r1): the blob of kernels/pack.hpp moe_w8_layout instead (int8 tiles of
// pack_dense_i8, fp32 row scales), the same stride rule.
// Changed in 2026 by nxtlvltech for an unofficial Qwen4-35B-A3B / Arc Pro B70 port (not upstream; see NOTICE, CHANGES.md):
// the int8-row expert format (w8r1), its native pack names and the file checks.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "xenithium/arch/qwen38/arch.hpp"
#include "xenithium/model/bulk_read.hpp"

namespace xenithium::arch::qwen38 {

struct ExpertLayout {
  ExpertFormat fmt = ExpertFormat::w4g128;
  int hidden = 0, inter = 0;
  size_t gu_codes = 0, dn_codes = 0, gu_scales = 0, dn_scales = 0;  // section offsets
  size_t bytes = 0;   // payload
  size_t stride = 0;  // bytes rounded up to 4 KiB: blob i starts at i * stride
  static ExpertLayout of(const Config &c);
};

// The checkpoint tensors of one expert in a fixed order, for bulk reads: int4 = gate/up/down x qweight/qzeros/scales
// (9), int8 rows = gate/up/down x weight/weight_scale (6).
std::vector<const model::TensorInfo *> expert_tensors(const model::Checkpoint &ck, int layer, int expert, ExpertFormat fmt = ExpertFormat::w4g128);

// Packs expert (layer, e) from bytes already read into `buf` into `out` (layout.stride
// bytes, the padding zeroed): int4 = the gate|up codes in the s4 operand order (pack_w4_gptq_cat_s4), the down codes in
// the nibble order (throws on a non-symmetric qzeros word); int8 rows = kernels::moe_w8_pack.
void pack_expert(const ExpertLayout &lay, const model::Checkpoint &ck, const model::BulkBuffer &buf, int layer, int expert,
                 uint8_t *out);

std::string expert_name(int layer, int expert, const char *proj, const char *part);

// A bake's prepacked per-card TP2 blobs of one layer (relative to <model>/native): pack_expert's bytes split by
// moe_split_tp. int4: "/experts-LNN.s4.tp2" (the ".s4" names the gate|up order; files without it, experts-LNN.tp2, were
// written in the nibble order before it and are refused by native_blob_dir); int8 rows: "/experts-LNN.w8r1.tp2".
std::string native_expert_file(int layer, ExpertFormat fmt = ExpertFormat::w4g128);
// <model_dir>/native when it holds prepacked blobs of this format (layer 0's file), nullopt when it holds none. Throws when
// it holds only the other format's packs ("run pack-native again or remove native/") or only the older nibble-order files.
// (The loader checks each file's size: 2 x experts x the TP2 stride.)
std::optional<std::string> native_blob_dir(const std::string &model_dir, ExpertFormat fmt = ExpertFormat::w4g128);

// The safetensors metadata (__metadata__) of one file; empty when it has none. Throws on an unreadable header.
std::map<std::string, std::string> safetensors_metadata(const std::string &path);
// The expert files against the config's format, by their metadata: every shard holding routed experts must say
// xenithium_expert_format "w8r1" (w8r1), or must not name another format (w4g128: an AutoRound / GPTQ export has none).
// Returns "" when they agree, else the problem (validate() lists it; the expert store throws it).
std::string check_expert_files(const model::Checkpoint &ck, ExpertFormat fmt);

}  // namespace xenithium::arch::qwen38
