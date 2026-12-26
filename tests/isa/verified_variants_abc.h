// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "native_frame_abc.h"

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <zlib.h>

namespace verified_variants {
using std::string;
using native_frame::Code;
using native_frame::Encoder;

struct Indexed {
  Code code;
  string source;
};

inline Indexed MakeIndexed(const Encoder& encoder, const isa_oracle::Catalog& catalog,
                           const string& variant, size_t count = 1) {
  const auto& spec = catalog.at(encoder.Opcode(variant));
  const auto width = spec.at("format").back().at("width").get<unsigned>();
  if (width != 16 && width != 32) throw std::invalid_argument("unexpected index width");
  const unsigned index = width == 16 ? 65535U : UINT32_MAX;
  const bool deprecated = variant.starts_with("DEPRECATED_");
  const bool store = variant.find("STOBJBYINDEX") != string::npos;
  const bool wide = variant.starts_with("WIDE_");
  Indexed result;
  auto& code = result.code;
  const auto load = [&] { encoder.Add(code, "TRYLDGLOBALBYNAME_IMM8_ID16", {0, 1}); };
  if (deprecated || store) {
    load();
    encoder.Add(code, "STA_V8", {0});
  }
  for (size_t i = 0; i < count; ++i) {
    if (store) encoder.Add(code, "LDAI_IMM32", {17});
    else if (deprecated) encoder.Add(code, "LDA_V8", {0});
    else load();
    if (store && !wide) encoder.Add(code, variant, {0, 0, index});
    else if (wide && !store) encoder.Add(code, variant, {index});
    else encoder.Add(code, variant, {0, index});
    result.source += "input[" + std::to_string(index) + (store ? "] = 17;\n" : "];\n");
  }
  encoder.Add(code, "RETURNUNDEFINED");
  return result;
}

// Unlike native_frame::Layout, this module has no child method or exports.
// Pool slot 1 is the global name, so every reference is resolved independently
// of the frozen file in a counting pass followed by an emission pass.
class EntryModule {
 public:
  static string Build(const Code& code, const string& profile, size_t limit = 1024 * 1024) {
    // The original builder charges 16 entity kinds, one pool string, each
    // instruction, and two copies of the final output.
    const size_t scratch = (16 + 1 + code.instructions) * 256;
    if (limit < scratch || limit > 128 * 1024 * 1024) throw std::length_error("builder scratch");
    EntryModule module;
    module.Emit(code, profile);
    if (module.position_ > (limit - scratch) / 2) throw std::length_error("builder output");
    module.output_.resize(module.position_);
    module.Emit(code, profile);
    const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(module.output_.data() + 12),
                                    module.output_.size() - 12);
    module.position_ = 8;
    module.UInt(checksum);
    return std::move(module.output_);
  }

 private:
  enum Entity { Classes, Region, Types, Pool, Literals, Input, EntryName, FieldName,
                ModuleData, Record, Entry, Body, End };
  std::array<size_t, End + 1> offsets_{};
  size_t position_ = 0;
  string output_;

  void Mark(Entity entity) {
    if (output_.empty()) offsets_[entity] = position_;
    else if (offsets_[entity] != position_) throw std::logic_error("ABC layout drift");
  }
  void UInt(size_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
      if (!output_.empty()) output_.at(position_) = static_cast<char>(value & 255);
      ++position_;
      value >>= 8;
    }
    if (value) throw std::overflow_error("ABC field overflow");
  }
  void Ref(Entity entity) { UInt(offsets_[entity]); }
  void Leb(size_t value) {
    while (value >= 128) {
      UInt((value & 127) | 128, 1);
      value >>= 7;
    }
    UInt(value, 1);
  }
  void Put(const string& bytes) {
    if (!output_.empty()) output_.replace(position_, bytes.size(), bytes);
    position_ += bytes.size();
  }
  void Name(const string& name) {
    Leb(name.size() * 2 + 1);
    Put(name);
    UInt(0, 1);
  }
  void Emit(const Code& code, const string& profile) {
    const bool legacy = profile == "DYNAMIC1206";
    if (!legacy && profile != "DYNAMIC2400") throw std::invalid_argument(profile);
    position_ = 0;
    Put(string("PANDA\0\0\0", 8));
    UInt(0);
    UInt(legacy ? 12 | (6 << 16) : 24);
    Ref(End);
    UInt(0); UInt(0);
    UInt(1); Ref(Classes);
    UInt(0); UInt(0);
    if (legacy) {
      UInt(1); Ref(Literals);
    } else {
      UInt(UINT32_MAX); UInt(UINT32_MAX);
    }
    UInt(1); Ref(Region);
    if (position_ != 60) throw std::logic_error("invalid ABC header");
    Mark(Classes); Ref(Record);
    Mark(Region);
    UInt(60); Ref(End);
    UInt(2); Ref(Types);
    UInt(2); Ref(Pool);
    UInt(0); UInt(0); UInt(0); UInt(0);
    Mark(Types); Ref(Record); UInt(6);
    Mark(Pool); Ref(Entry); Ref(Input);
    Mark(Literals); Ref(ModuleData);
    Mark(Input); Name("input");
    Mark(EntryName); Name("func_main_0");
    Mark(FieldName); Name("moduleRecordIdx");
    Mark(ModuleData);
    for (int i = 0; i < 7; ++i) UInt(0);
    Mark(Record); Name("Lisa_branch;");
    UInt(0); Leb(1); Leb(1); Leb(1);
    UInt(2, 1); UInt(0, 1); UInt(0, 1);
    UInt(0, 2); UInt(1, 2); Ref(FieldName); Leb(9);
    UInt(2, 1); Ref(ModuleData); UInt(0, 1);
    Mark(Entry);
    UInt(0, 2); UInt(65535, 2); Ref(EntryName); Leb(9);
    UInt(1, 1); Ref(Body); UInt(0, 1);
    Mark(Body);
    Leb(code.registers); Leb(code.arguments); Leb(code.bytes.size()); Leb(0);
    Put(code.bytes);
    Mark(End);
  }
};
}  // namespace verified_variants
