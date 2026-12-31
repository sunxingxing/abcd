// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "frame_entry.h"
#include "../analysis/derived_activation.h"
#include "abcd/analysis/derived_constructor.h"
#include "abcd/abc/control_transfer.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/lexical.h"
#include <algorithm>
#include <map>
#include "abcd/analysis/register_effect.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Constant = std::variant<std::int32_t, bool>;

// Integers and Booleans remain distinct even for 0 and 1. No property,
// conversion, loose equality or external predicate supplies a constant.
class EntryValues {
 public:
  bool Copy(const ScalarAssignment& assign, std::uint32_t locals) {
    auto result = Compute(assign.expression);
    if (!result) return false;
    if (const auto* reg = std::get_if<abc::RegisterId>(&assign.destination)) {
      if (reg->value >= locals) return false;
      values_[reg->value] = *result;
    } else {
      accumulator_ = *result;
    }
    return true;
  }
  // An unknown register read cannot support the next decision.
  void ForgetAccumulator() { accumulator_.reset(); }
  std::optional<bool> Taken(const UnaryExpression& test) const {
    if (!accumulator_ || !std::holds_alternative<Accumulator>(test.input)) return {};
    const auto nonzero = std::visit([](auto value) { return value != 0; }, *accumulator_);
    if (test.op == UnaryOperator::kFalseOrZero) return !nonzero;
    if (test.op == UnaryOperator::kTrueOrNonzeroNumber) return nonzero;
    return {};
  }
 private:
  std::optional<Constant> Read(const ScalarValue& value) const {
    if (std::holds_alternative<Accumulator>(value)) return accumulator_;
    if (const auto* literal = std::get_if<IntegerLiteral>(&value)) return literal->value;
    if (const auto* special = std::get_if<SpecialValue>(&value)) {
      if (*special == SpecialValue::kTrue || *special == SpecialValue::kFalse)
        return *special == SpecialValue::kTrue;
    }
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) {
      auto found = values_.find(reg->value);
      if (found != values_.end()) return found->second;
    }
    return {};
  }
  std::optional<Constant> Compute(const ScalarExpression& expression) const {
    if (const auto* value = std::get_if<ScalarValue>(&expression)) return Read(*value);
    const auto* comparison = std::get_if<BinaryExpression>(&expression);
    if (!comparison) return {};
    auto left = Read(comparison->left), right = Read(comparison->right);
    if (!left || !right) return {};
    if (comparison->op == BinaryOperator::kStrictEqual) return *left == *right;
    if (comparison->op == BinaryOperator::kStrictNotEqual) return *left != *right;
    return {};
  }
  std::map<std::uint32_t, Constant> values_;
  std::optional<Constant> accumulator_;
};

bool OutsideTry(const abc::MethodBody& body, auto visited) {
  if (body.tries.empty()) return true;
  const auto& code = body.instructions;
  std::vector<std::size_t> visits(code.size() + 1);
  for (std::size_t j = 0; j < code.size(); ++j) visits[j + 1] = visits[j] + visited(j);
  const auto before = [&](std::uint64_t pc) {
    const auto at = std::ranges::lower_bound(code, pc, {}, [](const auto& item) { return item.offset.value; });
    return visits[at - code.begin()];
  };
  for (const auto& region : body.tries)
    if (before(region.offset.value) != before(std::uint64_t{region.offset.value} + region.length)) return false;
  return true;
}

