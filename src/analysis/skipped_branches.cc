// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "skipped_branches.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/non_executable.h"

namespace abcd::analysis {
namespace {
bool AlwaysTaken(std::span<const abc::BodyInstruction> code, std::size_t at) {
  const auto& branch = code[at].decoded;
  if (!branch.conditional) return abc::GetControlTransfer(branch.opcode) == abc::ControlTransfer::kJump;
  if (!at) return false;
  const auto& input = code[at - 1].decoded;
  if (input.opcode != abc::Opcode::kLDAI_IMM32 || input.operand_count != 1 ||
      input.operands[0].kind != abc::OperandKind::kImmediate || input.operands[0].raw_bits > UINT32_MAX) return false;
  const auto lifted = LiftBranchCondition(branch);
  const auto* predicate = std::get_if<UnaryExpression>(&lifted);
  if (!predicate) return false;
  const bool zero = input.operands[0].raw_bits == 0;
  return predicate->op == (zero ? UnaryOperator::kFalseOrZero : UnaryOperator::kTrueOrNonzeroNumber);
}
struct SkippedRange {
  std::size_t jump, end;
  bool entered = false;
};
}  // namespace

void ProjectSkippedBranches(abc::MethodBody& body) {
  auto& code = body.instructions;
  std::vector<SkippedRange> ranges;
  std::size_t first = 0;
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (!code[i].decoded.conditional || !NonExecutable(code[i].decoded.opcode)) continue;
    // Only inspect the gap since the preceding candidate. A failed proof
    // leaves the original semantic refusal intact.
    for (auto j = i; j > first;) {
      --j;
      const auto target = code[j].branch_target;
      if (!target || *target <= code[i].offset || !AlwaysTaken(code, j)) continue;
      const auto end = std::ranges::lower_bound(code, *target, {}, &abc::BodyInstruction::offset);
      if (end == code.end() || end->offset != *target) break;
      const auto limit = static_cast<std::size_t>(end - code.begin());
      ranges.push_back({j, limit});
      i = limit - 1;
      break;
    }
    first = i + 1;
  }
  if (ranges.empty()) return;
  // No edge may enter the skipped instructions. A conditional jump must
  // also be reached exclusively via its constant load. Internal backedges
  // are harmless only after every independent entry has been excluded.
  const auto observe = [&](abc::CodeOffset target, std::optional<std::size_t> source) {
    auto it = std::ranges::upper_bound(ranges, target, {}, [&](const auto& range) {
      return code[range.jump].offset;
    });
    if (it == ranges.begin()) return;
    auto& range = *--it;
    const auto& jump = code[range.jump];
    if (target >= code[range.end].offset || (target == jump.offset && !jump.decoded.conditional)) return;
    if (!source || *source <= range.jump || *source >= range.end) range.entered = true;
  };
  for (const auto& handler : body.handlers) observe(handler.offset, {});
  for (std::size_t i = 0; i < code.size(); ++i)
    if (code[i].branch_target) observe(*code[i].branch_target, i);
  for (const auto& range : ranges) {
    if (range.entered) continue;
    for (auto i = range.jump; i < range.end; ++i) {
      auto& site = code[i];
      site.decoded = {.opcode = abc::Opcode::kNOP, .size = site.decoded.size};
      site.branch_target.reset();
    }
  }
}
}  // namespace abcd::analysis
