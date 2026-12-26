// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "native_frame_abc.h"

#include <cstddef>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace module_entry {
using std::string;
using native_frame::Code;
using native_frame::Encoder;
using native_frame::Handler;

// All instructions share the record's regional pool. The entry method is slot
// zero, followed by the nested functions and finally the string references.
enum class FunctionKind : unsigned { kMethod = 0, kBaseConstructor = 1, kArrow = 2 };

struct Body : Code {
  explicit Body(const Encoder& instructions, unsigned locals = 1) : encoder(&instructions) { registers = locals; }
  const Encoder* encoder;
  FunctionKind kind = FunctionKind::kBaseConstructor;

  void Op(const string& name, std::initializer_list<unsigned> operands = {}) {
    encoder->Add(*this, name, operands);
  }
  size_t Branch(const string& name) {
    const auto start = bytes.size();
    Op(name, {0});
    if (bytes.size() != start + 2) throw std::logic_error("expected an 8-bit branch");
    return start;
  }
  void Resume(size_t start) {
    const auto delta = bytes.size() - start;
    if (delta > 127) throw std::overflow_error("forward branch out of range");
    bytes.at(start + 1) = static_cast<char>(delta);
  }
  void FinishCatch(size_t start, bool separate_return) {
    const auto end = bytes.size();
    if (separate_return) Op("RETURNUNDEFINED");
    const auto handler = bytes.size();
    Op("RETURNUNDEFINED");
    caught = Handler{start, end, handler, bytes.size()};
  }
};

struct Module {
  explicit Module(const Encoder& encoder, unsigned locals = 1) : entry(encoder, locals) {}
  Body entry;
  bool modern = false, script = false, shared = false;
  std::vector<string> pool, exports;
  std::vector<std::pair<string, string>> imports;
  std::vector<std::pair<string, Body>> functions;

  Body& Function(const string& name, unsigned locals = 1) {
    functions.emplace_back(name, Body(*entry.encoder, locals));
    return functions.back().second;
  }
};

// native_frame::Layout always emits one exported child. These tests also
// need script records, shared fields, named imports, and zero or two children.
// Reserve each forward reference at its use and resolve it at its definition.
class Layout {
 public:
  static string Build(const Module& module) {
    Layout writer;
    writer.Emit(module);
    const auto sum = adler32_z(1, reinterpret_cast<const Bytef*>(writer.bytes_.data() + 12),
                               writer.bytes_.size() - 12);
    writer.Patch(8, sum);
    return std::move(writer.bytes_);
  }

