// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "shared_catch_entry.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "abcd/abc/control_transfer.h"

namespace abcd::source {
bool SplitSharedCatchEntries(abc::MethodBody& body) {
  using Op = abc::Opcode;
  using Transfer = abc::ControlTransfer;
  auto& code = body.instructions;
  const auto count = body.handlers.size();
  if (code.empty() || !count || count != body.tries.size() || count > code.size()) return false;
  const auto& last = code.back();
  const auto exit = abc::GetControlTransfer(last.decoded.opcode);
  if (exit != Transfer::kReturn && exit != Transfer::kThrow && exit != Transfer::kJump) return false;
  constexpr std::uint32_t width = 5;
  const auto end = std::uint64_t{last.offset.value} + last.decoded.size;
  if (end > UINT32_MAX || count > (UINT32_MAX - end) / width ||
      count > code.max_size() - code.size()) return false;

  // Normal entry supplies its own accumulator. The common instruction
  // either saves that payload or overwrites it without reading it. Keep
  // the instruction itself and all its effects at the original location.
  const auto at = [&](abc::CodeOffset pc) {
    return std::ranges::lower_bound(code, pc, {}, &abc::BodyInstruction::offset);
  };
  std::vector<abc::CodeOffset> arms;
  std::vector<bool> referenced(count);
  struct Interval { abc::CodeOffset begin, end; };
  std::vector<Interval> ranges;
  for (const auto& region : body.tries) {
    if (!region.length || region.handler_count != 1 || region.first_handler >= count ||
        referenced[region.first_handler]) return false;
    referenced[region.first_handler] = true;
    const auto& handler = body.handlers[region.first_handler];
    const auto limit = std::uint64_t{region.offset.value} + region.length;
    if (handler.type || handler.length || handler.offset >= region.offset || limit > end) return false;
    const auto start = at(region.offset);
    const auto finish = at({static_cast<std::uint32_t>(limit)});
    if (start == code.end() || start->offset != region.offset ||
        (finish == code.end() ? limit != end : finish->offset.value != limit)) return false;
    const auto store = at(handler.offset);
    if (store == code.end() || store == code.begin() || store->offset != handler.offset ||
        (store - 1)->decoded.opcode != Op::kLDA_V8) return false;
    const auto& op = store->decoded;
    if (op.opcode != Op::kSTA_V8 && (!op.accumulator_write || op.accumulator_read)) return false;
    arms.push_back((store - 1)->offset);
    ranges.push_back({region.offset, {static_cast<std::uint32_t>(limit)}});
  }
  std::ranges::sort(ranges, {}, &Interval::begin);
  for (std::size_t i = 1; i < count; ++i)
    if (ranges[i].begin < ranges[i - 1].end) return false;
  std::ranges::sort(arms);
  if (std::ranges::adjacent_find(arms) != arms.end()) return false;
  auto region = ranges.begin();
  for (auto arm : arms) {
    while (region != ranges.end() && region->end <= arm) ++region;
    if (region != ranges.end() && region->begin <= (at(arm) + 1)->offset) return false;
  }
  std::vector<bool> entered(count);
  for (const auto& site : code) {
    if (!site.branch_target) continue;
    if (site.branch_target->value >= end) return false;
    if (!site.decoded.conditional) continue;
    const auto arm = std::ranges::lower_bound(arms, *site.branch_target);
    if (arm != arms.end() && *arm == *site.branch_target) entered[arm - arms.begin()] = true;
  }
  if (std::ranges::find(entered, false) != entered.end()) return false;

  // Only exception dispatch can enter the suffix. Each new instruction is
  // a nonthrowing jump preserving the accumulator and all local registers.
  // Validate every displacement before modifying any exception table entry.
  const auto displacement = [&](std::size_t i) {
    return std::int64_t{body.handlers[i].offset.value} - static_cast<std::int64_t>(end + i * width);
  };
  for (std::size_t i = 0; i < count; ++i)
    if (displacement(i) < INT32_MIN) return false;
  code.reserve(code.size() + count);
  for (std::size_t i = 0; i < count; ++i) {
    auto& handler = body.handlers[i];
    const auto delta = displacement(i);
    const abc::CodeOffset pc{static_cast<std::uint32_t>(end + i * width)};
    abc::DecodedInstruction jump{.opcode = Op::kJMP_IMM32, .size = width, .operand_count = 1,
                                 .branch_delta = delta, .jump = true};
    jump.operands[0] = {static_cast<std::uint32_t>(delta), abc::OperandKind::kImmediate,
                        abc::OperandAccess::kRead, 32, true, false};
    code.push_back({pc, jump, handler.offset});
    handler.offset = pc;
    handler.length = width;
  }
  return true;
}
}  // namespace abcd::source
