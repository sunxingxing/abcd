// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "skipped_branches.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/non_executable.h"
#include "abcd/analysis/register_effect.h"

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
// A dispatch may save the entry accumulator to a private scratch register
// and reload it on entry to each arm. Do not infer anything about the
// dispatch predicate or its calls. Prove each use dead on the original
// instruction stream, including uses through implicit register ranges.
bool DeadDispatchSnapshot(const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  const auto& code = body.instructions;
  if (code.empty() || code.front().decoded.opcode != Op::kSTA_V8 || locals > frame ||
      !body.tries.empty() || !body.handlers.empty()) return false;
  const auto slot = code.front().decoded.operands[0].raw_bits;
  if (slot >= locals) return false;
  bool arm = false, back = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& site = code[i];
    const auto& op = site.decoded;
    if (HasCoroutine(site) || op.opcode == Op::kDEBUGGER) return false;
    if (site.branch_target) {
      if (*site.branch_target < site.offset) back = true;
      if (!arm && op.conditional) {
        const auto target = std::ranges::lower_bound(code, *site.branch_target, {}, &abc::BodyInstruction::offset);
        arm = target != code.end() && target->offset == *site.branch_target &&
              target->decoded.opcode == Op::kLDA_V8 && target->decoded.operands[0].raw_bits == slot;
        // Later branches may enter another arm with a reload.
      }
    }
    const auto accesses = abc::GetRegisterAccesses(op, frame);
    const auto* regs = std::get_if<abc::RegisterAccesses>(&accesses);
    if (!regs) return false;
    for (unsigned j = 0; j < regs->count; ++j) {
      const auto& window = regs->windows[j];
      if (slot < window.first.value || slot - window.first.value >= window.count) continue;
      if (op.opcode == Op::kSTA_V8) continue;
      if (op.opcode != Op::kLDA_V8 || i + 1 == code.size()) return false;
      const auto& next = code[i + 1].decoded;
      // A load falls through. The next instruction must kill the
      // accumulator without reading it, or return a fixed value.
      if (next.opcode == Op::kRETURNUNDEFINED) continue;
      const auto lifted = LiftRegisterEffect(next, frame);
      const auto* effects = std::get_if<RegisterEffect>(&lifted);
      if (!effects || !effects->write || !std::holds_alternative<Accumulator>(*effects->write))
        return false;
      for (unsigned k = 0; k < effects->read_count; ++k)
        if (std::holds_alternative<Accumulator>(effects->reads[k])) return false;
    }
  }
  return arm && back;
}
void RemoveDispatchSnapshot(abc::MethodBody& body) {
  const auto slot = body.instructions.front().decoded.operands[0].raw_bits;
  for (auto& site : body.instructions) {
    auto& op = site.decoded;
    if ((op.opcode == Op::kSTA_V8 || op.opcode == Op::kLDA_V8) && op.operands[0].raw_bits == slot)
      op = {.opcode = Op::kNOP, .size = op.size};
  }
}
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
void SetJump(abc::BodyInstruction& site, abc::CodeOffset target) {
  const auto delta = std::int64_t(target.value) - site.offset.value;
  site.decoded = {.opcode = Op::kJMP_IMM32, .size = 5, .operand_count = 1,
                  .branch_delta = delta, .jump = true};
  site.decoded.operands[0] = {static_cast<std::uint32_t>(delta), abc::OperandKind::kImmediate,
                              abc::OperandAccess::kRead, 32, true, false};
  site.branch_target = target;
}
// A conditional can enter a loop at its latch, bypassing the header on
// the first iteration. Split the entry edge, never the loop edge. Both
// copies execute the same straight-line effects and jump to the same PC.
// No register, accumulator or heap value is assumed equal on the two paths.
bool SplittableEffect(Op op) {
  // Only operations with no site-owned closure, class, environment change,
  // suspend point or inline protocol. Calls and writes remain in order.
  switch (op) {
    case Op::kLDA_V8:
    case Op::kSTA_V8:
    case Op::kLDTRUE:
    case Op::kLDFALSE:
    case Op::kLDAI_IMM32:
    case Op::kLDA_STR_ID16:
    case Op::kLDLEXVAR_IMM4_IMM4:
    case Op::kTRYLDGLOBALBYNAME_IMM8_ID16:
    case Op::kTRYLDGLOBALBYNAME_IMM16_ID16:
    case Op::kLDEXTERNALMODULEVAR_IMM8:
    case Op::kWIDE_LDEXTERNALMODULEVAR_PREF_IMM16:
    case Op::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16:
    case Op::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8:
    case Op::kADD2_IMM8_V8:
    case Op::kMUL2_IMM8_V8:
    case Op::kDIV2_IMM8_V8:
    case Op::kSTRICTNOTEQ_IMM8_V8:
    case Op::kSTRICTEQ_IMM8_V8:
    case Op::kLDOBJBYVALUE_IMM8_V8:
    case Op::kLDUNDEFINED:
    case Op::kLDNULL:
    case Op::kCALLRUNTIME_ISFALSE_PREF_IMM8:
    case Op::kMOV_V4_V4:
    case Op::kCALLTHISRANGE_IMM8_IMM8_V8:
    case Op::kCREATEEMPTYARRAY_IMM8:
    case Op::kCREATEARRAYWITHBUFFER_IMM8_ID16:
    case Op::kCREATEOBJECTWITHBUFFER_IMM8_ID16:
    case Op::kLDOBJBYNAME_IMM8_ID16:
    case Op::kLDOBJBYNAME_IMM16_ID16:
    case Op::kSTOBJBYNAME_IMM8_ID16_V8:
    case Op::kSTOBJBYNAME_IMM16_ID16_V8:
    case Op::kDEFINEPROPERTYBYNAME_IMM8_ID16_V8:
    case Op::kCALLRANGE_IMM8_IMM8_V8:
    case Op::kCALLARGS2_IMM8_V8_V8:
    case Op::kCALLTHIS0_IMM8_V8:
    case Op::kCALLTHIS1_IMM8_V8_V8:
      return true;
    default:
      return false;
  }
}

