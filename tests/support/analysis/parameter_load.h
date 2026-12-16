// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TEST_SUPPORT_PARAMETER_LOAD_H_
#define ABCD_TEST_SUPPORT_PARAMETER_LOAD_H_

#include <algorithm>
#include <iterator>
#include "ssa_fixture.h"

namespace abcd::test {
// Repeat an idempotent load on its fallthrough path. Optimized functions
// can start with a jump around an out-of-line handler.
inline void DuplicateParameterLoad(abc::MethodBody& body, abc::RegisterId parameter) {
  const auto load = std::ranges::find_if(body.instructions, [&](const auto& site) {
    if (site.decoded.opcode == abc::Opcode::kMOV_V8_V8)
      return site.decoded.operands[1].raw_bits == parameter.value;
    return site.decoded.opcode == abc::Opcode::kLDA_V8 &&
        site.decoded.operands[0].raw_bits == parameter.value;
  });
  Check(load != body.instructions.end());
  auto copy = *load;
  const std::uint32_t size = copy.decoded.size,
                      at = copy.offset.value + size;
  const auto shifted = [&](std::uint32_t pc) {
    return pc >= at ? pc + size : pc;
  };
  for (auto& instruction : body.instructions) {
    instruction.offset.value = shifted(instruction.offset.value);
    if (instruction.branch_target) {
      instruction.branch_target->value =
          shifted(instruction.branch_target->value);
      instruction.decoded.branch_delta =
          std::int64_t(instruction.branch_target->value) -
          instruction.offset.value;
    }
  }
  for (auto& region : body.tries) {
    const auto end = shifted(region.offset.value + region.length);
    region.offset.value = shifted(region.offset.value);
    region.length = end - region.offset.value;
  }
  for (auto& handler : body.handlers) {
    const auto end = shifted(handler.offset.value + handler.length);
    handler.offset.value = shifted(handler.offset.value);
    handler.length = end - handler.offset.value;
  }
  copy.offset = {at};
  body.instructions.insert(std::next(load), copy);
}
}  // namespace abcd::test
#endif
