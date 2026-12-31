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
// A suspended activation can have entry points outside the ordinary branch
// graph. Do not infer dead loops in a method with any coroutine protocol.
bool HasCoroutine(const abc::BodyInstruction& site) {
  using Op = abc::Opcode;
  switch (site.decoded.opcode) {
    case Op::kASYNCGENERATORREJECT_V8:
    case Op::kASYNCFUNCTIONENTER:
    case Op::kCREATEGENERATOROBJ_V8:
    case Op::kCREATEASYNCGENERATOROBJ_V8:
    case Op::kASYNCGENERATORRESOLVE_V8_V8_V8:
    case Op::kRESUMEGENERATOR:
    case Op::kGETRESUMEMODE:
    case Op::kSUSPENDGENERATOR_V8:
    case Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8:
    case Op::kASYNCFUNCTIONRESOLVE_V8:
    case Op::kASYNCFUNCTIONREJECT_V8:
    case Op::kSETGENERATORSTATE_IMM8:
    case Op::kDEPRECATED_RESUMEGENERATOR_PREF_V8:
    case Op::kDEPRECATED_GETRESUMEMODE_PREF_V8:
    case Op::kDEPRECATED_SUSPENDGENERATOR_PREF_V8_V8:
    case Op::kDEPRECATED_ASYNCFUNCTIONAWAITUNCAUGHT_PREF_V8_V8:
    case Op::kDEPRECATED_ASYNCFUNCTIONRESOLVE_PREF_V8_V8_V8:
    case Op::kDEPRECATED_ASYNCFUNCTIONREJECT_PREF_V8_V8_V8:
    case Op::kDEPRECATED_ASYNCGENERATORREJECT_PREF_V8_V8:
      return true;
    default: return false;
  }
}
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
  bool loop = false;
};

std::vector<SkippedRange> FindSkippedRanges(const abc::MethodBody& body) {
  const auto& code = body.instructions;
  std::vector<SkippedRange> ranges;
  std::size_t first = 0;
  std::size_t previous_branch = code.size();
  bool has_loop = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& tail = code[i];
    if (!tail.branch_target) continue;
    const auto guard = previous_branch;
    previous_branch = i;
    if (!tail.decoded.conditional) continue;
    if (!NonExecutable(tail.decoded.opcode)) {
      // A single backedge wholly inside a skipped region can otherwise
      // contribute a spurious lexical environment at the join. The previous
      // branch must skip exactly the loop. Tracking its index excludes
      // nested branches without rescanning the interval.
      if (guard >= i || i + 1 == code.size() || !body.handlers.empty() || !body.tries.empty() ||
          *tail.branch_target >= tail.offset || *tail.branch_target <= code[guard].offset ||
          code[guard].branch_target != code[i + 1].offset || !AlwaysTaken(code, guard)) continue;
      ranges.push_back({guard, i + 1, false, true});
      has_loop = true;
      first = i + 1;
      previous_branch = code.size();
      continue;
    }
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
      previous_branch = code.size();
      break;
    }
    first = i + 1;
  }
  if (ranges.empty()) return ranges;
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
  bool coroutine = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (has_loop && !coroutine && HasCoroutine(code[i])) coroutine = true;
    if (code[i].branch_target) observe(*code[i].branch_target, i);
  }
  std::erase_if(ranges, [coroutine](const auto& range) {
    return range.entered || (range.loop && coroutine);
  });
  return ranges;
}
void ApplySkippedRanges(abc::MethodBody& body, std::span<const SkippedRange> ranges) {
  for (const auto& range : ranges) {
    // Preserve the original branch and target for an otherwise decodable loop.
    const auto start = range.loop ? range.jump + 1 : range.jump;
    for (auto i = start; i < range.end; ++i) {
      auto& site = body.instructions[i];
      site.decoded = {.opcode = abc::Opcode::kNOP, .size = site.decoded.size};
      site.branch_target.reset();
    }
  }
}
}  // namespace

void ProjectSkippedBranches(abc::MethodBody& body) {
  ApplySkippedRanges(body, FindSkippedRanges(body));
}

std::optional<abc::MethodBody> CopyWithSkippedBranches(const abc::MethodBody& body) {
  const auto ranges = FindSkippedRanges(body);
  if (ranges.empty()) return std::nullopt;
  auto copy = body;
  ApplySkippedRanges(copy, ranges);
  return copy;
}
}  // namespace abcd::analysis
