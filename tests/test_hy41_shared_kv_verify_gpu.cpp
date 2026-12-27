// SPDX-License-Identifier: Apache-2.0
// GPU Parity & Silicon Microbench for v1.5.8 P5-D:
//   - Hy41IdxUnionVerifyK (k_idx_union_verify_groups): bit-exact reuse=0 sparse-group union + 2047->2048 seam
//   - Hy41MlaDecSharedKv16HK (16H/WG, 73.5 KiB SLM, 0 spills): SWA 512, dense DSA, sparse reuse=1 & reuse=0 union
//   - Hy41MlaDecSharedKvK (8H/WG, 71.0 KiB SLM, 0 spills): extended with bit-exact reuse=0 union
//   - Fused skip_merge=true + k_mla_project_v_and_gate_q8 parity across n_splits={8,16,32} & split_stride={16,32}
//   - Multi-slot safety check (shared_kv_safe=false with distinct slot_ids)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <vector>

#include "arch/hy41/kernels.hpp"

using namespace xenithium;
using namespace xenithium::arch::hy41;
using bf16 = sycl::ext::oneapi::bfloat16;

namespace {

int g_fail = 0;
#define CHECK(cond, msg)                                                                  \
  do {                                                                                    \
    if (!(cond)) {                                                                        \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));              \
      ++g_fail;                                                                           \
    }                                                                                     \
  } while (0)

struct DiffStats {
  double cos = 0.0;
  float max_abs = 0.0f;
  size_t bit_diff = 0;
};

DiffStats compare_bf16(const std::vector<bf16> &a, const std::vector<bf16> &b) {
  double dot = 0.0, na = 0.0, nb = 0.0;
  float ma = 0.0f;
  size_t bd = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const float fa = static_cast<float>(a[i]);
    const float fb = static_cast<float>(b[i]);
    dot += static_cast<double>(fa) * static_cast<double>(fb);
    na += static_cast<double>(fa) * static_cast<double>(fa);
    nb += static_cast<double>(fb) * static_cast<double>(fb);
    const float d = std::fabs(fa - fb);
    if (d > ma) ma = d;
    uint16_t ua, ub;
    std::memcpy(&ua, &a[i], 2);
    std::memcpy(&ub, &b[i], 2);
    if (ua != ub) ++bd;
  }
  DiffStats s;
  s.cos = (na > 0.0 && nb > 0.0) ? (dot / (std::sqrt(na) * std::sqrt(nb))) : 1.0;
  s.max_abs = ma;
  s.bit_diff = bd;
  return s;
}