struct EntrySplit {
  std::size_t entry, first, jump;
  std::optional<std::size_t> reload;
  abc::CodeOffset start;
};

std::vector<EntrySplit> FindEntrySplits(const abc::MethodBody& body) {
  const auto& code = body.instructions;
  if (!body.tries.empty() || !body.handlers.empty() || code.empty()) return {};
  const auto terminal = abc::GetControlTransfer(code.back().decoded.opcode);
  if (terminal != abc::ControlTransfer::kJump && terminal != abc::ControlTransfer::kReturn &&
      terminal != abc::ControlTransfer::kThrow) return {};
  std::uint64_t end = std::uint64_t(code.back().offset.value) + code.back().decoded.size;
  std::map<abc::CodeOffset, std::size_t> entries;
  std::vector<EntrySplit> splits;
  const auto lookup = [&](abc::CodeOffset pc) {
    const auto it = std::ranges::lower_bound(code, pc, {}, &abc::BodyInstruction::offset);
    return it == code.end() || it->offset != pc ? code.size() : std::size_t(it - code.begin());
  };
  const auto jump = [&](std::size_t i) {
    return i < code.size() && code[i].branch_target &&
           abc::GetControlTransfer(code[i].decoded.opcode) == abc::ControlTransfer::kJump;
  };
  // All entries into the same straight-line run share its first barrier.
  // Build once on demand, before any branch or instruction is rewritten.
  std::vector<std::size_t> barriers;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& site = code[i];
    if (HasCoroutine(site) || site.decoded.opcode == Op::kDEBUGGER) return {};
    if (!site.decoded.conditional || !site.branch_target || *site.branch_target <= site.offset) continue;
    const auto [it, fresh] = entries.emplace(*site.branch_target, i);
    if (fresh || it->second == code.size()) continue;
    const auto entry = std::exchange(it->second, code.size());
    // Either arm can own the copy. A short branch near the loop header
    // may reach the appended code even when the earlier entry cannot.
    const auto fits = [&](std::size_t pos) {
      const auto op = code[pos].decoded.opcode;
      const auto delta = end - code[pos].offset.value;
      return ((op == Op::kJEQZ_IMM16 || op == Op::kJNEZ_IMM16) && delta <= INT16_MAX) ||
          ((op == Op::kJEQZ_IMM8 || op == Op::kJNEZ_IMM8) && delta <= INT8_MAX);
    };
    if (!fits(entry) && !fits(i)) continue;
    const auto first = lookup(*site.branch_target);
    if (first == code.size()) continue;
    if (barriers.empty()) {
      barriers.resize(code.size());
      auto next = code.size();
      for (auto pos = code.size(); pos-- > 0;) {
        if (!SplittableEffect(code[pos].decoded.opcode)) next = pos;
        barriers[pos] = next;
      }
    }
    const auto last = barriers[first];
    if (first == last || !jump(last)) continue;
    auto header = lookup(*code[last].branch_target);
    std::optional<std::size_t> reload;
    // A shared register reload followed by a jump could still form a
    // second loop entry. Copy the reload and target the actual header.
    if (header < code.size() && code[header].decoded.opcode == Op::kLDA_V8 && jump(header + 1)) {
      reload = header;
      header = lookup(*code[header + 1].branch_target);
    }
    if (header <= entry || header >= i) continue;
    const auto tail = end + (code[last].offset.value - code[first].offset.value) + (reload ? code[*reload].decoded.size : 0);
    if (tail + 5 > UINT32_MAX || tail - code[header].offset.value > std::uint64_t(INT32_MAX) + 1)
      return {};
    splits.push_back({fits(entry) ? entry : i, first, last, reload, {static_cast<std::uint32_t>(end)}});
    end = tail + 5;
  }
  return splits;
}

