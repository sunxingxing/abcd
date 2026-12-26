// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "coverage_matrix.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <zlib.h>

namespace native_frame {
using std::string;

// A dynamic-profile module with one exported function. Keep the authored
// instruction stream independent of both the runtime oracle and the ABC reader.
struct Handler {
  size_t start, end, handler, handler_end;
};

struct Code {
  string bytes;
  size_t instructions = 0;
  unsigned registers = 1, arguments = 3;
  std::optional<Handler> caught;
};

struct Module {
  string profile;
  Code entry, function;
  bool property = false, arrow = false;
};

class Encoder {
 public:
  explicit Encoder(const isa_oracle::Catalog& catalog) {
    for (const auto& [opcode, spec] : catalog)
      if (!by_name_.emplace(spec.at("name").get<string>(), &spec).second)
        throw std::invalid_argument("duplicate opcode name: " + std::to_string(opcode));
  }

  unsigned Opcode(const string& name) const { return by_name_.at(name)->at("opcode").get<unsigned>(); }

  void Add(Code& code, const string& name, std::initializer_list<unsigned> operands = {}) const {
    const auto& spec = *by_name_.at(name);
    const auto& format = spec.at("format");
    if (operands.size() != format.size()) throw std::invalid_argument("operand count: " + name);
    const auto begin = code.bytes.size();
    const auto opcode = Opcode(name);
    code.bytes.push_back(static_cast<char>(opcode & 255));
    if (!spec.at("prefix").is_null()) code.bytes.push_back(static_cast<char>(opcode >> 8));
    std::uint64_t bits = 0;
    unsigned shift = 0;
    size_t index = 0;
    for (const auto value : operands) {
      const auto width = format.at(index++).at("width").get<unsigned>();
      if (!width || width > 32 || value >= (std::uint64_t{1} << width))
        throw std::invalid_argument("operand width: " + name);
      bits |= std::uint64_t{value} << shift;
      shift += width;
      while (shift >= 8) {
        code.bytes.push_back(static_cast<char>(bits & 255));
        shift -= 8;
        bits >>= 8;
      }
    }
    if (shift) code.bytes.push_back(static_cast<char>(bits));
    if (code.bytes.size() - begin != spec.at("size").get<size_t>())
      throw std::invalid_argument("instruction width: " + name);
    ++code.instructions;
  }

