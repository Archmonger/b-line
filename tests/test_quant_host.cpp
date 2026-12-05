// Gates for the bake tool's host pieces (src/quant): snappy, the Python-literal converter, fp16
// rounding, the quantiser, RTN == a zero-step tune, the CPU AutoRound reference beating RTN on
// held-out rows, the calibration file round trip, and the parquet reader on a real dataset file
// when ~/ai/datasets is present; the int8-row expert bake (rtn --bits 8) and its export.
// Changed in 2026 by nxtlvltech for an unofficial Qwen4-35B-A3B / Arc Pro B70 port (not upstream; see NOTICE, CHANGES.md).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

#include "xenithium/kernels/pack.hpp"  // hadamard128_bf16_row
#include "xenithium/model/checkpoint.hpp"
#include "xenithium/quant/autoround.hpp"
#include "xenithium/quant/calib.hpp"
#include "xenithium/quant/export.hpp"
#include "xenithium/quant/parquet.hpp"
#include "xenithium/util/json.hpp"
#include "quant_synth.hpp"

namespace {
namespace q = xenithium::quant;
using quant_test::Synth;
using quant_test::make_synth;

int g_failures = 0;
void expect(bool ok, const std::string &what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void test_snappy() {
  // literal "abcd", copy-1 (len 8, offset 4) -> "abcdabcdabcd"
  const uint8_t s1[] = {12, 3 << 2, 'a', 'b', 'c', 'd', static_cast<uint8_t>(1 | ((8 - 4) << 2)), 4};
  expect(q::snappy_decompress(s1, sizeof s1) == "abcdabcdabcd", "snappy: literal + overlapping copy-1");
  // copy-2: "xy" then copy len 6 offset 2
  const uint8_t s2[] = {8, 1 << 2, 'x', 'y', static_cast<uint8_t>(2 | ((6 - 1) << 2)), 2, 0};
  expect(q::snappy_decompress(s2, sizeof s2) == "xyxyxyxy", "snappy: copy-2");
  const uint8_t bad[] = {5, 1 << 2, 'x', 'y', static_cast<uint8_t>(1 | (0 << 2)), 9};
  bool threw = false;
  try {
    q::snappy_decompress(bad, sizeof bad);
  } catch (const std::exception &) {
    threw = true;
  }
  expect(threw, "snappy: an offset past the output throws");
}

void test_pylit() {
  const std::string in = "[{'id': 'call_0', 'ok': True, 'n': None, 'x': -1.5, 'args': '{\"path\": \"a\\'b\"}', 'u': '\\u00e9\\n'}]";
  xenithium::json::Value v;
  const bool ok = xenithium::json::parse(q::python_literal_to_json(in), v);
  expect(ok && v.is_array() && v.arr.size() == 1, "python literal: parses to JSON");
  if (ok) {
    const auto &o = v.arr[0];
    expect(o.get_string("args") && *o.get_string("args") == "{\"path\": \"a'b\"}", "python literal: nested quotes kept");
    expect(o.get("ok") && o.get("ok")->is_bool() && o.get("n") && o.get("n")->is_null(), "python literal: True / None");
    expect(o.get_string("u") && *o.get_string("u") == "\xc3\xa9\n", "python literal: \\u escape and newline");
  }
}

void test_half() {
  // against the compiler's _Float16 conversion on a sweep of floats
  std::mt19937 rng(1);
  int bad = 0;
  for (int i = 0; i < 2000000; ++i) {
    uint32_t u = rng();
    u = (u & 0x807fffffu) | ((100u + (rng() % 60u)) << 23);  // exponents across the half range
    float f;
    std::memcpy(&f, &u, 4);
    const _Float16 h = static_cast<_Float16>(f);
    uint16_t hb;
    std::memcpy(&hb, &h, 2);
    if (q::ar_half_bits(f) != hb) ++bad;
    if (q::ar_half(hb) != static_cast<float>(h)) ++bad;
  }
  expect(bad == 0, "fp16: ar_half_bits / ar_half == _Float16 on 2M floats (" + std::to_string(bad) + " off)");
}

void test_quantiser() {
  // ties round to even, clamp at -8 / 7, all-zero group
  expect(q::ar_code(2.5f, 1.f, 0.f) == 2 && q::ar_code(3.5f, 1.f, 0.f) == 4, "code: ties to even");
  bool inr = true;
  expect(q::ar_code(-9.f, 1.f, 0.f, &inr) == -8 && !inr, "code: clamp below, out of range");
  expect(q::ar_code(7.6f, 1.f, 0.f, &inr) == 7 && !inr, "code: clamp above (7.5 -> 8 -> 7)");
  expect(q::ar_code(0.3f, 1.f, 0.3f) == 1, "code: v shifts the rounding");
  expect(q::ar_scale(0.f, 0.f, 1.f, 1.f) != 0.f, "scale: an all-zero group keeps a non-zero scale");
  const float s = q::ar_scale(-0.75f, 0.3f, 1.f, 1.f);
  expect(s == q::ar_round_half(0.75f / 8.f) && q::ar_code(-0.75f, s, 0.f) == -8, "scale: |min| dominates -> s = |min| / 8 > 0, min -> -8");
  const float s2 = q::ar_scale(-0.3f, 0.75f, 1.f, 1.f);
  expect(s2 == -q::ar_round_half(0.75f / 8.f) && q::ar_code(0.75f, s2, 0.f) == -8 && q::ar_code(-0.3f, s2, 0.f) == 3,
         "scale: max dominates -> s = -max / 8 < 0, max -> -8");
  float src[128], dst[128];
  for (int i = 0; i < 128; ++i) src[i] = (i - 64) * 0.5f;
  q::ar_fake_quant_rows(src, 1, 128, 128, dst);
  bool ok = true;
  for (int i = 0; i < 128; ++i) {
    const float amax = 32.f;
    const float want = std::nearbyint(src[i] * (127.f / amax)) * (amax / 127.f);
    ok = ok && dst[i] == want;
  }
  expect(ok, "A8 fake quant: amax / 127, rne");
}

void test_autoround_cpu() {
  Synth S = make_synth(40, 64, 3);
  // iters = 0 == RTN, bit for bit
  {
    std::vector<std::unique_ptr<q::ArWorker>> ws;
    ws.push_back(q::make_cpu_worker(8));
    q::ArConfig cfg;
    cfg.iters = 0;
    std::vector<q::ExpertQuant> out;
    q::tune_layer(S.s, cfg, S.d, S.src, ws, 8, out);
    bool same = true;
    for (int e = 0; e < S.s.experts; ++e) {
      q::ExpertQuant r;
      q::rtn_expert(S.s, S.src, e, r);
      same = same && r.gu_q == out[static_cast<size_t>(e)].gu_q && r.gu_s == out[static_cast<size_t>(e)].gu_s &&
             r.dn_q == out[static_cast<size_t>(e)].dn_q && r.dn_s == out[static_cast<size_t>(e)].dn_s;
    }
    expect(same, "autoround cpu: iters 0 == rtn_expert (codes and scales)");
  }
  {
    std::vector<std::unique_ptr<q::ArWorker>> ws;
    ws.push_back(q::make_cpu_worker(16));
    q::ArConfig cfg;
    cfg.iters = 100;
    cfg.log_every = 0;
    std::vector<q::ExpertQuant> out;
    const auto st = q::tune_layer(S.s, cfg, S.d, S.src, ws, 8, out);
    char b[160];
    std::snprintf(b, sizeof b, "autoround cpu: held-out loss tuned %.4e < RTN %.4e (%.1f%%)", st.tuned_loss, st.rtn_loss,
                  100.0 * (st.tuned_loss / st.rtn_loss - 1.0));
    expect(st.tuned_loss < st.rtn_loss, b);
    bool range = true;
    for (const auto &o : out)
      for (const int8_t c : o.gu_q) range = range && c >= -8 && c <= 7;
    expect(range, "autoround cpu: codes in [-8, 7]");
  }
}

void test_calib_io() {
  q::CalibSet c;
  c.seqlen = 5;
  c.sources = {"a", "bb"};
  c.source_of = {0, 1, 1};
  for (int i = 0; i < 15; ++i) c.tokens.push_back(i * 7);
  const std::string p = (std::filesystem::temp_directory_path() / "xen-test-calib.xcb").string();
  q::write_calib(p, c);
  const auto r = q::read_calib(p);
  std::filesystem::remove(p);
  expect(r.seqlen == 5 && r.sources == c.sources && r.source_of == c.source_of && r.tokens == c.tokens, "calib: XCB1 round trip");
}

void test_parquet_real() {
  const char *h = std::getenv("HOME");
  const std::string f = std::string(h ? h : ".") + "/ai/datasets/pile-10k/data";
  if (!std::filesystem::is_directory(f)) {
    std::printf("[SKIP] parquet: no %s\n", f.c_str());
    return;
  }
  for (const auto &e : std::filesystem::directory_iterator(f)) {
    if (e.path().extension() != ".parquet") continue;
    const auto pf = q::ParquetFile::open(e.path().string());
    const auto t = pf.strings("text");
    expect(pf.rows() == 10000 && t.size() == 10000 && t[0].rfind("It is done, and submitted.", 0) == 0,
           "parquet: pile-10k text column (10,000 rows, first row's text)");
    return;
  }
}

// the host rotation of the --w4-rot matrices (kernels::hadamard128_bf16_row) is H128 / sqrt(128) of the
// Sylvester matrix (natural order) per 128-block: compared with the dense matrix product, applied twice ~ identity
// (H symmetric orthonormal), and blocks rotate independently (a 256-wide row = two 128-wide rows).
void test_hadamard_rot() {
  namespace kk = xenithium::kernels;
  constexpr int N = 128, K = 256;
  auto bval = [](uint16_t b) {  // (local: this gate links the quant library only)
    const uint32_t u = static_cast<uint32_t>(b) << 16;
    float f;
    std::memcpy(&f, &u, 4);
    return f;
  };
  auto bbits = [](float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return static_cast<uint16_t>(((u + 0x7fffu + ((u >> 16) & 1u)) >> 16) & 0xffffu);
  };
  std::mt19937 rng(7);
  std::normal_distribution<float> nd(0.f, 1.f);
  std::vector<uint16_t> x(K), y(K), z(K), y2(N);
  for (auto &b : x) b = bbits(nd(rng));
  kk::hadamard128_bf16_row(x.data(), K, y.data());
  double worst = 0;
  for (int b = 0; b < K / N; ++b)
    for (int i = 0; i < N; ++i) {
      double acc = 0;
      for (int j = 0; j < N; ++j) acc += (__builtin_popcount(static_cast<unsigned>(i & j)) & 1 ? -1.0 : 1.0) * bval(x[b * N + j]);
      acc /= std::sqrt(static_cast<double>(N));
      worst = std::max(worst, std::fabs(acc - bval(y[b * N + i])) / (std::fabs(acc) + 1e-3));
    }
  expect(worst < 1e-2, "hadamard128: == the Sylvester H128 / sqrt(128) product within bf16 rounding (" + std::to_string(worst) + ")");
  kk::hadamard128_bf16_row(y.data(), K, z.data());
  double e2 = 0, n2 = 0;
  for (int i = 0; i < K; ++i) {
    const double d = bval(z[i]) - bval(x[i]);
    e2 += d * d, n2 += static_cast<double>(bval(x[i])) * bval(x[i]);
  }
  expect(std::sqrt(e2 / n2) < 1e-2, "hadamard128: applied twice = identity within bf16 rounding (H symmetric, orthonormal)");
  kk::hadamard128_bf16_row(x.data() + N, N, y2.data());
  expect(std::memcmp(y2.data(), y.data() + N, N * 2) == 0, "hadamard128: 128-blocks rotate independently");
}

// The int8-row expert bake (rtn --bits 8, the format w8r1): rtn8_expert == quantize_i8_rows (clips 1) on every row; the
// rule's corners (an all-zero row, the amax element on +-127, ties at half steps to the even code); dequantised error at
// most half a step; the export's tensors (names, dtypes, shapes, data) written and read back through the checkpoint reader.
void test_rtn8() {
  namespace kk = xenithium::kernels;
  auto bits = [](float v) { return kk::bf16_bits(v); };
  {  // the rule's corners on one row of 8 (s = 127 / 127 = 1: the codes are the values rounded half to even)
    const std::vector<uint16_t> row = {bits(127.f), bits(0.5f), bits(1.5f), bits(2.5f), bits(-0.5f), bits(-1.5f), bits(-127.f), bits(3.f)};
    std::vector<int8_t> q(8);
    float sc = 0;
    kk::quantize_i8_rows(row.data(), 1, 8, q.data(), &sc, 1);
    expect(sc == 1.f && q == std::vector<int8_t>({127, 0, 2, 2, 0, -2, -127, 3}), "rtn8: s = amax / 127; ties at half steps to the even code; +-amax on +-127");
    const std::vector<uint16_t> zero(8, 0);
    kk::quantize_i8_rows(zero.data(), 1, 8, q.data(), &sc, 1);
    expect(sc == 1.f && q == std::vector<int8_t>(8, 0), "rtn8: an all-zero row gets s = 1, q = 0");
  }
  // a small layer's fused experts: gate_up [E][2I][H], down [E][H][I]
  q::ArShape s;
  s.hidden = 256, s.inter = 128, s.experts = 3, s.topk = 2;
  const size_t H = s.hidden, I = s.inter, E = s.experts;
  std::mt19937 rng(7);
  std::normal_distribution<float> nd(0.f, 0.02f);
  std::vector<uint16_t> gu(E * 2 * I * H), dn(E * H * I);
  for (auto &v : gu) v = bits(nd(rng));
  for (auto &v : dn) v = bits(nd(rng));
  for (size_t i = 0; i < H; ++i) gu[3 * H + i] = 0;  // expert 0, gate row 3: all zero
  const q::ExpertSource src{gu.data(), dn.data()};
  std::vector<q::ExpertW8> res(E);
  for (size_t e = 0; e < E; ++e) q::rtn8_expert(s, src, static_cast<int>(e), res[e]);
  bool same = true;
  double worst_step = 0;  // the largest |q s - w| / s
  for (size_t e = 0; e < E; ++e) {
    std::vector<int8_t> qg(2 * I * H), qd(H * I);
    std::vector<float> sg(2 * I), sd(H);
    kk::quantize_i8_rows(gu.data() + e * 2 * I * H, static_cast<int>(2 * I), static_cast<int>(H), qg.data(), sg.data(), 1);
    kk::quantize_i8_rows(dn.data() + e * H * I, static_cast<int>(H), static_cast<int>(I), qd.data(), sd.data(), 1);
    same = same && qg == res[e].gu_q && sg == res[e].gu_s && qd == res[e].dn_q && sd == res[e].dn_s;
    for (size_t r = 0; r < 2 * I; ++r)
      for (size_t c = 0; c < H; ++c) {
        const double w = kk::bf16_value(gu[(e * 2 * I + r) * H + c]), d = std::fabs(static_cast<double>(res[e].gu_q[r * H + c]) * res[e].gu_s[r] - w);
        worst_step = std::max(worst_step, d / res[e].gu_s[r]);
      }
  }
  expect(same, "rtn8: rtn8_expert == quantize_i8_rows (clips 1) on every gate | up and down row");
  {  // an independent scalar statement of the rule (no pack.hpp code): bf16 bits -> float, s = amax / 127 (fp32; 1 for an
     // all-zero row), q = round-half-even(w / s) clamped to +-127
    auto val = [](uint16_t b) {
      const uint32_t u = static_cast<uint32_t>(b) << 16;
      float f;
      std::memcpy(&f, &u, 4);
      return f;
    };
    auto rule = [&](const uint16_t *row, size_t k, int8_t *q, float *sc) {
      float amax = 0.f;
      for (size_t i = 0; i < k; ++i) amax = std::max(amax, std::fabs(val(row[i])));
      *sc = amax > 0.f ? amax / 127.f : 1.f;
      for (size_t i = 0; i < k; ++i) {
        const float r = std::nearbyint(val(row[i]) / *sc);  // the default rounding mode: half to even
        q[i] = static_cast<int8_t>(r > 127.f ? 127.f : r < -127.f ? -127.f : r);
      }
    };
    bool indep = true;
    std::vector<int8_t> qr(H);
    float sr = 0.f;
    for (size_t e = 0; e < E && indep; ++e) {
      for (size_t r = 0; r < 2 * I && indep; ++r) {
        rule(gu.data() + (e * 2 * I + r) * H, H, qr.data(), &sr);
        indep = std::memcmp(&sr, &res[e].gu_s[r], 4) == 0 && std::memcmp(qr.data(), res[e].gu_q.data() + r * H, H) == 0;
      }
      for (size_t r = 0; r < H && indep; ++r) {
        rule(dn.data() + (e * H + r) * I, I, qr.data(), &sr);
        indep = std::memcmp(&sr, &res[e].dn_s[r], 4) == 0 && std::memcmp(qr.data(), res[e].dn_q.data() + r * I, I) == 0;
      }
    }
    expect(indep, "rtn8: rtn8_expert == an independent scalar statement of the rule (amax / 127, half-to-even, +-127), bit for bit");
  }
  // half a step, plus the fp32 rounding of w / s and of s = amax / 127 (a few 1e-6 of a step)
  expect(worst_step <= 0.5 + 1e-4, "rtn8: every dequantised weight within half a step of its BF16 value (worst " + std::to_string(worst_step) + " step)");
  expect(res[0].gu_s[3] == 1.f && std::all_of(res[0].gu_q.begin() + 3 * H, res[0].gu_q.begin() + 4 * H, [](int8_t v) { return v == 0; }),
         "rtn8: the all-zero gate row: s = 1, codes 0");
  // the export, written and read back
  const auto ts = q::expert_export_tensors_w8(s, "model.language_model.", 5, res);
  bool names = ts.size() == 6 * E;
  for (size_t i = 0; names && i < ts.size(); ++i) {
    const auto &t = ts[i];
    const int p = static_cast<int>(i % 6);
    const std::string want = "model.language_model.layers.5.mlp.experts." + std::to_string(i / 6) + "." + (p < 2 ? "gate_proj." : p < 4 ? "up_proj." : "down_proj.") +
                             (p % 2 ? "weight_scale" : "weight");
    const std::vector<int64_t> shape = p % 2 ? std::vector<int64_t>{p < 4 ? static_cast<int64_t>(I) : static_cast<int64_t>(H)}
                                             : p < 4 ? std::vector<int64_t>{static_cast<int64_t>(I), static_cast<int64_t>(H)}
                                                     : std::vector<int64_t>{static_cast<int64_t>(H), static_cast<int64_t>(I)};
    names = t.name == want && t.dtype == (p % 2 ? "F32" : "I8") && t.shape == shape;
  }
  expect(names, "rtn8 export: per expert gate / up / down weight I8 [n][k] + weight_scale F32 [n], in that order");
  const std::filesystem::path d = std::filesystem::temp_directory_path() / ("xen-rtn8-" + std::to_string(::getpid()));
  std::filesystem::create_directories(d);
  q::write_safetensors((d / "experts-L05.safetensors").string(), ts, q::expert_w8_metadata());
  const auto ck = xenithium::model::Checkpoint::open(d.string());
  const auto &t = ck.at("model.language_model.layers.5.mlp.experts.2.up_proj.weight");
  const auto &tsd = ck.at("model.language_model.layers.5.mlp.experts.2.down_proj.weight_scale");
  std::vector<int8_t> back(t.bytes);
  std::vector<float> back_s(H);
  {
    std::FILE *f = std::fopen((d / "experts-L05.safetensors").c_str(), "rb");
    bool ok = f && std::fseek(f, static_cast<long>(t.offset), SEEK_SET) == 0 && std::fread(back.data(), 1, back.size(), f) == back.size() &&
              std::fseek(f, static_cast<long>(tsd.offset), SEEK_SET) == 0 && std::fread(back_s.data(), 4, H, f) == H;
    if (f) std::fclose(f);
    expect(ok && t.dtype == xenithium::model::DType::i8 && tsd.dtype == xenithium::model::DType::f32 &&
               std::memcmp(back.data(), res[2].gu_q.data() + I * H, back.size()) == 0 && back_s == res[2].dn_s,
           "rtn8 export: read back through the checkpoint reader, bit for bit (expert 2's up codes, down scales)");
  }
  std::filesystem::remove_all(d);
}

}  // namespace

int main() {
  test_rtn8();
  test_hadamard_rot();
  test_snappy();
  test_pylit();
  test_half();
  test_quantiser();
  test_calib_io();
  test_parquet_real();
  test_autoround_cpu();
  std::printf("%s: %d failure(s)\n", g_failures ? "FAIL" : "PASS", g_failures);
  return g_failures ? 1 : 0;
}
