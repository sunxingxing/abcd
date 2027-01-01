// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>

#include "exception_table.h"

namespace abcd::elf::detail {
// AArch64 frame encoding with code alignment 4 and data alignment -8.
// The accepted initial program defines CFA = SP and no saved columns.
// Unsupported rules (including signed return addresses) invalidate the
// entire frame proof without discarding the independent call-site table.
inline std::vector<artifact::FrameRow> UnwindRows(artifact::Bytes initial,
                                                  artifact::Bytes program,
                                                  std::uint64_t span,
                                                  bool big) {
  if (initial.size() < 3 || initial[0] != 0x0c || initial[1] != 31 ||
      initial[2] != 0 ||
      !std::all_of(initial.begin() + 3, initial.end(),
                   [](auto b) { return b == 0; }))
    return {};
  struct Rules {
    unsigned base = 31;
    std::int64_t displacement = 0;
    std::vector<artifact::FrameSave> saves;
  } rules;
  std::vector<Rules> stack;
  std::vector<artifact::FrameRow> rows;
  constexpr unsigned offset_extended = 0x05, restore_extended = 0x06;
  constexpr unsigned offset_primary = 0x80, restore_primary = 0xc0;
  constexpr unsigned last_vector_column = 95;  // AADWARF64 V0..V31 are columns 64..95.
  std::uint64_t pc = 0;
  auto advance = [&](std::uint64_t next) {
    if (pc < next)
      rows.push_back({pc, next, rules.base, rules.displacement, rules.saves});
    pc = next;
  };
  while (!program.empty()) {
    const unsigned code = program.front();
    program = program.subspan(1);
    if (!code) continue;
    if ((code >> 6) == 1 || (code >= 2 && code <= 4)) {
      std::uint64_t delta = code & 63;
      if (code < 64) {
        const unsigned width = 1u << (code - 2);
        if (width > program.size()) return {};
        delta = 0;
        for (unsigned i = 0; i < width; ++i)
          delta = (delta << 8) | program[big ? i : width - 1 - i];
        program = program.subspan(width);
      }
      if (delta > (span - pc) / 4) return {};
      advance(pc + 4 * delta);
    } else if (code >= offset_primary || code == offset_extended || code == restore_extended) {
      // Extended rules differ only in how the register operand is encoded.
      // Keep target column numbers intact, including the vector bank.
      unsigned column = code & 63;
      if (code < offset_primary) {
        const auto reg = TakeUnsigned(program);
        if (!reg || *reg > last_vector_column) return {};
        column = static_cast<unsigned>(*reg);
      }
      auto& saves = rules.saves;
      auto it = std::find_if(saves.begin(), saves.end(),
                             [&](auto save) { return save.column == column; });
      if (code >= restore_primary || code == restore_extended) {
        if (it != saves.end()) saves.erase(it);
      } else {
        const auto slot = TakeUnsigned(program);
        if (!slot || *slot > INT64_MAX / 8) return {};
        const auto offset = -8 * static_cast<std::int64_t>(*slot);
        if (it != saves.end())
          it->offset = offset;
        else
          saves.push_back({column, offset});
      }
    } else if (code == 10) {
      stack.push_back(rules);
    } else if (code == 11) {
      if (stack.empty()) return {};
      rules = std::move(stack.back());
      stack.pop_back();
    } else if (code >= 12 && code <= 14) {
      if (code != 14) {
        const auto base = TakeUnsigned(program);
        if (!base || *base > 31) return {};
        rules.base = static_cast<unsigned>(*base);
      }
      if (code != 13) {
        const auto displacement = TakeUnsigned(program);
        if (!displacement || *displacement > INT64_MAX) return {};
        rules.displacement = static_cast<std::int64_t>(*displacement);
      }
    } else
      return {};
  }
  if (!stack.empty()) return {};
  advance(span);
  return rows;
}
}  // namespace abcd::elf::detail