// Before the first proved arm we follow only the evaluated path. From
// there on, consider every successor up to the next definite store. This
// permits retaining the original loop header even when the first arm
// branches back into the middle of another arm.
bool DeadBranchingSnapshot(const abc::MethodBody& body, std::uint64_t frame,
                           const std::vector<bool>& seen, std::size_t prefix, std::size_t arm) {
  using Op = abc::Opcode;
  using Transfer = abc::ControlTransfer;
  const auto& code = body.instructions;
  const auto slot = code[arm].decoded.operands[0].raw_bits;
  if (code.front().decoded.opcode != Op::kSTA_V8 || code.front().decoded.operands[0].raw_bits != slot)
    return false;
  const auto touches = [&](const abc::DecodedInstruction& op) {
    auto access = abc::GetRegisterAccesses(op, frame);
    const auto* regs = std::get_if<abc::RegisterAccesses>(&access);
    if (!regs) return true;
    for (unsigned j = 0; j < regs->count; ++j) {
      const auto& window = regs->windows[j];
      if (slot >= window.first.value && slot - window.first.value < window.count) return true;
    }
    return false;
  };
  for (std::size_t i = 1; i < code.size(); ++i)
    if ((i < prefix || seen[i]) && touches(code[i].decoded)) return false;

  std::vector<bool> visited(code.size());
  std::vector<std::size_t> pending{arm + 1};
  bool branched = false;
  while (!pending.empty()) {
    const auto i = pending.back();
    pending.pop_back();
    if (i >= code.size()) return false;
    if (visited[i]) continue;
    visited[i] = true;
    const auto& site = code[i];
    const auto& op = site.decoded;
    if (op.opcode == Op::kSTA_V8 && op.operands[0].raw_bits == slot) continue;
    if (touches(op)) return false;
    const auto transfer = abc::GetControlTransfer(op.opcode);
    if (!transfer || *transfer == Transfer::kSuspend) return false;
    if (*transfer == Transfer::kBranch || *transfer == Transfer::kJump) {
      if (!site.branch_target) return false;
      const auto target = std::ranges::lower_bound(code, *site.branch_target, {}, &abc::BodyInstruction::offset);
      if (target == code.end() || target->offset != *site.branch_target) return false;
      pending.push_back(target - code.begin());
      branched |= *transfer == Transfer::kBranch;
    }
    if (*transfer == Transfer::kBranch || *transfer == Transfer::kFallthrough) pending.push_back(i + 1);
  }
  // No exception edge may observe the discarded entry value.
  return branched && OutsideTry(body, [&](std::size_t i) { return visited[i]; });
}

struct FirstDispatch {
  bool discard_entry = false;
  std::optional<std::size_t> jump, arm;
};
std::optional<InitialFrameEntry> TraceEntry(
    const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame, FirstDispatch* dispatch,
    bool snapshot = false) {
  using namespace analysis;
  using Transfer = abc::ControlTransfer;
  const auto& code = body.instructions;
  const bool trace_dispatch = dispatch != nullptr;
  if (locals > frame || (!trace_dispatch && (!body.tries.empty() || !body.handlers.empty()))) return {};
  std::optional<std::size_t> allocation, preheader;
  std::optional<abc::CodeOffset> earliest_target;
  bool prefix = true;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& site = code[i];
    const auto transfer = abc::GetControlTransfer(site.decoded.opcode);
    if (!transfer || *transfer == Transfer::kSuspend || site.decoded.opcode == abc::Opcode::kDEBUGGER) return {};
    if (site.branch_target && (!earliest_target || *site.branch_target < *earliest_target))
      earliest_target = site.branch_target;
    if (prefix && (site.decoded.opcode == abc::Opcode::kNOP ||
        (trace_dispatch && site.decoded.opcode == abc::Opcode::kLDA_V8))) preheader = i;
    if (prefix && *transfer != Transfer::kFallthrough) {
      if (dispatch && *transfer == Transfer::kJump) dispatch->jump = i;
      prefix = false;
    }
    auto lexical = LiftLexicalInstruction(site.decoded, frame);
    if (const auto* push = std::get_if<PushEnvironment>(&lexical)) {
      if (snapshot || allocation || !push->slots || push->scope) return {};
      allocation = i;
    } else if (std::holds_alternative<PopEnvironment>(lexical) ||
               std::holds_alternative<CurrentEnvironment>(lexical) ||
               std::holds_alternative<PushSendableEnvironment>(lexical)) return {};
  }
  if (!preheader || !earliest_target || (!snapshot && (!allocation || *preheader >= *allocation ||
            code[*preheader].decoded.size != code[*allocation].decoded.size)) ||
      code[*preheader].offset >= *earliest_target) return {};
  if (dispatch && (!dispatch->jump || code[*dispatch->jump].offset >= *earliest_target)) return {};
  // No abrupt edge may bypass the first allocation or re-enter its
  // preheader. Test covered instructions with prefix counts after tracing.
  for (const auto& handler : body.handlers)
    if (handler.offset <= code[dispatch ? *dispatch->jump : *preheader].offset) return {};
  // The incoming accumulator is unknown, so it must be overwritten before
  // any use. Each site is visited at most once. A loop with no proved first
  // activation is not an entry certificate.
  EntryValues values;
  std::vector<bool> seen(code.size());
  bool branched = false;
  bool after_jump = false, local_write = false;
  for (auto i = *preheader + 1; i < code.size();) {
    if (seen[i] || i <= *preheader) return {};
    if (snapshot && dispatch && dispatch->arm == i && code[i].decoded.opcode == abc::Opcode::kLDA_V8) allocation = i;
    if (i == allocation) {
      if (!branched) return {};
      if (!OutsideTry(body, [&](std::size_t j) { return j <= *preheader || seen[j] || j == i; })) return {};
      if (snapshot && dispatch)
        dispatch->discard_entry = DeadBranchingSnapshot(body, frame, seen, *preheader, i);
      return InitialFrameEntry{*preheader, i};
    }
    seen[i] = true;
    const auto& site = code[i];
    const auto& insn = site.decoded;
    if (insn.opcode == abc::Opcode::kNOP) { ++i; continue; }
    const auto transfer = abc::GetControlTransfer(insn.opcode);
    if (transfer == Transfer::kFallthrough) {
      const auto scalar = LiftScalarInstruction(insn, frame);
      const auto* assign = std::get_if<ScalarAssignment>(&scalar);
      if (after_jump && assign && std::holds_alternative<abc::RegisterId>(assign->destination))
        local_write = true;
      if (!assign || !values.Copy(*assign, locals)) {
        if (!trace_dispatch || insn.opcode != abc::Opcode::kLDA_V8) return {};
        values.ForgetAccumulator();
      }
      ++i;
      continue;
    }
    if (transfer == Transfer::kBranch) {
      const auto condition = LiftBranchCondition(insn);
      const auto* test = std::get_if<UnaryExpression>(&condition);
      if (!test) return {};
      auto taken = values.Taken(*test);
      if (!taken) return {};
      branched = true;
      // Only the first, non-reentrant jump may skip the pure comparisons.
      // No changes to locals may be lost before the selected arm.
      if (dispatch && (!after_jump || local_write)) return {};
      if (!*taken) {
        ++i;
        if (dispatch) dispatch->arm = i;
        continue;
      }
    } else if (transfer != Transfer::kJump) return {};
    if (!site.branch_target) return {};
    const auto target = std::ranges::lower_bound(code, *site.branch_target, {}, &abc::BodyInstruction::offset);
    if (target == code.end() || target->offset != *site.branch_target) return {};
    if (dispatch && dispatch->jump == i) after_jump = true;
    i = target - code.begin();
    if (dispatch && transfer == Transfer::kBranch) dispatch->arm = i;
  }
  return {};
}