// Two conditional entries can share a latch containing DEFINEFUNC. Keep
// its original site and route the incoming edges through one JEQZ instead
// of copying a closure with its site-owned capture and source evidence.
struct ClosureLoop {
  std::size_t entry, header, back;
  std::optional<std::size_t> initial;
};

std::optional<ClosureLoop> FindClosureLoop(const abc::MethodBody& body) {
  const auto& code = body.instructions;
  if (!body.tries.empty() || !body.handlers.empty() || code.size() < 8) return {};
  const auto terminal = abc::GetControlTransfer(code.back().decoded.opcode);
  if (terminal != abc::ControlTransfer::kJump && terminal != abc::ControlTransfer::kReturn &&
      terminal != abc::ControlTransfer::kThrow) return {};
  const auto end = std::uint64_t(code.back().offset.value) + code.back().decoded.size;
  if (end + 15 > UINT32_MAX) return {};
  std::optional<std::size_t> closure, previous, barrier;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& op = code[i];
    if (HasCoroutine(op) || op.decoded.opcode == Op::kDEBUGGER) return {};
    if (op.branch_target) previous = i;
    if (op.decoded.opcode == Op::kDEFINEFUNC_IMM8_ID16_IMM8) {
      closure = i;
      barrier = previous;
    }
  }
  if (!closure || !barrier) return {};
  auto back = *closure + 1;
  while (back < code.size() && !code[back].branch_target) ++back;
  if (back == code.size()) return {};
  const auto lookup = [&](abc::CodeOffset pc) {
    const auto it = std::ranges::lower_bound(code, pc, {}, &abc::BodyInstruction::offset);
    return it == code.end() || it->offset != pc ? code.size() : std::size_t(it - code.begin());
  };
  // At most one pair is considered. The second entry targets the same
  // straight-line suffix as the first and stays inside the loop.
  std::optional<std::size_t> inner;
  for (auto i = *barrier + 1; i-- > 0;) {
    const auto& test = code[i];
    if (!test.decoded.conditional || !test.branch_target ||
        *test.branch_target <= code[*barrier].offset || *test.branch_target > code[*closure].offset) continue;
    if (!inner) { inner = i; continue; }
    if (test.decoded.opcode != Op::kJEQZ_IMM16 || code[*inner].branch_target != test.branch_target ||
        end + 7 - test.offset.value > INT16_MAX) return {};
    const auto first = lookup(*test.branch_target);
    if (first == code.size() || code[first].decoded.accumulator_read || !code[first].decoded.accumulator_write)
      return {};
    auto header = lookup(*code[back].branch_target);
    std::optional<std::size_t> initial;
    if (code[back].decoded.opcode == Op::kJMP_IMM16) {
      // The untaken arm consists solely of a register reload and a
      // jump. The header unconditionally kills that reload.
      if (header != i + 3 || header >= *inner || code[i + 1].decoded.opcode != Op::kLDA_V8 ||
          code[i + 2].decoded.opcode != Op::kJMP_IMM8 || code[i + 2].branch_target != code[header].offset)
        return {};
    } else {
      // A lowered integer dispatch retains the original load and store
      // before each long jump. Bypass only its dead reload and jump.
      const auto landing = [&](std::size_t index) {
        if (code[index].decoded.opcode != Op::kJMP_IMM32 || !code[index].branch_target) return code.size();
        const auto load = lookup(*code[index].branch_target);
        if (load + 1 >= code.size() || code[load].decoded.opcode != Op::kLDA_V8 ||
            !code[load + 1].branch_target || code[load + 1].decoded.conditional) return code.size();
        return lookup(*code[load + 1].branch_target);
      };
      header = landing(back);
      if (header != i + 6 || header >= *inner || code[i + 1].decoded.opcode != Op::kLDA_V8 ||
          code[i + 2].decoded.opcode != Op::kSTA_V8 || landing(i + 3) != header) return {};
      initial = i + 3;
    }
    if (!code[header].decoded.accumulator_write || code[header].decoded.accumulator_read) return {};
    // If both arms push a new lexical frame and the method never pops,
    // the joined backedge cannot preserve the initial environment depth.
    // Retain the original predicates for the later reachability proof.
    const auto pushes = [&](std::size_t at) {
      return std::holds_alternative<PushEnvironment>(LiftLexicalInstruction(code[at].decoded, 0));
    };
    if (pushes(header) && pushes(first) && std::ranges::none_of(code, [](const auto& site) {
          return std::holds_alternative<PopEnvironment>(LiftLexicalInstruction(site.decoded, 0));
        })) return {};
    return ClosureLoop{i, header, back, initial};
  }
  return {};
}

