// Changed in 2026 by nxtlvltech for an unofficial Qwen4-35B-A3B / Arc Pro B70 port (not upstream; see NOTICE, CHANGES.md):
// the int8-row expert format (w8r1), its native pack names and the file checks.
#include "xenithium/arch/qwen38/experts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>
#include <stdexcept>

#include "xenithium/kernels/pack.hpp"
#include "xenithium/util/json.hpp"

namespace xenithium::arch::qwen38 {

namespace k = xenithium::kernels;

ExpertLayout ExpertLayout::of(const Config &c) {
  ExpertLayout l;
  l.fmt = c.wfmt;
  l.hidden = c.hidden;
  l.inter = c.moe_inter;
  if (c.wfmt == ExpertFormat::w8r1) {  // int8 tiles + fp32 row scales (pack.hpp moe_w8_layout)
    const k::MoeW8Layout w = k::moe_w8_layout(c.hidden, c.moe_inter);
    l.gu_codes = w.gu_codes, l.dn_codes = w.dn_codes, l.gu_scales = w.gu_scales, l.dn_scales = w.dn_scales, l.bytes = w.bytes;
    l.stride = (l.bytes + 4095) / 4096 * 4096;
    return l;
  }
  const size_t H = static_cast<size_t>(c.hidden), I = static_cast<size_t>(c.moe_inter);
  l.gu_codes = 0;
  l.dn_codes = l.gu_codes + H * 2 * I / 2;
  l.gu_scales = l.dn_codes + I * H / 2;
  l.dn_scales = l.gu_scales + H / k::kW4Group * 2 * I * 2;
  l.bytes = l.dn_scales + I / k::kW4Group * H * 2;
  l.stride = (l.bytes + 4095) / 4096 * 4096;
  if (l.dn_codes % 4096 || l.gu_scales % 512) throw std::runtime_error("qwen38 expert layout: sections not aligned for these dims");
  return l;
}

std::string expert_name(int layer, int expert, const char *proj, const char *part) {
  return std::string(kPrefix) + "layers." + std::to_string(layer) + ".mlp.experts." + std::to_string(expert) + "." + proj + "." +
         part;
}

std::string native_expert_file(int layer, ExpertFormat fmt) {
  char name[40];
  std::snprintf(name, sizeof name, fmt == ExpertFormat::w8r1 ? "/experts-L%02d.w8r1.tp2" : "/experts-L%02d.s4.tp2", layer);
  return name;
}

std::optional<std::string> native_blob_dir(const std::string &model_dir, ExpertFormat fmt) {
  const std::string dir = model_dir + "/native";
  if (std::filesystem::exists(dir + native_expert_file(0, fmt))) return dir;
  const ExpertFormat other = fmt == ExpertFormat::w8r1 ? ExpertFormat::w4g128 : ExpertFormat::w8r1;
  if (std::filesystem::exists(dir + native_expert_file(0, other)))
    throw std::runtime_error(dir + " holds " + (other == ExpertFormat::w8r1 ? "int8 (w8r1)" : "int4 (w4g128)") + " expert packs but this model's experts are " +
                             (fmt == ExpertFormat::w8r1 ? "int8 (w8r1)" : "int4 (w4g128)") + ": run `xenithium-bake pack-native --model " + model_dir +
                             " --out " + dir + "` again, or remove " + dir + " (the server then packs at load)");
  if (fmt == ExpertFormat::w4g128 && std::filesystem::exists(dir + "/experts-L00.tp2"))
    throw std::runtime_error(dir + " holds prepacked expert blobs in the older nibble order (experts-LNN.tp2); the engine reads the gate|up codes in the s4 order now: "
                             "rewrite them with `xenithium-bake pack-native --model <checkpoint> --out " + dir + "` (or remove the files to pack at load)");
  return std::nullopt;
}

std::vector<const model::TensorInfo *> expert_tensors(const model::Checkpoint &ck, int layer, int expert, ExpertFormat fmt) {
  std::vector<const model::TensorInfo *> v;
  if (fmt == ExpertFormat::w8r1) {
    for (const char *proj : {"gate_proj", "up_proj", "down_proj"})
      for (const char *part : {"weight", "weight_scale"}) v.push_back(&ck.at(expert_name(layer, expert, proj, part)));
    return v;
  }
  for (const char *proj : {"gate_proj", "up_proj", "down_proj"})
    for (const char *part : {"qweight", "qzeros", "scales"}) v.push_back(&ck.at(expert_name(layer, expert, proj, part)));
  return v;
}

void pack_expert(const ExpertLayout &lay, const model::Checkpoint &ck, const model::BulkBuffer &buf, int layer, int expert,
                 uint8_t *out) {
  const int H = lay.hidden, I = lay.inter;
  auto t = [&](const char *proj, const char *part) -> const model::TensorInfo & {
    return ck.at(expert_name(layer, expert, proj, part));
  };
  if (lay.fmt == ExpertFormat::w8r1) {  // int8 rows: the codes into pack_dense_i8's tiles, the fp32 row scales as they are
    // (the server runs no validate(): the sizes are checked here, before the packer reads [n][k] codes and [n] scales)
    for (const char *proj : {"gate_proj", "up_proj", "down_proj"}) {
      const size_t n = proj[0] == 'd' ? static_cast<size_t>(H) : static_cast<size_t>(I), kk = proj[0] == 'd' ? static_cast<size_t>(I) : static_cast<size_t>(H);
      const model::TensorInfo &q = t(proj, "weight"), &s = t(proj, "weight_scale");
      if (q.dtype != model::DType::i8 || q.bytes != n * kk || s.dtype != model::DType::f32 || s.bytes != n * 4)
        throw std::runtime_error(expert_name(layer, expert, proj, "weight") + ": not int8 rows of this model's shape (want weight I8 [" + std::to_string(n) + "][" +
                                 std::to_string(kk) + "], weight_scale F32 [" + std::to_string(n) + "])");
    }
    auto codes = [&](const char *proj) { return reinterpret_cast<const int8_t *>(buf.data(t(proj, "weight"))); };
    auto scales = [&](const char *proj) { return reinterpret_cast<const float *>(buf.data(t(proj, "weight_scale"))); };
    k::moe_w8_pack(codes("gate_proj"), codes("up_proj"), scales("gate_proj"), scales("up_proj"), codes("down_proj"), scales("down_proj"), H, I, out);
    if (lay.stride > lay.bytes) std::memset(out + lay.bytes, 0, lay.stride - lay.bytes);
    return;
  }
  for (const char *proj : {"gate_proj", "up_proj", "down_proj"}) {
    const auto &z = t(proj, "qzeros");
    const uint32_t *w = buf.as<uint32_t>(z);
    for (size_t i = 0; i < z.bytes / 4; ++i)
      if (w[i] != k::kW4ZeroWord) throw std::runtime_error(z.name + ": qzeros word " + std::to_string(i) + " is not symmetric");
  }
  k::pack_w4_gptq_cat_s4(buf.as<uint32_t>(t("gate_proj", "qweight")), buf.as<uint32_t>(t("up_proj", "qweight")), I, 2 * I, H,
                      out + lay.gu_codes);
  k::pack_w4_gptq(buf.as<uint32_t>(t("down_proj", "qweight")), H, I, out + lay.dn_codes);
  // gate|up scales: row g = gate row g | up row g (fp16 bytes copied, never converted).
  const uint8_t *gs = buf.data(t("gate_proj", "scales")), *us = buf.data(t("up_proj", "scales"));
  const size_t row = static_cast<size_t>(I) * 2;
  for (int g = 0; g < H / k::kW4Group; ++g) {
    std::memcpy(out + lay.gu_scales + g * 2 * row, gs + g * row, row);
    std::memcpy(out + lay.gu_scales + g * 2 * row + row, us + g * row, row);
  }
  std::memcpy(out + lay.dn_scales, buf.data(t("down_proj", "scales")), t("down_proj", "scales").bytes);
  if (lay.stride > lay.bytes) std::memset(out + lay.bytes, 0, lay.stride - lay.bytes);
}

std::map<std::string, std::string> safetensors_metadata(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  uint64_t n = 0;
  if (!f || !f.read(reinterpret_cast<char *>(&n), 8) || n == 0 || n > (100ull << 20)) throw std::runtime_error(path + ": not a safetensors file");
  std::string h(static_cast<size_t>(n), '\0');
  if (!f.read(h.data(), static_cast<std::streamsize>(n))) throw std::runtime_error(path + ": short safetensors header");
  json::Value v;
  std::string err;
  if (!json::parse(h, v, &err)) throw std::runtime_error(path + ": safetensors header: " + err);
  std::map<std::string, std::string> out;
  if (const json::Value *m = v.get("__metadata__"); m && m->is_object())
    for (const auto &kv : m->obj)
      if (kv.second.is_string()) out[kv.first] = kv.second.str;
  return out;
}

std::string check_expert_files(const model::Checkpoint &ck, ExpertFormat fmt) {
  // every shard that holds a routed expert's gate_proj (the bake writes one experts-LNN file per layer; another export may
  // spread a layer's experts over several shards). Both formats' tensor names are looked up, so a config copied onto the
  // other format's files is named here (the reads would only miss its tensors).
  const bool w8 = fmt == ExpertFormat::w8r1;
  auto int8_rows = [&](int l, int e) -> const model::TensorInfo * {
    const model::TensorInfo *t = ck.find(expert_name(l, e, "gate_proj", "weight"));
    return t && t->dtype == model::DType::i8 ? t : nullptr;  // (a BF16 source's per-expert weight is not int8 rows)
  };
  auto int4 = [&](int l, int e) { return ck.find(expert_name(l, e, "gate_proj", "qweight")); };
  std::set<uint32_t> shards;
  for (int l = 0;; ++l) {
    int e = 0;
    for (;; ++e) {
      const model::TensorInfo *own = w8 ? int8_rows(l, e) : int4(l, e), *other = w8 ? int4(l, e) : int8_rows(l, e);
      if (!own && !other) break;
      if (!own)
        return "layer " + std::to_string(l) + " expert " + std::to_string(e) + ": the config says " + (w8 ? "int8 experts (w8r1)" : "int4 experts (w4g128)") +
               " but the expert tensors are " + (w8 ? "int4 (qweight / qzeros / scales)" : "int8 rows (weight / weight_scale)") +
               ": a config copied onto other files";
      shards.insert(own->shard);
    }
    if (e == 0) break;  // no routed experts in this layer: past the last layer
  }
  for (const uint32_t s : shards) {
    const model::ShardInfo &sh = ck.shards()[s];
    std::map<std::string, std::string> md;
    try {
      md = safetensors_metadata(sh.path);
    } catch (const std::exception &e) {
      return e.what();
    }
    const auto it = md.find("xenithium_expert_format");
    const std::string got = it == md.end() ? "" : it->second;
    if (fmt == ExpertFormat::w8r1 && got != "w8r1")
      return sh.file + ": its metadata names expert format '" + (got.empty() ? std::string("none") : got) +
             "', the config w8r1: every expert file must come from one int8 bake (xenithium-bake rtn --bits 8)";
    if (fmt == ExpertFormat::w4g128 && !got.empty() && got != "w4g128")
      return sh.file + ": its metadata names expert format '" + got + "', the config int4 (w4g128): the config and the expert files come from different bakes";
  }
  return "";
}

}  // namespace xenithium::arch::qwen38