double now_us() {
  return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// CPU FP64 oracle for MLA attention (exact reference for SWA, dense DSA, sparse reuse=1 & reuse=0, linear & ZE tree!)
void ref_mla_cpu(int rows, int n_heads, bool is_swa, int swa_window, int swa_ring_cap, int max_ctx,
                 const std::vector<bf16> &q_abs, const std::vector<float> &sinks,
                 const std::vector<int32_t> &slot_ids,
                 const std::vector<int32_t> &positions, const std::vector<int32_t> *rope_pos,
                 const std::vector<uint16_t> *tree_mask,
                 const std::vector<bf16> &kv_f16_all,  // [n_slots, cap, 576]
                 const std::vector<int32_t> *sparse_idx, int sparse_k,
                 const std::vector<int32_t> *idx_hist_pos,
                 std::vector<bf16> &out_bf16) {
  out_bf16.assign(static_cast<size_t>(rows) * static_cast<size_t>(n_heads) * 512u, bf16(0.0f));
  const float scale = 1.0f / std::sqrt(256.0f);
  const int base_pos = positions[0];
  const bool has_tree = (tree_mask != nullptr);
  const int cap = is_swa ? swa_ring_cap : max_ctx;

  for (int r = 0; r < rows; ++r) {
    const int sl = slot_ids[static_cast<size_t>(r)];
    const int true_pos = rope_pos ? (*rope_pos)[static_cast<size_t>(r)] : positions[static_cast<size_t>(r)];
    const int pos_clamped = std::clamp(true_pos, 0, max_ctx - 1);
    const uint16_t mask_r = has_tree ? (*tree_mask)[static_cast<size_t>(r)] : 0u;
    const int hist_p = (has_tree && idx_hist_pos != nullptr) ? (*idx_hist_pos)[static_cast<size_t>(r)] : positions[static_cast<size_t>(r)];
    const int hist_clamped = std::clamp(hist_p, 0, max_ctx - 1);
    const bool row_sparse_sel = (!is_swa) && (sparse_idx != nullptr) && (sparse_k > 0) && ((hist_clamped >> 2) >= 512);
    const int t_begin = is_swa ? std::max(0, pos_clamped + 1 - swa_window) : 0;

    std::vector<int> valid_ts;
    if (!row_sparse_sel) {
      const int dense_end = has_tree ? std::min(base_pos + rows, max_ctx) : (pos_clamped + 1);
      for (int t = t_begin; t < dense_end; ++t) {
        if (t < 0 || t >= max_ctx) continue;
        if (!has_tree) {
          if (t <= pos_clamped) valid_ts.push_back(t);
        } else if (t < base_pos) {
          valid_ts.push_back(t);
        } else {
          const int j = t - base_pos;
          if (j < 16 && ((mask_r & (1u << j)) != 0u)) valid_ts.push_back(t);
        }
      }
    } else {
      for (int k = 0; k < sparse_k; ++k) {
        const int t = (*sparse_idx)[static_cast<size_t>(r) * static_cast<size_t>(sparse_k) + static_cast<size_t>(k)];
        if (t < 0 || t >= max_ctx) continue;
        if (has_tree ? (t < base_pos) : (t <= pos_clamped)) valid_ts.push_back(t);
      }
      if (has_tree) {
        for (int j = 0; j < rows; ++j) {
          const int t = base_pos + j;
          if (t >= 0 && t < max_ctx && j < 16 && ((mask_r & (1u << j)) != 0u)) valid_ts.push_back(t);
        }
      }
    }

    for (int hd = 0; hd < n_heads; ++hd) {
      const bf16 *qp = q_abs.data() + (static_cast<size_t>(r) * static_cast<size_t>(n_heads) + static_cast<size_t>(hd)) * 576u;
      std::vector<float> scores(valid_ts.size());
      float m = sinks[static_cast<size_t>(hd)];
      for (size_t i = 0; i < valid_ts.size(); ++i) {
        const int t = valid_ts[i];
        const int kv_row = is_swa ? (t % swa_ring_cap) : t;
        const bf16 *kp = kv_f16_all.data() + (static_cast<size_t>(sl) * static_cast<size_t>(cap) + static_cast<size_t>(kv_row)) * 576u;
        double dot = 0.0;
        for (int d = 0; d < 576; ++d) dot += static_cast<double>(static_cast<float>(qp[d])) * static_cast<double>(static_cast<float>(kp[d]));
        scores[i] = static_cast<float>(dot) * scale;
        if (scores[i] > m) m = scores[i];
      }
      double l = std::exp(static_cast<double>(sinks[static_cast<size_t>(hd)] - m));
      std::vector<double> acc(512, 0.0);
      for (size_t i = 0; i < valid_ts.size(); ++i) {
        const double w = std::exp(static_cast<double>(scores[i] - m));
        l += w;
        const int t = valid_ts[i];
        const int kv_row = is_swa ? (t % swa_ring_cap) : t;
        const bf16 *vp = kv_f16_all.data() + (static_cast<size_t>(sl) * static_cast<size_t>(cap) + static_cast<size_t>(kv_row)) * 576u;
        for (int d = 0; d < 512; ++d) acc[static_cast<size_t>(d)] += w * static_cast<double>(static_cast<float>(vp[d]));
      }
      bf16 *op = out_bf16.data() + (static_cast<size_t>(r) * static_cast<size_t>(n_heads) + static_cast<size_t>(hd)) * 512u;
      for (int d = 0; d < 512; ++d) op[d] = bf16(static_cast<float>(acc[static_cast<size_t>(d)] / l));
    }
  }
}

// Build realistic sorted 512-group sparse index rows with configurable overlap ratio (in [0, 1])
void build_sparse_rows(int rows, int max_ctx, bool is_tree,
                       const std::vector<int32_t> &positions,
                       const std::vector<int32_t> &idx_hist_pos,
                       double overlap_frac, uint32_t seed,
                       std::vector<int32_t> &out_2048,
                       bool shuffle_within_row = false) {
  out_2048.assign(static_cast<size_t>(rows) * 2048u, -1);
  std::mt19937 rng(seed);
  const int base_hist = std::clamp(is_tree ? idx_hist_pos[0] : positions[0], 0, max_ctx - 1);
  const int base_own = base_hist >> 2;
  const int n_shared = std::clamp(static_cast<int>(std::round(511.0 * overlap_frac)), 0, 511);

  std::vector<int> pool;
  if (base_own >= 512) {
    pool.resize(static_cast<size_t>(base_own));
    for (int g = 0; g < base_own; ++g) pool[static_cast<size_t>(g)] = g;
    std::shuffle(pool.begin(), pool.end(), rng);
  }
  std::vector<int> shared_g;
  if (base_own >= 512) {
    shared_g.assign(pool.begin(), pool.begin() + n_shared);
  }

  for (int r = 0; r < rows; ++r) {
    const int hp = std::clamp(is_tree ? idx_hist_pos[static_cast<size_t>(r)] : positions[static_cast<size_t>(r)], 0, max_ctx - 1);
    const int own_g = hp >> 2;
    if (own_g < 512) {
      // Simulate k_idx_score_and_select early return (leaves garbage/uninitialized values in out_2048!)
      for (int k = 0; k < 2048; ++k) out_2048[static_cast<size_t>(r) * 2048u + static_cast<size_t>(k)] = 0x13579BDF;
      continue;
    }
    std::vector<int> gs = shared_g;
    if (overlap_frac == 0.0 && own_g >= rows * 511) {
      // Disjoint worst-case U = rows * 511 + own_g
      gs.clear();
      for (int i = 0; i < 511; ++i) gs.push_back(r * 511 + i);
    } else {
      std::set<int> used(gs.begin(), gs.end());
      std::uniform_int_distribution<int> gd(0, own_g - 1);
      while (static_cast<int>(gs.size()) < 511) {
        const int cand = gd(rng);
        if (used.insert(cand).second) gs.push_back(cand);
      }
    }
    if (!shuffle_within_row) {
      std::sort(gs.begin(), gs.end());
    } else {
      std::shuffle(gs.begin(), gs.end(), rng);
    }
    int32_t *row_p = out_2048.data() + static_cast<size_t>(r) * 2048u;
    for (int i = 0; i < 511; ++i) {
      for (int u = 0; u < 4; ++u) row_p[i * 4 + u] = gs[static_cast<size_t>(i)] * 4 + u;
    }
    for (int u = 0; u < 4; ++u) {
      const int t = own_g * 4 + u;
      row_p[2044 + u] = (t <= hp) ? t : -1;
    }
  }
}

void verify_union_gpu_vs_cpu(sycl::queue &q, const char *label, int rows, int max_ctx, bool is_tree,
                             const std::vector<int32_t> &h_pos, const std::vector<int32_t> &h_hist,
                             const std::vector<int32_t> &h_sp,
                             int32_t *d_pos, int32_t *d_hist, int32_t *d_sp,
                             int32_t *d_ug, uint8_t *d_um, int32_t *d_un) {
  q.memcpy(d_pos, h_pos.data(), static_cast<size_t>(rows) * sizeof(int32_t));
  q.memcpy(d_hist, h_hist.data(), static_cast<size_t>(rows) * sizeof(int32_t));
  q.memcpy(d_sp, h_sp.data(), static_cast<size_t>(rows) * 2048u * sizeof(int32_t));
  q.memset(d_ug, 0xFF, 4096u * sizeof(int32_t));
  q.memset(d_um, 0x00, 4096u * sizeof(uint8_t));
  q.memset(d_un, 0x00, 16u * sizeof(int32_t));
  k_idx_union_verify_groups(q, rows, max_ctx, is_tree, d_pos, is_tree ? d_hist : nullptr, d_sp, d_ug, d_um, d_un);
  q.wait();

  int32_t got_n = -1;
  std::vector<int32_t> got_g(4096);
  std::vector<uint8_t> got_m(4096);
  q.memcpy(&got_n, d_un, sizeof(int32_t)).wait();
  q.memcpy(got_g.data(), d_ug, 4096u * sizeof(int32_t)).wait();
  q.memcpy(got_m.data(), d_um, 4096u * sizeof(uint8_t)).wait();

  // Independent CPU oracle
  std::map<int32_t, uint8_t> ref_map;
  for (int r = 0; r < rows; ++r) {
    const int hp = std::clamp(is_tree ? h_hist[static_cast<size_t>(r)] : h_pos[static_cast<size_t>(r)], 0, max_ctx - 1);
    const int own_g = hp >> 2;
    if (own_g < 512) {
      for (int g = 0; g <= own_g; ++g) ref_map[g] |= static_cast<uint8_t>(1u << r);
    } else {
      for (int gi = 0; gi < 511; ++gi) {
        const int32_t tok = h_sp[static_cast<size_t>(r) * 2048u + static_cast<size_t>(gi) * 4u];
        if (tok >= 0 && tok < max_ctx) ref_map[tok >> 2] |= static_cast<uint8_t>(1u << r);
      }
      ref_map[own_g] |= static_cast<uint8_t>(1u << r);
    }
  }

  bool ok = (got_n == static_cast<int32_t>(ref_map.size()));
  int idx = 0;
  for (const auto &kv : ref_map) {
    if (!ok || idx >= got_n || got_g[static_cast<size_t>(idx)] != kv.first || got_m[static_cast<size_t>(idx)] != kv.second) {
      ok = false;
      std::fprintf(stderr, "  [%s] MISMATCH at idx=%d: got (n=%d, g=%d, m=0x%02x) vs ref (n=%zu, g=%d, m=0x%02x)\n",
                   label, idx, got_n, (idx < 4096 ? got_g[static_cast<size_t>(idx)] : -1),
                   (idx < 4096 ? got_m[static_cast<size_t>(idx)] : 0), ref_map.size(), kv.first, kv.second);
      break;
    }
    ++idx;
  }
  CHECK(ok, label);
  if (ok) std::printf("  [PASS] union %-28s rows=%d U=%4d (exact 0 diffs)\n", label, rows, got_n);
}

}  // namespace