bool SelectFirstArm(abc::MethodBody& body, std::uint64_t registers,
                    const FirstDispatch& dispatch, std::optional<std::size_t> reload = {}) {
  auto& code = body.instructions;
  // The accumulator at the initial jump differs from the comparison
  // result. The selected arm must overwrite it without reading either.
  const auto target = code[*dispatch.arm].offset;
  const auto next_effect = [&](std::size_t at) {
    while (at < code.size() && code[at].decoded.opcode == abc::Opcode::kNOP) ++at;
    return at;
  };
  const auto replaces_accumulator = [&](std::size_t at) {
    if (at >= code.size()) return false;
    const auto effect = LiftRegisterEffect(code[at].decoded, registers);
    const auto* use = std::get_if<RegisterEffect>(&effect);
    if (!use || !use->write || !std::holds_alternative<Accumulator>(*use->write)) return false;
    for (unsigned i = 0; i < use->read_count; ++i)
      if (std::holds_alternative<Accumulator>(use->reads[i])) return false;
    return true;
  };
  const auto kill = next_effect(*dispatch.arm);
  if (!replaces_accumulator(kill)) return false;
  // Only discard an arm-local reload with a definite overwrite. A later
  // dispatch may still use the same register as a live result or argument.
  const bool discard = code[kill].decoded.opcode == abc::Opcode::kLDA_V8 &&
      replaces_accumulator(next_effect(kill + 1));
  if (reload && (!discard || kill != *reload)) return false;
  if (dispatch.discard_entry) {
    auto& entry = code.front().decoded;
    entry = {.opcode = abc::Opcode::kNOP, .size = entry.size};
  } else {
    auto& jump = code[*dispatch.jump];
    const auto width = jump.decoded.operands[0].width_bits;
    if (width != 8 && width != 16 && width != 32) return false;
    const auto delta = std::int64_t{target.value} - jump.offset.value;
    const auto bound = std::int64_t{1} << (width - 1);
    if (delta < -bound || delta >= bound) return false;
    jump.branch_target = target;
    jump.decoded.branch_delta = delta;
    jump.decoded.operands[0].raw_bits = static_cast<std::uint64_t>(delta) & ((std::uint64_t{1} << width) - 1);
  }
  if (discard) {
    auto& dead = code[kill].decoded;
    dead = {.opcode = abc::Opcode::kNOP, .size = dead.size};
  }
  return true;
}

}  // namespace

