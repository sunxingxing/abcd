// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "field_mutations.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

namespace quality::member_uses {
using abcd::artifact::AddressMembers;
using abcd::artifact::MemberUses;

struct FrameConflict {
  const char* reason;
  std::size_t offset, save, write, reload;
  std::uint32_t saved_registers;
  std::map<unsigned, int> slots;
};

// Independently locate the live saved pair in the linked straight-line
// probes. Only ordinary BL, an external byte store or a writing callee,
// and a matching SP-relative reload can justify a refusal here.
inline std::optional<FrameConflict> InspectFrame(std::string_view code, std::size_t call,
                                                  bool writing_callee, unsigned displacement) {
  if (call >= code.size() || code.size() % 4 || call % 4 ||
      (Word(code, call) >> 26) != 0x25) return {};
  std::map<int, unsigned> saves;
  std::map<unsigned, int> slots;
  // Offset from the pointer in X0 at entry. Never treat a non-SP base
  // as external solely because its physical register is different.
  std::array<std::optional<std::uint64_t>, 32> bases{};
  bases[0] = 0;
  std::map<int, std::uint64_t> spills;
  std::optional<std::size_t> store, link_save, first_reload;
  std::uint32_t saved_registers = 0;
  int sp = 0;
  for (std::size_t pc = 0; pc < code.size(); pc += 4) {
    const auto word = Word(code, pc);
    const auto kind = word & 0xffc00000u;
    const auto dst = word & 31, base = (word >> 5) & 31;
    const auto immediate = (word >> 10) & 4095;
    if (pc == call) {
      if (!link_save || first_reload) return {};
      if (writing_callee) {
        if (bases[0] != displacement) return {};
        store = pc;
      }
      std::fill_n(bases.begin(), 19, std::nullopt);
      bases[30].reset();
    } else if ((word & 0xffc003ffu) == 0xd10003ffu && saves.empty()) {
      sp -= int(immediate);
    } else if (kind == 0x91000000u) {
      if (dst == 31) {
        if (base != 31 || !saves.empty() || !first_reload) return {};
        sp += int(immediate);
      } else {
        bases[dst] = bases[base];
        if (bases[dst]) *bases[dst] += immediate;
      }
    } else if ((word & 0xffe0ffe0u) == 0xaa0003e0u) {
      if (dst != 31) bases[dst] = bases[(word >> 16) & 31];
    } else if ((word & 0xffe0ffe0u) == 0x2a0003e0u || (word & 0xffe0fc00u) == 0x4a000000u ||
               kind == 0x39400000u) {
      bases[dst].reset();
    } else if (base == 31 && (kind == 0xf9000000u || kind == 0xf9400000u ||
                              kind == 0xb9000000u || kind == 0xb9400000u)) {
      const int bytes = word >> 30 == 3 ? 8 : 4;
      const int slot = sp + bytes * int(immediate);
      if (word & (1u << 22)) {
        bases[dst].reset();
        if (dst != 31 && bytes == 8 && spills.contains(slot)) bases[dst] = spills.at(slot);
      } else {
        for (const auto& [start, pair] : saves)
          if (slot < start + 16 && slot + bytes > start) return {};
        spills.erase(slot & ~7);
        if (bytes == 8 && bases[dst]) spills[slot] = *bases[dst];
      }
    } else if ((kind == 0xa9000000u || kind == 0xa9800000u ||
                kind == 0xa9400000u || kind == 0xa8c00000u) && ((word >> 5) & 31) == 31) {
      const auto delta = 8 * (int(((word >> 15) & 127) ^ 64) - 64);
      const int slot = sp + (kind == 0xa8c00000u ? 0 : delta);
      const auto registers = word & 0x7c1fu;
      if (kind == 0xa9000000u || kind == 0xa9800000u) {
        if (pc >= call || store || !saves.emplace(slot, registers).second) return {};
        // All accepted saves precede the writer and survive to the reload.
        // Padding, zero registers and volatile temporaries are not ABI checks.
        for (unsigned lane = 0; lane < 2; ++lane) {
          const unsigned reg = lane ? (word >> 10) & 31u : dst;
          if (reg < 19 || reg > 30) continue;
          if (!slots.emplace(reg, slot + 8 * int(lane)).second) return {};
          saved_registers |= std::uint32_t{1} << reg;
        }
        spills.erase(slot);
        spills.erase(slot + 8);
        if ((word & 31) == 30 || ((word >> 10) & 31) == 30) link_save = pc;
      } else {
        const auto saved = saves.find(slot);
        if (pc <= call || !store || saved == saves.end() || saved->second != registers ||
            (word & 31) < 19 || (word & 31) >= 30) return {};
        if (!first_reload) first_reload = pc;
        saves.erase(saved);
      }
      if (kind == 0xa9800000u || kind == 0xa8c00000u) sp += delta;
    } else if (kind == 0x39000000u) {
      if (!link_save || store || writing_callee || !bases[base] ||
          *bases[base] + immediate != displacement) return {};
      store = pc;
      spills.clear();
    } else if (word != 0xd65f03c0u || pc + 4 != code.size()) {
      return {};
    }
  }
  if (!link_save || !store || !first_reload || !saves.empty() || sp != 0) return {};
  return FrameConflict{writing_callee ? "unproven_callee" :
                       *store < call ? "link_register_modified" : "preserved_register_modified",
                       *store <= call ? call : *first_reload, *link_save, *store, *first_reload,
                       saved_registers, std::move(slots)};
}

// Expectations for local observations come from the source access list.
// An update additionally requires an explicit dependent operation. A read
// followed by an independent replacement has the same access directions.
inline AddressMembers Local(const Example& example) {
  std::map<std::pair<std::int64_t, unsigned>, abcd::artifact::AddressMember> fields;
  for (const auto& access : example.accesses) {
    auto& field = fields[{access.displacement, access.bits}];
    field.displacement = access.displacement;
    field.bits = access.bits;
    if (access.write) {
      field.write = true;
      field.uses.update = field.read && mutations::Updates(example.mutation);
    } else {
      field.read = true;
      if (access.signed_result == 32) field.uses.sign_to_32 = true;
      else if (access.signed_result == 64) field.uses.sign_to_64 = true;
      else if (access.bits < 32) field.uses.zero_to_32 = true;
    }
  }
  AddressMembers members;
  for (const auto& [range, member] : fields) members.push_back(member);
  return members;
}

inline AddressMembers Expected(const Example& example) {
  if (example.Combined()) return example.combined_members;
  if (example.read_argument) return example.read_argument->members;
  if (example.read_pair) {
    const auto& pair = *example.read_pair;
    return pair.IndependentElements() ? pair.element_members : pair.members;
  }
  return Local(example);
}

inline constexpr std::array names{"sign_to_32", "sign_to_64", "zero_to_32", "zero_to_64", "update", "address"};

inline std::array<bool, names.size()> Flags(MemberUses uses) {
  return {uses.sign_to_32, uses.sign_to_64, uses.zero_to_32, uses.zero_to_64, uses.update, uses.address};
}

inline Json Describe(MemberUses uses) {
  Json result = Json::object();
  const auto flags = Flags(uses);
  for (std::size_t i = 0; i < flags.size(); ++i)
    if (flags[i]) result[names[i]] = true;
  return result;
}

// Check both recall and over-publication by member and interpretation.
// A correct bit at a different anchor, index or width earns no credit.
inline void Score(Json& row, const Example& example, const abcd::artifact::Source* source) {
  const auto expected = Expected(example);
  const bool elements = example.read_pair && example.read_pair->IndependentElements();
  const bool forwarded = example.read_argument || example.read_pair;
  const auto* call = example.read_argument ? &*example.read_argument : nullptr;
  const auto anchor = call && !example.Combined() ? call->displacement : 0;
  const auto index = call ? call->Index() : abcd::artifact::AddressIndex{};
  const AddressMembers* actual = nullptr;
  std::size_t published = 0, layouts = 0;
  auto count = [&](const auto& members) {
    if (members)
      for (const auto& member : *members) published += std::ranges::count(Flags(member.uses), true);
  };
  if (source) {
    layouts = source->parameter_layouts.size() + source->element_layouts.size();
    for (const auto& layout : source->parameter_layouts) {
      count(layout.members);
      if (!elements && layouts == 1 && !layout.base && layout.displacement == anchor &&
          layout.index == index && layout.through_call == forwarded && layout.combined == example.Combined())
        actual = layout.members.get();
    }
    for (const auto& layout : source->element_layouts) {
      count(layout.members);
      count(layout.prefix);
      if (elements && layouts == 1 && !layout.base && !layout.displacement &&
          (!layout.prefix || layout.prefix->empty()) &&
          layout.stride == example.read_pair->calls.front().stride)
        actual = layout.members.get();
    }
  }
  std::array<unsigned, names.size()> requested{}, hits{};
  std::size_t total = 0, matched = 0;
  for (const auto& member : expected) {
    const auto wanted = Flags(member.uses);
    std::array<bool, names.size()> seen{};
    if (actual) {
      const auto found = std::ranges::find_if(*actual, [&](const auto& other) {
        return other.displacement == member.displacement && other.bits == member.bits &&
               other.read == member.read && other.write == member.write;
      });
      if (found != actual->end()) seen = Flags(found->uses);
    }
    for (std::size_t i = 0; i < wanted.size(); ++i) {
      requested[i] += wanted[i];
      total += wanted[i];
      hits[i] += wanted[i] && seen[i];
      matched += wanted[i] && seen[i];
    }
  }
  auto ratio = [&](const string& key, std::size_t correct, std::size_t denominator) {
    row["metrics"][key] = {{"matched", correct}, {"total", denominator}};
  };
  for (std::size_t i = 0; i < names.size(); ++i)
    ratio("member_" + string(names[i]), hits[i], requested[i]);
  ratio("member_uses", matched, total);
  ratio("published_member_uses", matched, published);
  const bool exact = actual && *actual == expected;
  ratio("member_layouts", exact, 1);
  ratio("published_member_layouts", exact, layouts);
  const bool independent = std::ranges::any_of(expected, [](const auto& member) {
    return member.read && member.write && !member.uses.update;
  });
  ratio("independent_read_write", independent && exact, independent);
}
}  // namespace quality::member_uses
