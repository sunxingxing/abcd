// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "high_product.h"  // Word reads a little-endian instruction.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace quality::pointee_evidence {
namespace artifact = abcd::artifact;

// This oracle reads the linked bytes directly. It knows no decoder, SSA,
// binding names, sample IDs or optimization levels.
struct StackOrigin {
  std::size_t store;
  std::int64_t displacement;
};

struct Observation {
  std::vector<std::size_t> entry_reads;
  std::map<std::size_t, StackOrigin> origins;  // Reload PC -> intact stack write.
  std::vector<artifact::LocalDereference> sites;
  Json computed = Json::array();
  Json reloads = Json::array();
  const char* failure = nullptr;
  std::size_t stopped = 0;
};

struct Transfer {
  unsigned bits, result;
  bool read, sign;
  std::int64_t displacement = 0;
  artifact::AddressIndex index{};
};

inline std::optional<Transfer> DecodeTransfer(std::uint32_t word) {
  const unsigned size = word >> 30, op = (word >> 22) & 3;
  if (op >= 2 && (size == 3 || (size == 2 && op == 3))) return {};  // Reserved or prefetch.
  Transfer access{8u << size, size == 3 || op == 2 ? 64u : 32u, op != 0, op >= 2};
  if ((word & 0x3f000000) == 0x39000000) {
    access.displacement = ((word >> 10) & 4095) << size;
  } else if ((word & 0x3f200c00) == 0x38000000) {
    access.displacement = int(((word >> 12) & 511) ^ 256) - 256;  // LDUR/STUR
  } else if ((word & 0x3f200c00) == 0x38200800) {
    const unsigned option = (word >> 13) & 7, index = (word >> 16) & 31;
    if (!(option & 2)) return {};
    if (index != 31) {
      access.index.input = static_cast<std::uint8_t>(index);
      access.index.width = (option & 1) ? 64 : 32;
      access.index.sign = (option & 4) != 0;
      access.index.coefficient = (word & 4096) ? 1u << size : 1u;
    }
  } else {
    return {};
  }
  return access;
}

inline artifact::AddressMember Member(const Transfer& access) {
  artifact::AddressMember member{access.displacement, access.bits, access.read, !access.read};
  if (access.read && access.bits < access.result) {
    member.uses.sign_to_32 = access.sign && access.result == 32;
    member.uses.sign_to_64 = access.sign && access.result == 64;
    member.uses.zero_to_32 = !access.sign && access.result == 32;
    member.uses.zero_to_64 = !access.sign && access.result == 64;
  }
  return member;
}

// Rn must already hold a loaded pointer. Capture Rm as it was used by
// this instruction, even when Rd overwrites one of the operands.
inline std::optional<artifact::AddressIndex> AddressCalculation(std::uint32_t word) {
  const auto input = static_cast<std::uint8_t>((word >> 16) & 31);
  if (input == 31 || (word & 31) == 31) return {};
  artifact::AddressIndex index{input, 64, false, 0};
  unsigned shift;
  switch (word & 0xbfe00000u) {  // X form, no flags, ADD or SUB
    case 0x8b000000:  // LSL
      shift = (word >> 10) & 63;
      break;
    case 0x8b200000: {  // UXTW, UXTX, SXTW or SXTX
      const auto option = (word >> 13) & 7;
      shift = (word >> 10) & 7;
      if (!(option & 2) || shift > 4) return {};
      index.width = option & 1 ? 64 : 32;
      index.sign = (option & 4) != 0;
      break;
    }
    default:
      return {};
  }
  const auto scale = std::uint64_t{1} << shift;
  index.coefficient = (word & (1u << 30)) ? 0 - scale : scale;
  return index;
}

// Recognize only integer instructions that define Rd without a memory
// or control effect. Their results cannot carry a proven load identity.
inline bool Arithmetic(std::uint32_t word) {
  const auto kind = word & 0x7f000000;
  const bool wide = word >> 31;
  if ((word & 0x1f200000) == 0x0b000000)  // ADD/SUB shifted
    return ((word >> 22) & 3) != 3 && (wide || !(word & 0x8000));
  if ((word & 0x1fe00000) == 0x0b200000)  // ADD/SUB extended
    return ((word >> 10) & 7) <= 4 && ((word & 31) != 31 || (word & (1u << 29)));
  if ((word & 0x1f000000) == 0x0a000000)  // Logical shifted register
    return wide || !(word & 0x8000);
  if ((word & 0x1f800000) == 0x12800000)  // MOVN/MOVZ/MOVK
    return ((word >> 29) & 3) != 1 && (wide || !(word & (1u << 22)));
  if ((kind == 0x13000000 || kind == 0x53000000) && !(word & (1u << 23)))
    return wide == bool(word & (1u << 22)) && (wide || !(word & 0x208000));  // SBFM/UBFM
  return false;
}