int main(int argc, char **argv) {
  bool bench_mode = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--bench") == 0) bench_mode = true;
  }

  sycl::device dev{sycl::gpu_selector_v};
  sycl::queue q(dev, sycl::property::queue::in_order{});
  const Hy41SharedKvCfg skc = hy41_shared_kv_cfg();
  std::printf("[INFO] test_hy41_shared_kv_verify_gpu on %s (mode=%s, sk=%d, 16h=%d, swa=%d, dense=%d, union=%d)\n",
              dev.get_info<sycl::info::device::name>().c_str(), bench_mode ? "bench" : "parity",
              skc.enabled ? 1 : 0, skc.use_16h ? 1 : 0, skc.allow_swa ? 1 : 0,
              skc.allow_dense ? 1 : 0, skc.allow_union ? 1 : 0);

  const int kSlots = 2;
  const int kMaxCtx = 16384;
  const int kSwaCap = 544;
  const int kSwaWin = 512;
  const int kMaxHeads = 64;
  const int kSparseK = 2048;

  std::mt19937 rng(20261226);
  std::uniform_real_distribution<float> dist(-0.22f, 0.22f);

  std::vector<bf16> h_swa_kv(static_cast<size_t>(kSlots) * static_cast<size_t>(kSwaCap) * 576u);
  for (auto &v : h_swa_kv) v = bf16(dist(rng));

  std::vector<uint8_t> h_dsa_i4(static_cast<size_t>(kSlots) * static_cast<size_t>(kMaxCtx) * 288u);
  std::vector<uint16_t> h_dsa_i4_s(static_cast<size_t>(kSlots) * static_cast<size_t>(kMaxCtx) * 18u);
  std::vector<bf16> h_dsa_i4_deq(static_cast<size_t>(kSlots) * static_cast<size_t>(kMaxCtx) * 576u);
  std::uniform_int_distribution<int> nib_dist(1, 15);
  std::uniform_real_distribution<float> sc_dist(0.01f, 0.045f);
  for (int sl = 0; sl < kSlots; ++sl) {
    for (int t = 0; t < kMaxCtx; ++t) {
      const size_t row_idx = static_cast<size_t>(sl) * static_cast<size_t>(kMaxCtx) + static_cast<size_t>(t);
      for (int c = 0; c < 18; ++c) {
        const bf16 sc_b = bf16(sc_dist(rng));
        const float sc_f = static_cast<float>(sc_b);
        uint16_t sc_u;
        std::memcpy(&sc_u, &sc_b, 2);
        h_dsa_i4_s[row_idx * 18u + static_cast<size_t>(c)] = sc_u;
        for (int j = 0; j < 16; ++j) {
          const int lo = nib_dist(rng);
          const int hi = nib_dist(rng);
          h_dsa_i4[row_idx * 288u + static_cast<size_t>(c) * 16u + static_cast<size_t>(j)] =
              static_cast<uint8_t>((lo & 0xF) | ((hi & 0xF) << 4));
          h_dsa_i4_deq[row_idx * 576u + static_cast<size_t>(c) * 32u + static_cast<size_t>(j * 2 + 0)] =
              bf16(static_cast<float>(lo - 8) * sc_f);
          h_dsa_i4_deq[row_idx * 576u + static_cast<size_t>(c) * 32u + static_cast<size_t>(j * 2 + 1)] =
              bf16(static_cast<float>(hi - 8) * sc_f);
        }
      }
    }
  }

  std::vector<bf16> h_q(8u * static_cast<size_t>(kMaxHeads) * 576u);
  for (auto &v : h_q) v = bf16(dist(rng));
  std::vector<float> h_sinks(static_cast<size_t>(kMaxHeads));
  for (int i = 0; i < kMaxHeads; ++i) h_sinks[static_cast<size_t>(i)] = -0.35f + 0.015f * static_cast<float>(i);

  // Q8_G32 kv_b_uv weights & gate for fused skip_merge + projV parity & timing
  // kv_b_uv_i8: [kMaxHeads, 16 tiles, 16 groups, 16*32=512 i8] = [kMaxHeads, 256, 512]
  const size_t uv_blocks = static_cast<size_t>(kMaxHeads) * 256u;
  std::vector<int8_t> h_uv_i8(uv_blocks * 512u);
  std::vector<bf16> h_uv_sc(uv_blocks * 16u);
  std::uniform_int_distribution<int> i8_dist(-64, 64);
  for (auto &v : h_uv_i8) v = static_cast<int8_t>(i8_dist(rng));
  for (auto &v : h_uv_sc) v = bf16(sc_dist(rng));
  std::vector<bf16> h_gate(8u * static_cast<size_t>(kMaxHeads) * 256u);
  for (auto &v : h_gate) v = bf16(dist(rng));

  bf16 *d_swa_kv = sycl::malloc_device<bf16>(h_swa_kv.size(), q);
  uint8_t *d_dsa_i4 = sycl::malloc_device<uint8_t>(h_dsa_i4.size(), q);
  uint16_t *d_dsa_i4_s = sycl::malloc_device<uint16_t>(h_dsa_i4_s.size(), q);
  bf16 *d_q = sycl::malloc_device<bf16>(h_q.size(), q);
  float *d_sinks = sycl::malloc_device<float>(h_sinks.size(), q);
  int32_t *d_sparse = sycl::malloc_device<int32_t>(8u * 2048u, q);
  int32_t *d_slots = sycl::malloc_device<int32_t>(16, q);
  int32_t *d_pos = sycl::malloc_device<int32_t>(16, q);
  int32_t *d_rpos = sycl::malloc_device<int32_t>(16, q);
  int32_t *d_hist = sycl::malloc_device<int32_t>(16, q);
  uint16_t *d_tmask = sycl::malloc_device<uint16_t>(16, q);
  int32_t *d_ug = sycl::malloc_device<int32_t>(4096, q);
  uint8_t *d_um = sycl::malloc_device<uint8_t>(4096, q);
  int32_t *d_un = sycl::malloc_device<int32_t>(16, q);
  bf16 *d_out = sycl::malloc_device<bf16>(8u * static_cast<size_t>(kMaxHeads) * 512u, q);
  float *d_split_acc = sycl::malloc_device<float>(static_cast<size_t>(kMaxHeads) * 256u * 512u, q);
  float *d_split_ml = sycl::malloc_device<float>(static_cast<size_t>(kMaxHeads) * 256u * 2u, q);
  int8_t *d_uv_i8 = sycl::malloc_device<int8_t>(h_uv_i8.size(), q);
  bf16 *d_uv_sc = sycl::malloc_device<bf16>(h_uv_sc.size(), q);
  bf16 *d_gate = sycl::malloc_device<bf16>(h_gate.size(), q);
  bf16 *d_ogated = sycl::malloc_device<bf16>(8u * static_cast<size_t>(kMaxHeads) * 256u, q);
  bf16 *d_ogated_ref = sycl::malloc_device<bf16>(8u * static_cast<size_t>(kMaxHeads) * 256u, q);

  q.memcpy(d_swa_kv, h_swa_kv.data(), h_swa_kv.size() * sizeof(bf16));
  q.memcpy(d_dsa_i4, h_dsa_i4.data(), h_dsa_i4.size());
  q.memcpy(d_dsa_i4_s, h_dsa_i4_s.data(), h_dsa_i4_s.size() * sizeof(uint16_t));
  q.memcpy(d_q, h_q.data(), h_q.size() * sizeof(bf16));
  q.memcpy(d_sinks, h_sinks.data(), h_sinks.size() * sizeof(float));
  q.memcpy(d_uv_i8, h_uv_i8.data(), h_uv_i8.size());
  q.memcpy(d_uv_sc, h_uv_sc.data(), h_uv_sc.size() * sizeof(bf16));
  q.memcpy(d_gate, h_gate.data(), h_gate.size() * sizeof(bf16));
  q.wait();

  static constexpr int kTreeDepth[8] = {0, 1, 1, 2, 2, 2, 2, 3};
  static constexpr uint16_t kTreeMask[8] = {0x01, 0x03, 0x05, 0x0B, 0x13, 0x25, 0x45, 0x8B};

  if (!bench_mode) {
    std::printf("\n=== PART 1: k_idx_union_verify_groups Exactness ===\n");
    struct UnionCase { const char *name; int rows; int base_pos; bool is_tree; double ov; bool shuf; };
    const UnionCase ucases[] = {
        {"rows2_ov90_tree",   2, 12000, true,  0.90, false},
        {"rows4_ov80_tree",   4, 12000, true,  0.80, false},
        {"rows8_ov85_tree",   8, 12000, true,  0.85, false},
        {"rows8_ov50_lin",    8, 12000, false, 0.50, false},
        {"rows8_ov00_disj",   8, 16380, true,  0.00, false},
        {"rows8_unsorted",    8, 12000, true,  0.60, true},
        {"seam_2045_lin",     8,  2045, false, 0.85, false},
        {"seam_2046_tree",    8,  2046, true,  0.85, false},
        {"seam_2047_tree",    8,  2047, true,  0.85, false},
        {"seam_2048_tree",    8,  2048, true,  0.85, false},
        {"seam_2049_tree",    8,  2049, true,  0.85, false},
    };
    for (int ci = 0; ci < static_cast<int>(sizeof(ucases) / sizeof(ucases[0])); ++ci) {
      const auto &uc = ucases[ci];
      std::vector<int32_t> pos(static_cast<size_t>(uc.rows)), hist(static_cast<size_t>(uc.rows));
      for (int r = 0; r < uc.rows; ++r) {
        pos[static_cast<size_t>(r)] = uc.base_pos + r;
        hist[static_cast<size_t>(r)] = std::max(0, uc.base_pos - 1);
      }
      std::vector<int32_t> sp;
      build_sparse_rows(uc.rows, kMaxCtx, uc.is_tree, pos, hist, uc.ov, 100u + static_cast<uint32_t>(ci), sp, uc.shuf);
      verify_union_gpu_vs_cpu(q, uc.name, uc.rows, kMaxCtx, uc.is_tree, pos, hist, sp,
                              d_pos, d_hist, d_sparse, d_ug, d_um, d_un);
    }
    // Also explicitly test >128K context bitonic fallback path (max_own >= 32768, e.g. pos=160000)!
    {
      const int kBigCtx = 200000;
      std::vector<int32_t> pos(8), hist(8);
      for (int r = 0; r < 8; ++r) { pos[r] = 160000 + r; hist[r] = 159999; }
      std::vector<int32_t> sp;
      build_sparse_rows(8, kBigCtx, true, pos, hist, 0.85, 4242u, sp, false);
      verify_union_gpu_vs_cpu(q, "gt128k_bitonic_fallback", 8, kBigCtx, true, pos, hist, sp,
                              d_pos, d_hist, d_sparse, d_ug, d_um, d_un);
    }

    std::printf("\n=== PART 2: SharedKv16H / SharedKv8H Full GPU Parity vs FP64 CPU Oracle ===\n");
    struct MlaCase {
      const char *name;
      int rows;
      int nh;
      bool is_swa;
      int base_pos;
      bool is_tree;
      bool use_sparse;
      bool reuse_idx;
      double ov;
      bool test_fused_projv;
    };
    const MlaCase mcases[] = {
        {"SWA_64H_M8_TREE_2500",      8, 64, true,   2500, true,  false, false, 1.0,  true},
        {"SWA_64H_M4_LIN_2500",       4, 64, true,   2500, false, false, false, 1.0,  true},
        {"SWA_64H_M3_TREE_94",        3, 64, true,     94, true,  false, false, 1.0,  false},
        {"SWA_64H_M2_LIN_2500",       2, 64, true,   2500, false, false, false, 1.0,  false},
        {"SWA_32H_M8_TREE_2500",      8, 32, true,   2500, true,  false, false, 1.0,  true},
        {"SWA_32H_M4_LIN_2500",       4, 32, true,   2500, false, false, false, 1.0,  false},
        {"SWA_16H_M8_TREE_2500",      8, 16, true,   2500, true,  false, false, 1.0,  true},
        {"SWA_16H_M2_TREE_2500",      2, 16, true,   2500, true,  false, false, 1.0,  false},
        {"DSA_32H_M8_DENSE_900",      8, 32, false,   900, true,  false, false, 1.0,  true},
        {"DSA_16H_M8_DENSE_94",       8, 16, false,    94, true,  false, false, 1.0,  true},
        {"DSA_8H_M8_DENSE_900",       8,  8, false,   900, true,  false, false, 1.0,  true},
        {"DSA_32H_M8_R1_TREE_12K",    8, 32, false, 12000, true,  true,  true,  1.0,  true},
        {"DSA_16H_M8_R1_TREE_12K",    8, 16, false, 12000, true,  true,  true,  1.0,  true},
        {"DSA_8H_M8_R1_TREE_12K",     8,  8, false, 12000, true,  true,  true,  1.0,  true},
        {"DSA_32H_M8_UNION85_TR",     8, 32, false, 12000, true,  true,  false, 0.85, true},
        {"DSA_16H_M8_UNION85_TR",     8, 16, false, 12000, true,  true,  false, 0.85, true},
        {"DSA_16H_M8_UNION50_LIN",    8, 16, false, 12000, false, true,  false, 0.50, true},
        {"DSA_16H_M4_UNION00_TR",     4, 16, false, 12000, true,  true,  false, 0.00, false},
        {"DSA_8H_M8_UNION85_TR",      8,  8, false, 12000, true,  true,  false, 0.85, true},
        {"DSA_8H_M8_UNION50_LIN",     8,  8, false, 12000, false, true,  false, 0.50, false},
        {"SEAM_16H_M8_2045_LIN",      8, 16, false,  2045, false, true,  false, 0.85, true},
        {"SEAM_16H_M8_2046_TR",       8, 16, false,  2046, true,  true,  false, 0.85, false},
        {"SEAM_16H_M8_2048_TR",       8, 16, false,  2048, true,  true,  false, 0.85, true},
        {"SEAM_32H_M8_2045_LIN",      8, 32, false,  2045, false, true,  false, 0.85, false},
        {"SEAM_8H_M8_2047_TR",        8,  8, false,  2047, true,  true,  false, 0.85, false},
    };

    for (int ci = 0; ci < static_cast<int>(sizeof(mcases) / sizeof(mcases[0])); ++ci) {
      const auto &mc = mcases[ci];
      std::vector<int32_t> slots(static_cast<size_t>(mc.rows), 0);
      std::vector<int32_t> pos(static_cast<size_t>(mc.rows));
      std::vector<int32_t> rpos(static_cast<size_t>(mc.rows));
      std::vector<int32_t> hist(static_cast<size_t>(mc.rows));
      std::vector<uint16_t> tmask(static_cast<size_t>(mc.rows), 0u);
      for (int r = 0; r < mc.rows; ++r) {
        pos[static_cast<size_t>(r)] = mc.base_pos + r;
        rpos[static_cast<size_t>(r)] = mc.is_tree ? (mc.base_pos + kTreeDepth[r]) : (mc.base_pos + r);
        hist[static_cast<size_t>(r)] = std::max(0, mc.base_pos - 1);
        tmask[static_cast<size_t>(r)] = mc.is_tree ? kTreeMask[r] : 0u;
      }
      std::vector<int32_t> sp;
      if (mc.use_sparse) {
        build_sparse_rows(mc.rows, kMaxCtx, mc.is_tree, pos, hist, mc.reuse_idx ? 1.0 : mc.ov,
                          500u + static_cast<uint32_t>(ci), sp);
        if (mc.reuse_idx) {
          for (int r = 1; r < mc.rows; ++r) {
            std::memcpy(sp.data() + static_cast<size_t>(r) * 2048u, sp.data(), 2048u * sizeof(int32_t));
          }
        }
        q.memcpy(d_sparse, sp.data(), static_cast<size_t>(mc.rows) * 2048u * sizeof(int32_t));
      }
      q.memcpy(d_slots, slots.data(), static_cast<size_t>(mc.rows) * sizeof(int32_t));
      q.memcpy(d_pos, pos.data(), static_cast<size_t>(mc.rows) * sizeof(int32_t));
      q.memcpy(d_rpos, rpos.data(), static_cast<size_t>(mc.rows) * sizeof(int32_t));
      q.memcpy(d_hist, hist.data(), static_cast<size_t>(mc.rows) * sizeof(int32_t));
      q.memcpy(d_tmask, tmask.data(), static_cast<size_t>(mc.rows) * sizeof(uint16_t));

      const bool do_union = mc.use_sparse && !mc.reuse_idx;
      if (do_union) {
        k_idx_union_verify_groups(q, mc.rows, kMaxCtx, mc.is_tree, d_pos, mc.is_tree ? d_hist : nullptr,
                                  d_sparse, d_ug, d_um, d_un);
      }

      const size_t n_el = static_cast<size_t>(mc.rows) * static_cast<size_t>(mc.nh) * 512u;
      q.memset(d_out, 0, n_el * sizeof(bf16));
      k_mla_attend_latent_sinks(
          q, mc.rows, mc.nh, 512, 64, d_q, d_sinks, d_slots, d_pos,
          mc.is_swa, kSwaWin, kSwaCap, kMaxCtx, /*kv_mode=*/1,
          mc.is_swa ? d_swa_kv : nullptr, nullptr, nullptr,
          mc.is_swa ? nullptr : d_dsa_i4, mc.is_swa ? nullptr : d_dsa_i4_s,
          mc.use_sparse ? d_sparse : nullptr, mc.use_sparse ? kSparseK : 0,
          d_out, d_split_acc, d_split_ml,
          mc.is_tree ? d_rpos : nullptr, mc.is_tree ? d_tmask : nullptr,
          /*skip_merge=*/false, /*shared_kv_safe=*/true,
          do_union ? d_ug : nullptr, do_union ? d_um : nullptr, do_union ? d_un : nullptr);
      q.wait();

      std::vector<bf16> got(n_el), ref;
      q.memcpy(got.data(), d_out, n_el * sizeof(bf16)).wait();
      ref_mla_cpu(mc.rows, mc.nh, mc.is_swa, kSwaWin, kSwaCap, kMaxCtx,
                  h_q, h_sinks, slots, pos, mc.is_tree ? &rpos : nullptr, mc.is_tree ? &tmask : nullptr,
                  mc.is_swa ? h_swa_kv : h_dsa_i4_deq,
                  mc.use_sparse ? &sp : nullptr, mc.use_sparse ? kSparseK : 0,
                  mc.is_tree ? &hist : nullptr, ref);
      const DiffStats ds = compare_bf16(got, ref);
      const bool ok = (ds.cos >= 0.99999 && ds.max_abs < 0.02f);
      CHECK(ok, mc.name);
      std::printf("  [%s] %-24s cos=%.7f max_abs=%.5f", ok ? "PASS" : "FAIL", mc.name, ds.cos, ds.max_abs);

      if (mc.test_fused_projv) {
        // Verify fused skip_merge=true + k_mla_project_v_and_gate_q8 matches unfused o_lat -> proj_v!
        const bool sk_allowed = hy41_shared_kv_mode_allowed(mc.is_swa, mc.use_sparse, do_union, skc);
        const bool do_16h = hy41_can_shared_kv_16h(mc.rows, mc.nh, sk_allowed, true, skc.enabled, skc.use_16h, mc.is_swa, mc.use_sparse);
        const bool do_sk = hy41_can_shared_kv_mla(mc.rows, mc.nh, sk_allowed, true, skc.enabled, skc.use_16h, mc.is_swa, mc.use_sparse);
        const int ns = hy41_dec_mla_n_splits(mc.rows, mc.nh, true, mc.is_swa, do_sk, mc.use_sparse, do_16h);
        const int ss = hy41_dec_mla_split_stride(ns);
        const size_t n_og = static_cast<size_t>(mc.rows) * static_cast<size_t>(mc.nh) * 256u;
        // Unfused reference from d_out
        k_mla_project_v_and_gate_q8(q, mc.rows, mc.nh, d_out, d_uv_i8, d_uv_sc, d_gate, d_ogated_ref,
                                    nullptr, nullptr, nullptr, 0, 16, mc.nh * 256);
        // Fused attend(skip_merge=true) -> proj_v(split_acc, split_ml, ns, ss)
        k_mla_attend_latent_sinks(
            q, mc.rows, mc.nh, 512, 64, d_q, d_sinks, d_slots, d_pos,
            mc.is_swa, kSwaWin, kSwaCap, kMaxCtx, 1,
            mc.is_swa ? d_swa_kv : nullptr, nullptr, nullptr,
            mc.is_swa ? nullptr : d_dsa_i4, mc.is_swa ? nullptr : d_dsa_i4_s,
            mc.use_sparse ? d_sparse : nullptr, mc.use_sparse ? kSparseK : 0,
            d_out, d_split_acc, d_split_ml,
            mc.is_tree ? d_rpos : nullptr, mc.is_tree ? d_tmask : nullptr,
            /*skip_merge=*/true, /*shared_kv_safe=*/true,
            do_union ? d_ug : nullptr, do_union ? d_um : nullptr, do_union ? d_un : nullptr);
        k_mla_project_v_and_gate_q8(q, mc.rows, mc.nh, d_out, d_uv_i8, d_uv_sc, d_gate, d_ogated,
                                    d_split_acc, d_split_ml, d_sinks, ns, ss, mc.nh * 256);
        q.wait();
        std::vector<bf16> og_got(n_og), og_ref(n_og);
        q.memcpy(og_got.data(), d_ogated, n_og * sizeof(bf16)).wait();
        q.memcpy(og_ref.data(), d_ogated_ref, n_og * sizeof(bf16)).wait();
        const DiffStats fds = compare_bf16(og_got, og_ref);
        const bool fok = (fds.cos >= 0.99995 && fds.max_abs < 0.05f);
        CHECK(fok, "fused skip_merge + proj_v parity");
        std::printf(" | fused(ns=%2d,ss=%2d) cos=%.6f max=%.4f", ns, ss, fds.cos, fds.max_abs);
      }
      std::printf("\n");
    }

    // Multi-slot safety check (slots = {0, 1, 0, 1}, shared_kv_safe = false)
    {
      const int rows = 4, nh = 32;
      std::vector<int32_t> slots{0, 1, 0, 1};
      std::vector<int32_t> pos{1200, 1500, 1201, 1501};
      q.memcpy(d_slots, slots.data(), 4 * sizeof(int32_t));
      q.memcpy(d_pos, pos.data(), 4 * sizeof(int32_t));
      const size_t n_el = 4u * 32u * 512u;
      k_mla_attend_latent_sinks(q, rows, nh, 512, 64, d_q, d_sinks, d_slots, d_pos,
                                true, kSwaWin, kSwaCap, kMaxCtx, 1,
                                d_swa_kv, nullptr, nullptr, nullptr, nullptr,
                                nullptr, 0, d_out, d_split_acc, d_split_ml,
                                nullptr, nullptr, false, /*shared_kv_safe=*/false);
      q.wait();
      std::vector<bf16> got(n_el), ref;
      q.memcpy(got.data(), d_out, n_el * sizeof(bf16)).wait();
      ref_mla_cpu(rows, nh, true, kSwaWin, kSwaCap, kMaxCtx, h_q, h_sinks, slots, pos, nullptr, nullptr,
                  h_swa_kv, nullptr, 0, nullptr, ref);
      const DiffStats ds = compare_bf16(got, ref);
      CHECK(ds.cos >= 0.99999 && ds.max_abs < 0.02f, "multi-slot shared_kv_safe=false");
      std::printf("  [%s] MULTISLOT_SWA_32H_M4     cos=%.7f max_abs=%.5f\n",
                  (ds.cos >= 0.99999) ? "PASS" : "FAIL", ds.cos, ds.max_abs);
    }
  } else {
    std::printf("\n=== SILICON MICROBENCH (attend + fused projV, median/mean us/layer) ===\n");
    // 1. Standalone k_idx_union_verify_groups latency
    for (int rcnt : {2, 4, 8}) {
      std::vector<int32_t> pos(static_cast<size_t>(rcnt)), hist(static_cast<size_t>(rcnt));
      for (int r = 0; r < rcnt; ++r) { pos[static_cast<size_t>(r)] = 12000 + r; hist[static_cast<size_t>(r)] = 11999; }
      std::vector<int32_t> sp;
      build_sparse_rows(rcnt, kMaxCtx, true, pos, hist, 0.85, 777u, sp);
      q.memcpy(d_pos, pos.data(), static_cast<size_t>(rcnt) * sizeof(int32_t));
      q.memcpy(d_hist, hist.data(), static_cast<size_t>(rcnt) * sizeof(int32_t));
      q.memcpy(d_sparse, sp.data(), static_cast<size_t>(rcnt) * 2048u * sizeof(int32_t));
      q.wait();
      for (int w = 0; w < 20; ++w)
        k_idx_union_verify_groups(q, rcnt, kMaxCtx, true, d_pos, d_hist, d_sparse, d_ug, d_um, d_un);
      q.wait();
      const int iters = 200;
      const double t0 = now_us();
      for (int it = 0; it < iters; ++it)
        k_idx_union_verify_groups(q, rcnt, kMaxCtx, true, d_pos, d_hist, d_sparse, d_ug, d_um, d_un);
      q.wait();
      int32_t got_u = 0;
      q.memcpy(&got_u, d_un, sizeof(int32_t)).wait();
      std::printf("  UNION_ONLY  rows=%d ov=85%% U=%4d : %6.2f us\n", rcnt, got_u, (now_us() - t0) / iters);
    }

    struct BenchCase {
      const char *name;
      int rows;
      int nh;
      bool is_swa;
      int base_pos;
      bool use_sparse;
      bool reuse_idx;
      double ov;
    };
    const BenchCase bcases[] = {
        // 1x B70 (SWA 64h x30, DSA 32h x12)
        {"1x_SWA_64H_M8_512",      8, 64, true,   2500, false, false, 1.0},
        {"1x_SWA_64H_M4_512",      4, 64, true,   2500, false, false, 1.0},
        {"1x_SWA_64H_M8_94",       8, 64, true,     94, false, false, 1.0},
        {"1x_DSA_32H_M8_DENSE",    8, 32, false,   900, false, false, 1.0},
        {"1x_DSA_32H_M8_R1_2K",    8, 32, false, 12000, true,  true,  1.0},
        {"1x_DSA_32H_M8_UN85",     8, 32, false, 12000, true,  false, 0.85},
        {"1x_DSA_32H_M8_UN70",     8, 32, false, 12000, true,  false, 0.70},
        // 2x B70 (SWA 32h x30, DSA 16h x12)
        {"2x_SWA_32H_M8_512",      8, 32, true,   2500, false, false, 1.0},
        {"2x_SWA_32H_M4_512",      4, 32, true,   2500, false, false, 1.0},
        {"2x_SWA_32H_M8_94",       8, 32, true,     94, false, false, 1.0},
        {"2x_DSA_16H_M8_DENSE",    8, 16, false,   900, false, false, 1.0},
        {"2x_DSA_16H_M8_DENSE94",  8, 16, false,    94, false, false, 1.0},
        {"2x_DSA_16H_M8_R1_2K",    8, 16, false, 12000, true,  true,  1.0},
        {"2x_DSA_16H_M8_UN85",     8, 16, false, 12000, true,  false, 0.85},
        {"2x_DSA_16H_M8_UN70",     8, 16, false, 12000, true,  false, 0.70},
        {"2x_DSA_16H_M4_UN85",     4, 16, false, 12000, true,  false, 0.85},
        // 4x B70 (SWA 16h x30, DSA 8h x12)
        {"4x_SWA_16H_M8_512",      8, 16, true,   2500, false, false, 1.0},
        {"4x_DSA_8H_M8_R1_2K",     8,  8, false, 12000, true,  true,  1.0},
        {"4x_DSA_8H_M8_UN85",      8,  8, false, 12000, true,  false, 0.85},
    };
    for (int ci = 0; ci < static_cast<int>(sizeof(bcases) / sizeof(bcases[0])); ++ci) {
      const auto &bc = bcases[ci];
      std::vector<int32_t> slots(static_cast<size_t>(bc.rows), 0);
      std::vector<int32_t> pos(static_cast<size_t>(bc.rows));
      std::vector<int32_t> rpos(static_cast<size_t>(bc.rows));
      std::vector<int32_t> hist(static_cast<size_t>(bc.rows));
      std::vector<uint16_t> tmask(static_cast<size_t>(bc.rows), 0u);
      for (int r = 0; r < bc.rows; ++r) {
        pos[static_cast<size_t>(r)] = bc.base_pos + r;
        rpos[static_cast<size_t>(r)] = bc.base_pos + kTreeDepth[r];
        hist[static_cast<size_t>(r)] = std::max(0, bc.base_pos - 1);
        tmask[static_cast<size_t>(r)] = kTreeMask[r];
      }
      std::vector<int32_t> sp;
      if (bc.use_sparse) {
        build_sparse_rows(bc.rows, kMaxCtx, true, pos, hist, bc.reuse_idx ? 1.0 : bc.ov, 900u + static_cast<uint32_t>(ci), sp);
        if (bc.reuse_idx) {
          for (int r = 1; r < bc.rows; ++r)
            std::memcpy(sp.data() + static_cast<size_t>(r) * 2048u, sp.data(), 2048u * sizeof(int32_t));
        }
        q.memcpy(d_sparse, sp.data(), static_cast<size_t>(bc.rows) * 2048u * sizeof(int32_t));
      }
      q.memcpy(d_slots, slots.data(), static_cast<size_t>(bc.rows) * sizeof(int32_t));
      q.memcpy(d_pos, pos.data(), static_cast<size_t>(bc.rows) * sizeof(int32_t));
      q.memcpy(d_rpos, rpos.data(), static_cast<size_t>(bc.rows) * sizeof(int32_t));
      q.memcpy(d_hist, hist.data(), static_cast<size_t>(bc.rows) * sizeof(int32_t));
      q.memcpy(d_tmask, tmask.data(), static_cast<size_t>(bc.rows) * sizeof(uint16_t));
      q.wait();

      const bool do_union = bc.use_sparse && !bc.reuse_idx && skc.enabled && skc.allow_union;
      const bool shared_kv_safe = bc.is_swa ? true : (!bc.use_sparse ? true : (bc.reuse_idx ? true : do_union));
      const bool sk_allowed = shared_kv_safe && hy41_shared_kv_mode_allowed(bc.is_swa, bc.use_sparse, do_union, skc);
      const bool do_16h = hy41_can_shared_kv_16h(bc.rows, bc.nh, sk_allowed, true, skc.enabled, skc.use_16h, bc.is_swa, bc.use_sparse);
      const bool do_sk = hy41_can_shared_kv_mla(bc.rows, bc.nh, sk_allowed, true, skc.enabled, skc.use_16h, bc.is_swa, bc.use_sparse);
      const int ns = hy41_dec_mla_n_splits(bc.rows, bc.nh, true, bc.is_swa, do_sk, bc.use_sparse, do_16h);
      const int ss = hy41_dec_mla_split_stride(ns);

      auto run_one = [&](bool with_projv) {
        if (do_union && do_sk) {
          k_idx_union_verify_groups(q, bc.rows, kMaxCtx, true, d_pos, d_hist, d_sparse, d_ug, d_um, d_un);
        }
        k_mla_attend_latent_sinks(
            q, bc.rows, bc.nh, 512, 64, d_q, d_sinks, d_slots, d_pos,
            bc.is_swa, kSwaWin, kSwaCap, kMaxCtx, 1,
            bc.is_swa ? d_swa_kv : nullptr, nullptr, nullptr,
            bc.is_swa ? nullptr : d_dsa_i4, bc.is_swa ? nullptr : d_dsa_i4_s,
            bc.use_sparse ? d_sparse : nullptr, bc.use_sparse ? kSparseK : 0,
            d_out, d_split_acc, d_split_ml, d_rpos, d_tmask,
            /*skip_merge=*/true, /*shared_kv_safe=*/shared_kv_safe,
            (do_union && do_sk) ? d_ug : nullptr,
            (do_union && do_sk) ? d_um : nullptr,
            (do_union && do_sk) ? d_un : nullptr);
        if (with_projv) {
          k_mla_project_v_and_gate_q8(q, bc.rows, bc.nh, d_out, d_uv_i8, d_uv_sc, d_gate, d_ogated,
                                      d_split_acc, d_split_ml, d_sinks, ns, ss, bc.nh * 256);
        }
      };

      for (int w = 0; w < 15; ++w) run_one(true);
      q.wait();
      const int iters = 100;
      const double t0 = now_us();
      for (int it = 0; it < iters; ++it) run_one(false);
      q.wait();
      const double att_us = (now_us() - t0) / iters;

      const double t1 = now_us();
      for (int it = 0; it < iters; ++it) run_one(true);
      q.wait();
      const double tot_us = (now_us() - t1) / iters;
      int32_t uval = 0;
      if (do_union && do_sk) q.memcpy(&uval, d_un, sizeof(int32_t)).wait();
      std::printf("  %-22s path=%-7s ns=%2d U=%4d | attend=%6.1f us | att+projV=%6.1f us\n",
                  bc.name, do_16h ? "SK16H" : (do_sk ? "SK8H" : "PERROW"), ns, uval, att_us, tot_us);
    }
  }

  // === 3. Exact tight-allocation Split-K projV parity across n_splits = {1,3,4,7,8,12,16,20,32,36} ===
  std::printf("\n=== 3. Tight-Allocation Split-K Merge+ProjV Bounds & Parity ===\n");
  {
    const int kRowsT = 8, kNhT = 16;
    const int ns_list[] = {1, 3, 4, 7, 8, 12, 16, 20, 32, 36};
    for (int ns : ns_list) {
      const size_t rh_tot = static_cast<size_t>(kRowsT) * static_cast<size_t>(kNhT);
      const size_t acc_el = rh_tot * static_cast<size_t>(ns) * 512u;
      const size_t ml_el = rh_tot * static_cast<size_t>(ns) * 2u;
      float *d_tacc = sycl::malloc_device<float>(acc_el, q);
      float *d_tml = sycl::malloc_device<float>(ml_el, q);
      const char *sf16 = std::getenv("XEN_HY41_MLA_SPLIT_FP16");
      const bool use_fp16 = (sf16 && (std::strcmp(sf16, "1") == 0 || std::strcmp(sf16, "true") == 0));
      std::vector<sycl::half> h_acc_fp16(acc_el);
      std::vector<float> h_acc_fp32(acc_el);
      std::vector<float> h_ml(ml_el);
      std::mt19937 rng_t(777u + static_cast<uint32_t>(ns));
      std::uniform_real_distribution<float> du(-0.5f, 0.5f);
      std::uniform_real_distribution<float> dm(-3.0f, 3.0f);
      std::uniform_real_distribution<float> dl(0.1f, 4.0f);
      for (size_t i = 0; i < acc_el; ++i) { const float v = du(rng_t); h_acc_fp16[i] = sycl::half(v); h_acc_fp32[i] = v; }
      for (size_t i = 0; i < rh_tot * static_cast<size_t>(ns); ++i) {
        h_ml[i * 2u] = dm(rng_t);
        h_ml[i * 2u + 1u] = (i % 7 == 3) ? 0.0f : dl(rng_t);
      }
      // Compute CPU merged o_lat then compare k_mla_project_v_and_gate_q8(fused) vs k_mla_project_v_and_gate_q8(unfused)
      std::vector<bf16> h_olat(rh_tot * 512u);
      for (int r = 0; r < kRowsT; ++r) {
        for (int h = 0; h < kNhT; ++h) {
          const size_t rh = static_cast<size_t>(r) * static_cast<size_t>(kNhT) + static_cast<size_t>(h);
          float m_tot = h_sinks[static_cast<size_t>(h)];
          for (int sp = 0; sp < ns; ++sp) {
            const float m = h_ml[(rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 2u];
            const float l = h_ml[(rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 2u + 1u];
            if (l > 0.0f && m > m_tot) m_tot = m;
          }
          float l_tot = std::exp(h_sinks[static_cast<size_t>(h)] - m_tot);
          std::vector<float> ws(static_cast<size_t>(ns), 0.0f);
          for (int sp = 0; sp < ns; ++sp) {
            const float m = h_ml[(rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 2u];
            const float l = h_ml[(rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 2u + 1u];
            if (l > 0.0f) {
              const float al = std::exp(m - m_tot) * l;
              l_tot += al;
              ws[static_cast<size_t>(sp)] = al;
            }
          }
          for (int d = 0; d < 512; ++d) {
            float acc = 0.0f;
            for (int sp = 0; sp < ns; ++sp) {
              if (ws[static_cast<size_t>(sp)] > 0.0f) {
                const size_t idx_el = (rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 512u + static_cast<size_t>(d);
                if (use_fp16) acc += static_cast<float>(h_acc_fp16[idx_el]) * (ws[static_cast<size_t>(sp)] / l_tot);
                else acc += h_acc_fp32[idx_el] * (std::exp(h_ml[(rh * static_cast<size_t>(ns) + static_cast<size_t>(sp)) * 2u] - m_tot) / l_tot);
              }
            }
            h_olat[rh * 512u + static_cast<size_t>(d)] = bf16(acc);
          }
        }
      }
      if (use_fp16) q.memcpy(d_tacc, h_acc_fp16.data(), acc_el * sizeof(sycl::half));
      else q.memcpy(d_tacc, h_acc_fp32.data(), acc_el * sizeof(float));
      q.memcpy(d_tml, h_ml.data(), ml_el * sizeof(float));
      q.memcpy(d_out, h_olat.data(), rh_tot * 512u * sizeof(bf16));
      q.wait();
      k_mla_project_v_and_gate_q8(q, kRowsT, kNhT, d_out, d_uv_i8, d_uv_sc, d_gate, d_ogated,
                                  d_tacc, d_tml, d_sinks, ns, ns, kNhT * 256);
      k_mla_project_v_and_gate_q8(q, kRowsT, kNhT, d_out, d_uv_i8, d_uv_sc, d_gate, d_ogated_ref,
                                  nullptr, nullptr, nullptr, 0, 16, kNhT * 256);
      q.wait();
      const size_t n_og = rh_tot * 256u;
      std::vector<bf16> got_og(n_og), ref_og(n_og);
      q.memcpy(got_og.data(), d_ogated, n_og * sizeof(bf16));
      q.memcpy(ref_og.data(), d_ogated_ref, n_og * sizeof(bf16));
      q.wait();
      double dot = 0.0, ng = 0.0, nr = 0.0, maxe = 0.0;
      for (size_t i = 0; i < n_og; ++i) {
        const double gv = static_cast<float>(got_og[i]);
        const double rv = static_cast<float>(ref_og[i]);
        dot += gv * rv; ng += gv * gv; nr += rv * rv;
        maxe = std::max(maxe, std::abs(gv - rv));
      }
      const double cosv = (ng > 0 && nr > 0) ? (dot / (std::sqrt(ng) * std::sqrt(nr))) : 0.0;
      const bool ok = (cosv >= 0.9999);
      std::printf("  [%s] tight_projv_ns=%2d (rows=%d nh=%d): cos=%.7f max_err=%.5f\n",
                  ok ? "PASS" : "FAIL", ns, kRowsT, kNhT, cosv, maxe);
      if (!ok) ++g_fail;
      sycl::free(d_tacc, q);
      sycl::free(d_tml, q);
    }
  }

  sycl::free(d_swa_kv, q); sycl::free(d_dsa_i4, q); sycl::free(d_dsa_i4_s, q);
  sycl::free(d_q, q); sycl::free(d_sinks, q); sycl::free(d_sparse, q);
  sycl::free(d_slots, q); sycl::free(d_pos, q); sycl::free(d_rpos, q);
  sycl::free(d_hist, q); sycl::free(d_tmask, q); sycl::free(d_ug, q);
  sycl::free(d_um, q); sycl::free(d_un, q); sycl::free(d_out, q);
  sycl::free(d_split_acc, q); sycl::free(d_split_ml, q);
  sycl::free(d_uv_i8, q); sycl::free(d_uv_sc, q); sycl::free(d_gate, q);
  sycl::free(d_ogated, q); sycl::free(d_ogated_ref, q);

  if (g_fail == 0) {
    std::printf("\ntest_hy41_shared_kv_verify_gpu: ALL CHECKS PASSED!\n");
    return 0;
  }
  std::fprintf(stderr, "\ntest_hy41_shared_kv_verify_gpu: %d FAILURES!\n", g_fail);
  return 1;
}