std::optional<RepeatedFrameEntry> TraceRepeatedFrame(
    const abc::MethodBody& body, const abc::FrameLayout& frame) {
  if (!body.handlers.empty() || !body.tries.empty()) return {};
  FirstDispatch dispatch;
  const auto path = TraceEntry(body, frame.locals, frame.registers, &dispatch);
  if (!path || !dispatch.jump || !dispatch.arm) return {};
  const auto& code = body.instructions;
  for (std::size_t i = 0; i <= path->preheader; ++i) {
    const auto op = analysis::LiftLexicalInstruction(code[i].decoded, frame.registers);
    const auto* error = std::get_if<analysis::LexicalError>(&op);
    if (!error || *error != analysis::LexicalError::kUnsupportedOpcode) return {};
  }
  const auto op = analysis::LiftLexicalInstruction(code[path->allocation].decoded, frame.registers);
  return RepeatedFrameEntry{path->preheader, path->allocation, std::get<analysis::PushEnvironment>(op).slots};
}

// The reported reload may belong to a later arm. Discard two overwritten
// reads and either discard the dead entry store or bypass pure comparisons.
bool ProjectInitialSnapshot(abc::MethodBody& body, const abc::FrameLayout& frame, abc::CodeOffset pc) {
  FirstDispatch dispatch;
  const auto path = TraceEntry(body, frame.locals, frame.registers, &dispatch, true);
  if (!path || !dispatch.jump || !dispatch.arm) return false;
  auto& prefix = body.instructions[path->preheader].decoded;
  const auto& load = body.instructions[path->allocation].decoded;
  const auto failed = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
  if (failed == body.instructions.end() || failed->offset != pc || failed->decoded.opcode != abc::Opcode::kLDA_V8 ||
      failed->decoded.operands[0].raw_bits != load.operands[0].raw_bits) return false;
  if (prefix.opcode != abc::Opcode::kLDA_V8 || prefix.operands[0].raw_bits >= frame.locals ||
      prefix.operands[0].raw_bits != load.operands[0].raw_bits) return false;
  if (!SelectFirstArm(body, frame.registers, dispatch, path->allocation)) return false;
  prefix = {.opcode = abc::Opcode::kNOP, .size = prefix.size};
  return true;
}

std::optional<InitialFrameEntry> FindInitialFrameEntry(
    const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  return TraceEntry(body, locals, frame, nullptr);
}

std::optional<abc::CodeOffset> ProjectInvariantFrame(abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  using namespace analysis;
  const auto path = FindInitialFrameEntry(body, locals, frame);
  if (!path) return {};
  auto& code = body.instructions;
  const auto index = path->allocation;
  // A single straight-line initializer must overwrite the internal
  // allocation result before any use and cannot be entered midway. Reject
  // other frame observers even outside the first execution path.
  std::optional<std::size_t> initialized;
  bool string_value = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& op = code[i].decoded;
    const auto lifted = LiftLexicalInstruction(op, frame);
    if (i == index) {
      if (std::get<PushEnvironment>(lifted).slots != 1) return {};
    } else if (i > index && !initialized) {
      if (op.opcode == abc::Opcode::kNOP) continue;
      if (op.opcode == abc::Opcode::kLDA_STR_ID16) {
        string_value = true;
        continue;
      }
      const auto* store = std::get_if<LexicalStore>(&lifted);
      if (!string_value || !store || store->address.depth.value || store->address.slot.value ||
          !std::holds_alternative<Accumulator>(store->value)) return {};
      initialized = i;
    } else {
      const auto* error = std::get_if<LexicalError>(&lifted);
      if (!error || *error != LexicalError::kUnsupportedOpcode) return {};
    }
  }
  if (!initialized) return {};
  for (const auto& site : code) {
    if (site.branch_target && *site.branch_target > code[index].offset &&
        *site.branch_target <= code[*initialized].offset) return {};
  }
  // A first jump through a shared dispatcher can hide the dominance of
  // this initializer over later captures. Keep the original proof above:
  // the dispatch trace alone also admits register reloads in the prefix.
  FirstDispatch dispatch;
  const auto first = TraceEntry(body, locals, frame, &dispatch);
  auto& allocation = code[index].decoded;
  code[path->preheader].decoded = allocation;
  allocation = {.opcode = abc::Opcode::kNOP, .size = allocation.size};
  // After moving the allocation, check the actual accumulator overwrite
  // at the selected arm. Failure leaves the original dispatch intact.
  if (first && first->preheader == path->preheader && first->allocation == index &&
      dispatch.jump && dispatch.arm)
    SelectFirstArm(body, frame, dispatch);
  return code[index].offset;
}