void ApplyClosureLoop(abc::MethodBody& body, ClosureLoop loop) {
  auto& code = body.instructions;
  const auto end = code.back().offset.value + code.back().decoded.size;
  auto& entry = code[loop.entry];
  auto test = entry;
  const auto retarget = [](abc::BodyInstruction& op, abc::CodeOffset target) {
    const auto delta = std::int64_t(target.value) - op.offset.value;
    op.branch_target = target;
    op.decoded.branch_delta = delta;
    op.decoded.operands[0].raw_bits = static_cast<std::uint16_t>(delta);
  };
  test.offset = {end + (loop.initial ? 7U : 1U)};
  retarget(test, *entry.branch_target);
  const auto force_header = [&](std::uint32_t pc) {
    code.push_back({{pc}, {.opcode = Op::kLDTRUE, .size = 1, .accumulator_write = true}, {}});
  };
  if (loop.initial) {
    // The taken branch preserves its false-or-zero accumulator. Give
    // each other edge a separate true load so the test is the sole join.
    retarget(entry, test.offset);
    SetJump(code[*loop.initial], {end});
    SetJump(code[loop.back], {end + 6});
    force_header(end);
    abc::BodyInstruction hop{{end + 1}, {}, {}};
    SetJump(hop, test.offset);
    code.push_back(hop);
  } else {
    // Forward the original predicate unchanged to the relocated test.
    entry.decoded = code[loop.back].decoded;
    retarget(entry, test.offset);
    retarget(code[loop.back], {end});
  }
  force_header(test.offset.value - 1);
  code.push_back(test);
  abc::BodyInstruction jump{{test.offset.value + test.decoded.size}, {}, {}};
  SetJump(jump, code[loop.header].offset);
  code.push_back(jump);
}

void ApplyEntrySplits(abc::MethodBody& body, std::span<const EntrySplit> splits) {
  if (splits.empty()) {
    if (const auto loop = FindClosureLoop(body)) ApplyClosureLoop(body, *loop);
    return;
  }
  auto& code = body.instructions;
  for (const auto& [entry, first, last, reload, start] : splits) {
    auto& branch = code[entry];
    const auto delta = start.value - branch.offset.value;
    branch.branch_target = start;
    branch.decoded.branch_delta = delta;
    branch.decoded.operands[0].raw_bits = delta;
    for (auto i = first; i <= last; ++i) {
      auto site = code[i];
      site.offset.value = start.value + (site.offset.value - code[first].offset.value);
      if (i == last) {
        if (reload) {
          auto load = code[*reload];
          load.offset = site.offset;
          code.push_back(load);
          site.offset.value += load.decoded.size;
          site.branch_target = code[*reload + 1].branch_target;
        }
        SetJump(site, *site.branch_target);
      }
      code.push_back(site);
    }
  }
}

void ApplyDirectEdges(abc::MethodBody& body, std::span<const DirectEdge> edges) {
  for (const auto& [load, target] : edges) {
    auto& site = body.instructions[load];
    SetJump(site, target);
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
  if (DeadDispatchSnapshot(body, locals, frame)) RemoveDispatchSnapshot(body);
  if (body.tries.empty() && body.handlers.empty())
    ApplyDirectEdges(body, DirectEdges(body.instructions, locals, frame));
  ApplySkippedRanges(body, FindSkippedRanges(body));
  ApplyEntrySplits(body, FindEntrySplits(body));
}

std::optional<abc::MethodBody> CopyWithSkippedBranches(
    const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  if (DeadDispatchSnapshot(body, locals, frame)) {
    auto copy = body;
    RemoveDispatchSnapshot(copy);
    ProjectSkippedBranches(copy, locals, frame);
    return copy;
  }
  if (body.tries.empty() && body.handlers.empty()) {
    const auto edges = DirectEdges(body.instructions, locals, frame);
    if (!edges.empty()) {
      auto copy = body;
      ApplyDirectEdges(copy, edges);
      ApplySkippedRanges(copy, FindSkippedRanges(copy));
      ApplyEntrySplits(copy, FindEntrySplits(copy));
      return copy;
    }
  }
  const auto ranges = FindSkippedRanges(body);
  const auto splits = FindEntrySplits(body);
  if (ranges.empty() && splits.empty() && !FindClosureLoop(body)) return std::nullopt;
  auto copy = body;
  ApplySkippedRanges(copy, ranges);
  if (ranges.empty()) ApplyEntrySplits(copy, splits);
  else ApplyEntrySplits(copy, FindEntrySplits(copy));
  return copy;
}
}  // namespace abcd::analysis
