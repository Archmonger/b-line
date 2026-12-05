// Xenithium · qwen38 MoE weights per (card, layer) for kernels::moe_decode.
//
// Router: mlp.gate (512 rows) with mlp.shared_expert_gate appended (bf16, 528 rows padded).
// Shared expert: gate_proj with up_proj appended (int8, 1280 rows) and down_proj (int8). All
// replicated (dense plan). The expert blob tables are set separately: they come from wherever
// the experts live (ExpertStore, or a probe's own single-layer upload).
// Changed in 2026 by nxtlvltech for an unofficial Qwen4-35B-A3B / Arc Pro B70 port (not upstream; see NOTICE, CHANGES.md):
// the experts' format (int4 g128 or int8 rows) carried to the kernels' shape and blob layouts.
#pragma once

#include <vector>

#include "xenithium/arch/qwen38/arch.hpp"
#include "xenithium/arch/qwen38/experts.hpp"
#include "xenithium/kernels/moe/moe.hpp"
#include "xenithium/load/dense_store.hpp"

namespace xenithium::arch::qwen38 {

kernels::MoeBlobLayout moe_blob_layout(const ExpertLayout &lay);
// The kernels' name of the checkpoint's expert format (Config::wfmt).
inline kernels::MoeWFmt moe_wfmt(const Config &c) { return c.wfmt == ExpertFormat::w8r1 ? kernels::MoeWFmt::w8r1 : kernels::MoeWFmt::w4g128; }
// The per-card blob layout of this checkpoint's experts over `cards` (kernels::moe_tp_layout in its format; cards 1 =
// the whole expert in the TP layout); stride: its bytes per blob.
inline kernels::MoeBlobLayout expert_tp_layout(const Config &c, int cards, size_t *stride) {
  return kernels::moe_tp_layout(c.hidden, c.moe_inter, cards, stride, moe_wfmt(c));
}

struct MoeSet {
  kernels::MoeShape shape;                            // card = 0; use shape_of(c)
  std::vector<std::vector<kernels::MoeWeights>> w;    // [card][layer], blobs null
  kernels::MoeShape shape_of(int card) const {
    kernels::MoeShape s = shape;
    s.card = card;
    return s;
  }
  static MoeSet from(const load::DenseStore &dense, const Config &cfg, int cards, bool tp = false);
};

}  // namespace xenithium::arch::qwen38