namespace {
// Both forms seed the slot from the invocation frame. Only a proved
// derived binding may subsequently replace the seed with a fresh object.
std::optional<abc::CodeOffset> MoveInitialFrame(abc::MethodBody& body, const abc::FrameLayout& frame,
                                               const analysis::ActivationProof* derived) {
  using namespace analysis;
  if (!frame.this_value || frame.this_value->value < frame.locals || frame.this_value->value >= frame.registers)
    return {};
  FirstDispatch dispatch;
  const auto path = TraceEntry(body, frame.locals, frame.registers, &dispatch);
  if (!path || !dispatch.jump || !dispatch.arm) return {};
  auto& code = body.instructions;
  const auto allocation = path->allocation;
  std::optional<std::size_t> initialized;
  if (derived && code[allocation].offset != derived->allocation) return {};
  bool receiver = false, committed = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& op = code[i].decoded;
    const auto effect = LiftRegisterEffect(op, frame.registers);
    const auto* use = std::get_if<RegisterEffect>(&effect);
    if (!use) return {};
    if (use->write) {
      const auto* reg = std::get_if<abc::RegisterId>(&*use->write);
      if (reg && *reg == *frame.this_value) return {};
    }
    const auto lexical = LiftLexicalInstruction(op, frame.registers);
    if (i == allocation) {
      if (std::get<PushEnvironment>(lexical).slots != 1) return {};
    } else if (i > allocation && !initialized) {
      if (op.opcode == abc::Opcode::kNOP) continue;
      if (op.opcode == abc::Opcode::kLDA_V8 && op.operands[0].raw_bits == frame.this_value->value) {
        receiver = true;
        continue;
      }
      const auto* store = std::get_if<LexicalStore>(&lexical);
      if (!receiver || !store || store->address.depth.value || store->address.slot.value ||
          !std::holds_alternative<Accumulator>(store->value)) return {};
      initialized = i;
    } else if (derived && code[i].offset == derived->commit) {
      const auto* store = std::get_if<LexicalStore>(&lexical);
      if (!store || store->address.depth.value || store->address.slot.value ||
          !std::holds_alternative<Accumulator>(store->value)) return {};
      committed = true;
    } else if (const auto* read = std::get_if<LexicalLoad>(&lexical)) {
      if (i <= path->preheader || read->address.depth.value || read->address.slot.value) return {};
    } else {
      const auto* error = std::get_if<LexicalError>(&lexical);
      if (!error || *error != LexicalError::kUnsupportedOpcode) return {};
    }
  }
  if (!initialized || (derived && !committed)) return {};
  const auto first = code[allocation].offset;
  const auto last = code[*initialized].offset;
  const auto inside = [&](abc::CodeOffset target) { return target > first && target <= last; };
  for (const auto& site : code)
    if (site.branch_target && inside(*site.branch_target)) return {};
  for (const auto& handler : body.handlers)
    if (inside(handler.offset)) return {};
  for (const auto& region : body.tries)
    if (region.offset <= last && std::uint64_t{region.offset.value} + region.length > first.value) return {};
  if (!SelectFirstArm(body, frame.registers, dispatch)) return {};
  auto& push = code[allocation].decoded;
  code[path->preheader].decoded = push;
  push = {.opcode = abc::Opcode::kNOP, .size = push.size};
  return first;
}
}  // namespace

std::optional<abc::CodeOffset> ProjectReceiverFrame(abc::MethodBody& body, const abc::FrameLayout& frame) {
  return MoveInitialFrame(body, frame, nullptr);
}

bool ProjectDerivedFrame(abc::MethodBody& body, const abc::FrameLayout& frame,
                         const analysis::ActivationProof& proof) {
  if (!proof.may_repeat || proof.first_only.empty()) return false;
  // Only an initialized receiver guard or a nonthrowing local load may
  // lose its exceptional edge. Keep every instruction and normal edge
  // into the old handler. Never discard an enclosing catch around a call.
  if (!body.tries.empty()) {
    auto guards = proof.initialized_checks;
    std::ranges::sort(guards);
    if (!OutsideTry(body, [&](std::size_t i) {
          const auto& site = body.instructions[i];
          if (site.decoded.opcode == abc::Opcode::kLDA_V8) return false;
          if (!std::ranges::binary_search(guards, site.offset)) return true;
          const auto decoded = analysis::LiftSuperInstruction(site.decoded, frame.registers);
          const auto* check = std::get_if<analysis::SuperCheck>(&decoded);
          return !check || check->kind != analysis::SuperCheckKind::kRequireInitialized;
        })) return false;
  }
  if (!MoveInitialFrame(body, frame, &proof)) return false;
  body.tries.clear();
  body.handlers.clear();
  return true;
}
}  // namespace abcd::source