  Module Start(const string& profile, unsigned length) const {
    Module module;
    module.profile = profile;
    Add(module.entry, "DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, length});
    Add(module.entry, "STMODULEVAR_IMM8", {0});
    Add(module.entry, "RETURNUNDEFINED");
    return module;
  }

  Module CatchLocal(const string& profile, bool copied, bool initialized) const {
    auto module = Start(profile, 1);
    module.property = true;
    auto& body = module.function;
    body.registers = 2;
    body.arguments = 4;
    Add(body, "LDA_V8", {5});
    if (initialized) Add(body, "STA_V8", {0});
    const auto start = body.bytes.size();
    Add(body, "LDOBJBYNAME_IMM8_ID16", {0, 2});
    const auto end = body.bytes.size();
    Add(body, "STA_V8", {0});
    Add(body, "RETURN");
    const auto handler = body.bytes.size();
    if (copied) Add(body, "MOV_V8_V8", {1, 0});
    Add(body, "LDA_V8", {static_cast<unsigned>(copied)});
    Add(body, "RETURN");
    body.caught = Handler{start, end, handler, body.bytes.size()};
    return module;
  }

  Module Specimen(const string& kind, const string& profile, size_t count = 1) const {
    const bool receiver = kind.find("THISBY") != string::npos;
    const bool keyed = kind.find("BYVALUE") != string::npos;
    const bool rest = kind == "WIDE_COPYRESTARGS_PREF_IMM16";
    auto module = Start(profile, (receiver && keyed) || rest ? 1 : 0);
    auto& body = module.function;
    auto op = [&](const string& name, std::initializer_list<unsigned> args = {}) { Add(body, name, args); };
    if (receiver) {
      module.property = true;
      body.arguments = keyed ? 4 : 3;
      const bool store = kind.starts_with("ST");
      if (store) op("LDAI_IMM32", {1});
      else if (keyed) op("LDA_V8", {4});
      if (!keyed) op(kind, {0, 2});
      else if (store) op(kind, {0, 4});
      else op(kind, {0});
      if (store) op("LDTHIS");
    } else if (kind == "STOWNBYNAME_IMM16_ID16_V8" || kind == "STOWNBYVALUE_IMM16_V8_V8") {
      module.property = true;
      body.registers = 2;
      op("CREATEEMPTYOBJECT");
      op("STA_V8", {0});
      if (keyed) {
        op("LDA_STR_ID16", {2});
        op("STA_V8", {1});
      }
      op("LDAI_IMM32", {1});
      if (keyed) op(kind, {0, 0, 1});
      else op(kind, {0, 2, 0});
      op("LDA_V8", {0});
    } else if (kind == "WIDE_STOWNBYINDEX_PREF_V8_IMM32") {
      op("CREATEEMPTYARRAY_IMM8", {0});
      op("STA_V8", {0});
      op("LDAI_IMM32", {1});
      op(kind, {0, 0});
      op("LDA_V8", {0});
    } else if (kind == "CREATEITERRESULTOBJ_V8_V8") {
      body.registers = 2;
      op("LDAI_IMM32", {7});
      op("STA_V8", {0});
      op("LDTRUE");
      op("STA_V8", {1});
      op(kind, {0, 1});
    } else if (rest) {
      body.arguments = 5;
      op(kind, {1});
    } else if (kind == "THROW_UNDEFINEDIFHOLE_PREF_V8_V8") {
      module.property = true;
      body.registers = 2;
      op("LDAI_IMM32", {1});
      op("STA_V8", {0});
      op("LDA_STR_ID16", {2});
      op("STA_V8", {1});
      op(kind, {0, 1});
      op("LDA_V8", {0});
    } else {
      for (size_t i = 0; i < count; ++i) op(kind);
    }
    op("RETURN");
    return module;
  }

 private:
  std::map<string, const isa_oracle::Json*> by_name_;
};

// Counting and writing share every layout action. All forward references are
// resolved by entity identity before the second pass writes any bytes.
class Layout {
  enum Entity {
    ClassIndex, Region, Types, Pool, Literals, Property, EntryName, ModuleName, FunctionName,
    ExportName, ModuleData, Record, Entry, Function, EntryCode, FunctionCode, End
  };
  std::array<size_t, End + 1> offsets_{};
  size_t position_ = 0;
  string bytes_;

