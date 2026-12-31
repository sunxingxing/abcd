// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "skipped_branches.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/register_access.h"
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
using Op = abc::Opcode;
using Sites = std::span<const abc::BodyInstruction>;
struct DirectEdge {
  std::size_t load;
  abc::CodeOffset target;
};

// A suffix of strict integer comparisons may route several independent
// predecessors. Prove every entry, including the two arms of a selection,
// before replacing any load. A destination must kill the accumulator.
std::vector<DirectEdge> DirectEdges(Sites code, std::uint32_t locals, std::uint64_t frame) {
  const auto n = code.size();
  const auto op = [&](std::size_t i) { return code[i].decoded.opcode; };
  const auto jump = [&](std::size_t i) {
    return abc::GetControlTransfer(op(i)) == abc::ControlTransfer::kJump;
  };
  if (!locals || n < 12 || !jump(n - 1) || !jump(n - 2) ||
      code[n - 2].branch_target != code[n - 1].offset) return {};
  const auto arg = [&](std::size_t i, unsigned k = 0) {
    return code[i].decoded.operands[k].raw_bits;
  };
  std::size_t start = n - 2;
  if (op(start - 2) != Op::kSTRICTNOTEQ_IMM8_V8) return {};
  const auto state = arg(start - 2, 1);
  if (state >= locals || locals > frame) return {};
  std::map<std::uint64_t, abc::CodeOffset> cases;
  while (start >= 3 && op(start - 3) == Op::kLDAI_IMM32 &&
         op(start - 2) == Op::kSTRICTNOTEQ_IMM8_V8 && arg(start - 2, 1) == state &&
         (op(start - 1) == Op::kJEQZ_IMM8 || op(start - 1) == Op::kJEQZ_IMM16)) {
    const auto target = code[start - 1].branch_target;
    if (!target || !cases.emplace(arg(start - 3), *target).second) return {};
    start -= 3;
  }
  if (cases.size() < 2 || start < 3 || !jump(start - 1)) return {};
  for (const auto& [_, target] : cases) {
    const auto it = std::ranges::lower_bound(code, target, {}, &abc::BodyInstruction::offset);
    if (it == code.end() || it->offset != target || target >= code[start].offset ||
        it->decoded.opcode != Op::kLDA_V8) return {};
  }

  std::vector<unsigned char> incoming(start);
  for (std::size_t i = 0; i < start; ++i) {
    if (HasCoroutine(code[i]) || op(i) == Op::kDEBUGGER) return {};
    const auto target = code[i].branch_target;
    if (!target) continue;
    if (*target > code[start].offset) return {};
    if (*target == code[start].offset) continue;
    const auto it = std::ranges::lower_bound(code, *target, {}, &abc::BodyInstruction::offset);
    if (it == code.end() || it->offset != *target) return {};
    auto& count = incoming[it - code.begin()];
    if (count < 2) ++count;
  }
  std::vector<DirectEdge> edges;
  const auto select = [&](std::size_t i) {
    if (op(i) != Op::kLDAI_IMM32) return false;
    const auto it = cases.find(arg(i));
    if (it == cases.end()) return false;
    const auto delta = std::int64_t(it->second.value) - code[i].offset.value;
    if (delta < INT32_MIN || delta > INT32_MAX) return false;
    edges.push_back({i, it->second});
    return true;
  };
  for (std::size_t i = 0; i < start; ++i) {
    const auto accesses = abc::GetRegisterAccesses(code[i].decoded, frame);
    const auto* regs = std::get_if<abc::RegisterAccesses>(&accesses);
    if (!regs) return {};
    for (unsigned j = 0; j < regs->count; ++j) {
      const auto& window = regs->windows[j];
      if (state >= window.first.value && state - window.first.value < window.count &&
          window.access != abc::OperandAccess::kWrite) return {};
    }
    if (code[i].branch_target != code[start].offset) continue;
    if (i < 2 || !jump(i) || incoming[i] || op(i - 1) != Op::kSTA_V8 ||
        arg(i - 1) != state || !select(i - 2)) return {};
    if (!incoming[i - 1]) continue;
    if (incoming[i - 1] != 1 || i < 4 || incoming[i - 3] || !jump(i - 3) ||
        code[i - 3].branch_target != code[i - 1].offset || !select(i - 4)) return {};
  }
  return edges;
}
void ApplyDirectEdges(abc::MethodBody& body, std::span<const DirectEdge> edges) {
  for (const auto& [load, target] : edges) {
    auto& site = body.instructions[load];
    const auto delta = std::int64_t(target.value) - site.offset.value;
    site.decoded = {.opcode = Op::kJMP_IMM32, .size = 5, .operand_count = 1,
                    .branch_delta = delta, .jump = true};
    site.decoded.operands[0] = {static_cast<std::uint32_t>(delta), abc::OperandKind::kImmediate,
                                abc::OperandAccess::kRead, 32, true, false};
    site.branch_target = target;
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

void ProjectSkippedBranches(abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  if (body.tries.empty() && body.handlers.empty())
    ApplyDirectEdges(body, DirectEdges(body.instructions, locals, frame));
  ApplySkippedRanges(body, FindSkippedRanges(body));
}

std::optional<abc::MethodBody> CopyWithSkippedBranches(
    const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  if (body.tries.empty() && body.handlers.empty()) {
    const auto edges = DirectEdges(body.instructions, locals, frame);
    if (!edges.empty()) {
      auto copy = body;
      ApplyDirectEdges(copy, edges);
      ApplySkippedRanges(copy, FindSkippedRanges(copy));
      return copy;
    }
  }
  const auto ranges = FindSkippedRanges(body);
  if (ranges.empty()) return std::nullopt;
  auto copy = body;
  ApplySkippedRanges(copy, ranges);
  return copy;
}
}  // namespace abcd::analysis
