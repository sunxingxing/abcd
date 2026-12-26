// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "high_product.h"  // Word

#include <optional>
#include <string_view>

namespace quality {
// Classify physical coverage independently of recovered facts. Only the
// simple forward diamond in the source experiment is in scope. A shared
// stack location proves the shape, never equality of the stored pointers.
inline Json InspectAddressJoin(std::string_view code, std::optional<std::size_t> call) {
  auto unknown = [](const char* why) { return Json{{"kind", "unknown"}, {"reason", why}}; };
  if (code.empty() || code.size() % 4) return unknown("invalid_range");
  using Path = std::vector<std::size_t>;
  std::optional<std::size_t> guard;
  auto trace = [&](bool taken, Path& path) {
    bool split = false;
    for (std::size_t pc = 0; pc < code.size();) {
      path.push_back(pc);
      const auto word = Word(code, pc);
      if (pc == call) return (word & 0x7c000000u) == 0x14000000u;
      if (word == 0xd65f03c0u) return !call;
      unsigned distance = 1;
      const bool bit = (word & 0x7e000000u) == 0x36000000u;
      const bool compare = (word & 0x7e000000u) == 0x34000000u;
      if (bit || compare || (word & 0xff000010u) == 0x54000000u) {
        if ((bit || compare) ? (word & 31u) == 31 : (word & 15u) >= 14) return false;
        if (split || (guard && *guard != pc)) return false;
        split = true;
        guard = pc;
        const auto sign = bit ? 0x2000u : 0x40000u;
        const auto target = (word >> 5) & (2 * sign - 1);
        if (!target || target >= sign) return false;
        if (taken) distance = target;
      } else if ((word & 0xfc000000u) == 0x14000000u) {
        distance = word & 0x03ffffffu;
        if (!distance || distance >= 0x02000000u) return false;
      } else if ((word & 0x1c000000u) == 0x14000000u && word != 0xd503201fu) {
        return false;  // Unaccounted transfer, system instruction or exception.
      }
      pc += 4 * distance;
    }
    return false;
  };
  Path left, right;
  if (!trace(false, left)) return unknown("unsupported_control");
  if (!guard) return {{"kind", "branchless"}};
  if (!trace(true, right)) return unknown("unsupported_target");
  std::size_t common = 0;
  while (common < left.size() && common < right.size() &&
         left[left.size() - common - 1] == right[right.size() - common - 1]) ++common;
  if (common < 2) return unknown("no_shared_reload");

  // SP or FP must be unchanged from the split to the common reload. Both
  // arms have to define the whole same slot. Reject other writes, including
  // partial overwrites, instead of inferring aliases from instruction order.
  struct Slot {
    unsigned base;
    int offset;
    bool operator==(const Slot&) const = default;
  };
  auto slot = [](std::uint32_t word, bool load) -> std::optional<Slot> {
    const unsigned base = (word >> 5) & 31u;
    if ((base != 31 && base != 29) || bool(word & (1u << 22)) != load) return {};
    if ((word & 0xff800000u) == 0xf9000000u)
      return Slot{base, int((word >> 10) & 4095u) * 8};
    if ((word & 0xffa00c00u) == 0xf8000000u)
      return Slot{base, int(((word >> 12) & 511u) ^ 256u) - 256};
    return {};
  };
  const auto reload = left[left.size() - common];
  const auto load = Word(code, reload);
  const auto location = slot(load, true);
  if (!location || (load & 31u) == 31) return unknown("unsupported_reload");
  if (location->base == 29) {
    // Do not assume an incoming X29 denotes a local frame. Require an
    // explicit ADD X29,SP,#imm dominating this branch in the prefix.
    bool frame = false;
    for (auto pc : left) {
      if (pc >= *guard) break;
      const auto word = Word(code, pc);
      if ((word & 0xffc003ffu) == 0x910003fdu) frame = true;
      else if ((word & 31u) == 29) frame = false;
    }
    if (!frame) return unknown("unverified_frame");
  }
  auto definition = [&](const Path& path) -> std::optional<std::size_t> {
    std::optional<std::size_t> stored;
    for (auto pc : path) {
      if (pc <= *guard || pc >= reload) continue;
      const auto word = Word(code, pc);
      if ((word & 0xfc000000u) == 0x14000000u || word == 0xd503201fu) continue;
      if (slot(word, false) == location) {
        if (stored || (word & 31u) == 31) return {};
        stored = pc;
        continue;
      }
      const auto dst = word & 31u;
      if (dst == 29 || dst == 31) return {};
      if ((word & 0xbfc00000u) == 0xb9400000u ||  // LDR W/X
          (word & 0xbfe00c00u) == 0xb8400000u ||  // LDUR W/X
          (word & 0xff800000u) == 0x91000000u ||  // ADD immediate
          (word & 0xff000000u) == 0x8b000000u ||  // ADD shifted or extended
          (word & 0xffc00000u) == 0xd3400000u ||  // UBFM, including LSL
          (word & 0x7fe0ffe0u) == 0x2a0003e0u) continue;  // MOV W/X
      return {};
    }
    return stored;
  };
  const auto a = definition(left), b = definition(right);
  if (!a || !b || a == b) return unknown("unverified_arm_stores");
  const auto use = left[left.size() - common + 1];
  const auto consumer = Word(code, use);
  if (call ? (use != *call || (load & 31u) != 0)
           : ((consumer & 0xbfc00000u) != 0xb9400000u ||
              ((consumer >> 5) & 31u) != (load & 31u)))
    return unknown("unverified_reload_use");
  return {{"kind", "cross_block"}, {"guard", *guard}, {"stores", {*a, *b}},
          {"base", location->base}, {"slot_offset", location->offset},
          {"reload", reload}, {"use", use}};
}
}  // namespace quality