  void Mark(Entity id) {
    if (bytes_.empty()) offsets_[id] = position_;
    else if (offsets_[id] != position_) throw std::logic_error("ABC layout drift");
  }
  void UInt(size_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
      if (!bytes_.empty()) bytes_.at(position_) = static_cast<char>(value & 255);
      ++position_;
      value >>= 8;
    }
    if (value) throw std::overflow_error("ABC integer width");
  }
  void Ref(Entity id) { UInt(offsets_[id]); }
  void Leb(size_t value) {
    while (value >= 128) {
      UInt((value & 127) | 128, 1);
      value >>= 7;
    }
    UInt(value, 1);
  }
  void Put(const string& data) {
    if (!bytes_.empty()) bytes_.replace(position_, data.size(), data);
    position_ += data.size();
  }
  void Name(const string& value) {
    Leb(2 * value.size() + 1);
    Put(value);
    UInt(0, 1);
  }
  void Method(Entity name, Entity code, unsigned kind) {
    UInt(0, 2);
    UInt(65535, 2);
    Ref(name);
    Leb(9 | (kind << 8));
    UInt(1, 1);
    Ref(code);
    UInt(0, 1);
  }
  void Body(const Code& code) {
    Leb(code.registers);
    Leb(code.arguments);
    Leb(code.bytes.size());
    Leb(code.caught.has_value());
    Put(code.bytes);
    if (code.caught) {
      const auto [start, end, handler, finish] = *code.caught;
      if (start >= end || end > code.bytes.size() || handler >= finish || finish > code.bytes.size())
        throw std::invalid_argument("invalid handler range");
      Leb(start);
      Leb(end - start);
      Leb(1);
      Leb(0);
      Leb(handler);
      Leb(finish - handler);
    }
  }
  void Emit(const Module& module) {
    static const std::map<string, unsigned> versions{
        {"DYNAMIC1202", 12 | (2 << 16)}, {"DYNAMIC1206", 12 | (6 << 16)},
        {"DYNAMIC1301", 13 | (1 << 16)}, {"DYNAMIC2400", 24}};
    position_ = 0;
    Put(string("PANDA\0\0\0", 8));
    UInt(0);
    UInt(versions.at(module.profile));
    Ref(End);
    UInt(0); UInt(0);
    UInt(1); Ref(ClassIndex);
    UInt(0); UInt(0);
    if (module.profile == "DYNAMIC1202" || module.profile == "DYNAMIC1206") {
      UInt(1); Ref(Literals);
    } else {
      UInt(UINT32_MAX); UInt(UINT32_MAX);
    }
    UInt(1); Ref(Region);
    if (position_ != 60) throw std::logic_error("ABC header size");
    Mark(ClassIndex); Ref(Record);
    Mark(Region);
    UInt(60); Ref(End);
    UInt(2); Ref(Types);
    UInt(2 + module.property); Ref(Pool);
    UInt(0); UInt(0); UInt(0); UInt(0);
    Mark(Types); Ref(Record); UInt(6);
    Mark(Pool); Ref(Entry); Ref(Function);
    if (module.property) Ref(Property);
    Mark(Literals); Ref(ModuleData);
    if (module.property) {
      Mark(Property); Name("p");
    }
    Mark(EntryName); Name("func_main_0");
    Mark(ModuleName); Name("moduleRecordIdx");
    Mark(FunctionName); Name("f");
    Mark(ExportName); Name("f");
    Mark(ModuleData);
    UInt(0); UInt(0); UInt(0); UInt(0);
    UInt(1); Ref(ExportName); Ref(ExportName);
    UInt(0); UInt(0);
    Mark(Record); Name("Lisa_branch;");
    UInt(0); Leb(1); Leb(1); Leb(2);
    UInt(2, 1); UInt(0, 1); UInt(0, 1);
    UInt(0, 2); UInt(1, 2); Ref(ModuleName); Leb(9);
    UInt(2, 1); Ref(ModuleData); UInt(0, 1);
    Mark(Entry); Method(EntryName, EntryCode, 0);
    Mark(Function); Method(FunctionName, FunctionCode, module.arrow ? 2 : 1);
    Mark(EntryCode); Body(module.entry);
    Mark(FunctionCode); Body(module.function);
    Mark(End);
  }

 public:
  static string Build(const Module& module, size_t limit = 1024 * 1024) {
    // Match the original builder's 16 entity categories, one export, one
    // function, four labels per catch, and two copies of the output.
    const auto charge = [](const Code& code) {
      return code.instructions + (code.caught ? 5 : 0);
    };
    const size_t scratch = (16 + 1 + charge(module.entry) + charge(module.function) +
                            module.property) * 256 + 2048;
    Layout layout;
    layout.Emit(module);
    if (limit > 128 * 1024 * 1024 || scratch > limit || layout.position_ > (limit - scratch) / 2)
      throw std::length_error("ABC builder byte limit");
    layout.bytes_.resize(layout.position_);
    layout.Emit(module);
    const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(layout.bytes_.data() + 12),
                                   layout.bytes_.size() - 12);
    for (unsigned i = 0; i < 4; ++i)
      layout.bytes_[8 + i] = static_cast<char>((checksum >> (8 * i)) & 255);
    return std::move(layout.bytes_);
  }
};
}  // namespace native_frame