inline Observation Inspect(std::string_view code) {
  enum class Kind { kUnknown, kEntry, kLoad, kIndexed, kComputed };
  struct Value {
    Kind kind = Kind::kUnknown;
    std::size_t site = 0;
    artifact::AddressIndex index{};
    std::optional<std::size_t> index_offset{};
  };
  std::array<Value, 32> registers{};
  for (unsigned i = 0; i < 8; ++i) registers[i] = {Kind::kEntry, i};
  // Only intact full-width entry spills carry identity through memory.
  // Reloading a computed element address starts a fresh physical root.
  struct Spill {
    std::size_t store;
    std::optional<std::size_t> entry;
  };
  std::map<std::int64_t, Spill> spills;
  std::int64_t sp = 0;
  Observation result;
  auto fail = [&](std::size_t pc, const char* reason) {
    result.stopped = pc;
    result.failure = reason;
    return result;
  };
  if (code.size() % 4) return fail(code.size() & ~std::size_t{3}, "partial_instruction");
  for (std::size_t pc = 0; pc < code.size(); pc += 4) {
    const auto word = Word(code, pc);
    const unsigned dst = word & 31, base = (word >> 5) & 31;
    auto write = [&](Value value) {
      if (dst != 31) registers[dst] = value;
    };
    if (word == 0xd65f03c0) {
      if (pc + 4 != code.size()) return fail(pc, "nonterminal_return");
      if (sp) return fail(pc, "unbalanced_stack");
      return result;
    }
    if (word == 0xd503201f) continue;
    if ((word & 0xffe0ffe0) == 0xaa0003e0) {
      write(registers[(word >> 16) & 31]);  // MOV Xd,Xm
      continue;
    }
    if ((word & 0x1f800000) == 0x11000000) {
      const auto amount = std::int64_t((word >> 10) & 4095) << ((word & (1u << 22)) ? 12 : 0);
      if (dst == 31 && !(word & (1u << 29))) {
        if (base != 31 || !(word >> 31)) return fail(pc, "unsupported_stack_base");
        sp += (word & (1u << 30)) ? -amount : amount;
        if (sp > 0 || sp % 16) return fail(pc, "invalid_stack_adjustment");
        spills.clear();
      } else {
        write({Kind::kComputed, pc});
      }
      continue;
    }
    if (registers[base].kind == Kind::kLoad) {
      if (const auto index = AddressCalculation(word)) {
        write({Kind::kIndexed, registers[base].site, *index, pc});
        continue;
      }
    }
    if (Arithmetic(word)) {
      // A valid full-width ADD/SUB of the zero register preserves Rn.
      // Check this after excluding encodings with a stack destination.
      if ((word & 0xbf000000u) == 0x8b000000u && ((word >> 16) & 31) == 31 && base != 31)
        write(registers[base]);
      else
        write({Kind::kComputed, pc});
      continue;
    }
    const auto access = DecodeTransfer(word);
    if (!access) return fail(pc, "unsupported_instruction");
    const auto& a = *access;
    const bool full = a.bits == 64;
    Value next = full ? Value{Kind::kLoad, pc} : Value{};
    if (base == 31) {
      const auto start = sp + a.displacement, end = start + a.bits / 8;
      if (a.index.width || start < sp || end > 0) return fail(pc, "unsupported_stack_range");
      if (!a.read) {
        spills.erase(spills.lower_bound(start - 7), spills.lower_bound(end));
        const auto value = registers[dst];
        // A real full-width store identifies an effect even when the
        // register's value is not available to the independent observer.
        if (full && dst != 31) {
          Spill spill{pc, std::nullopt};
          if (value.kind == Kind::kEntry) spill.entry = value.site;
          spills[start] = spill;
        }
      } else if (full) {
        Json reload{{"definition", pc}, {"entry_sp_offset", start}};
        if (const auto saved = spills.find(start); saved != spills.end()) {
          const auto& spill = saved->second;
          reload["store"] = spill.store;
          if (spill.entry)
            next = {Kind::kEntry, *spill.entry};
          else
            result.origins.emplace(pc, StackOrigin{spill.store, start});
        }
        reload["entry_proven"] = next.kind == Kind::kEntry;
        result.reloads.push_back(reload);
      }
    } else {
      // Snapshot Rn before replacing Rt, including LDR Xn,[Xn].
      const auto origin = registers[base];
      if (origin.kind == Kind::kUnknown) return fail(pc, "unproven_base");
      const bool indexed = origin.kind == Kind::kIndexed;
      if (indexed && a.index.width)
        return fail(pc, "second_address_index");
      if (origin.kind == Kind::kEntry && !origin.site && a.read)
        result.entry_reads.push_back(pc);
      if (origin.kind == Kind::kComputed) {
        result.computed.push_back({{"offset", pc}, {"definition", origin.site},
                                   {"word", Word(code, origin.site)}, {"base", base},
                                   {"access_word", word}});
      } else if (origin.kind == Kind::kLoad || indexed) {
        result.sites.push_back({origin.site, pc, Member(a), indexed ? origin.index : a.index,
                                origin.index_offset});
        const auto prior = std::ranges::lower_bound(result.sites, origin.site, {},
                                                     &artifact::LocalDereference::offset);
        if (prior != result.sites.end() && prior->offset == origin.site)
          prior->member.uses.address = true;
      }
      if (!a.read) spills.clear();  // No external pointer is assumed disjoint from SP.
    }
    if (a.read) write(next);
  }
  return fail(code.size(), code.empty() ? "missing_code" : "missing_return");
}
}  // namespace quality::pointee_evidence
