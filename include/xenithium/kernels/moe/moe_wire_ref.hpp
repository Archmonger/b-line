// Xenithium · the decode MoE combine's two-card sum (kernels::MoeWire, TP2's pair wire): the exact host form of both
// wires, shared by the host reference (kernels::moe_ref) and the host gate (tests/test_moe_cpu_host.cpp). Host only.
//
// fp32 wire (today): each card sends its fp32 partial, both write bf16(own + peer) (fp32 addition commutes: the same
// bits on both cards). bf16 wire (MoeWire::bf16 / XEN_MOE_WIRE_BF16): each card sends bf16(own) packed two per
// mailbox word (element 2i in the low half) and both write bf16(bf16(own) + bf16(peer)) with the add in fp32 - half the
// combine's link words, one more bf16 rounding of each partial (a numerics change: KL-gated).
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#pragma once

#include <cstdint>
#include <cstring>

namespace xenithium::kernels {

// The mailbox's empty word (kMoeMailEmpty) and the word a bf16 pair goes as when it would equal it (two bf16 quiet
// NaNs: comm/mailbox_esimd.hpp kNanPairWord). moe.cpp checks both against the device constants.
inline constexpr uint32_t kMoeWire16Empty = 0xFFFFFFFFu;
inline constexpr uint32_t kMoeWire16NanWord = 0x7fc07fc0u;

// fp32 -> bf16 bits, round to nearest even (the device's conversion); a NaN stays a quiet NaN of the same sign.
inline uint16_t moe_wire_bf16_bits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  if ((u & 0x7fffffffu) > 0x7f800000u) return static_cast<uint16_t>((u >> 16) | 0x40u);
  u += 0x7fffu + ((u >> 16) & 1u);
  return static_cast<uint16_t>(u >> 16);
}
inline float moe_wire_bf16_float(uint16_t b) {
  const uint32_t u = static_cast<uint32_t>(b) << 16;
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
inline float moe_wire_bf16_round(float f) { return moe_wire_bf16_float(moe_wire_bf16_bits(f)); }

// The value one card adds for its partial p: p itself on the fp32 wire, bf16(p) on the bf16 wire.
inline float moe_wire_operand(float p, bool wire_bf16) { return wire_bf16 ? moe_wire_bf16_round(p) : p; }

// A row element of the combine's output (bf16 bits) from the two cards' fp32 partials: the same bits whichever card
// computes it (own / peer swapped).
inline uint16_t moe_pair_sum16(float own, float peer, bool wire_bf16) {
  return moe_wire_bf16_bits(moe_wire_operand(own, wire_bf16) + moe_wire_operand(peer, wire_bf16));
}

// The bf16 wire's mailbox word of two values (lo = element 2i, hi = element 2i + 1), as mail_send stores it: a word equal
// to the empty pattern (only two 0xFFFF NaN halves) goes as kMoeWire16NanWord (still two NaNs when unpacked).
inline uint32_t moe_wire16_word(uint16_t lo, uint16_t hi) {
  const uint32_t w = static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16);
  return w == kMoeWire16Empty ? kMoeWire16NanWord : w;
}

}  // namespace xenithium::kernels
