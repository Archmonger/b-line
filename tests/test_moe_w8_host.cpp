// Host gate for the int8-row expert blobs (the MoE weight format w8r1, kernels/pack.hpp moe_w8_*), no card:
//   * the layout's sizes at Qwen4-35B-A3B's shape (TP1 3,158,016 bytes per expert, a TP2 card's 1,583,104) and its
//     refusals (columns not in whole 128-k groups);
//   * moe_w8_pack == pack_dense_i8 of the [gate; up] matrix and of down, bit for bit (the trunk's int8 tile layout, which
//     the kernels widen with dense_gemm's own conversion), the fp32 row scales in place; unpack_dense_i8 inverts it;
//   * moe_w8_split_tp over 1, 2 and 4 cards: each card's tiles unpacked == that card's slice of the codes (its gate and up
//     rows over all of k, the down rows over its k range), its row scales, every down scale, and every byte of the card's
//     layout written (two different fills of the output give the same bytes).
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "xenithium/kernels/pack.hpp"

namespace {
namespace k = xenithium::kernels;

int g_failures = 0, g_checks = 0;
bool expect(bool ok, const std::string &what) {
  ++g_checks;
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
  return ok;
}

struct Expert {
  int H = 0, I = 0;
  std::vector<int8_t> gate, up, down;  // [I][H], [I][H], [H][I]
  std::vector<float> gs, us, ds;       // [I], [I], [H]
};
Expert random_expert(int H, int I, unsigned seed) {
  Expert e;
  e.H = H, e.I = I;
  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> q(-127, 127);
  std::uniform_real_distribution<float> sc(1e-4f, 1e-2f);
  e.gate.resize(static_cast<size_t>(I) * H), e.up.resize(e.gate.size()), e.down.resize(static_cast<size_t>(H) * I);
  for (auto *v : {&e.gate, &e.up, &e.down})
    for (auto &x : *v) x = static_cast<int8_t>(q(rng));
  e.gs.resize(I), e.us.resize(I), e.ds.resize(H);
  for (auto *v : {&e.gs, &e.us, &e.ds})
    for (auto &x : *v) x = sc(rng);
  return e;
}

void layout() {
  const k::MoeW8Layout t1 = k::moe_w8_layout(2048, 512), t2 = k::moe_w8_layout(2048, 256), t4 = k::moe_w8_layout(2048, 128);
  expect(t1.bytes == 3158016 && t1.dn_codes == 2097152 && t1.gu_scales == 3145728 && t1.dn_scales == 3149824,
         "layout: Qwen4 TP1 expert = 2,097,152 gate|up + 1,048,576 down codes + 4,096 + 8,192 scale bytes = 3,158,016");
  expect(t2.bytes == 1583104 && t2.dn_codes == 1048576 && t2.gu_scales == 1572864 && t2.dn_scales == 1574912,
         "layout: a TP2 card's half = 1,583,104 bytes (1,546 KiB: its 1 KiB stride adds nothing)");
  expect(t4.bytes == 2048ull * 256 + 2048ull * 128 + 256 * 4 + 2048 * 4, "layout: a TP4 card's quarter (whole 128-k down groups)");
  expect(t1.gu_codes % 2048 == 0 && t1.dn_codes % 2048 == 0 && t1.gu_scales % 64 == 0 && t1.dn_scales % 64 == 0 && t2.dn_scales % 64 == 0,
         "layout: code blocks 2 KiB-aligned, scale rows 64-byte-aligned (the kernels' 16-float loads)");
  // a decode step's expert bytes per card on two cards: 10,240 x 1,583,104 = 15.10 GiB (int4: 811,008 -> 7.73 GiB)
  const double gib = 10240.0 * static_cast<double>(t2.bytes) / (1ull << 30);
  expect(gib > 15.09 && gib < 15.11, "layout: all 10,240 Qwen4 experts per card at TP2 = " + std::to_string(gib) + " GiB");
  bool threw = false;
  try {
    (void)k::moe_w8_layout(2048, 160);  // TP4 of Qwen3.8's 640 columns: not whole 128-k groups
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  expect(threw, "layout: refused for columns that are not whole 128-k groups (160 per card)");
}

void pack_and_split(int H, int I) {
  const Expert e = random_expert(H, I, static_cast<unsigned>(H * 7 + I));
  const k::MoeW8Layout fl = k::moe_w8_layout(H, I);
  std::vector<uint8_t> full(fl.bytes, 0x5A);
  k::moe_w8_pack(e.gate.data(), e.up.data(), e.gs.data(), e.us.data(), e.down.data(), e.ds.data(), H, I, full.data());
  // == pack_dense_i8 of [gate; up] and of down
  std::vector<int8_t> cat(static_cast<size_t>(2) * I * H), want_gu(cat.size()), want_dn(e.down.size());
  std::memcpy(cat.data(), e.gate.data(), e.gate.size());
  std::memcpy(cat.data() + e.gate.size(), e.up.data(), e.up.size());
  k::pack_dense_i8(cat.data(), 2 * I, H, want_gu.data());
  k::pack_dense_i8(e.down.data(), H, I, want_dn.data());
  const std::string tag = " (hidden " + std::to_string(H) + ", inter " + std::to_string(I) + ")";
  expect(std::memcmp(full.data() + fl.gu_codes, want_gu.data(), want_gu.size()) == 0 && std::memcmp(full.data() + fl.dn_codes, want_dn.data(), want_dn.size()) == 0,
         "pack: moe_w8_pack's codes == pack_dense_i8 of [gate; up] and of down, bit for bit" + tag);
  expect(std::memcmp(full.data() + fl.gu_scales, e.gs.data(), e.gs.size() * 4) == 0 && std::memcmp(full.data() + fl.gu_scales + e.gs.size() * 4, e.us.data(), e.us.size() * 4) == 0 &&
             std::memcmp(full.data() + fl.dn_scales, e.ds.data(), e.ds.size() * 4) == 0,
         "pack: the fp32 row scales in place (gate rows, up rows, down rows)" + tag);
  std::vector<int8_t> back(cat.size());
  k::unpack_dense_i8(reinterpret_cast<const int8_t *>(full.data() + fl.gu_codes), 2 * I, H, back.data());
  expect(back == cat, "pack: unpack_dense_i8 gives the gate | up codes back" + tag);
  for (const int cards : {1, 2, 4}) {
    if (I % (cards * 128)) continue;
    const int ic = I / cards;
    const k::MoeW8Layout tl = k::moe_w8_layout(H, ic);
    bool ok = true, all_written = true;
    for (int c = 0; c < cards; ++c) {
      std::vector<uint8_t> a(tl.bytes, 0x00), b(tl.bytes, 0xFF);
      k::moe_w8_split_tp(full.data(), H, I, cards, c, a.data());
      k::moe_w8_split_tp(full.data(), H, I, cards, c, b.data());
      all_written = all_written && a == b;
      // this card's gate | up rows: gate rows [c ic, c ic + ic), then up rows likewise, over all of k
      std::vector<int8_t> gu(static_cast<size_t>(2) * ic * H), dn(static_cast<size_t>(H) * ic);
      k::unpack_dense_i8(reinterpret_cast<const int8_t *>(a.data() + tl.gu_codes), 2 * ic, H, gu.data());
      k::unpack_dense_i8(reinterpret_cast<const int8_t *>(a.data() + tl.dn_codes), H, ic, dn.data());
      for (int r = 0; r < ic && ok; ++r) {
        ok = std::memcmp(gu.data() + static_cast<size_t>(r) * H, e.gate.data() + static_cast<size_t>(c * ic + r) * H, H) == 0 &&
             std::memcmp(gu.data() + static_cast<size_t>(ic + r) * H, e.up.data() + static_cast<size_t>(c * ic + r) * H, H) == 0;
      }
      for (int r = 0; r < H && ok; ++r) ok = std::memcmp(dn.data() + static_cast<size_t>(r) * ic, e.down.data() + static_cast<size_t>(r) * I + c * ic, ic) == 0;
      ok = ok && std::memcmp(a.data() + tl.gu_scales, e.gs.data() + c * ic, static_cast<size_t>(ic) * 4) == 0 &&
           std::memcmp(a.data() + tl.gu_scales + static_cast<size_t>(ic) * 4, e.us.data() + c * ic, static_cast<size_t>(ic) * 4) == 0 &&
           std::memcmp(a.data() + tl.dn_scales, e.ds.data(), static_cast<size_t>(H) * 4) == 0;
    }
    expect(ok, "split: " + std::to_string(cards) + " card(s): each card's tiles == its gate / up rows and its down k range, its row scales, every down scale" + tag);
    expect(all_written, "split: " + std::to_string(cards) + " card(s): every byte of the card's layout written (two fills, the same bytes)" + tag);
  }
}

}  // namespace

int main() {
  layout();
  pack_and_split(256, 256);
  pack_and_split(512, 512);
  pack_and_split(2048, 512);  // Qwen4-35B-A3B's expert
  std::printf("%s: %d of %d checks failed\n", g_failures ? "FAIL" : "PASS", g_failures, g_checks);
  return g_failures ? 1 : 0;
}
