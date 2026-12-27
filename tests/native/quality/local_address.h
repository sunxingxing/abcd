// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "argument_layouts.h"
#include "high_product.h"  // Word

#include <algorithm>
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
  return Reload{call - 4, call, target, offset, sp + int(offset)};
}

struct Rendering {
  bool declared = false, consumed = false;
};

// A linked reader after a proven frame join or an intervening external
// store. A prototype, register mirror or adapter cannot supply the operand.
inline Rendering InspectText(string_view text, const Reload& reload, std::optional<unsigned> store_bits) {
  const auto name = "loaded_address" + to_string(reload.definition / 4 + 1);
  const auto slot = "stack_" + to_string(-reload.entry_offset) + "_address";
  const auto raw = reload.offset ? "s.sp+" + to_string(reload.offset) + "ull" : string("s.sp");
  const auto declare = "constu64" + name + "=s.load_le<64>(";
  const auto reader = "read_" + to_string(reload.target) + "(s,";
  const auto effect = "effect_" + to_string(reload.target) + "(s,";
  const auto operand = name + ");";
  const auto write = "s.store_le<" + to_string(store_bits.value_or(0)) + ">(";
  bool named_slot = false, written = false;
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
    if (store_bits && statement.starts_with(write) && statement.ends_with(",false,true);")) {
      if (written || result.declared) return {};
      written = true;
    }
    if (statement.starts_with("constu64loaded_address")) {
      if ((store_bits && !written) || result.declared ||
          (statement != declare + raw + ",true,false);" &&
           !(named_slot && statement == declare + slot + ",true,false);"))) return {};
      result.declared = true;
    } else if (written && !result.consumed && statement.find("s.load_le<64>(") != string::npos) {
      return {};
    }
    if (statement.find(reader) != string::npos || statement.find(effect) != string::npos) {
      if (!result.declared || result.consumed ||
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
                        const argument_layouts::Shape& child, std::optional<unsigned> store_bits) {
  Evidence result;
  result.rendering = InspectText(source.text, reload, store_bits);
  if (source.local_address_uses.size() != 1) return result;
  if (std::ranges::any_of(source.address_arguments, [&](const auto& argument) {
        return argument.offset == reload.call && argument.argument == slot;
      })) return result;
  const auto& use = source.local_address_uses.front();
  result.site = use.definition == reload.definition && use.offset == reload.call && use.target == reload.target;
  const auto* layout = std::get_if<ParameterLayout>(&use.layout);
  if (!result.site || !layout || child.Elements() || layout->base != slot ||
      layout->displacement != child.anchor || layout->index != child.index ||
      layout->through_call || layout->combined || !layout->members) return result;
  result.shape = std::ranges::equal(*layout->members, child.members, [](const auto& a, const auto& b) {
    return a.displacement == b.displacement && a.bits == b.bits && a.read == b.read && a.write == b.write;
  });
  result.uses = *layout->members == child.members;
  return result;
}
}  // namespace quality::local_address