 private:
  string bytes_;
  void UInt(size_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
      bytes_.push_back(static_cast<char>(value & 255));
      value >>= 8;
    }
    if (value) throw std::overflow_error("ABC field overflow");
  }
  void Leb(size_t value) {
    while (value >= 128) {
      UInt((value & 127) | 128, 1);
      value >>= 7;
    }
    UInt(value, 1);
  }
  size_t Reserve() {
    const auto offset = bytes_.size();
    UInt(0);
    return offset;
  }
  void Patch(size_t offset, size_t value) {
    for (unsigned i = 0; i < 4; ++i) {
      bytes_.at(offset + i) = static_cast<char>(value & 255);
      value >>= 8;
    }
    if (value) throw std::overflow_error("ABC reference overflow");
  }
  size_t Name(const string& name) {
    const auto offset = bytes_.size();
    Leb(name.size() * 2 + 1);
    bytes_ += name;
    UInt(0, 1);
    return offset;
  }
  void Field(size_t name, size_t value) {
    UInt(0, 2); UInt(1, 2); UInt(name); Leb(9);
    UInt(2, 1);
    UInt(value);
    UInt(0, 1);
  }
  void EmitBody(const Code& code) {
    Leb(code.registers); Leb(code.arguments); Leb(code.bytes.size()); Leb(code.caught.has_value());
    bytes_ += code.bytes;
    if (code.caught) {
      const auto [start, end, handler, finish] = *code.caught;
      if (start >= end || end > code.bytes.size() || handler >= finish || finish > code.bytes.size())
        throw std::logic_error("invalid handler range");
      Leb(start); Leb(end - start); Leb(1); Leb(0); Leb(handler); Leb(finish - handler);
    }
  }
  void Emit(const Module& module) {
    const size_t methods = 1 + module.functions.size();
    bytes_.append("PANDA\0\0\0", 8);
    UInt(0); UInt(module.modern ? 24 : (12 | (6 << 16)));
    const auto size = Reserve();
    UInt(0); UInt(0);
    UInt(1); UInt(60);
    UInt(0); UInt(0);
    UInt(module.modern ? UINT32_MAX : 1);
    const auto literals = Reserve();
    UInt(1); UInt(64);
    if (bytes_.size() != 60) throw std::logic_error("invalid header layout");
    const auto record = Reserve();
    UInt(60);
    const auto region_end = Reserve();
    UInt(2);
    const auto types = Reserve();
    UInt(methods + module.pool.size());
    const auto pool = Reserve();
    UInt(0); UInt(0); UInt(0); UInt(0);
    Patch(types, bytes_.size());
    const auto class_type = Reserve();
    UInt(6);
    Patch(pool, bytes_.size());
    std::vector<size_t> method_refs;
    for (size_t i = 0; i < methods; ++i) method_refs.push_back(Reserve());
    std::vector<size_t> strings;
    for (size_t i = 0; i < module.pool.size(); ++i) strings.push_back(Reserve());
    Patch(literals, module.modern ? UINT32_MAX : bytes_.size());
    const auto literal = Reserve();
    for (size_t i = 0; i < strings.size(); ++i) Patch(strings[i], Name(module.pool[i]));

    std::vector<size_t> names{Name("func_main_0")};
    const auto shared = module.shared ? Name("isSharedModule") : 0;
    const auto field = Name(module.script ? "isCommonjs" : "moduleRecordIdx");
    for (const auto& function : module.functions) names.push_back(Name(function.first));
    std::vector<size_t> exports;
    for (const auto& value : module.exports) exports.push_back(Name(value));
    std::vector<std::pair<size_t, size_t>> imports;
    for (const auto& [request, value] : module.imports) {
      const auto path = Name(request);
      imports.emplace_back(path, Name(value));
    }

    const auto data = bytes_.size();
    Patch(literal, data);
    UInt(0);
    UInt(imports.size());
    for (const auto& item : imports) UInt(item.first);
    UInt(imports.size());
    for (size_t i = 0; i < imports.size(); ++i) {
      UInt(imports[i].second); UInt(imports[i].second); UInt(i, 2);
    }
    UInt(0);
    UInt(exports.size());
    for (auto name : exports) { UInt(name); UInt(name); }
    UInt(0); UInt(0);

    Patch(record, bytes_.size());
    Patch(class_type, bytes_.size());
    Name("Lisa_branch;");
    UInt(0); Leb(1); Leb(1 + module.shared); Leb(methods);
    UInt(2, 1); UInt(0, 1); UInt(0, 1);
    Field(field, module.script ? 0 : data);
    if (module.shared) Field(shared, 1);
    std::vector<size_t> bodies;
    for (size_t i = 0; i < methods; ++i) {
      Patch(method_refs[i], bytes_.size());
      const auto kind = i == 0 ? FunctionKind::kMethod : module.functions[i - 1].second.kind;
      UInt(0, 2); UInt(65535, 2); UInt(names[i]); Leb(9 | (static_cast<unsigned>(kind) << 8));
      UInt(1, 1);
      bodies.push_back(Reserve());
      UInt(0, 1);
    }
    Patch(bodies[0], bytes_.size());
    EmitBody(module.entry);
    for (size_t i = 0; i < module.functions.size(); ++i) {
      Patch(bodies[i + 1], bytes_.size());
      EmitBody(module.functions[i].second);
    }
    Patch(size, bytes_.size());
    Patch(region_end, bytes_.size());
  }
};
}  // namespace module_entry
