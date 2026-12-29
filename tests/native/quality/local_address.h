// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "argument_layouts.h"
#include "high_product.h"  // Word

#include <algorithm>
#include <limits>
#include <optional>
#include <string_view>
#include <variant>

namespace quality::local_address {
using abcd::artifact::ParameterLayout;
using abcd::artifact::Source;
using std::string_view;
using std::to_string;

// InspectFrame already verified the straight-line frame, the external
// store and the BL. Locate the actual argument reload independently of
// frame_slots. Nothing here equates the slot's contents with an entry value.
struct Reload {
  std::size_t definition, call, target;
  unsigned offset;
  std::int64_t entry_offset;
  std::optional<std::size_t> prior_store{};
};

inline std::optional<Reload> Inspect(string_view code, std::size_t store, std::size_t call,
                                     std::size_t target, unsigned slot) {
  if (call < 4 || call % 4 || call > code.size() || code.size() - call < 4 ||
      store >= call - 4 || slot >= 8 || (Word(code, call) >> 26) != 0x25) return {};
  const auto load = Word(code, call - 4);
  if ((load & 0xffc003ffu) != (0xf94003e0u | slot)) return {};
  std::int64_t sp = 0;
  for (std::size_t pc = 0; pc < call - 4; pc += 4) {
    const auto word = Word(code, pc);
    if ((word & 0xffc003ffu) == 0xd10003ffu) sp -= int((word >> 10) & 4095);
    if ((word & 0xffc003e0u) == 0xa98003e0u)
      sp += 8 * (int(((word >> 15) & 127) ^ 64) - 64);
  }
  const auto offset = 8u * ((load >> 10) & 4095);
  return Reload{call - 4, call, target, offset, sp + int(offset), store};
}

struct Rendering {
  bool declared = false, consumed = false;
};

// A linked reader after a proven frame join or an intervening external
// store. A prototype, register mirror or adapter cannot supply the operand.
inline Rendering InspectText(string_view text, const Reload& reload, std::optional<unsigned> store_bits,
                             bool record = false, const Access* scalar = nullptr,
                             string_view field_type = {}) {
  const auto id = to_string(reload.definition / 4 + 1);
  auto name = "loaded_address" + id;
  const auto type = "CallRecord" + id;
  const auto view = "pointee" + id;
  const auto cell = "stack_" + to_string(-reload.entry_offset);
  const auto slot = cell + "_address";
  bool frame_cell = false;
  const auto raw = reload.offset ? "s.sp+" + to_string(reload.offset) + "ull" : string("s.sp");
  const auto declare = "constu64" + name + "=s.load_le<64>(";
  const auto reader = "read_" + to_string(reload.target) + "(s,";
  const auto effect = "effect_" + to_string(reload.target) + "(s,";
  const bool projected = record || !field_type.empty();
  const auto store_id = to_string(reload.prior_store.value_or(0) / 4 + 1);
  const auto marker = "/*store" + store_id + "*/";
  bool linked = false;
  const auto write = "s.store_le<" + to_string(store_bits.value_or(0)) + ">(";
  bool named_slot = false, written = false, typed = false, constructed = false;
  bool selected = false;
  string declaration, field_store;
  if (scalar) {
    if (!scalar->write || scalar->stride || scalar->bits != store_bits || scalar->displacement < 0) return {};
    const auto base = to_string(scalar->base);
    declaration = "constabcd::native::GuestField<" + to_string(scalar->bits) + ">field" + base +
                  "{address" + base + (scalar->displacement ? "+" + to_string(scalar->displacement) + "ull" : "") + "};";
    field_store = "field" + base + ".store_le(s,";
  }
  Rendering result;
  while (!text.empty()) {
    const auto end = text.find('\n');
    auto line = text.substr(0, end);
    text.remove_prefix(end == text.npos ? text.size() : end + 1);
    if (const auto comment = line.find("//"); comment != line.npos) line = line.substr(0, comment);
    string statement;
    for (char c : line)
      if (c != ' ' && c != '\t' && c != '\r') statement += c;
    if (statement == "constauto" + slot + "=s.sp-" + to_string(-reload.entry_offset) + "ull;")
      named_slot = true;
    if (statement == "constabcd::native::GuestFrameSlot<64>" + cell +
                     "{s.sp-" + to_string(-reload.entry_offset) + "ull};")
      frame_cell = true;
    if (scalar && statement == declaration) {
      if (selected || written || result.declared) return {};
      selected = true;
    }
    // Match the actual instruction offset independently of the renderer.
    const bool annotated = statement.ends_with(marker);
    if (annotated) statement.resize(statement.size() - marker.size());
    const bool raw_store = store_bits && statement.starts_with(write) && statement.ends_with(",false,true);");
    const bool via_field = scalar && statement.starts_with(field_store) && statement.ends_with(");");
    if (annotated) {
      if (!reload.prior_store || !frame_cell || (!raw_store && !via_field)) return {};
      linked = true;
      name = cell + "_after_store" + store_id + "_read" + id;
    }
    if (raw_store || via_field) {
      if (written || result.declared || (scalar && (!selected || raw_store))) return {};
      written = true;
    }
    if (statement.starts_with("structCallRecord")) {
      if (!record || typed || statement != "struct" + type + "{") return {};
      typed = true;
    }
    if (statement.starts_with("constCallRecord")) {
      if (!typed || !result.declared || constructed || result.consumed ||
          statement != "const" + type + view + "{" + name + "};") return {};
      constructed = true;
    }
    if (statement.starts_with("constabcd::native::PointeeField")) {
      if (field_type.empty() || constructed || !result.declared || result.consumed ||
          statement != "constabcd::native::" + string(field_type) + view + "{" + name + "};") return {};
      constructed = true;
    }
    if (statement.starts_with("constu64loaded_address") ||
        (linked && statement.starts_with("constu64" + name + "="))) {
      const bool direct = !linked && (statement == declare + raw + ",true,false);" ||
                                      (named_slot && statement == declare + slot + ",true,false);"));
      const bool through_cell = frame_cell && statement == "constu64" + name + "=" + cell + ".load_le(s);";
      if ((store_bits && !written) || result.declared || (!direct && !through_cell)) return {};
      result.declared = true;
    } else if ((written || result.declared) && !result.consumed &&
               (statement.find("s.load_le<64>(") != string::npos ||
                (statement.find("stack_") != string::npos && statement.find(".load_le(s)") != string::npos))) {
      return {};
    }
    if (statement.find(reader) != string::npos || statement.find(effect) != string::npos) {
      const auto operand = (projected ? view + ".address" : name) + ");";
      if (!result.declared || result.consumed || projected != constructed ||
          !(statement.ends_with("=" + reader + operand) || statement.ends_with("=" + effect + operand) ||
            statement == effect + operand)) return {};
      result.consumed = true;
    }
  }
  return result;
}

struct Evidence {
  bool site = false, shape = false, uses = false;
  Rendering rendering{};
};

inline Evidence Compare(const Source& source, const Reload& reload, unsigned slot,
                        const argument_layouts::Shape& child, std::optional<unsigned> store_bits,
                        const Access* scalar = nullptr) {
  Evidence result;
  const bool record_expected = child.members.size() > 1;
  if (scalar && (scalar->base >= 32 || source.scalar_fields != (1u << scalar->base))) return {};
  string field_type;
  if (child.members.size() == 1 && !child.index.width) {
    const auto& member = child.members.front();
    if (member.displacement < 0 || child.anchor > std::numeric_limits<std::int64_t>::max() -
        member.displacement || child.anchor + member.displacement < 0) return {};
    field_type = "PointeeField<" + to_string(child.anchor + member.displacement) + "," +
                 to_string(member.bits) + ">";
  }
  result.rendering = InspectText(source.text, reload, store_bits, record_expected, scalar, field_type);
  const bool consumed = result.rendering.consumed;
  if (record_expected || !source.call_pointee_layouts.empty()) result.rendering.consumed = false;
  if (source.local_address_uses.size() != 1) return result;
  if (std::ranges::any_of(source.address_arguments, [&](const auto& argument) {
        return argument.offset == reload.call && argument.argument == slot;
      })) return result;
  const auto& use = source.local_address_uses.front();
  result.site = use.definition == reload.definition && use.offset == reload.call && use.target == reload.target &&
                !use.index_offset && use.index == abcd::artifact::AddressIndex{};
  const auto* layout = std::get_if<ParameterLayout>(&use.layout);
  if (!result.site || !layout || child.Elements() || layout->base != slot ||
      layout->displacement != child.anchor || layout->index != child.index ||
      layout->through_call || layout->combined || !layout->members) return result;
  result.shape = std::ranges::equal(*layout->members, child.members, [](const auto& a, const auto& b) {
    return a.displacement == b.displacement && a.bits == b.bits && a.read == b.read && a.write == b.write;
  });
  result.uses = *layout->members == child.members;
  // These probes have exactly one argument and no local pointee fields.
  // Bind the view to that actual reload, never to its reaching stack store.
  if (record_expected) {
    if (!result.uses || child.index.width ||
        source.call_pointee_layouts.size() != 1) return result;
    const auto& record = source.call_pointee_layouts.front();
    if (record.store || record.definitions.size() != 1 || record.definitions.front() != reload.definition ||
        record.arguments.size() != 1 || record.arguments.front() != 0 || !record.members) return result;
    result.rendering.consumed = consumed && std::ranges::equal(
        *record.members, child.members, [&](const auto& actual, auto expected) {
          if (expected.displacement < 0 ||
              child.anchor > std::numeric_limits<std::int64_t>::max() - expected.displacement) return false;
          expected.displacement += child.anchor;
          return expected.displacement >= 0 && actual == expected;
        });
  }
  return result;
}
}  // namespace quality::local_address
