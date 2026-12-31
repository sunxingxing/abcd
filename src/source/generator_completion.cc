// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_completion.h"
#include "abcd/abc/branch_encoding.h"
#include "abcd/abc/method_target.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <optional>
#include <vector>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/await_catch.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/transparent_rethrow.h"
#include "async_handlers.h"
#include "coroutine_layout.h"
#include "coroutine_try_index.h"
#include "generator_async_yield.h"
#include "generator_delegate_cleanup.h"
#include "generator_delegate_flow.h"
#include "generator_return_flow.h"
#include "register_copy_facts.h"
#include "../analysis/capture_flow.h"
#include "../analysis/yield_catch_graph.h"
#include "abcd/analysis/exception_ssa.h"
#include "method_timing.h"

namespace abcd::source {
const GeneratorDelegate* GeneratorDelegate::NestedAt(abc::CodeOffset pc) const {
  if (nested.empty()) return nullptr;
  const auto next = std::ranges::upper_bound(nested, pc, {}, [](const auto& item) { return item.origin.create; });
  if (next == nested.begin()) return nullptr;
  const auto& child = *std::prev(next);
  return pc < child.origin.continuation ? &child : nullptr;
}
namespace {
using abc::Opcode;
using Error = FunctionEmitError;
using Check = GeneratorCompletionCheck;
using analysis::kPendingCopy;
using analysis::kPendingSettlement;
void Require(bool value) { if (!value) throw Error::kKind; }
bool Op(const abc::BodyInstruction& site, Opcode op) { return site.decoded.opcode == op; }
abc::RegisterId Reg(const abc::BodyInstruction& site, std::size_t operand = 0) {
  Require(operand < site.decoded.operand_count &&
      site.decoded.operands[operand].kind == abc::OperandKind::kRegister &&
      site.decoded.operands[operand].raw_bits <= std::numeric_limits<std::uint32_t>::max());
  return {static_cast<std::uint32_t>(site.decoded.operands[operand].raw_bits)};
}
// Schema indices are instruction positions, not byte widths. Pinned:
// FunctionBuilder::{SuspendResumeExecution,HandleCompletion}, OH7 frontend.
enum ResumeStep : std::size_t {
  kSuspend, kStateForValue, kResume, kStoreResult, kStateForMode, kMode, kStoreMode,
  kDispatch
};
enum YieldPrefixStep : std::size_t {
  kLoadYieldDone, kSaveYieldDone, kCreateYieldResult
};
constexpr std::size_t kPreservingTailSize = 2; // Load payload, then complete.
// Pinned AsyncGeneratorFunctionBuilder::{ImplicitReturn,DirectReturn,CleanUp}:
// instruction positions, not encoded byte widths or guessed source returns.
enum AsyncExitStep : std::size_t {
  kImplicitValue, kSaveExitValue, kCanSuspend, kSaveCanSuspend, kExitState,
  kExitComplete, kResolveExit, kExitReturn, kAsyncExitSize
};
enum AsyncExplicitSettlementStep : std::size_t {
  kExplicitState, kExplicitComplete, kExplicitDone, kSaveExplicitDone,
  kResolveExplicit, kReturnExplicit, kExplicitSettlementSize
};
enum AsyncCatchStep : std::size_t {
  kSaveException, kCatchState, kCatchComplete, kExceptionValue, kRejectExit,
  kCatchReturn, kAsyncCatchSize
};
enum class ProtocolPart : std::uint8_t {
  kSource, kResume, kYieldPrefix, kNextTransfer, kDelegateSave, kDelegateReload,
  kDelegatePredicate, kDelegateBranch, kPayloadCopy, kDelegateTerminal, kAsyncBareReturn
};
bool ProjectedReturn(ProtocolPart part) {
  return part == ProtocolPart::kDelegateSave || part == ProtocolPart::kDelegateReload ||
      part == ProtocolPart::kDelegatePredicate || part == ProtocolPart::kDelegateBranch ||
      part == ProtocolPart::kPayloadCopy || part == ProtocolPart::kDelegateTerminal;
}
struct ResumeRegion {
  analysis::YieldRegion origin;
  // The physical protocol end and the NEXT destination can differ. An
  // adjacent result reload may also receive a predecessor that never suspended.
  std::size_t return_body, cleanup, protocol_size;
  std::optional<std::size_t> continuation_reload;
  // Equality reads whose integer operand must be proved in original SSA.
  std::optional<std::size_t> return_test, throw_test;
  // If NEXT has no payload reload, this removed accumulator definition
  // cannot be observed by any retained instruction.
  std::optional<std::size_t> discarded_accumulator;
  std::optional<std::size_t> next_transfer;
  bool reads_cleanup_mode = false;
  bool has_local_handler = false;
  bool handler_at_cleanup_entry = false;
  bool captures_return_test = false;
  std::size_t throw_copies = 0;
};
struct AsyncCleanup {
  AsyncYieldReturnCorridor sites;
  std::size_t yield;
  ResumeRegion resume;
};
struct ResumeSlots { abc::RegisterId result, mode; };
ResumeSlots ResumePrefix(const abc::MethodBody& body, std::size_t begin,
    abc::RegisterId state, const abc::FrameLayout& frame, GeneratorCompletionFailure& failure,
    bool synchronous = false) {
  Require(begin <= body.instructions.size() && kDispatch <= body.instructions.size() - begin);
  failure = {Error::kKind, Check::kResumePrefix, body.instructions[begin].offset};
  const auto at = [&](ResumeStep step) -> const auto& { return body.instructions[begin + step]; };
  Require(Op(at(kSuspend), Opcode::kSUSPENDGENERATOR_V8) && Reg(at(kSuspend)) == state);
  for (auto step : {kStateForValue, kStateForMode})
    Require(Op(at(step), Opcode::kLDA_V8) && Reg(at(step)) == state);
  Require(Op(at(kResume), Opcode::kRESUMEGENERATOR) && Op(at(kMode), Opcode::kGETRESUMEMODE) &&
      Op(at(kStoreResult), Opcode::kSTA_V8) && Op(at(kStoreMode), Opcode::kSTA_V8));
  const auto result = Reg(at(kStoreResult)), mode = Reg(at(kStoreMode));
  failure = {Error::kKind, Check::kResumeSlots, at(kStoreMode).offset};
  Require(result != mode && result != state && (synchronous || mode != state) && result.value < frame.locals && mode.value < frame.locals);
  return {result, mode};
}
struct AsyncInitialResume {
  std::size_t suspend, continuation;
  std::array<std::optional<abc::RegisterId>, 2> slots;
};
bool CompletesAsyncGenerator(std::span<const abc::BodyInstruction> code, std::size_t load,
    abc::RegisterId state) {
  if (!Op(code[load], Opcode::kLDA_V8) || Reg(code[load]) != state) return false;
  return analysis::UpdatesGeneratorState(code[load + 1].decoded, analysis::GeneratorState::kCompleted);
}

// The pinned builder uses the same DirectReturn protocol for a bare return
// and the implicit fallthrough. Its position in the method is irrelevant.
bool ReadsBareAsyncExit(std::span<const abc::BodyInstruction> code, std::size_t exit,
    abc::RegisterId state, const abc::FrameLayout& frame) {
  const auto at = [&](AsyncExitStep step) -> const auto& { return code[exit + step]; };
  if (!Op(at(kImplicitValue), Opcode::kLDUNDEFINED) || !Op(at(kSaveExitValue), Opcode::kSTA_V8) ||
      !Op(at(kCanSuspend), Opcode::kLDTRUE) || !Op(at(kSaveCanSuspend), Opcode::kSTA_V8) ||
      !CompletesAsyncGenerator(code, exit + kExitState, state) ||
      !Op(at(kResolveExit), Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8) || !Op(at(kExitReturn), Opcode::kRETURN)) return false;
  const auto value = Reg(at(kSaveExitValue)), flag = Reg(at(kSaveCanSuspend));
  return value != flag && value != state && flag != state && value.value < frame.locals && flag.value < frame.locals &&
      Reg(at(kResolveExit)) == state && Reg(at(kResolveExit), 1) == value && Reg(at(kResolveExit), 2) == flag;
}

// Pinned AsyncGeneratorFunctionBuilder::ExplicitReturn owns an await whose
// resume value is settled as done regardless of mode. This is a distinct
// protocol from AwaitRegion and cannot become a source AwaitExpr.
std::optional<std::size_t> ExplicitAsyncExit(const abc::MethodBody& body, std::size_t first,
    std::size_t handler, abc::RegisterId state, const abc::FrameLayout& frame) {
  const auto& code = body.instructions;
  constexpr std::array<Opcode, kExplicitSettlementSize> settlement{
      Opcode::kLDA_V8, Opcode::kSETGENERATORSTATE_IMM8,
      Opcode::kLDTRUE, Opcode::kSTA_V8, Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8, Opcode::kRETURN};
  // ResumeStep starts at Suspend. ExplicitReturn may leave the unused mode
  // in the accumulator, as in optimized ABC, so the last store is optional.
  constexpr std::size_t kAwaitPrefix = 1;
  constexpr std::array<Opcode, kAwaitPrefix + kStoreMode> resume{
      Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8, Opcode::kSUSPENDGENERATOR_V8,
      Opcode::kLDA_V8, Opcode::kRESUMEGENERATOR, Opcode::kSTA_V8, Opcode::kLDA_V8, Opcode::kGETRESUMEMODE};
  if (handler - first < settlement.size() + resume.size()) return {};
  const auto done = handler - settlement.size();
  for (std::size_t s = 0; s < settlement.size(); ++s)
    if (!Op(code[done + s], settlement[s])) return {};
  if (!CompletesAsyncGenerator(code, done + kExplicitState, state)) return {};
  const auto flag = Reg(code[done + kSaveExplicitDone]);
  const auto& resolve = code[done + kResolveExplicit];
  const auto value = Reg(resolve, 1);
  if (Reg(resolve) != state || Reg(resolve, 2) != flag || flag == state || value == state ||
      value == flag || flag.value >= frame.locals || value.value >= frame.locals) return {};
  const bool stores_mode = Op(code[done - 1], Opcode::kSTA_V8);
  if (stores_mode && (handler - first == settlement.size() + resume.size() ||
      Reg(code[done - 1]) == value || Reg(code[done - 1]) == state ||
      Reg(code[done - 1]).value >= frame.locals)) return {};
  const auto begin = done - resume.size() - stores_mode;
  for (std::size_t s = 0; s < resume.size(); ++s)
    if (!Op(code[begin + s], resume[s])) return {};
  if (Reg(code[begin]) != state) return {};
  for (auto s : {kSuspend, kStateForValue, kStateForMode})
    if (Reg(code[begin + kAwaitPrefix + s]) != state) return {};
  if (Reg(code[begin + kAwaitPrefix + kStoreResult]) != value) return {};
  return begin;
}
AsyncInitialResume AsyncEntryResume(const abc::MethodBody& body, std::size_t begin,
    abc::RegisterId state, const abc::FrameLayout& frame, abc::ProfileId profile,
    GeneratorCompletionFailure& failure) {
  using namespace analysis;
  const auto& code = body.instructions;
  auto suspend = begin;
  bool local_accumulator = false, undefined = false;
  for (; suspend < code.size() && !Op(code[suspend], Opcode::kSUSPENDGENERATOR_V8); ++suspend) {
    const auto& site = code[suspend];
    failure = {Error::kKind, Check::kPrelude, site.offset};
    const auto lifted = LiftSemanticInstruction(site, profile, frame.registers, &frame);
    const auto* operation = std::get_if<SemanticInstruction>(&lifted);
    Require(operation && abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kFallthrough &&
        operation->effects.normal == LanguageEffect::kNone &&
        operation->effects.before_throw == LanguageEffect::kNone &&
        operation->effects.exceptional == ExceptionalCompletion::kImpossible);
    const auto& registers = operation->effects.normal_registers;
    // The removed CREATE/STA leaves its private object in the accumulator.
    // Retained frame preparation may use only an accumulator it defined.
    if (!local_accumulator)
      for (const auto& slot : std::span(registers.reads).first(registers.read_count))
        Require(!std::holds_alternative<Accumulator>(slot));
    const auto& write = registers.write;
    if (!write) continue;
    if (const auto* slot = std::get_if<abc::RegisterId>(&*write)) {
      Require(slot->value < frame.locals && *slot != state);
      continue;
    }
    local_accumulator = true;
    const auto* assignment = std::get_if<ScalarAssignment>(&operation->operation);
    const auto* scalar = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
    const auto* special = scalar ? std::get_if<SpecialValue>(scalar) : nullptr;
    undefined = special && *special == SpecialValue::kUndefined;
  }
  Require(suspend < code.size());
  failure = {Error::kKind, Check::kResumePrefix, code[suspend].offset};
  Require(undefined && Reg(code[suspend]) == state);
  auto i = suspend + 1;
  const auto read = [&](Opcode opcode) {
    Require(i < code.size());
    failure = {Error::kKind, Check::kResumePrefix, code[i].offset};
    Require(Op(code[i], Opcode::kLDA_V8) && Reg(code[i]) == state);
    ++i;
    Require(i < code.size() && Op(code[i], opcode));
    ++i;
    if (i >= code.size() || !Op(code[i], Opcode::kSTA_V8)) return std::optional<abc::RegisterId>{};
    const auto slot = Reg(code[i++]);
    Require(slot.value < frame.locals && slot != state);
    return std::optional{slot};
  };
  const auto result = read(Opcode::kRESUMEGENERATOR), mode = read(Opcode::kGETRESUMEMODE);
  Require(!result || !mode || result != mode);
  return {suspend, i, {result, mode}};
}
// HandleCompletion emits its preserving tail even after Compile(finalizer)
// returned/threw. Reachability is confined to this owned RETURN corridor;
// external entries are rejected separately. Borrow original instruction edges
// and the shared raw graph for internal catches, without slicing the body.
std::vector<std::uint8_t> ReachableCleanup(const abc::MethodBody& body,
    std::size_t begin, std::size_t count, std::uint64_t registers,
    const analysis::ExceptionFlow* original, bool captures_return_test,
    std::optional<std::size_t> settlement = {}, std::span<const std::uint8_t> pending_copies = {}) {
  enum class Accumulator : std::uint8_t { kUnseen, kDefined, kUndefined };
  constexpr std::size_t kVisits = 2; // Unseen -> Defined -> Undefined, never back.
  const auto end = begin + count;
  std::vector<std::uint8_t> retained(count);
  std::vector<Accumulator> incoming(count, Accumulator::kUnseen);
  std::vector<std::size_t> queue;
  queue.reserve(kVisits * count);
  const auto add = [&](std::size_t target, Accumulator value) {
    Require(target >= begin && target < end);
    auto& prior = incoming[target - begin];
    if (prior == Accumulator::kUnseen || (prior == Accumulator::kDefined && value == Accumulator::kUndefined)) {
      prior = value;
      queue.push_back(target);
    }
  };
  add(begin, Accumulator::kUndefined);
  for (std::size_t head = 0; head < queue.size(); ++head) {
    const auto i = queue[head];
    if (i == settlement) {
      retained[i - begin] = 1;
      continue;
    }
    const auto& site = body.instructions[i];
    const auto access = abc::GetRegisterAccesses(site.decoded, registers);
    const auto* known = std::get_if<abc::RegisterAccesses>(&access); Require(known != nullptr);
    const bool removed = !pending_copies.empty() && pending_copies[i];
    Require(removed || incoming[i - begin] == Accumulator::kDefined || !known->accumulator_read ||
        (i == begin && captures_return_test));
    retained[i - begin] = 1;
    const auto out = !removed && known->accumulator_write ? Accumulator::kDefined : incoming[i - begin];
    if (original) {
      using enum analysis::ExceptionPhase;
      const auto& before = original->nodes[OriginalNode(*original, i, kBefore).value];
      for (std::size_t edge = 0; edge < before.successor_count; ++edge) {
        const auto& arc = before.successors[edge];
        const auto& target = original->nodes[arc.target.value];
        if (arc.kind == analysis::ExceptionArcKind::kException) {
          Require(target.phase == kCatch);
          // A catch receives the thrown value even when no normal commit exists.
          if (target.instruction.value >= begin && target.instruction.value < end)
            add(target.instruction.value, Accumulator::kDefined);
          continue;
        }
        Require(target.phase == kCommit && target.instruction.value == i);
        for (std::size_t next = 0; next < target.successor_count; ++next) {
          const auto& destination = original->nodes[target.successors[next].target.value];
          Require(destination.phase == kBefore);
          add(destination.instruction.value, out);
        }
      }
      continue;
    }
    const auto transfer = abc::GetControlTransfer(site.decoded.opcode);
    Require(transfer.has_value());
    if (*transfer == abc::ControlTransfer::kReturn || *transfer == abc::ControlTransfer::kThrow) continue;
    if (*transfer != abc::ControlTransfer::kJump) add(i + 1, out);
    if (*transfer == abc::ControlTransfer::kJump || *transfer == abc::ControlTransfer::kBranch) {
      Require(site.branch_target.has_value());
      const auto first = body.instructions.begin() + begin;
      const auto last = body.instructions.begin() + end;
      const auto target = std::lower_bound(first, last, *site.branch_target,
          [](const auto& candidate, auto pc) { return candidate.offset < pc; });
      Require(target != last && target->offset == *site.branch_target);
      add(static_cast<std::size_t>(target - body.instructions.begin()), out);
    }
  }
  return retained;
}
}  // namespace
ResumeModeTest ReadResumeModeTest(const abc::MethodBody& body, std::size_t begin,
    abc::RegisterId result, abc::RegisterId resume_mode, const abc::FrameLayout& frame,
    analysis::CoroutineResumeMode expected, std::span<const abc::CodeOffset> redundant,
    std::optional<abc::RegisterId> preserved_state) {
  using namespace analysis;
  const auto& code = body.instructions;
  auto i = begin;
  for (; i < code.size(); ++i) {
    if (std::ranges::binary_search(redundant, code[i].offset)) continue;
    const auto lifted = LiftScalarInstruction(code[i].decoded, frame.registers);
    const auto* assignment = std::get_if<ScalarAssignment>(&lifted);
    Require(assignment != nullptr);
    if (const auto* equal = std::get_if<BinaryExpression>(&assignment->expression)) {
      const auto* mode = std::get_if<abc::RegisterId>(&equal->left);
      Require(equal->op == BinaryOperator::kEqual && mode && *mode == resume_mode &&
          std::holds_alternative<Accumulator>(equal->right) &&
          std::holds_alternative<Accumulator>(assignment->destination));
      break;
    }
    const auto* value = std::get_if<ScalarValue>(&assignment->expression);
    Require(value && assignment->completion == CompletionEffect::kNormal &&
        (std::holds_alternative<IntegerLiteral>(*value) || std::holds_alternative<Accumulator>(*value) ||
         std::holds_alternative<abc::RegisterId>(*value)));
    if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination))
      Require(reg->value < frame.locals && *reg != result && *reg != resume_mode &&
          *reg != preserved_state);
  }
  Require(i > begin && i < code.size());
  auto branch = i + 1;
  while (branch < code.size() && std::ranges::binary_search(redundant, code[branch].offset)) ++branch;
  Require(branch < code.size() && code[branch].branch_target.has_value());
  const auto condition = LiftBranchCondition(code[branch].decoded);
  const auto* predicate = std::get_if<UnaryExpression>(&condition);
  Require(predicate && predicate->op == UnaryOperator::kFalseOrZero);
  const auto& direct = code[begin].decoded;
  const bool immediate = i == begin + 1 && direct.opcode == Opcode::kLDAI_IMM32 &&
      direct.operand_count == 1 && direct.operands[0].kind == abc::OperandKind::kImmediate &&
      direct.operands[0].raw_bits == static_cast<std::uint32_t>(expected);
  return {begin, i, branch, immediate ? std::nullopt : std::optional{i}};
}
namespace {
ResumeRegion Resume(const abc::MethodBody& body, std::size_t begin,
    abc::RegisterId state, const abc::FrameLayout& frame, GeneratorCompletionFailure& failure) {
  const auto& code = body.instructions;
  const auto slots = ResumePrefix(body, begin, state, frame, failure, true);
  failure = {Error::kKind, Check::kResumeDispatch, code[begin].offset};
  const auto returns = ReadResumeModeTest(body, begin + kDispatch, slots.result, slots.mode,
      frame, analysis::CoroutineResumeMode::kReturn);
  const auto target = std::lower_bound(code.begin() + returns.branch + 1, code.end(), *code[returns.branch].branch_target,
      [](const auto& site, auto pc) { return site.offset < pc; });
  Require(target != code.end() && target->offset == *code[returns.branch].branch_target);
  const auto throw_begin = static_cast<std::size_t>(target - code.begin());
  Require(throw_begin - (returns.branch + 1) >= kPreservingTailSize);
  const auto throws = ReadResumeModeTest(body, throw_begin, slots.result, slots.mode,
      frame, analysis::CoroutineResumeMode::kThrow);
  // The THROW route may transport frame slots before the preserving load.
  // The original use and equality proofs decide whether they can disappear.
  const auto throw_copies = throws.branch + 1;
  auto throw_payload = throw_copies;
  for (; throw_payload < code.size(); ++throw_payload) {
    const auto lifted = analysis::LiftScalarInstruction(code[throw_payload].decoded, frame.registers);
    const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted);
    const auto* source = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
    const auto* destination = assignment ? std::get_if<abc::RegisterId>(&assignment->destination) : nullptr;
    if (!source || !destination || assignment->completion != analysis::CompletionEffect::kNormal ||
        !std::holds_alternative<abc::RegisterId>(*source)) break;
    Require(destination->value < frame.locals && *destination != slots.result);
  }
  Require(code.size() - throw_payload >= kPreservingTailSize);
  const auto protocol_end = throw_payload + kPreservingTailSize;
  const auto next_pc = *code[throws.branch].branch_target;
  auto next = code.begin() + protocol_end;
  const bool adjacent = next != code.end() && next->offset == next_pc;
  if (!adjacent) {
    next = std::lower_bound(code.begin(), code.end(), next_pc,
        [](const auto& site, auto pc) { return site.offset < pc; });
    Require(next != code.end() && next->offset == next_pc);
    Require(next < code.begin() + begin || next >= code.begin() + protocol_end);
  }
  for (const auto i : {throw_begin - kPreservingTailSize, throw_payload})
    Require(Op(code[i], Opcode::kLDA_V8) && Reg(code[i]) == slots.result);
  Require(Op(code[throw_begin - 1], Opcode::kRETURN) && Op(code[protocol_end - 1], Opcode::kTHROW_PREF_NONE));
  analysis::YieldRegion region{{}, code[begin].offset, code[begin + kResume].offset,
      code[begin + kStoreResult].offset, code[begin + kMode].offset, code[begin + kStoreMode].offset,
      next_pc, state, {}, slots.result, slots.mode, code[throws.branch].offset,
      code[protocol_end - 1].offset};
  const auto cleanup = throw_begin - (returns.branch + 1) - kPreservingTailSize;
  if (cleanup) region.return_route = analysis::YieldReturnRoute{code[returns.branch].offset,
      code[returns.branch + 1].offset, code[throw_begin - kPreservingTailSize].offset, code[throw_begin - 1].offset};
  const bool reload = adjacent && Op(*next, Opcode::kLDA_V8) && Reg(*next) == slots.result;
  ResumeRegion resume{region, returns.branch + 1 - begin, cleanup, protocol_end - begin,
      reload ? std::optional{protocol_end} : std::nullopt,
      returns.value_proof, throws.value_proof, reload ? std::nullopt : std::optional{throws.branch - 1},
      adjacent ? std::nullopt : std::optional{throws.branch}};
  resume.throw_copies = throw_payload - throw_copies;
  return resume;
}
void ProjectNextTransfer(abc::DecodedInstruction& instruction) {
  // ModeTest admits the accumulator-only JEQZ forms. The certified NEXT
  // edge uses the same signed displacement and no longer reads the mode test.
  switch (instruction.opcode) {
    case Opcode::kJEQZ_IMM8: instruction.opcode = Opcode::kJMP_IMM8; break;
    case Opcode::kJEQZ_IMM16: instruction.opcode = Opcode::kJMP_IMM16; break;
    case Opcode::kJEQZ_IMM32: instruction.opcode = Opcode::kJMP_IMM32; break;
    default: Require(false);
  }
  instruction.conditional = false;
  instruction.accumulator_read = false;
}
struct YieldProtocol {
  std::size_t prefix, suspend;
  ResumeRegion resume;
  std::pair<std::size_t, std::size_t> ThrowCopies() const {
    const auto end = suspend + resume.protocol_size - kPreservingTailSize;
    return {end - resume.throw_copies, end};
  }
};
analysis::ExceptionFlow ReadOriginalFlow(const abc::MethodBody& body, const abc::FrameLayout& frame,
    abc::ProfileId profile, GeneratorCompletionFailure& failure,
    analysis::ExceptionDispatch* dispatch, analysis::NormalFlow* normal = nullptr) {
  using namespace analysis;
  // Original register/suspend correspondence also needs private operands
  // and their throw edges. Binding those names remains a separate source gate.
  auto built = BuildCaptureFlow(body, profile, frame.registers, &frame, dispatch,
      PrivateNameUse::kObserve, normal);
  if (const auto* error = std::get_if<SemanticFailure>(&built)) {
    failure.pc = error->pc;
    const auto* ssa_error = std::get_if<SsaError>(&error->ssa_cause);
    if (error->kind == SemanticError::kResourceLimit || (ssa_error && *ssa_error == SsaError::kWorkLimit))
      throw Error::kResourceLimit;
  }
  if (const auto* error = std::get_if<FlowFailure>(&built); error && error->kind == FlowError::kResourceLimit)
    throw Error::kResourceLimit;
  if (const auto* error = std::get_if<DispatchFailure>(&built); error && error->kind == DispatchError::kResourceLimit)
    throw Error::kResourceLimit;
  auto* flow = std::get_if<ExceptionFlow>(&built);
  Require(flow != nullptr);
  return std::move(*flow);
}
analysis::ExceptionSsa ReadOriginalRegisters(const analysis::ExceptionFlow& flow,
    const abc::FrameLayout& frame) {
  using namespace analysis;
  auto renamed = ExceptionSsa::Build(flow, frame.registers);
  auto* ssa = std::get_if<ExceptionSsa>(&renamed);
  if (!ssa) {
    std::visit([](const auto& error) {
      using T = std::decay_t<decltype(error)>;
      if constexpr (std::is_same_v<T, RegisterUseFailure>) {
        if (error.kind == RegisterUseError::kResourceLimit || error.kind == RegisterUseError::kWorkLimit)
          throw Error::kResourceLimit;
      } else if constexpr (requires { T::kResourceLimit; }) {
        if (error == T::kResourceLimit) throw Error::kResourceLimit;
        if constexpr (requires { T::kWorkLimit; })
          if (error == T::kWorkLimit) throw Error::kResourceLimit;
      }
    }, renamed);
    Require(false);
  }
  return std::move(*ssa);
}

void VerifyOriginalConstant(const abc::MethodBody& body, const analysis::ExceptionFlow& flow,
    const analysis::ExceptionSsa& ssa, std::optional<std::size_t> compare,
    std::variant<analysis::CoroutineResumeMode, abc::RegisterId> expected, std::uint8_t fact,
    std::span<std::uint8_t> visited, std::vector<analysis::SsaValueId>& pending,
    GeneratorCompletionFailure& failure) {
  using namespace analysis;
  if (!compare) return;
  const auto values = ssa.Values();
  const auto node = [&](std::size_t site, ExceptionPhase phase) { return OriginalNode(flow, site, phase); };
  const auto read = [&](std::size_t site, const auto& slot) -> std::optional<SsaValueId> {
    for (const auto& item : ssa.Reads(node(site, ExceptionPhase::kBefore))) {
      const auto* actual = std::get_if<std::decay_t<decltype(slot)>>(&values[item.value.value].slot);
      if (!actual) continue;
      if constexpr (std::is_same_v<std::decay_t<decltype(slot)>, abc::RegisterId>)
        if (*actual != slot) continue;
      return item.value;
    }
    return {};
  };
  const auto queue = [&](SsaValueId value) {
    if (visited[value.value] & fact) return;
    visited[value.value] |= fact;
    pending.push_back(value);
  };
  const auto* done = std::get_if<abc::RegisterId>(&expected);
  const auto input = done ? read(*compare, *done) : read(*compare, Accumulator{});
  if (done) Require(input.has_value());
  if (!input) return; // The entire test is unreachable in the raw graph.
  failure = {Error::kKind, done ? Check::kYield : Check::kModeConstant, body.instructions[*compare].offset};
  pending.clear();
  queue(*input);
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto value = pending[i];
    const auto& origin = values[value.value].origin;
    if (const auto* definition = std::get_if<InstructionValue>(&origin)) {
      const auto& commit = flow.nodes[definition->instruction.value];
      Require(commit.phase == ExceptionPhase::kCommit);
      const auto& operation = flow.instructions[commit.instruction.value].operation;
      const auto* assignment = std::get_if<ScalarAssignment>(&operation);
      const auto* operand = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      Require(operand != nullptr);
      if (const auto* integer = std::get_if<IntegerLiteral>(operand)) {
        const auto* mode = std::get_if<CoroutineResumeMode>(&expected);
        Require(mode && integer->value == static_cast<std::int32_t>(*mode));
        continue;
      }
      if (const auto* literal = std::get_if<SpecialValue>(operand)) {
        Require(done && *literal == SpecialValue::kFalse);
        continue;
      }
      std::optional<SsaValueId> source;
      if (const auto* reg = std::get_if<abc::RegisterId>(operand)) source = read(commit.instruction.value, *reg);
      else if (std::holds_alternative<Accumulator>(*operand)) source = read(commit.instruction.value, Accumulator{});
      Require(source.has_value());
      queue(*source);
    } else {
      const auto inputs = ssa.Inputs(value);
      Require(std::holds_alternative<PhiValue>(origin) && !inputs.empty());
      for (const auto& incoming : inputs) queue(incoming.value);
    }
  }
}

template<class Visible, class Erased, class Recover = std::nullptr_t>
void VerifyRetainedRegisterUses(const analysis::ExceptionFlow& flow,
    const analysis::ExceptionSsa& ssa, std::span<std::uint8_t> visited,
    std::vector<analysis::SsaValueId>& pending, std::uint8_t seen, Visible visible,
    Erased erased, GeneratorCompletionFailure& failure, Recover recover = nullptr,
    std::span<const analysis::CompletionEdge> replaced_exceptions = {}) {
  using namespace analysis;
  failure = {Error::kKind, Check::kErasedDefinition, {}};
  pending.clear();
  const auto queue = [&](SsaValueId value) {
    if (visited[value.value] & seen) return;
    visited[value.value] |= seen;
    pending.push_back(value);
  };
  // A retained copy is an original read. Follow Phi inputs so that a
  // deleted definition is also checked on each retained exceptional use.
  for (const auto& use : ssa.AllReads()) {
    if (visible(flow.nodes[use.instruction.value].instruction.value, use)) queue(use.value);
  }
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto value = pending[i];
    if (erased(value)) {
      const auto definition = std::get<InstructionValue>(ssa.Values()[value.value].origin);
      const auto site = flow.nodes[definition.instruction.value].instruction.value;
      if constexpr (!std::is_same_v<Recover, std::nullptr_t>) {
        if (recover(value, site)) {
          for (const auto& use : ssa.Reads(OriginalNode(flow, site, analysis::ExceptionPhase::kBefore))) queue(use.value);
          continue;
        }
      }
      failure.pc = flow.instructions[site].pc;
      throw Error::kKind;
    }
    for (const auto& input : ssa.Inputs(value)) {
      if (!replaced_exceptions.empty()) {
        const auto* edge = std::get_if<SsaEdge>(&input.edge);
        if (edge && std::ranges::binary_search(replaced_exceptions, CompletionEdge{{edge->source.value}, edge->successor}))
          continue;
      }
      queue(input.value);
    }
  }
}

// Pinned JSAsyncGeneratorObject::AsyncGeneratorResolve settles an intrinsic
// iterator result and returns undefined even if resuming a queued request
// leaves a pending exception. The interpreter and lowering check the returned
// tag. With resource failures excluded, a settlement of the proved generator
// has no local language exception edge, including inside a source try.
void VerifyBareAsyncExits(const abc::MethodBody& body, const analysis::ExceptionFlow& original,
    const analysis::ExceptionSsa& ssa, std::size_t state_store,
    std::span<const analysis::CompletedAsyncExit> exits, GeneratorCompletionFailure& failure) {
  using namespace analysis;
  const auto state_value = ssa.Write(OriginalNode(original, state_store, ExceptionPhase::kCommit));
  Require(state_value.has_value());
  for (const auto interval : exits) {
    const auto exit = interval.first.value;
    const auto resolve = OriginalNode(original, exit + kResolveExit, ExceptionPhase::kBefore);
    if (ssa.Reads(resolve).empty()) continue;
    for (auto step : {kExitState, kResolveExit}) {
      failure = {Error::kKind, Check::kStateDefinition, body.instructions[exit + step].offset};
      const auto reads = ssa.Reads(OriginalNode(original, exit + step, ExceptionPhase::kBefore));
      Require(std::ranges::find(reads, *state_value, &SsaRead::value) != reads.end());
    }
  }
}

// Each folded interval owns its transfers and commits. Catch and normal
// entries use the original topology, including VM-only internal handlers.
void MarkDelegateDefinitions(const abc::MethodBody& body, const analysis::ExceptionFlow& original,
    const analysis::ExceptionSsa& ssa, std::span<const GeneratorDelegate> delegates,
    abc::RegisterId state, std::optional<analysis::SsaValueId> state_definition,
    std::span<std::uint8_t> visited, std::uint8_t erased,
    GeneratorCompletionFailure& failure, std::span<const GeneratorOrigin> origins, std::span<const ProtocolPart> protocol,
    std::span<const YieldProtocol> yields = {}) {
  using namespace analysis;
  const auto values = ssa.Values();
  const auto node = [&](std::size_t site, ExceptionPhase phase) {
    return OriginalNode(original, site, phase);
  };
  if (std::ranges::any_of(delegates, [](const auto& item) {
        return std::holds_alternative<DelegateErasedDefinitions>(*item.origin.private_registers);
      })) {
    const auto entry = [&](abc::CodeOffset target) -> const GeneratorDelegate* {
      const auto after = std::upper_bound(delegates.begin(), delegates.end(), target,
          [](auto pc, const auto& item) { return pc < item.origin.create; });
      if (after == delegates.begin()) return nullptr;
      const auto& item = *std::prev(after);
      if (const auto* nested = item.NestedAt(target); nested && nested->origin.create < target) return nested;
      // A retained NEXT reload is still private in the raw interval.
      return item.origin.create < target && target < body.instructions[item.end].offset ? &item : nullptr;
    };
    const auto check_entry = [&](std::size_t site, abc::CodeOffset target) {
      if (const auto* owner = entry(target); owner && (site < owner->begin || site >= owner->end)) {
        failure = {Error::kKind, Check::kProjection, body.instructions[site].offset};
        throw Error::kKind;
      }
    };
    for (std::size_t site = 0; site < body.instructions.size(); ++site) {
      if (const auto target = body.instructions[site].branch_target) check_entry(site, *target);
      const auto& before = original.nodes[node(site, ExceptionPhase::kBefore).value];
      if (before.exception && before.exception->target) check_entry(site, before.exception->target->handler_pc);
    }
  }
  const auto projected_delegate = [](const auto& delegate) {
    return std::holds_alternative<DelegateErasedDefinitions>(*delegate.origin.private_registers);
  };
  for (const auto& delegate : delegates) {
    const bool project = projected_delegate(delegate);
    for (auto i = delegate.begin; i < delegate.end; ++i) {
      failure = {Error::kKind, Check::kStateDefinition, body.instructions[i].offset};
      // Synchronous projected delegates verify actual coroutine operands
      // in VerifyResumeRegisters. Other reads may use a recycled local.
      if (!project || delegate.origin.execution != YieldExecution::kSynchronous) {
        for (const auto& use : ssa.Reads(node(i, ExceptionPhase::kBefore))) {
          const auto* slot = std::get_if<abc::RegisterId>(&values[use.value.value].slot);
          if (slot && *slot == state && use.value != state_definition)
            Require(!origins.empty() && origins[use.value.value].kind == GeneratorOriginKind::kGenerator);
        }
      }
      // Ordinary nested yields own their own erasure and retained-use proof.
      while (!yields.empty() && yields.front().suspend + yields.front().resume.protocol_size <= i)
        yields = yields.subspan(1);
      if (!yields.empty() && delegate.begin < yields.front().prefix && yields.front().prefix <= i &&
          yields.front().suspend + yields.front().resume.protocol_size <= delegate.end) continue;
      // Async cleanup suspensions have an independent await/yield proof.
      // Their projected resume definitions are not iterator machinery.
      if (const auto& route = delegate.origin.return_route; route &&
          delegate.origin.execution == YieldExecution::kAsynchronous &&
          body.instructions[i].offset >= route->cleanup && body.instructions[i].offset < route->payload &&
          (protocol[i] == ProtocolPart::kResume || protocol[i] == ProtocolPart::kNextTransfer)) continue;
      if (!project || (delegate.origin.return_route && protocol[i] == ProtocolPart::kSource)) continue;
      if (const auto id = ssa.Write(node(i, ExceptionPhase::kCommit))) {
        // Native yield supplies the same completed value in acc. Every
        // other definition removed by delegation has to be unobservable.
        if (std::holds_alternative<Accumulator>(values[id->value].slot)) {
          const auto* nested = delegate.NestedAt(body.instructions[i].offset);
          if (i + 1 == delegate.end || (nested && i + 1 == nested->end)) continue;
        }
        visited[id->value] |= erased;
      }
    }
  }
}

// Prove the removed copies together. A copy on a removed resume or close
// tail cannot establish an equality for another copy on that path.
std::vector<std::uint8_t> ProveGeneratorTransports(
    const analysis::NormalFlow& normal, const analysis::ExceptionFlow& original,
    std::uint32_t registers, std::span<const GeneratorDelegate> delegates,
    std::span<const std::uint8_t> retained, std::span<const ProtocolPart> protocol,
    std::span<const std::uint8_t> transport,
    const YieldProtocol* entry = nullptr, std::span<const YieldProtocol> yields = {}) {
  const auto size = original.instructions.size();
  std::vector<std::uint8_t> selected(size);
  for (const auto& item : delegates) {
    if (!std::holds_alternative<analysis::DelegateErasedDefinitions>(*item.origin.private_registers)) continue;
    for (auto i = item.begin; i < item.end; ++i) {
      selected[i] = IsScalarTransport(original, i);
    }
  }
  if (entry) {
    const auto select_throw = [&](const YieldProtocol& item) {
      const auto [begin, end] = item.ThrowCopies();
      for (auto i = begin; i < end; ++i) {
        selected[i] = true;
      }
    };
    select_throw(*entry);
    for (const auto& item : yields) select_throw(item);
  }
  std::vector<std::uint8_t> preserved;
  if (!retained.empty()) {
    preserved.resize(size);
    for (std::size_t i = 0; i < size; ++i) {
      preserved[i] = retained[i] && protocol[i] == ProtocolPart::kSource &&
          (transport.empty() || !transport[i]);
    }
  }
  return ProveRedundantRegisterCopies(normal, original, registers, selected, preserved);
}

void VerifyAsyncResumeModes(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const analysis::ExceptionFlow& original,
    const analysis::ExceptionSsa& ssa, std::span<const AsyncYieldChecks> checks,
    std::span<const AsyncCleanup> cleanups, std::span<const GeneratorDelegate> delegates,
    std::size_t state_store, abc::RegisterId state,
    std::span<const std::uint8_t> retained, std::span<const ProtocolPart> protocol,
    std::span<const std::uint8_t> transport,
    GeneratorCompletionFailure& failure, const analysis::NormalFlow* original_normal,
    std::span<const analysis::CompletionEdge> replaced_exceptions,
    std::vector<std::uint8_t>& covered) {
  using namespace analysis;
  const auto count = ssa.Values().size();
  std::vector<std::uint8_t> visited(count);
  std::vector<SsaValueId> pending;
  pending.reserve(count);
  enum Fact : std::uint8_t { kReturn = 1, kThrow = 2, kErased = 4, kRetained = 8, kDelegateCopy = 16 };
  MarkDelegateDefinitions(body, original, ssa, delegates, state,
      ssa.Write(OriginalNode(original, state_store, ExceptionPhase::kCommit)),
      visited, kErased | kDelegateCopy, failure, {}, protocol);
  const auto erase = [&](std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i) {
      failure = {Error::kKind, Check::kErasedDefinition, body.instructions[i].offset};
      Require(!retained[i]);
      if (auto definition = ssa.Write(OriginalNode(original, i, ExceptionPhase::kCommit)))
        visited[definition->value] |= kErased;
    }
  };
  for (const auto& check : checks) {
    const auto& [returns, throws] = check.modes;
    VerifyOriginalConstant(body, original, ssa, returns.value_proof, CoroutineResumeMode::kReturn,
        kReturn, visited, pending, failure);
    VerifyOriginalConstant(body, original, ssa, throws.value_proof, CoroutineResumeMode::kThrow,
        kThrow, visited, pending, failure);
    if (!check.retains_return_test) erase(returns.begin, returns.compare + 1);
    erase(throws.begin, throws.compare + 1);
    erase(check.preparation.front(), check.preparation.back());
  }
  // Frame slots may be recycled by nested awaits and ordinary cleanup. Only
  // the erased reaching definitions are private. The settlement's substituted
  // preserving marker has no original reads.
  for (const auto& cleanup : cleanups) {
    for (const auto pc : {cleanup.sites.awaited_result_store, cleanup.sites.awaited_mode_store}) {
      const auto store = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
      Require(store != body.instructions.end() && store->offset == pc);
      const auto i = static_cast<std::size_t>(store - body.instructions.begin());
      erase(i, i + 1);
    }
  }
  for (std::size_t i = 0; i < transport.size(); ++i) {
    if (transport[i] != kPendingCopy) continue;
    const auto definition = ssa.Write(OriginalNode(original, i, ExceptionPhase::kCommit));
    Require(definition.has_value());
    visited[definition->value] |= kErased;
  }
  std::optional<std::vector<std::uint8_t>> redundant;
  const auto recover = [&](SsaValueId value, std::size_t site) {
    if (!original_normal || !(visited[value.value] & kDelegateCopy) || !IsScalarTransport(original, site))
      return false;
    if (!redundant) {
      redundant.emplace(ProveGeneratorTransports(*original_normal, original, frame.registers, delegates,
          retained, protocol, transport));
    }
    return site < redundant->size() && (*redundant)[site] != 0;
  };
  VerifyRetainedRegisterUses(original, ssa, visited, pending, kRetained,
      [&](std::size_t site, const SsaRead& use) {
        return retained[site] && !ProjectedReturn(protocol[site]) && (transport.empty() || !transport[site]) &&
            !(protocol[site] == ProtocolPart::kNextTransfer &&
                std::holds_alternative<Accumulator>(ssa.Values()[use.value.value].slot));
      },
      [&](SsaValueId value) { return visited[value.value] & kErased; }, failure, recover, replaced_exceptions);
  // Re-entering an async yield through a loop may overwrite a slot still
  // probed by the preceding NEXT. A RETURN cleanup can observe slots too,
  // so use the original SSA read closure above, including exceptional phis.
  // Mark only actual private commits before cleanup. The Before edge and
  // any path bypassing the write still have to pass the catch-input walk.
  for (const auto& cleanup : cleanups) {
    const auto& origin = cleanup.resume.origin;
    if (!origin.private_registers) continue;
    const auto* roles = std::get_if<AsyncYieldRegisters>(&*origin.private_registers);
    if (!roles) continue;
    const auto start = std::ranges::lower_bound(body.instructions, origin.create, {}, &abc::BodyInstruction::offset);
    const auto begin = static_cast<std::size_t>(start - body.instructions.begin());
    Require(begin < cleanup.sites.first && start->offset == origin.create);
    for (auto i = begin; i < cleanup.sites.first; ++i) {
      if (protocol[i] != ProtocolPart::kResume || retained[i]) continue;
      const auto& write = original.instructions[i].effects.normal_registers.write;
      const auto* slot = write ? std::get_if<abc::RegisterId>(&*write) : nullptr;
      if (!slot || std::ranges::find(*roles, *slot) == roles->end()) continue;
      const auto definition = ssa.Write(OriginalNode(original, i, ExceptionPhase::kCommit));
      if (!definition || (visited[definition->value] & kRetained)) continue;
      if (covered.empty()) covered.resize(retained.size());
      covered[i] = 1;
    }
  }
}

struct DelegateHandlers {
  std::vector<std::uint8_t> tries, catches;
  std::set<abc::CodeOffset> cleanup_handlers;
};

DelegateHandlers FindDelegateHandlers(const abc::MethodBody& body,
    std::span<const GeneratorDelegate> delegates, GeneratorCompletionFailure& failure) {
  if (delegates.empty()) return {};
  DelegateHandlers result{std::vector<std::uint8_t>(body.tries.size()),
      std::vector<std::uint8_t>(body.handlers.size())};
  std::size_t inner_catches = 0;
  for (std::size_t i = 0; i < body.tries.size(); ++i) {
    const auto& region = body.tries[i];
    const auto after = std::ranges::upper_bound(delegates, region.offset, {}, [](const auto& item) {
      return item.origin.create;
    });
    if (after == delegates.begin()) continue;
    const auto& delegate = *std::prev(after);
    const auto* nested = delegate.NestedAt(region.offset);
    const auto& owner = nested ? *nested : delegate;
    const bool inner = region.offset == owner.close_begin;
    const auto& route = delegate.origin.return_route;
    const bool contained = (delegate.origin.return_iterator || route) && delegate.origin.create < region.offset &&
        region.offset < delegate.origin.continuation;
    if (!inner && !contained) continue;
    failure = {Error::kKind, Check::kDelegateOwnership, region.offset};
    Require(region.handler_count == 1 && region.first_handler < body.handlers.size());
    const auto& caught = body.handlers[region.first_handler];
    const auto try_end = std::uint64_t(region.offset.value) + region.length;
    const auto catch_end = std::uint64_t(caught.offset.value) + caught.length;
    Require(!caught.type && !result.catches[region.first_handler]);
    if (route && !inner) {
      Require(!nested);
      // The paired RETURN proof includes both local exceptional paths.
      // Retain a whole handler with its protected range, or drop both
      // with the other copy. A range crossing the partition is unsafe.
      const auto inside = [&](abc::CodeOffset start, std::uint64_t end) {
        return start >= route->cleanup && start < route->payload && end <= route->payload.value;
      };
      const auto outside = [&](abc::CodeOffset start, std::uint64_t end) {
        return end <= route->cleanup.value || start >= route->payload;
      };
      if (inside(region.offset, try_end) && inside(caught.offset, catch_end)) {
        result.cleanup_handlers.insert(caught.offset);
        continue;
      }
      Require(outside(region.offset, try_end) && outside(caught.offset, catch_end));
    }
    if (inner) {
      Require(try_end == owner.close_end.value &&
          caught.offset == owner.close_catch && catch_end == owner.close_catch_end.value);
      ++inner_catches;
    } else {
      // A protected range and its handler may be erased only as a unit.
      // MarkDelegateDefinitions independently checks every original entry.
      Require(try_end <= delegate.origin.continuation.value && delegate.origin.create < caught.offset &&
          caught.offset < delegate.origin.continuation && catch_end <= delegate.origin.continuation.value);
    }
    result.tries[i] = result.catches[region.first_handler] = 1;
  }
  std::size_t expected = delegates.size();
  for (const auto& item : delegates) expected += item.nested.size();
  Require(inner_catches == expected);
  return result;
}

// Extended dispatch erases real raw definitions. The shared original graph
// and exception SSA prove provenance before publishing the source body.
void VerifyResumeRegisters(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const analysis::ExceptionFlow& original, std::size_t state_store, const YieldProtocol& entry,
    std::span<const YieldProtocol> yields, std::span<const GeneratorDelegate> delegates,
    std::span<std::uint8_t> retained, std::span<const ProtocolPart> protocol,
    std::size_t& source_entry, GeneratorCompletionFailure& failure,
    const analysis::ExceptionSsa* shared,
    const analysis::NormalFlow* original_normal, std::span<const analysis::CompletionEdge> replaced_exceptions,
    std::span<const std::uint8_t> preserving_reloads, std::vector<std::uint8_t>& private_transports,
    std::vector<GeneratorOrigin> origins,
    std::vector<analysis::ResumeWrite>& resume_writes,
    std::vector<std::uint8_t>& covered, std::vector<std::uint8_t> visited,
    std::vector<analysis::SsaValueId> pending) {
  using namespace analysis;
  failure = {Error::kKind, Check::kOriginalRegisters, entry.resume.origin.suspend};
  const auto* flow = &original;
  const auto* ssa = shared;
  const auto values = ssa->Values();
  // Reuse the done proof's storage, never its facts. The worklist grows
  // with reached definitions rather than reserving the entire SSA up front.
  visited.assign(values.size(), 0);
  pending.clear();
  // ExceptionFlow pairs Before and Commit in original instruction order.
  const auto node = [&](std::size_t pc, ExceptionPhase phase) {
    return OriginalNode(original, pc, phase);
  };
  const auto read = [&](std::size_t i, const auto& slot) -> std::optional<SsaValueId> {
    for (const auto& use : ssa->Reads(node(i, ExceptionPhase::kBefore))) {
      const auto* actual = std::get_if<std::decay_t<decltype(slot)>>(&values[use.value.value].slot);
      if (!actual) continue;
      if constexpr (std::is_same_v<std::decay_t<decltype(slot)>, abc::RegisterId>) {
        if (*actual != slot) continue;
      }
      return use.value;
    }
    return {};
  };
  enum Fact : std::uint8_t {
    kReturnConstant = 1, kThrowConstant = 2, kErased = 4, kRetainedUse = 8,
    kResumeModeDefinition = 16, kCleanupRead = 32, kErasedCopyCandidate = 64, kReplayCopy = 128
  };
  const auto queue = [&](SsaValueId id, Fact fact) {
    if (visited[id.value] & fact) return;
    visited[id.value] |= fact;
    pending.push_back(id);
  };
  const auto erase = [&](std::size_t i, bool accumulator = false) {
    if (const auto definition = ssa->Write(node(i, ExceptionPhase::kCommit)); definition &&
        (accumulator || std::holds_alternative<abc::RegisterId>(values[definition->value].slot)))
      visited[definition->value] |= kErased;
  };
  erase(state_store);
  erase(entry.suspend + kStoreResult);
  erase(entry.suspend + kStoreMode);
  if (entry.resume.continuation_reload) erase(*entry.resume.continuation_reload, true);
  const auto entry_return = entry.suspend + kDispatch;
  const auto entry_throw = entry.suspend + entry.resume.return_body + kPreservingTailSize;
  const auto in_entry_setup = [&](std::size_t site) {
    return (entry.resume.return_test && site >= entry_return && site < *entry.resume.return_test) ||
        (entry.resume.throw_test && site >= entry_throw && site < *entry.resume.throw_test);
  };
  if (entry.resume.return_test || entry.resume.throw_test) {
    // Initial NEXT reaches both discriminator inputs in order. A source
    // definition restored from either input cannot read a removed resume,
    // branch result, or other accumulator transport. Mark their actual SSA
    // definitions along with the potential source initializers.
    for (auto i = entry.prefix; i < source_entry; ++i) {
      if (!retained[i]) erase(i, true);
    }
  }
  const auto state = entry.resume.origin.state;
  const auto state_definition = ssa->Write(node(state_store, ExceptionPhase::kCommit));
  Require(state_definition.has_value());
  const auto verify_state = [&](std::optional<SsaValueId> actual) {
    if (!actual || actual == state_definition) return;
    if (origins.empty()) origins = ProveGeneratorOrigins(body, frame, original, *ssa, entry.prefix);
    Require(origins.size() == values.size() && origins[actual->value].kind == GeneratorOriginKind::kGenerator);
  };
  const auto verify = [&](const YieldProtocol& item) {
    const auto& resume = item.resume;
    VerifyOriginalConstant(body, original, *ssa, resume.return_test, CoroutineResumeMode::kReturn,
        kReturnConstant, visited, pending, failure);
    VerifyOriginalConstant(body, original, *ssa, resume.throw_test, CoroutineResumeMode::kThrow,
        kThrowConstant, visited, pending, failure);
    for (const auto step : {kSuspend, kStateForValue, kStateForMode}) {
      failure = {Error::kKind, Check::kStateDefinition, body.instructions[item.suspend + step].offset};
      const auto actual = read(item.suspend + step, resume.origin.state);
      Require(actual.has_value());
      verify_state(actual);
    }
    failure = {Error::kKind, Check::kErasedDefinition, resume.origin.suspend};
    const auto erase_tests = [&](std::size_t start, std::optional<std::size_t> compare) {
      if (!compare) return;
      for (auto i = start; i < *compare; ++i) {
        if (!retained[i]) erase(i);
        else if (const auto definition = ssa->Write(node(i, ExceptionPhase::kCommit))) {
          // Native THROW bypasses the retained RETURN discriminator. A
          // local write needs a path-specific escape proof before admission.
          Require(std::holds_alternative<Accumulator>(values[definition->value].slot));
        }
      }
    };
    erase_tests(item.suspend + kDispatch, resume.return_test);
    erase_tests(item.suspend + resume.return_body + resume.cleanup + kPreservingTailSize, resume.throw_test);
    const auto [copy_begin, copy_end] = item.ThrowCopies();
    for (auto i = copy_begin; i < copy_end; ++i) {
      if (const auto id = ssa->Write(node(i, ExceptionPhase::kCommit)))
        visited[id->value] |= kErased | kErasedCopyCandidate;
    }
    if (resume.discarded_accumulator) erase(*resume.discarded_accumulator, true);
  };
  verify(entry);
  for (const auto& yield : yields) verify(yield);
  if (std::any_of(yields.begin(), yields.end(), [](const auto& yield) { return yield.resume.reads_cleanup_mode; })) {
    // A raw mode register can be reused after the discriminator. The cleanup
    // executes without the VM's mode store in source, so its ordinary reads
    // must never depend on that store, including along exceptional Phi inputs.
    pending.clear();
    const auto mark_mode = [&](const YieldProtocol& item) {
      if (const auto id = ssa->Write(node(item.suspend + kStoreMode, ExceptionPhase::kCommit)))
        visited[id->value] |= kResumeModeDefinition;
    };
    mark_mode(entry);
    for (const auto& yield : yields) {
      mark_mode(yield);
      const auto& resume = yield.resume;
      if (!resume.reads_cleanup_mode) continue;
      const auto cleanup_begin = yield.suspend + resume.return_body;
      for (auto i = cleanup_begin; i < cleanup_begin + resume.cleanup; ++i) {
        if (protocol[i] != ProtocolPart::kSource) continue;
        if (const auto value = read(i, resume.origin.resume_mode)) queue(*value, kCleanupRead);
      }
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto id = pending[i];
      if (visited[id.value] & kResumeModeDefinition) {
        const auto definition = std::get<InstructionValue>(values[id.value].origin);
        failure = {Error::kKind, Check::kReturnCleanup,
            flow->instructions[flow->nodes[definition.instruction.value].instruction.value].pc};
        throw Error::kKind;
      }
      for (const auto& incoming : ssa->Inputs(id)) queue(incoming.value, kCleanupRead);
    }
  }
  // A catch can restore the generator through a saved register even when
  // every slot has other uses. Verify the original identity at the join,
  // and let retained-use validation reject any observable copy.
  for (const auto& delegate : delegates) {
    if (!std::holds_alternative<DelegateErasedDefinitions>(*delegate.origin.private_registers)) continue;
    // Register allocation can restore the generator in another local
    // while the original slot already holds an ordinary source value.
    // Verify the exact SSA read at each suspension and resume instead.
    for (auto i = delegate.begin; i < delegate.end; ++i) {
      const auto op = LiftCoroutineInstruction(body.instructions[i].decoded, frame.registers);
      const auto* transfer = std::get_if<CoroutineTransfer>(&op);
      const auto* resume = std::get_if<CoroutineRead>(&op);
      if (!transfer && !resume) continue;
      failure = {Error::kKind, Check::kStateDefinition, body.instructions[i].offset};
      const auto actual = std::visit([&](auto slot) { return read(i, slot); },
          transfer ? transfer->state : resume->state);
      Require(actual.has_value());
      verify_state(actual);
    }
  }
  if (!origins.empty()) {
    private_transports.resize(body.instructions.size());
    for (std::size_t i = state_store + 1; i < retained.size(); ++i) {
      if (!retained[i] || protocol[i] != ProtocolPart::kSource) continue;
      const auto id = ssa->Write(node(i, ExceptionPhase::kCommit));
      if (!id || origins[id->value].kind != GeneratorOriginKind::kGenerator) continue;
      Require(IsScalarTransport(original, i));
      private_transports[i] = kPendingCopy;
      visited[id->value] |= kErased;
    }
  }
  // Saving the pending RETURN value cannot make it available to source.
  // Reject any retained observer, including one reached through a catch phi.
  for (std::size_t i = 0; i < private_transports.size(); ++i)
    if (private_transports[i] == kPendingCopy) erase(i);
  MarkDelegateDefinitions(body, original, *ssa, delegates, state, state_definition,
      visited, kErased | kErasedCopyCandidate, failure, origins, protocol, yields);
  std::optional<std::vector<std::uint8_t>> redundant_copies;
  // A delegate can also carry an ordinary assignment base through its
  // protocol. Replay a demanded register copy on successful NEXT only if
  // its Commit dominates completion and the replay below proves its input
  // identity. An escaping catch could observe a different snapshot.
  std::optional<DominatorTree> dominance;
  bool carried = false;
  const auto carry = [&](SsaValueId value, std::size_t site) {
    const auto* target = std::get_if<abc::RegisterId>(&values[value.value].slot);
    const auto reads = ssa->Reads(node(site, ExceptionPhase::kBefore));
    if (!target || reads.size() != 1) return false;
    const auto* source = std::get_if<abc::RegisterId>(&values[reads.front().value.value].slot);
    // A recycled state slot can hold a source value. The retained-use walk
    // follows every replay input back to its definition, including state_store.
    if (!source) return false;
    const auto next = std::ranges::upper_bound(delegates, site, {}, &GeneratorDelegate::begin);
    if (next == delegates.begin()) return false;
    const auto& item = *std::prev(next);
    if (site >= item.end || protocol[site] != ProtocolPart::kResume) return false;
    if (!dominance) {
      auto built = BuildExceptionDominators(original);
      if (const auto* error = std::get_if<DominatorError>(&built)) {
        if (*error == DominatorError::kResourceLimit || *error == DominatorError::kWorkLimit)
          throw Error::kResourceLimit;
        throw Error::kKind;
      }
      dominance.emplace(std::get<DominatorTree>(std::move(built)));
    }
    if (!dominance->Dominates({node(site, ExceptionPhase::kCommit).value},
                              {node(item.end - 1, ExceptionPhase::kBefore).value})) return false;
    if (const auto& route = item.origin.return_route) {
      // Replay only a common input. Both the NEXT continuation and the
      // retained RETURN arm must have observed the original assignment.
      if (body.instructions[site].offset >= route->branch) return false;
      const auto cleanup = std::ranges::lower_bound(body.instructions, route->cleanup, {},
          &abc::BodyInstruction::offset);
      if (cleanup == body.instructions.end() || cleanup->offset != route->cleanup ||
          !dominance->Dominates({node(site, ExceptionPhase::kCommit).value},
              {node(cleanup - body.instructions.begin(), ExceptionPhase::kBefore).value})) return false;
    }
    visited[value.value] |= kReplayCopy;
    carried = true;
    retained[site] = 1;
    return true;
  };
  const auto preserve = [&](SsaValueId value, std::size_t site) {
    if (in_entry_setup(site)) {
      // A throw into a suspended-start generator leaves before the body.
      // Retaining an input must not make a VM-only user catch publishable.
      const auto initial_throw = entry.suspend + entry.resume.protocol_size - 1;
      const auto& exceptional = original.nodes[node(initial_throw, ExceptionPhase::kBefore).value].exception;
      if (exceptional && exceptional->target &&
          exceptional->target->handler_pc != body.handlers.back().offset) return false;
      // Resume proved these fallthrough intervals on initial NEXT. Preserve
      // only the demanded definitions and verify their inputs in this walk.
      retained[site] = 1;
      source_entry = std::min(source_entry, site);
      return true;
    }
    // A demanded spill in the THROW discriminator executes on NEXT, after
    // the RETURN arm has left. Preserve only an independent immediate/store
    // pair in a sealed direct yield. Native THROW bypasses both instructions,
    // so its handler must separately prove the slot unobserved.
    const auto& code = body.instructions;
    // A constant feeding either mode test is protocol storage, even if
    // the same register is subsequently read as an ordinary source value.
    if (!(visited[value.value] & (kReturnConstant | kThrowConstant)) &&
        site && Op(code[site], Opcode::kSTA_V8) && Op(code[site - 1], Opcode::kLDAI_IMM32)) {
      const auto end = std::ranges::upper_bound(yields, site, {}, &YieldProtocol::suspend);
      if (end != yields.begin()) {
        const auto& item = *std::prev(end);
        const auto& resume = item.resume;
        const auto begin = item.suspend + resume.return_body + kPreservingTailSize;
        if (!resume.cleanup && resume.throw_test && site > begin && site < *resume.throw_test &&
            retained[item.suspend + kStoreMode] && Reg(code[site]) != resume.origin.state) {
          const auto input = read(site, Accumulator{});
          if (!input || input != ssa->Write(node(site - 1, ExceptionPhase::kCommit))) return false;
          retained[site - 1] = retained[site] = 1;
          resume_writes.push_back({resume.origin.create, Reg(code[site])});
          return true;
        }
      }
    }
    if (!(visited[value.value] & kErasedCopyCandidate) || !original_normal || !IsScalarTransport(original, site))
      return false;
    if (!redundant_copies) {
      const bool throw_transports = entry.resume.throw_copies ||
          std::ranges::any_of(yields, [](const auto& item) { return item.resume.throw_copies != 0; });
      const auto visible = throw_transports ? std::span<const std::uint8_t>(retained) : std::span<const std::uint8_t>{};
      redundant_copies.emplace(ProveGeneratorTransports(*original_normal, original, frame.registers, delegates,
          visible, protocol, {}, throw_transports ? &entry : nullptr, yields));
    }
    return (site < redundant_copies->size() && (*redundant_copies)[site] != 0) || carry(value, site);
  };
  VerifyRetainedRegisterUses(original, *ssa, visited, pending, kRetainedUse,
      [&](std::size_t instruction, const SsaRead& use) {
        // The original RETURN reload was already checked against its exact
        // resume seed. Its slot keeps that seed when all transfers are removed.
        return retained[instruction] && (preserving_reloads.empty() || !preserving_reloads[instruction]) &&
            !ProjectedReturn(protocol[instruction]) && (private_transports.empty() || !private_transports[instruction]) &&
            !(protocol[instruction] == ProtocolPart::kNextTransfer &&
                std::holds_alternative<Accumulator>(values[use.value.value].slot));
      }, [&](SsaValueId value) { return visited[value.value] & kErased; }, failure, preserve, replaced_exceptions);
  // Only a committed private definition with no retained observer kills
  // a catch probe. Its Before edge still carries the incoming register.
  if (!yields.empty()) {
    // A private state restore is omitted along with all its VM users.
    // The retained-use walk above proves the restored value cannot reach
    // source, including through copies or joins on an exceptional path.
    for (std::size_t i = 0; i < private_transports.size(); ++i) {
      if (private_transports[i] != kPendingCopy) continue;
      const auto id = ssa->Write(node(i, ExceptionPhase::kCommit));
      if (!id || (visited[id->value] & (kErased | kRetainedUse)) != kErased) continue;
      if (covered.empty()) covered.resize(retained.size());
      covered[i] = 1;
    }
    for (const auto& item : delegates) {
      if (!std::holds_alternative<DelegateErasedDefinitions>(*item.origin.private_registers)) continue;
      for (auto i = item.begin; i < item.end; ++i) {
        const auto id = ssa->Write(node(i, ExceptionPhase::kCommit));
        if (!id || (visited[id->value] & (kErased | kRetainedUse)) != kErased ||
            !std::holds_alternative<abc::RegisterId>(values[id->value].slot)) continue;
        if (covered.empty()) covered.resize(retained.size());
        covered[i] = 1;
      }
    }
  }
  if (!carried) return;
  // Compare projected register versions with the original SSA before each
  // demanded copy. A later scratch reuse need not invalidate a saved value.
  // A join inside the fold needs an independent path-equivalence proof.
  // Retained resume sites include nested yields and their accumulator
  // protocol. Only carry() proved a register-to-register replay. Use the
  // original committed SSA definition for both replay and escape checks.
  const auto replay_copy = [&](std::size_t site) -> std::optional<SsaValueId> {
    const auto id = ssa->Write(node(site, ExceptionPhase::kCommit));
    if (!id || !(visited[id->value] & kReplayCopy)) return {};
    return id;
  };
  std::map<SsaValueId, const GeneratorDelegate*> escaping;
  for (const auto& item : delegates) {
    std::optional<abc::RegisterId> spill;
    std::map<std::uint32_t, SsaValueId> latest;
    bool escapes = false, replay = false;
    const auto internal = [&](std::size_t i) { return i >= item.begin && i < item.end; };
    for (auto i = item.begin; i < item.end; ++i) {
      const auto& edge = original.nodes[node(i, ExceptionPhase::kBefore).value].exception;
      if (edge && edge->target) {
        const auto pc = edge->target->handler_pc;
        escapes |= pc != body.handlers.back().offset && (pc < item.origin.create || pc >= item.origin.continuation);
      }
      if (protocol[i] == ProtocolPart::kDelegateSave) spill = Reg(body.instructions[i]);
      if (i == item.begin || !retained[i] || protocol[i] != ProtocolPart::kResume) continue;
      const auto copy = replay_copy(i);
      if (!copy) continue;
      replay = true;
      failure = {Error::kKind, Check::kErasedDefinition, body.instructions[i].offset};
      const auto input = ssa->Reads(node(i, ExceptionPhase::kBefore)).front().value;
      const auto& origin = values[input.value].origin;
      const auto source = std::get<abc::RegisterId>(values[input.value].slot);
      const auto previous = latest.find(source.value);
      if (const auto* phi = std::get_if<PhiValue>(&origin))
        Require(!internal(original.nodes[phi->block.value].instruction.value));
      const auto* def = std::get_if<InstructionValue>(&origin);
      if (def && internal(original.nodes[def->instruction.value].instruction.value))
        Require(previous != latest.end() && previous->second == input);
      else
        Require(previous == latest.end());
      const auto output = *copy;
      const auto destination = std::get<abc::RegisterId>(values[output.value].slot);
      Require(source != spill && destination != spill);
      latest.insert_or_assign(destination.value, output);
    }
    if (replay && escapes) {
      for (auto i = item.begin + 1; i < item.end; ++i)
        if (const auto copy = replay_copy(i)) escaping.emplace(*copy, &item);
    }
  }
  if (escaping.empty()) return;
  // Copies replay after native delegation. Every external observation must
  // pass through its successful completion, including demanded phi edges.
  const auto observe = [&](SsaValueId value, std::uint32_t at) {
    const auto found = escaping.find(value);
    if (found == escaping.end()) return;
    const auto& item = *found->second;
    const auto site = original.nodes[at].instruction.value;
    // Internal reads were checked against the ordered replay above.
    if (site >= item.begin && site < item.end) return;
    Require(dominance->Dominates({node(item.end - 1, ExceptionPhase::kCommit).value}, {at}));
  };
  for (const auto& use : ssa->AllReads())
    if (retained[original.nodes[use.instruction.value].instruction.value])
      observe(use.value, use.instruction.value);
  for (auto id : pending) for (const auto& input : ssa->Inputs(id)) {
    const auto found = escaping.find(input.value);
    if (found == escaping.end()) continue;
    const auto* edge = std::get_if<SsaEdge>(&input.edge);
    Require(edge);
    const auto& item = *found->second;
    Require(dominance->Dominates({node(item.end - 1, ExceptionPhase::kCommit).value}, edge->source));
  }
}
std::vector<std::uint8_t> ValidateCleanup(const abc::MethodBody& body, std::size_t begin,
    ResumeRegion& resume, const abc::FrameLayout& frame,
    std::span<const ProtocolPart> protocol,
    const analysis::ExceptionFlow* original, GeneratorCompletionFailure& failure,
    std::span<const std::uint8_t> async_transport = {},
    std::span<const GeneratorDelegate> nested = {}, std::span<const std::uint8_t> sync_transport = {}) {
  const bool asynchronous = !async_transport.empty();
  const auto state = resume.origin.state, result = resume.origin.result, mode = resume.origin.resume_mode;
  std::vector<std::uint8_t> retained;
  if (resume.cleanup) {
    const auto cleanup = resume.cleanup;
    auto& region = resume.origin;
    std::vector<abc::CodeOffset> entries;
    entries.reserve(cleanup);
    bool abrupt = false;
    for (std::size_t i = begin + resume.return_body; i < begin + resume.return_body + cleanup; ++i) {
      const auto& site = body.instructions[i];
      const auto control = abc::GetControlTransfer(site.decoded.opcode);
      Require(control && (*control == abc::ControlTransfer::kFallthrough ||
          *control == abc::ControlTransfer::kBranch || *control == abc::ControlTransfer::kJump ||
          *control == abc::ControlTransfer::kReturn || *control == abc::ControlTransfer::kThrow ||
          (*control == abc::ControlTransfer::kSuspend && protocol[i] == ProtocolPart::kResume)));
      abrupt |= *control == abc::ControlTransfer::kReturn || *control == abc::ControlTransfer::kThrow;
      if (*control == abc::ControlTransfer::kBranch || *control == abc::ControlTransfer::kJump) {
        Require(site.branch_target && *site.branch_target >= region.return_route->cleanup &&
            *site.branch_target <= region.return_route->payload);
        entries.push_back(*site.branch_target);
      }
    }
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    const auto first = begin + resume.return_body;
    // A taken RETURN mode reaches this entry with the equality result true.
    // Lift a leading copy from that value explicitly. No other read inherits
    // the test accumulator, and no branch or handler may re-enter the copy.
    if (!asynchronous && !resume.handler_at_cleanup_entry &&
        !std::binary_search(entries.begin(), entries.end(), region.return_route->cleanup)) {
      const auto lifted = analysis::LiftScalarInstruction(body.instructions[first].decoded, frame.registers);
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&lifted);
      const auto* input = copy ? std::get_if<analysis::ScalarValue>(&copy->expression) : nullptr;
      resume.captures_return_test = input && std::holds_alternative<analysis::Accumulator>(*input) &&
          std::holds_alternative<abc::RegisterId>(copy->destination) &&
          copy->completion == analysis::CompletionEffect::kNormal;
    }
    bool accumulator = false, start = true, needs_flow = abrupt || original;
    std::size_t entry = 0;
    for (std::size_t i = begin + resume.return_body; i < begin + resume.return_body + cleanup; ++i) {
      const auto& site = body.instructions[i];
      while (!nested.empty() && nested.front().end <= i) nested = nested.subspan(1);
      const bool in_delegate = !nested.empty() && nested.front().begin <= i;
      const auto control = abc::GetControlTransfer(site.decoded.opcode);
      // Fast path for block-local acc. Cross-block reads need the owned CFG's
      // must-availability check, not rejection or a dispatch-derived input.
      const bool target = entry < entries.size() && entries[entry] == site.offset;
      if (start || target) accumulator = false;
      if (target) ++entry;
      const auto access = abc::GetRegisterAccesses(site.decoded, frame.registers);
      const auto* known = std::get_if<abc::RegisterAccesses>(&access); Require(known != nullptr);
      needs_flow |= !accumulator && known->accumulator_read && !(i == first && resume.captures_return_test);
      accumulator |= known->accumulator_write;
      start = *control != abc::ControlTransfer::kFallthrough;
      // The preserving tail still reads the pending payload. Source uses
      // of the generator's frame slot are checked by the original SSA
      // during projection, including every later resume of the generator.
      for (std::size_t w = 0; w < known->count; ++w) {
        const auto& window = known->windows[w];
        const auto covers = [&](abc::RegisterId slot) {
          return slot.value >= window.first.value && slot.value - window.first.value < window.count;
        };
        if (!asynchronous && covers(result) && (sync_transport.empty() || !sync_transport[i])) {
          failure.pc = site.offset;
          throw Error::kKind;
        }
        // The pending result remains live, but the mode has already been consumed.
        if (!asynchronous) {
          // The delegate's symbolic execution proves each mode input.
          // Its scratch writes may reuse the consumed outer discriminator.
          // Nested yield setup and dispatch own their mode reads. Source
          // reads still require the original SSA check against every mode store.
          Require(!covers(mode) || mode == state || protocol[i] == ProtocolPart::kSource ||
                  in_delegate || protocol[i] == ProtocolPart::kYieldPrefix || protocol[i] == ProtocolPart::kResume);
          resume.reads_cleanup_mode |= protocol[i] == ProtocolPart::kSource &&
              window.access != abc::OperandAccess::kWrite && covers(mode);
        }
      }
    }
    Require(entry == entries.size() || (entry + 1 == entries.size() && entries.back() == region.return_route->payload));
    if (needs_flow || asynchronous) {
      const auto settlement = asynchronous ? std::optional{first + cleanup} : std::nullopt;
      retained = ReachableCleanup(body, begin + resume.return_body, cleanup + (asynchronous ? 1 : kPreservingTailSize),
          frame.registers, original,
          resume.captures_return_test, settlement, async_transport);
      if (!retained.back()) region.return_route->completion.reset();
    }
  }
  return retained;
}
// True when a path from `from` may read one of the entry resume slots before
// overwriting it. Forward may-hold-initial masks over normal
// successors (a suspend resumes at the next instruction) and, for user
// regions, catch handlers with the pre-instruction mask. Masks only grow, so
// each instruction is processed at most three times. Catch replaces the
// accumulator with the thrown value even when it preserves the frame slots.
bool InitialSlotsObserved(const abc::MethodBody& body, std::size_t from, std::size_t end,
                          std::array<std::optional<abc::RegisterId>, 2> slots, const abc::FrameLayout& frame, GeneratorCompletionFailure& failure) {
  const auto& code = body.instructions;
  constexpr std::uint8_t kAccumulator = 1u << 2;
  constexpr std::uint8_t kSlots = kAccumulator - 1;
  const auto first_access = abc::GetRegisterAccesses(code[from].decoded, frame.registers);
  const auto* first = std::get_if<abc::RegisterAccesses>(&first_access);
  Require(first && !first->accumulator_read);
  const auto seed = static_cast<std::uint8_t>((first->accumulator_write ? 0u : kAccumulator) |
      (slots[0] ? 1u : 0u) | (slots[1] ? 2u : 0u));
  if (!seed) return false;
  const auto visits = static_cast<std::size_t>(std::popcount(seed));
  std::vector<std::uint8_t> mask(code.size(), 0);
  std::vector<std::size_t> pending;
  pending.reserve(visits * code.size());
  const auto index_of = [&](abc::CodeOffset pc) -> std::optional<std::size_t> {
    const auto found = std::lower_bound(code.begin(), code.end(), pc,
        [](const auto& site, auto value) { return site.offset < value; });
    if (found == code.end() || found->offset != pc) return std::nullopt;
    return static_cast<std::size_t>(found - code.begin());
  };
  const auto push = [&](std::optional<std::size_t> at, std::uint8_t bits) {
    Require(at.has_value());
    if (*at >= end || (mask[*at] | bits) == mask[*at]) return;
    mask[*at] |= bits; pending.push_back(*at);
  };
  push(from, seed);
  // The last try belongs to the generator protocol, not to user code.
  ResumeSlotRegions regions(std::span(body.tries).first(body.tries.empty() ? 0 : body.tries.size() - 1));
  bool observed = false;
  while (!pending.empty()) {
    const auto i = pending.back(); pending.pop_back();
    const auto in = mask[i];
    const auto access = abc::GetRegisterAccesses(code[i].decoded, frame.registers);
    const auto* known = std::get_if<abc::RegisterAccesses>(&access); Require(known != nullptr);
    std::uint8_t out = in;
    if ((in & kAccumulator) && known->accumulator_read) {
      failure.pc = code[i].offset;
      throw Error::kKind;
    }
    if (known->accumulator_write) out &= static_cast<std::uint8_t>(~kAccumulator);
    for (std::size_t w = 0; w < known->count; ++w) {
      const auto& window = known->windows[w];
      for (std::size_t s = 0; s < slots.size(); ++s) {
        const bool covered = slots[s] && slots[s]->value >= window.first.value &&
            slots[s]->value - window.first.value < window.count;
        if (!covered) continue;
        if (window.access != abc::OperandAccess::kWrite && (in & (1u << s))) observed = true;
        if (window.access == abc::OperandAccess::kWrite) out &= static_cast<std::uint8_t>(~(1u << s));
      }
    }
    regions.Visit(code[i].offset, in & kSlots, [&](const abc::TryRegion& region) {
      for (std::uint32_t h = 0; h < region.handler_count; ++h)
        push(index_of(body.handlers[region.first_handler + h].offset), in & kSlots);
    });
    const auto control = abc::GetControlTransfer(code[i].decoded.opcode);
    Require(control.has_value());
    switch (*control) {
      case abc::ControlTransfer::kReturn:
      case abc::ControlTransfer::kThrow: break;
      case abc::ControlTransfer::kJump: push(index_of(*code[i].branch_target), out); break;
      case abc::ControlTransfer::kBranch:
        push(index_of(*code[i].branch_target), out);
        if (i + 1 < end) push(i + 1, out);
        break;
      default: if (i + 1 < end) push(i + 1, out); break;
    }
  }
  return observed;
}
}  // namespace
bool HasRawGeneratorCreation(const abc::MethodBody& body) {
  return std::ranges::any_of(body.instructions, [](const auto& site) {
    return Op(site, Opcode::kCREATEGENERATOROBJ_V8);
  });
}
static std::variant<GeneratorBody, GeneratorCompletionFailure, abc::MetadataError> NormalizeGeneratorLayout(
    const abc::MethodBody& body, const abc::FrameLayout& frame,
    abc::ProfileId profile, ResourceFailureScope resources, const GeneratorNames* names,
    GeneratorExecution execution, GeneratorEntry entry,
    analysis::ExternalExceptionPolicy exceptions,
    std::span<const abc::CodeOffset> redundant = {},
    std::optional<AsyncStateCopies>* state_copies = nullptr) {
  GeneratorCompletionFailure failure;
  try {
    Require(resources == ResourceFailureScope::kExcluded &&
        abc::HasPinnedRuntimeSemantics(profile));
    const auto& code = body.instructions;
    Require(execution == GeneratorExecution::kSynchronous || execution == GeneratorExecution::kAsynchronous);
    const bool asynchronous = execution == GeneratorExecution::kAsynchronous;
    const bool ordinary = entry == GeneratorEntry::kOrdinaryMethod;
    const bool native_formals = entry == GeneratorEntry::kNativeFormals;
    bool formal_projection = false, writes_parameters = false;
    Require(!ordinary || !asynchronous);
    constexpr std::size_t kEntryPrefix = 3;
    Require(!code.empty());
    std::size_t enter = 0;
    // OH7 PandaGen::{InitializeLexEnv,CopyFunctionArguments} prepend fresh
    // VM-only environment allocation and frame copies. Retain them in shared
    // IR. Delaying this unobservable prefix until first next is allowed only
    // with allocation failure excluded; no user effects/default evaluation.
    // Entry markers may precede the fresh environment. Keep their original
    // positions and exclude any operation that can observe or change the frame.
    while (enter < code.size()) {
      const auto& site = code[enter];
      const auto lifted = analysis::LiftSemanticInstruction(site, profile, frame.registers, &frame);
      const auto* marker = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!marker || !std::holds_alternative<analysis::NoOperation>(marker->operation) ||
          marker->effects.normal != analysis::LanguageEffect::kNone ||
          marker->effects.before_throw != analysis::LanguageEffect::kNone ||
          marker->effects.exceptional != analysis::ExceptionalCompletion::kImpossible ||
          marker->effects.normal_registers.read_count || marker->effects.normal_registers.range ||
          marker->effects.normal_registers.write || site.branch_target ||
          abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) break;
      ++enter;
    }
    Require(enter < code.size());
    const auto lexical = analysis::LiftLexicalInstruction(code[enter].decoded, frame.registers);
    const auto* environment = std::get_if<analysis::PushEnvironment>(&lexical);
    if (environment) ++enter;
    const auto copy_begin = enter;
    const auto is_frame_copy = [](const auto& site) {
      return Op(site, Opcode::kMOV_V4_V4) || Op(site, Opcode::kMOV_V8_V8) || Op(site, Opcode::kMOV_V16_V16);
    };
    const auto is_cell_copy = [&](std::size_t i) {
      if (!environment || i + 1 >= code.size() || !Op(code[i], Opcode::kLDA_V8) ||
          Reg(code[i]).value < frame.locals || Reg(code[i]).value >= frame.registers) return false;
      const auto lifted = analysis::LiftLexicalInstruction(code[i + 1].decoded, frame.registers);
      const auto* store = std::get_if<analysis::LexicalStore>(&lifted);
      // Only a fresh private cell may receive this immutable ABI value. An
      // outer store would change an observable capture at invocation time.
      return store && std::holds_alternative<analysis::Accumulator>(store->value) &&
          store->address.depth.value == 0 && store->address.slot.value < environment->slots;
    };
    while (enter < code.size()) {
      if (is_frame_copy(code[enter])) ++enter;
      else if (is_cell_copy(enter)) enter += 2;
      else break;
    }
    const auto frame_copy_end = enter;
    failure = {Error::kKind, Check::kPrelude, {}};
    std::optional<std::size_t> environment_site;
    std::optional<analysis::PushEnvironment> deferred_environment;
    std::optional<analysis::LexicalSlot> highest_private_slot;
    bool allocates_functions = false;
    // Native generators cannot defer observable parameter work into the body.
    // An ordinary method can keep it at invocation: selection and source
    // projection use Prepare's original PC as the phase boundary. Both forms
    // still need a closed normal region and the original private-frame proof.
    while (enter < code.size() && !Op(code[enter], asynchronous ? Opcode::kCREATEASYNCGENERATOROBJ_V8 : Opcode::kCREATEGENERATOROBJ_V8)) {
      failure.pc = code[enter].offset;
      const auto lifted = analysis::LiftSemanticInstruction(code[enter], profile, frame.registers, &frame);
      const auto* semantic = std::get_if<analysis::SemanticInstruction>(&lifted); Require(semantic);
      const auto* store = std::get_if<analysis::LexicalStore>(&semantic->operation);
      const auto* load = std::get_if<analysis::LexicalLoad>(&semantic->operation);
      const auto* address = store ? &store->address : load ? &load->address : nullptr;
      if (const auto* fresh = std::get_if<analysis::PushEnvironment>(&semantic->operation)) {
        // This is the same private allocation as the direct entry form. It
        // takes effect only on paths that execute it; prove that below.
        Require(!environment && !deferred_environment);
        environment_site = enter;
        deferred_environment = *fresh;
      } else if (address) {
        const auto* active = environment ? environment :
            deferred_environment ? &*deferred_environment : nullptr;
        if (native_formals && load && (!active || address->depth.value != 0)) {
          // An invocation read from the enclosing chain must be consumed
          // by the signature proof. A native generator body resumes later.
          formal_projection = true;
        } else if (active) {
          Require(address->depth.value == 0 && address->slot.value < active->slots);
        } else {
          Require(address->depth.value == 0);
          if (!highest_private_slot || highest_private_slot->value < address->slot.value)
            highest_private_slot = address->slot;
        }
      } else if (!ordinary) {
        const bool inert = semantic->effects.normal == analysis::LanguageEffect::kNone &&
            semantic->effects.before_throw == analysis::LanguageEffect::kNone &&
            semantic->effects.exceptional == analysis::ExceptionalCompletion::kImpossible;
        Require(inert || native_formals);
        bool private_function = false;
        if (!inert && !formal_projection && names && names->lookup && IsCoroutineFunctionAllocation(*semantic)) {
          const auto& creation = std::get<analysis::FunctionCreation>(semantic->operation);
          auto target = abc::ResolveMethodTarget(names->file, names->header, names->index,
              *names->lookup, names->method, creation.method);
          if (const auto* error = std::get_if<abc::MetadataError>(&target)) return *error;
          const auto* resolved = std::get_if<abc::MethodTarget>(&target);
          private_function = resolved && !resolved->attributes.sendable;
        }
        // Keep private hoisted closures in the normalized body. Until first
        // resume, an entirely private prelude only holds them in frame slots;
        // an observable operation anywhere in it still requires native formals.
        allocates_functions |= private_function;
        formal_projection |= !inert && !private_function;
      }
      const auto transfer = abc::GetControlTransfer(code[enter].decoded.opcode);
      Require(transfer && (*transfer == abc::ControlTransfer::kFallthrough ||
          *transfer == abc::ControlTransfer::kJump || *transfer == abc::ControlTransfer::kBranch));
      ++enter;
    }
    Require(!highest_private_slot || (deferred_environment && highest_private_slot->value < deferred_environment->slots));
    if (enter != frame_copy_end) {
      // Topological removal proves termination for all decisions, including
      // unreachable arms. Keep the original CFG's edges, independent of layout.
      enum class EnvironmentEntry : std::uint8_t { kUnreachable, kAbsent, kPresent, kMixed };
      const auto nodes = enter - frame_copy_end;
      std::vector<std::uint32_t> indegree(nodes), queue;
      queue.reserve(indegree.size());
      std::vector<EnvironmentEntry> environment_entry;
      if (environment_site) {
        environment_entry.resize(nodes);
        environment_entry.front() = EnvironmentEntry::kAbsent;
      }
      const auto index = [&](abc::CodeOffset pc) {
        const auto found = std::lower_bound(code.begin(), code.end(), pc, [](const auto& s, auto p) { return s.offset < p; });
        Require(found != code.end() && found->offset == pc); return static_cast<std::size_t>(found - code.begin());
      };
      const auto successors = [&](std::size_t i, auto visit) {
        const auto transfer = *abc::GetControlTransfer(code[i].decoded.opcode);
        if (transfer != abc::ControlTransfer::kJump) visit(i + 1);
        if (code[i].branch_target) visit(index(*code[i].branch_target));
      };
      for (std::size_t i = frame_copy_end; i < enter; ++i) successors(i, [&](std::size_t target) {
        Require(target >= frame_copy_end && target <= enter);
        if (target < enter) ++indegree[target - frame_copy_end];
      });
      for (std::uint32_t i = 0; i < indegree.size(); ++i) if (!indegree[i]) queue.push_back(i);
      for (std::size_t head = 0; head < queue.size(); ++head) {
        const auto site = queue[head] + frame_copy_end;
        auto state = EnvironmentEntry::kUnreachable;
        if (environment_site) {
          state = environment_entry[queue[head]];
          failure.pc = code[site].offset;
          if (state != EnvironmentEntry::kUnreachable && site == *environment_site) {
            Require(state == EnvironmentEntry::kAbsent);
            state = EnvironmentEntry::kPresent;
          } else if (state == EnvironmentEntry::kAbsent || state == EnvironmentEntry::kMixed) {
            const auto access = analysis::LiftLexicalInstruction(code[site].decoded, frame.registers);
            Require(!std::holds_alternative<analysis::LexicalStore>(access) &&
                (!std::holds_alternative<analysis::LexicalLoad>(access) ||
                    (native_formals && state == EnvironmentEntry::kAbsent)));
            formal_projection |= std::holds_alternative<analysis::LexicalLoad>(access);
          }
        }
        successors(site, [&](std::size_t target) {
          if (state != EnvironmentEntry::kUnreachable) {
            // Native entry owns this frame on every path to Prepare. A
            // bypassed allocation cannot establish that premise at a join.
            if (target == enter) Require(state == EnvironmentEntry::kPresent);
            else {
              auto& target_entry = environment_entry[target - frame_copy_end];
              if (target_entry == EnvironmentEntry::kUnreachable) target_entry = state;
              else if (target_entry != state) target_entry = EnvironmentEntry::kMixed;
            }
          }
          if (target < enter && --indegree[target - frame_copy_end] == 0) queue.push_back(target - frame_copy_end);
        });
      }
      Require(queue.size() == indegree.size());
      for (std::size_t i = enter; i < code.size(); ++i)
        if (code[i].branch_target) Require(*code[i].branch_target >= code[enter].offset);
      for (const auto& handler : body.handlers) Require(handler.offset >= code[enter].offset);
      if (ordinary || formal_projection || allocates_functions)
        for (std::size_t i = 0; i + 1 < body.tries.size(); ++i)
          Require(body.tries[i].offset >= code[enter].offset);
    }
    Require(code.size() - enter > kEntryPrefix && frame.function &&
        Op(code[enter], asynchronous ? Opcode::kCREATEASYNCGENERATOROBJ_V8 : Opcode::kCREATEGENERATOROBJ_V8) &&
        Op(code[enter + 1], Opcode::kSTA_V8) && (asynchronous || Op(code[enter + 2], Opcode::kLDUNDEFINED)));
    const auto state = Reg(code[enter + 1]); Require(state.value < frame.locals);
    failure = {Error::kKind, Check::kResumePrefix, code[enter].offset};
    std::optional<AsyncInitialResume> async_entry;
    std::optional<ResumeRegion> entry_resume;
    auto first = enter + kEntryPrefix + kDispatch;
    if (asynchronous) {
      async_entry = AsyncEntryResume(body, enter + 2, state, frame, profile, failure);
      first = async_entry->continuation;
    } else {
      entry_resume = Resume(body, enter + kEntryPrefix, state, frame, failure);
      Require(!entry_resume->cleanup && !entry_resume->next_transfer);
      first = enter + kEntryPrefix + entry_resume->protocol_size + entry_resume->continuation_reload.has_value();
    }
    Require(first < code.size() - 1);
    const auto initial_slots = async_entry ? async_entry->slots :
        std::array<std::optional<abc::RegisterId>, 2>{entry_resume->origin.result, entry_resume->origin.resume_mode};
    failure = {Error::kKind, Check::kPrelude, code[enter].offset};
    const auto callee = Reg(code[enter]);
    bool same_function = callee == *frame.function;
    for (std::size_t i = copy_begin; i < frame_copy_end;) {
      const auto& copy = code[i];
      if (!is_frame_copy(copy)) { Require(is_cell_copy(i)); i += 2; continue; }
      Require(copy.decoded.operand_count == 2 && Reg(copy).value < frame.locals && Reg(copy) != state &&
          Reg(copy) != initial_slots[0] && Reg(copy) != initial_slots[1] &&
          Reg(copy, 1).value >= frame.locals && Reg(copy, 1).value < frame.registers);
      // FunctionRegScope binds the callee to a copied local. All admitted
      // sources are immutable ABI inputs; the last write decides its identity.
      if (Reg(copy) == callee) same_function = Reg(copy, 1) == *frame.function;
      ++i;
    }
    Require(same_function);
    for (std::size_t i = frame_copy_end; i < enter; ++i) {
      const auto effect = analysis::LiftRegisterEffect(code[i].decoded, frame.registers);
      const auto* access = std::get_if<analysis::RegisterEffect>(&effect); Require(access);
      if (access->write) if (const auto* r = std::get_if<abc::RegisterId>(&*access->write)) {
        const bool parameter = *r >= frame.first_parameter;
        Require(*r != callee && (r->value < frame.locals || ((ordinary || native_formals) && parameter)));
        writes_parameters |= native_formals && parameter;
      }
    }
    failure = {Error::kKind, Check::kCompletionCatch, {}};
    std::size_t handler;
    if (asynchronous) {
      Require(code.size() >= kAsyncCatchSize);
      handler = code.size() - kAsyncCatchSize;
    } else {
      Require(!body.handlers.empty());
      const auto pc = body.handlers.back().offset;
      const auto at = std::lower_bound(code.begin() + first, code.end(), pc,
          [](const auto& site, auto offset) { return site.offset < offset; });
      Require(at != code.end() && at->offset == pc);
      handler = static_cast<std::size_t>(at - code.begin());
      failure.pc = pc;
      const auto previous = abc::GetControlTransfer(code[handler - 1].decoded.opcode);
      Require(previous == abc::ControlTransfer::kReturn || previous == abc::ControlTransfer::kThrow ||
          previous == abc::ControlTransfer::kJump);
      const auto tail = std::span(code).subspan(handler);
      const auto rethrow = analysis::ProveTransparentRethrow(tail, frame.registers, frame.locals);
      if (const auto* error = std::get_if<analysis::RethrowProofError>(&rethrow);
          error && *error == analysis::RethrowProofError::kResourceLimit)
        throw Error::kResourceLimit;
      const auto* count = std::get_if<std::size_t>(&rethrow);
      Require(count && *count == tail.size());
    }
    std::optional<std::size_t> explicit_exit;
    if (asynchronous) {
      Require(handler >= first + kAsyncExitSize && !body.tries.empty() && Op(code[handler], Opcode::kSTA_V8));
      const auto caught = Reg(code[handler]); Require(caught != state && caught.value < frame.locals);
      Require(CompletesAsyncGenerator(code, handler + kCatchState, state));
      Require(Op(code[handler + kExceptionValue], Opcode::kLDA_V8) && Reg(code[handler + kExceptionValue]) == caught &&
          Op(code[handler + kRejectExit], Opcode::kASYNCGENERATORREJECT_V8) && Reg(code[handler + kRejectExit]) == state &&
          Op(code[handler + kCatchReturn], Opcode::kRETURN));
      explicit_exit = ExplicitAsyncExit(body, first, handler, state, frame);
      if (explicit_exit) {
        const auto settle_pc = code[*explicit_exit].offset;
        for (const auto& region : std::span(body.tries).first(body.tries.size() - 1)) {
          // The source expression still owns its original exceptions. Only
          // the terminal wait and settlement use the compiler's outer catch.
          Require(std::uint64_t(region.offset.value) + region.length <= settle_pc.value);
        }
      } else {
        Require(ReadsBareAsyncExit(code, handler - kAsyncExitSize, state, frame));
      }
    }
    // The synchronous completion catch is a proved transparent rethrow. It
    // may cover invocation effects too, since their original exceptions still
    // escape the call. The async completion catch has a settlement effect.
    auto catch_begin = code[enter + (asynchronous ? 2 : 0)].offset;
    if (!asynchronous && !body.tries.empty() && body.tries.back().offset < catch_begin) {
      const auto start = std::lower_bound(code.begin(), code.end(), body.tries.back().offset,
          [](const auto& site, auto pc) { return site.offset < pc; });
      if (start != code.end() && start->offset == body.tries.back().offset)
        catch_begin = body.tries.back().offset;
    }
    failure.pc = code[handler].offset;
    Require(HasAsyncCompletionCatch(body, catch_begin, code[handler].offset, profile, frame,
        asynchronous ? CompletionCatchCoverage::kFull : CompletionCatchCoverage::kNonthrowingSuffix));
    // RETURN cleanup stays in the common graph; tree composition must route it
    // on native RETURN. Do not erase it or treat it as a normal resume effect.
    const auto yield_count = static_cast<std::size_t>(std::count_if(code.begin(), code.end(),
        [](const auto& site) { return Op(site, Opcode::kCREATEITERRESULTOBJ_V8_V8) ||
            Op(site, Opcode::kGETITERATOR_IMM8) || Op(site, Opcode::kGETITERATOR_IMM16) ||
            Op(site, Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8); }));
    GeneratorBody result;
    result.creation = code[enter].offset;
    result.requires_formal_projection = formal_projection || writes_parameters;
    result.writes_parameters = writes_parameters;
    result.ark_explicit_return = explicit_exit.has_value();
    result.body.instructions.reserve(code.size()); result.source_pcs.reserve(code.size());
    result.yields.reserve(yield_count);
    std::vector<std::uint8_t> interior(code.size()), retained(code.size(), 1);
    std::vector<ProtocolPart> protocol(code.size(), ProtocolPart::kSource);
    std::vector<YieldProtocol> yields;
    yields.reserve(yield_count);
    std::vector<std::size_t> private_sites;
    std::vector<GeneratorDelegate> delegates; delegates.reserve(yield_count);
    std::vector<analysis::AwaitRegion> await_regions;
    std::vector<AsyncYieldChecks> async_mode_tests;
    std::vector<AsyncCleanup> async_cleanups;
    std::optional<analysis::ExceptionFlow> original_flow;
    analysis::ExceptionDispatch original_dispatch;
    std::optional<analysis::NormalFlow> original_normal;
    const auto original = [&]() -> const analysis::ExceptionFlow& {
      if (!original_flow) {
        original_flow.emplace(ReadOriginalFlow(body, frame, profile, failure, &original_dispatch,
            original_normal ? &*original_normal : nullptr));
      }
      return *original_flow;
    };
    std::optional<analysis::ExceptionSsa> async_registers;
    const auto async_ssa = [&]() -> const analysis::ExceptionSsa& {
      if (!async_registers) {
        const auto& graph = original();
        failure = {Error::kKind, Check::kOriginalRegisters, code[enter].offset};
        async_registers.emplace(ReadOriginalRegisters(graph, frame));
      }
      return *async_registers;
    };
    std::optional<analysis::ExceptionSsa> delegate_registers;
    std::vector<DelegateModeFact> delegate_constants;
    DelegateOrigins delegate_origins{enter, {}};
    bool tried_delegate_registers = false;
    const auto original_delegate_registers = [&]() -> const analysis::ExceptionSsa* {
      if (!tried_delegate_registers) {
        tried_delegate_registers = true;
        try {
          if (!original_flow) original_normal.emplace();
          const analysis::ExceptionSsa* ssa;
          if (asynchronous) {
            ssa = &async_ssa();
          } else {
            const auto& graph = original();
            delegate_registers.emplace(ReadOriginalRegisters(graph, frame));
            ssa = &*delegate_registers;
          }
          const auto count = ssa->Values().size();
          delegate_constants.resize(count);
        } catch (Error error) {
          if (error != Error::kKind) throw;
        }
      }
      const auto& registers = asynchronous ? async_registers : delegate_registers;
      return registers ? &*registers : nullptr;
    };
    const auto acquisition = [&](std::size_t i) {
      if (asynchronous) return Op(code[i], Opcode::kGETASYNCITERATOR_IMM8);
      return Op(code[i], Opcode::kGETITERATOR_IMM8) || Op(code[i], Opcode::kGETITERATOR_IMM16);
    };
    // A synchronous return can enter a source finalizer that acquires
    // another iterator. The ordinary protocol jumps over that cleanup.
    // Bound the extended walk by the first entry from before the candidate:
    // MarkDelegateDefinitions forbids any such target in a projected interior.
    // A failed walk that jumps past another acquisition thus also bounds
    // the later candidate before it can replay the same suffix.
    auto next_acquire = first;
    auto next_suspend = first;
    std::size_t indexed = 0;
    std::set<abc::CodeOffset> forward_entries;
    const auto limit = [&](std::size_t begin) {
      next_acquire = std::max(next_acquire, begin + 1);
      std::optional<abc::CodeOffset> furthest;
      while (next_acquire < handler && !acquisition(next_acquire)) {
        const auto target = code[next_acquire++].branch_target;
        if (!asynchronous && target && (!furthest || *furthest < *target)) furthest = target;
      }
      auto end = next_acquire;
      if (furthest && next_acquire < handler && *furthest > code[next_acquire].offset) {
        while (indexed < begin) {
          const auto& site = code[indexed++];
          if (site.branch_target && *site.branch_target > code[begin].offset)
            forward_entries.insert(*site.branch_target);
        }
        const auto entry = forward_entries.upper_bound(code[begin].offset);
        if (entry == forward_entries.end()) end = handler;
        else if (*entry > code[next_acquire].offset) {
          end = std::ranges::lower_bound(code.begin() + next_acquire, code.begin() + handler,
              *entry, {}, &abc::BodyInstruction::offset) - code.begin();
        }
      }
      next_suspend = std::max(next_suspend, begin + 1);
      while (next_suspend < end && !Op(code[next_suspend], Opcode::kSUSPENDGENERATOR_V8)) {
        ++next_suspend;
      }
      return end;
    };
    struct DeferredDelegate {
      abc::CodeOffset begin, continuation, port;
    };
    std::optional<DeferredDelegate> deferred;
    std::vector<analysis::CompletionEdge> replaced_exceptions;
    if (names) for (std::size_t i = first; i < handler; ++i) {
      if (!acquisition(i)) continue;
      auto parsed = asynchronous ? DelegateProofResult{Error::kKind} :
          std::visit([](auto item) -> DelegateProofResult { return item; },
              ParseGeneratorDelegate(body, i, state, frame, *names));
      if (const auto* error = std::get_if<Error>(&parsed); error && *error == Error::kKind) {
        const auto end = limit(i);
        if (const auto* ssa = next_suspend < end ? original_delegate_registers() : nullptr) {
          parsed = ProveGeneratorDelegateFlow(body, i, end, state, frame, *names,
              *original_flow, original_dispatch, *ssa, delegate_constants,
              asynchronous ? analysis::YieldExecution::kAsynchronous : analysis::YieldExecution::kSynchronous,
              &delegate_origins);
        }
      }
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) return *error;
      if (const auto* error = std::get_if<Error>(&parsed)) {
        if (*error == Error::kResourceLimit) throw *error;
        continue;
      }
      std::optional<DelegateFinalizer> arm;
      if (auto* open = std::get_if<DelegateOpenReturns>(&parsed)) {
        const auto& absent = open->without_method;
        const auto& returned = open->completed_method;
        const auto port = absent && returned ? std::min(absent->entry, returned->entry) :
            absent ? absent->entry : returned->entry;
        failure = {Error::kKind, Check::kDelegateCleanup, port};
        const auto& registers = asynchronous ? async_registers : delegate_registers;
        Require(registers && original_flow);
        const auto closure = ProveDelegateCleanup(body, frame, *names, *original_flow, original_dispatch,
            *registers, delegate_constants, *open, code[handler].offset, exceptions);
        if (const auto* error = std::get_if<abc::MetadataError>(&closure)) return *error;
        if (const auto* error = std::get_if<Error>(&closure); error && *error != Error::kKind) throw *error;
        if (auto* proved = std::get_if<DelegateCleanup>(&closure)) {
          const auto missing = std::ranges::find(proved->covered, 0);
          if (missing != proved->covered.end() &&
              !DelegateCoverageClosed(*original_flow, open->delegate.begin, proved->covered, open->decisions))
            return GeneratorCompletionFailure{Error::kKind, Check::kDelegateOwnership,
                code[open->delegate.begin + (missing - proved->covered.begin())].offset};
          if (!replaced_exceptions.capacity() && !proved->replaced_exceptions.empty()) {
            const auto count = code.size(); // At most one selected raw exception per instruction.
            replaced_exceptions.reserve(count);
          }
          Require(proved->replaced_exceptions.size() <= replaced_exceptions.capacity() - replaced_exceptions.size());
          replaced_exceptions.insert(replaced_exceptions.end(), proved->replaced_exceptions.begin(),
              proved->replaced_exceptions.end());
          auto delegate = open->delegate;
          delegate.origin.return_iterator = proved->acquisition;
          parsed = std::move(delegate);
        } else {
          if (MatchDelegateReturnEffects(body, frame, *names, *original_flow, *registers, *open,
                  original_dispatch, delegate_constants, delegate_origins, &arm)) {
            if (!arm) { failure.cause = Check::kReturnCleanup; return failure; }
            auto delegate = open->delegate;
            delegate.nested = std::move(arm->nested);
            delegate.origin.continuation = code[arm->reload].offset;
            const auto terminal = code[arm->completion].offset;
            delegate.origin.return_route = analysis::YieldReturnRoute{
                code[arm->branch].offset, code[arm->cleanup].offset, terminal, terminal};
            parsed = std::move(delegate);
          } else {
            if (!asynchronous) return failure;
            deferred = DeferredDelegate{code[i].offset, open->delegate.origin.continuation, port};
            break;
          }
        }
      }
      auto delegate = std::get<GeneratorDelegate>(std::move(parsed));
      Require(delegate.end < handler);
      std::fill(interior.begin() + i + 1, interior.begin() + delegate.end, 1);
      std::fill(retained.begin() + i + 1, retained.begin() + delegate.end, 0);
      std::fill(protocol.begin() + i, protocol.begin() + delegate.end, ProtocolPart::kResume);
      if (arm) {
        retained[arm->save] = retained[arm->predicate] = retained[arm->branch] = retained[arm->reload] = 1;
        protocol[arm->save] = ProtocolPart::kDelegateSave;
        protocol[arm->predicate] = ProtocolPart::kDelegatePredicate;
        protocol[arm->reload] = ProtocolPart::kDelegateReload;
        protocol[arm->branch] = ProtocolPart::kDelegateBranch;
        std::fill(retained.begin() + arm->cleanup, retained.begin() + arm->completion + 1, 1);
        std::fill(protocol.begin() + arm->cleanup, protocol.begin() + arm->completion, ProtocolPart::kSource);
        for (auto copy : arm->pending_copies) protocol[copy] = ProtocolPart::kPayloadCopy;
        protocol[arm->completion] = ProtocolPart::kDelegateTerminal;
        private_sites.insert(private_sites.end(), arm->private_sites.begin(), arm->private_sites.end());
        for (const auto& nested : delegate.nested) {
          std::fill(retained.begin() + nested.begin + 1, retained.begin() + nested.end, 0);
          std::fill(protocol.begin() + nested.begin, protocol.begin() + nested.end, ProtocolPart::kResume);
        }
      }
      delegates.push_back(std::move(delegate)); i = delegates.back().end - 1;
    }
    forward_entries.clear();
    std::vector<DelegateModeFact>().swap(delegate_constants);
    const auto delegate_handlers = FindDelegateHandlers(body, delegates, failure);
    // Each appended group is sorted by its physical sources in a disjoint,
    // forward-scanned interval. No catch input from outside an interval is cut.
    Require(std::ranges::is_sorted(replaced_exceptions));
    if (asynchronous) {
      const auto cleanup_failure = [&] {
        return GeneratorCompletionFailure{Error::kKind, Check::kDelegateCleanup, deferred->port};
      };
      const auto implicit_exit = explicit_exit.value_or(handler - kAsyncExitSize);
      // Restore only the selected source cleanup for await discovery.
      // Keep the delegate sealed against unrelated control-flow entries.
      const auto seal_cleanups = [&](bool sealed) {
        for (const auto& delegate : delegates) {
          if (!delegate.origin.return_route) continue;
          for (auto i = delegate.begin; i < delegate.end; ++i)
            if (protocol[i] == ProtocolPart::kSource) interior[i] = sealed;
        }
      };
      seal_cleanups(false);
      auto found = analysis::FindAwaitRegions(body, profile, frame.registers,
          explicit_exit ? std::optional{code[*explicit_exit].offset} : std::nullopt, interior);
      seal_cleanups(true);
      if (const auto* error = std::get_if<analysis::AwaitRegionFailure>(&found)) {
        const auto check = error->kind == analysis::AwaitRegionError::kUnsupportedShape
            ? Check::kAwaitLayout : Check::kProjection;
        failure = {Error::kKind, check, error->pc};
        if (deferred && check == Check::kAwaitLayout && error->pc &&
            *error->pc >= deferred->begin && *error->pc < deferred->continuation)
          failure = cleanup_failure();
        throw error->kind == analysis::AwaitRegionError::kResourceLimit ? Error::kResourceLimit : Error::kKind;
      }
      if (deferred) return cleanup_failure();
      await_regions = std::get<std::vector<analysis::AwaitRegion>>(std::move(found));

      result.awaits.reserve(await_regions.size());
      // Shared AwaitRegion owns pairing, rejection and exception boundaries.
      // Retain the same await/result/mode/continuation operations used by async
      // functions. Native rejection skips the VM commits; catch-input analysis
      // must prove those lost writes unobserved by each user catch.
      std::size_t ordinary = 0;
      for (std::size_t r = 0; r < await_regions.size(); ++r) {
        const auto region = await_regions[r];
        failure = {Error::kKind, Check::kProjection, region.await};
        // The last await can resume directly at the retained implicit
        // undefined return. Its normal continuation still has one owner.
        Require(region.state == state && region.result.value < frame.locals && region.resume_mode.value < frame.locals &&
            region.await >= code[first].offset && region.continuation <= code[implicit_exit].offset);
        const auto begin = std::lower_bound(code.begin() + first, code.begin() + handler, region.await,
            [](const auto& site, auto pc) { return site.offset < pc; });
        Require(begin != code.begin() + handler && begin->offset == region.await && region.instructions);
        const auto index = static_cast<std::size_t>(begin - code.begin());
        Require(index < implicit_exit && analysis::kAwaitProtocolInstructions <= handler - index);
        // An intrinsic outbound wait is followed by AsyncYield settlement.
        // Its injected RETURN wait belongs to the same native yield. Keep
        // explicit source awaits in the common AwaitSite list independently.
        std::optional<AsyncGeneratorYield> yielded;
        if (r + 1 < await_regions.size()) {
          auto parsed = ReadAsyncGeneratorYield(body, index, state, frame, region, await_regions[r + 1], redundant);
          if (const auto* error = std::get_if<Error>(&parsed)) {
            failure = {*error, Check::kYield, region.await};
            throw *error;
          }
          if (auto* accepted = std::get_if<AsyncGeneratorYield>(&parsed)) yielded.emplace(std::move(*accepted));
        }
        if (yielded) {
          Require(yielded->end <= implicit_exit + 1);
          if (yielded->checks) {
            if (async_mode_tests.empty()) {
              async_mode_tests.reserve(yield_count);

            }
            async_mode_tests.push_back(*yielded->checks);
          }
          auto& origin = yielded->origin;
          for (std::size_t i = yielded->begin; i < yielded->end; ++i) {
            const auto pc = code[i].offset;
            interior[i] |= i != yielded->begin;
            retained[i] = pc == origin.create || pc == origin.result_store || pc == origin.mode ||
                pc == origin.mode_store;
            protocol[i] = ProtocolPart::kResume;
          }
          if (const auto& cleanup = yielded->cleanup) {
            failure = {Error::kKind, Check::kReturnCleanup, code[cleanup->first].offset};
            if (async_cleanups.empty()) {
              async_cleanups.reserve(yield_count);

            }
            Require(async_cleanups.empty() || async_cleanups.back().sites.completion < cleanup->first);
            std::fill(retained.begin() + cleanup->test, retained.begin() + cleanup->branch + 1, 1);
            std::fill(retained.begin() + cleanup->first, retained.begin() + cleanup->settlement, 1);
            std::fill(protocol.begin() + cleanup->first, protocol.begin() + cleanup->settlement, ProtocolPart::kSource);
            async_cleanups.push_back({*cleanup, result.yields.size(),
                {origin, 0, cleanup->settlement - cleanup->first, 0}});
          }
          if (const auto next = yielded->next_transfer) {
            retained[*next] = 1;
            protocol[*next] = ProtocolPart::kNextTransfer;
          }
          result.yields.push_back({origin.create, origin.mode, origin});
          ++r; continue;
        }
        for (std::size_t step = 0; step < analysis::kAwaitProtocolInstructions; ++step) {
          const auto pc = code[index + step].offset;
          Require((*region.instructions)[step] == pc);
          // Its resume commits stay sealed. A separate continuation proof
          // admits independent predecessors after all awaits are classified.
          interior[index + step] |= step != 0;
          retained[index + step] = pc == region.await || pc == region.result_store || pc == region.mode ||
              pc == region.mode_store || pc == region.continuation;
          protocol[index + step] = ProtocolPart::kResume;
        }
        result.awaits.push_back({region.await, region, region.mode});
        await_regions[ordinary++] = region;
      }
      await_regions.resize(ordinary);
    }
    // Legacy frame-only entry keeps its original sealed interior. The new
    // private prelude has its own acyclic/closed-entry proof above.
    std::fill(interior.begin() + (enter == frame_copy_end ? 0 : enter),
              interior.begin() + first, 1);
    const auto retain_bare_exit = [&](std::size_t exit) {
      std::fill(retained.begin() + exit + kSaveExitValue, retained.begin() + exit + kExitReturn, 0);
      std::fill(interior.begin() + exit + kSaveExitValue, interior.begin() + exit + kAsyncExitSize, 1);
      // The source value may also be the continuation of a preceding await.
      std::fill(protocol.begin() + exit + kSaveExitValue, protocol.begin() + exit + kAsyncExitSize,
          ProtocolPart::kAsyncBareReturn);
    };
    if (explicit_exit) {
      std::fill(retained.begin() + *explicit_exit + 1, retained.begin() + handler, 0);
      std::fill(interior.begin() + *explicit_exit + 1, interior.begin() + handler, 1);
      protocol[*explicit_exit] = ProtocolPart::kResume;
    } else if (asynchronous) {
      // Erase only the implicit VM settlement and keep the actual undefined
      // load and Return as the fallthrough completion.
      retain_bare_exit(handler - kAsyncExitSize);
    }
    std::vector<analysis::CompletedAsyncExit> bare_exits;
    std::vector<analysis::CompletedAsyncExit> copied_bare_exits;
    const auto capture_bare_exit = [&](std::size_t exit) {
      bare_exits.push_back({{static_cast<std::uint32_t>(exit)}, {static_cast<std::uint32_t>(exit + kExitReturn)}});
    };
    if (asynchronous) {
      const auto end = explicit_exit.value_or(handler - kAsyncExitSize);
      for (auto i = first; end - i >= kAsyncExitSize; ++i) {
        if (!retained[i] || !ReadsBareAsyncExit(code, i, state, frame) ||
            !std::ranges::all_of(std::span(protocol).subspan(i + kSaveExitValue, kAsyncExitSize - kSaveExitValue),
                [](ProtocolPart part) { return part == ProtocolPart::kSource; })) continue;
        if (bare_exits.empty()) {
          bare_exits.reserve(yield_count);
        }
        capture_bare_exit(i);
        retain_bare_exit(i);
        i += kAsyncExitSize - 1;
      }
      bool unclaimed_resolution = false;
      for (auto i = first; i < end; ++i) {
        if (retained[i] && protocol[i] == ProtocolPart::kSource &&
            Op(code[i], Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8)) {
          unclaimed_resolution = true;
          break;
        }
      }
      if (unclaimed_resolution) {
        const auto& ssa = async_ssa();
        std::vector<std::uint8_t> selected(code.size());
        for (auto i = first; i < end; ++i) {
          selected[i] = retained[i] && protocol[i] == ProtocolPart::kSource;
        }
        copied_bare_exits = ProveBareAsyncReturnFlows(body, frame, *original_flow, ssa, enter, selected);
        for (const auto exit : copied_bare_exits) {
          const auto begin = exit.first.value;
          const auto after = std::size_t(exit.last.value) + 1;
          std::fill(retained.begin() + begin + 1, retained.begin() + after, 0);
          std::fill(interior.begin() + begin + 1, interior.begin() + after, 1);
          std::fill(protocol.begin() + begin, protocol.begin() + after, ProtocolPart::kAsyncBareReturn);
        }
      }
      if (!bare_exits.empty() || !copied_bare_exits.empty()) {
        if (!explicit_exit) {
          capture_bare_exit(end);
        }
        // Check original entries, including branches removed with another
        // coroutine protocol. Only the undefined load can admit an entry.
        for (std::size_t i = 0; i < code.size(); ++i) {
          const auto& site = code[i];
          if (!site.branch_target) continue;
          const auto at = std::ranges::lower_bound(code, *site.branch_target, {}, &abc::BodyInstruction::offset);
          if (at != code.end() && at->offset == *site.branch_target &&
              protocol[at - code.begin()] == ProtocolPart::kAsyncBareReturn && interior[at - code.begin()]) {
            const analysis::InstructionId target{static_cast<std::uint32_t>(at - code.begin())};
            const auto owner = std::ranges::lower_bound(copied_bare_exits, target, {}, &analysis::CompletedAsyncExit::last);
            if (owner != copied_bare_exits.end() && owner->first <= target &&
                owner->first.value <= i && i <= owner->last.value) continue;
            failure = {Error::kKind, Check::kProjection, site.offset};
            throw Error::kKind;
          }
        }
      }
    }
    const auto retain = [&](std::size_t i) {
      result.body.instructions.push_back(code[i]); result.source_pcs.push_back(code[i].offset);
    };
    // Parse exact handshakes first, including yields compiled inside RETURN
    // cleanup. handleReturn_ suppresses recursive outer cleanup injection in
    // pinned OH7 FunctionBuilder::HandleCompletion; nested cleanup routes stay
    // unsupported. Thus each instruction belongs to at most one cleanup and
    // one handshake: O(I + Y log I), no repeated nested-slice graph walks.
    std::size_t cleanup_end = 0;
    std::vector<std::uint8_t> false_done;
    std::vector<analysis::SsaValueId> done_inputs;
    if (!asynchronous) for (std::size_t site = first; site < handler; ++site) {
      const auto& create = code[site];
      if (protocol[site] == ProtocolPart::kResume || !Op(create, Opcode::kCREATEITERRESULTOBJ_V8_V8)) continue;
      failure = {Error::kKind, Check::kYield, create.offset};
      const auto value = Reg(create), done = Reg(create, 1);
      Require(site + 1 < handler && Op(code[site + 1], Opcode::kSUSPENDGENERATOR_V8));
      const auto active_state = Reg(code[site + 1]);
      Require(active_state.value < frame.locals && value != done && value != active_state &&
          done != active_state && value.value < frame.registers &&
          done.value < frame.locals);
      // The sealed prefix proves false locally. Otherwise retain every producer
      // in source order and prove the done operand over all incoming SSA edges.
      auto i = site;
      if (site - first >= kCreateYieldResult && Op(code[site - kCreateYieldResult], Opcode::kLDFALSE) &&
          Op(code[site - 1], Opcode::kSTA_V8) && Reg(code[site - 1]) == done) {
        i -= kCreateYieldResult;
      } else {
        if (!original_flow) original_normal.emplace();
        const auto& graph = original();
        if (!delegate_registers) delegate_registers.emplace(ReadOriginalRegisters(graph, frame));
        if (false_done.empty()) false_done.resize(delegate_registers->Values().size());
        VerifyOriginalConstant(body, graph, *delegate_registers, site, done, 1, false_done, done_inputs, failure);
      }
      const auto suspend = site + 1;
      auto resume = Resume(body, suspend, active_state, frame, failure);
      const auto occupied = resume.protocol_size + resume.continuation_reload.has_value();
      Require(occupied <= handler - suspend);
      Require(i >= cleanup_end || (!resume.cleanup && suspend + occupied <= cleanup_end));
      if (resume.cleanup) cleanup_end = suspend + resume.return_body + resume.cleanup;
      auto& region = resume.origin;
      region.create = create.offset; region.value = value;
      // Only validated VM protocol operations may access the state register.
      // An inner result/mode may never alias an outer pending completion.
      std::fill(protocol.begin() + i + kLoadYieldDone, protocol.begin() + suspend, ProtocolPart::kYieldPrefix);
      std::fill(protocol.begin() + suspend, protocol.begin() + suspend + resume.return_body, ProtocolPart::kResume);
      std::fill(protocol.begin() + suspend + resume.return_body + resume.cleanup,
          protocol.begin() + suspend + resume.protocol_size, ProtocolPart::kResume);
      yields.push_back({i, suspend, std::move(resume)});
    }
    if (!original_flow && ((!asynchronous && entry_resume->throw_copies) ||
        std::ranges::any_of(yields, [](const auto& item) { return item.resume.throw_copies != 0; })))
      original_normal.emplace();
    // Only an owned handler can enter the otherwise sealed RETURN corridor.
    // Index the already parsed disjoint intervals, and check actual throwing
    // edges on the original graph. A covering try may overlap the corridor
    // without creating an incoming exception from the overlap.
    std::vector<ResumeRegion*> cleanup_owners;
    if (body.handlers.size() > 1 || !async_cleanups.empty()) {
      const auto count = async_cleanups.size() + static_cast<std::size_t>(std::count_if(yields.begin(), yields.end(),
          [](const auto& yield) { return yield.resume.cleanup != 0; }));
      cleanup_owners.reserve(count);

      for (auto& yield : yields) if (yield.resume.cleanup) cleanup_owners.push_back(&yield.resume);
      for (auto& cleanup : async_cleanups) cleanup_owners.push_back(&cleanup.resume);
    }
    const auto cleanup_predecessor = [&](abc::CodeOffset pc) -> ResumeRegion* {
      const auto after = std::upper_bound(cleanup_owners.begin(), cleanup_owners.end(), pc,
          [](auto target, const auto* resume) { return target < resume->origin.return_route->cleanup; });
      return after == cleanup_owners.begin() ? nullptr : *std::prev(after);
    };
    const auto cleanup_owner = [&](abc::CodeOffset pc) -> ResumeRegion* {
      auto* owner = cleanup_predecessor(pc);
      return owner && pc < owner->origin.return_route->payload ? owner : nullptr;
    };
    if (!cleanup_owners.empty()) {
      bool has_local_handlers = false;
      for (std::size_t h = 0; h < body.handlers.size(); ++h) {
        const auto& caught = body.handlers[h];
        auto* owner = cleanup_owner(caught.offset);
        if (!owner) continue;
        // The delegate owns its close handler. Include the original edges
        // for reachability without projecting an additional source catch.
        if (!delegate_handlers.catches.empty() && delegate_handlers.catches[h]) {
          owner->has_local_handler = true;
          has_local_handlers = true;
          continue;
        }
        failure = {Error::kKind, Check::kReturnCleanup, caught.offset};
        const auto target = std::lower_bound(code.begin(), code.end(), caught.offset,
            [](const auto& site, auto pc) { return site.offset < pc; });
        Require(target != code.end() && target->offset == caught.offset &&
            protocol[target - code.begin()] == ProtocolPart::kSource &&
            std::uint64_t(caught.offset.value) + caught.length <= owner->origin.return_route->payload.value);
        owner->has_local_handler = true;
        owner->handler_at_cleanup_entry |= caught.offset == owner->origin.return_route->cleanup;
        has_local_handlers = true;
      }
      if (has_local_handlers) {
        const auto& graph = original();
        for (const auto& node : graph.nodes) {
          if (!node.exception || !node.exception->target) continue;
          const auto target = node.exception->target->handler_pc;
          if (const auto* owner = cleanup_owner(target)) {
            failure = {Error::kKind, Check::kReturnCleanup, node.exception->before};
            Require(cleanup_owner(node.exception->before) == owner);
          }
        }
      }
    }
    // AwaitRegion marks every source suspension before cleanup reachability
    // runs. Intersect with its retained sites so the intrinsic handshakes
    // stay erased. A local handler uses the same owned exception edges as
    // synchronous RETURN cleanup.
    std::vector<std::uint8_t> pending_transport;
    if (!async_cleanups.empty()) {
      const auto& ssa = async_ssa();
      std::vector<RegisterValueTransport> routes;
      routes.reserve(async_cleanups.size());
      for (const auto& cleanup : async_cleanups) {
        const auto& sites = cleanup.sites;
        const auto seed = std::ranges::lower_bound(code, sites.awaited_result_store, {},
            &abc::BodyInstruction::offset);
        Require(seed != code.end() && seed->offset == sites.awaited_result_store &&
            seed < code.begin() + sites.first);
        routes.push_back({static_cast<std::size_t>(seed - code.begin()), sites.first,
            sites.settlement, sites.resolve, Reg(code[sites.resolve], 1)});
      }
      auto proof = ProveRegisterValueTransport(body, frame, *original_flow, ssa, routes);
      if (const auto* error = std::get_if<RegisterTransportFailure>(&proof)) {
        failure = {Error::kKind, Check::kReturnCleanup, error->pc};
        throw Error::kKind;
      }
      pending_transport = std::get<std::vector<std::uint8_t>>(std::move(proof));
    }
    for (auto& cleanup : async_cleanups) {
      const auto& sites = cleanup.sites;
      failure = {Error::kKind, Check::kReturnCleanup, code[sites.first].offset};
      const auto live = ValidateCleanup(body, sites.first, cleanup.resume, frame, protocol,
          cleanup.resume.has_local_handler ? &*original_flow : nullptr, failure, pending_transport);
      Require(!live.empty());
      for (auto i = sites.first; i < sites.settlement; ++i)
        retained[i] &= live[i - sites.first];
      if (live.back()) {
        retained[sites.settlement] = retained[sites.completion] = 1;
        pending_transport[sites.settlement] = kPendingSettlement;
      } else {
        result.yields[cleanup.yield].origin.return_route->completion.reset();
      }
    }
    std::fill(retained.begin() + enter, retained.begin() + first, 0);
    std::vector<std::uint8_t> preserving_reloads;
    // A synchronous finally can spill the pending result before a throwing
    // call and restore it in a local handler. Prove the preserving reload
    // against the original resume definition on every incoming edge.
    if (entry_resume && !asynchronous) {
      std::vector<RegisterValueTransport> routes;
      for (const auto& item : yields) {
        if (!item.resume.cleanup || !item.resume.has_local_handler) continue;
        const auto first = item.suspend + item.resume.return_body;
        const auto end = first + item.resume.cleanup;
        const auto result = item.resume.origin.result;
        const auto saves_result = [&](const auto& site) {
          return Op(site, Opcode::kMOV_V8_V8) && Reg(site, 1) == result;
        };
        if (std::any_of(code.begin() + first, code.begin() + end, saves_result))
          routes.push_back({item.suspend + kStoreResult, first, end, end, result});
      }
      if (!routes.empty()) {
        const auto& graph = original();
        if (!delegate_registers) delegate_registers.emplace(ReadOriginalRegisters(graph, frame));
        auto proof = ProveRegisterValueTransport(body, frame, graph, *delegate_registers, routes);
        if (const auto* error = std::get_if<RegisterTransportFailure>(&proof))
          return GeneratorCompletionFailure{Error::kKind, Check::kReturnCleanup, error->pc};
        preserving_reloads.resize(code.size());
        for (const auto& route : routes) {
          Require(Op(code[route.consumer], Opcode::kLDA_V8) && Reg(code[route.consumer]) == route.result);
          preserving_reloads[route.consumer] = 1;
        }
        pending_transport = std::get<std::vector<std::uint8_t>>(std::move(proof));
        for (std::size_t i = 0; i < pending_transport.size(); ++i) {
          if (pending_transport[i] && (!Op(code[i], Opcode::kMOV_V8_V8) || protocol[i] != ProtocolPart::kSource))
            pending_transport[i] = 0;
        }
      }
    }
    const bool prepared = async_entry && async_entry->suspend > enter + kEntryPrefix;
    if (prepared)
      std::fill(retained.begin() + enter + 2, retained.begin() + async_entry->suspend, 1);
    std::fill(retained.begin() + handler, retained.end(), 0);
    for (auto& parsed : yields) {
      const auto i = parsed.prefix, suspend = parsed.suspend;
      auto& resume = parsed.resume;
      failure = {Error::kKind, Check::kDelegateOwnership, resume.origin.suspend};
      const auto cleanup_begin = suspend + resume.return_body;
      const auto cleanup_end = cleanup_begin + resume.cleanup;
      std::span<const GeneratorDelegate> nested;
      if (resume.cleanup) {
        auto first_delegate = std::ranges::lower_bound(delegates, cleanup_begin, {}, &GeneratorDelegate::begin);
        auto after = first_delegate;
        while (after != delegates.end() && after->begin < cleanup_end) {
          Require(after->end <= cleanup_end);
          ++after;
        }
        nested = {first_delegate, after};
      }
      failure = {Error::kKind, Check::kReturnCleanup, resume.origin.suspend};
      const auto cleanup = ValidateCleanup(body, suspend, resume, frame, protocol,
          resume.has_local_handler ? &*original_flow : nullptr, failure, {}, nested,
          asynchronous ? std::span<const std::uint8_t>{} : std::span<const std::uint8_t>{pending_transport});
      const bool reachable = retained[i];
      const auto protocol_end = suspend + resume.protocol_size;
      // Leave the ordinary continuation to its enclosing region. In nested
      // RETURN cleanup it still inherits the outer protocol's entry boundary.
      // Seal the local initializer when it supplies the proof. With a
      // reaching-definition proof, only the create is the protocol entry.
      std::fill(interior.begin() + i + kSaveYieldDone, interior.begin() + protocol_end, 1);
      // Strip protocol, leaving ordinary cleanup instructions in the shared IR.
      std::fill(retained.begin() + suspend, retained.begin() + protocol_end, 0);
      if (!reachable) {
        std::fill(retained.begin() + i, retained.begin() + suspend, 0);
        if (resume.continuation_reload) retained[*resume.continuation_reload] = 0;
        continue;
      }
      for (auto step : {kStoreResult, kMode, kStoreMode}) retained[suspend + step] = 1;
      if (resume.cleanup) {
        for (std::size_t step = kDispatch; step < resume.return_body + resume.cleanup + kPreservingTailSize; ++step) {
          if (step >= resume.return_body && !cleanup.empty() && !cleanup[step - resume.return_body]) continue;
          retained[suspend + step] = 1;
        }
      }
      // Reachability is over the original body. Keep only the certified
      // delegate boundary until retained-use verification selects copies.
      for (const auto& item : nested)
        std::fill(retained.begin() + item.begin + 1, retained.begin() + item.end, 0);
      if (resume.continuation_reload) retained[*resume.continuation_reload] = 1;
      if (resume.next_transfer) {
        retained[*resume.next_transfer] = 1;
        protocol[*resume.next_transfer] = ProtocolPart::kNextTransfer;
      }
      const auto& region = resume.origin;
      result.yields.push_back({region.create, region.mode, region,
          resume.captures_return_test ? std::optional{region.return_route->cleanup} : std::nullopt});
    }
    for (const auto& delegate : delegates) {
      Require(retained[delegate.begin]);
      result.yields.push_back({delegate.origin.create, {}, delegate.origin});
      for (const auto& nested : delegate.nested)
        result.yields.push_back({nested.origin.create, {}, nested.origin});
    }
    std::sort(result.yields.begin(), result.yields.end(), [](const auto& a, const auto& b) { return a.origin.create < b.origin.create; });
    const auto await_continuation = [&](abc::CodeOffset pc) -> const analysis::AwaitRegion* {
      const auto next = std::ranges::lower_bound(await_regions, pc, {}, &analysis::AwaitRegion::await);
      return next != await_regions.begin() && std::prev(next)->continuation == pc ? &*std::prev(next) : nullptr;
    };
    const auto is_await_boundary = [&](abc::CodeOffset pc) {
      return await_continuation(pc) ||
          std::ranges::binary_search(await_regions, pc, {}, &analysis::AwaitRegion::await);
    };
    if (asynchronous) {
      // A user entry cannot bypass invocation or the retained resume writes.
      // A half-open range can end at a retained ordinary await continuation:
      // the await proof covers its entire interior and its exceptional input.
      // This does not grant entries to that continuation from elsewhere.
      const auto boundary = [&](std::uint64_t pc, bool exit) {
        const auto found = std::lower_bound(code.begin(), code.end(), pc,
            [](const auto& site, auto value) { return site.offset.value < value; });
        failure.pc.reset();
        Require(found != code.end() && found->offset.value == pc);
        failure.pc = found->offset;
        const auto i = static_cast<std::size_t>(found - code.begin());
        if (!interior[i]) return;
        if (const auto* owner = cleanup_predecessor(found->offset); owner && retained[i]) {
          const auto payload = owner->origin.return_route->payload;
          if ((exit && found->offset == payload) || (found->offset < payload &&
              (protocol[i] == ProtocolPart::kSource || is_await_boundary(found->offset)))) return;
        }
        Require(exit && retained[i]);
        Require(await_continuation(found->offset));
      };
      for (std::size_t t = 0; t + 1 < body.tries.size(); ++t) {
        if (!delegate_handlers.tries.empty() && delegate_handlers.tries[t])
          continue;
        boundary(body.tries[t].offset.value, false);
        boundary(std::uint64_t(body.tries[t].offset.value) + body.tries[t].length, true);
      }
      for (std::size_t h = 0; h + 1 < body.handlers.size(); ++h) {
        if (!delegate_handlers.catches.empty() && delegate_handlers.catches[h])
          continue;
        boundary(body.handlers[h].offset.value, false);
        boundary(std::uint64_t(body.handlers[h].offset.value) + body.handlers[h].length, true);
      }
    }
    failure = {Error::kKind, Check::kErasedDefinition, code[first].offset};
    const bool initial_observed = async_entry &&
        InitialSlotsObserved(body, first, handler, initial_slots, frame, failure);
    bool needs_original = false, relocated_state = false, extended_throw = false;
    if (entry_resume) {
      const auto collect = [&](const ResumeRegion& resume) {
        relocated_state |= resume.origin.state != state;
        extended_throw |= resume.throw_test.has_value();
        needs_original |= resume.origin.resume_mode == state || resume.return_test.has_value() || resume.throw_test.has_value() ||
            resume.discarded_accumulator.has_value() || resume.reads_cleanup_mode || resume.throw_copies != 0;
      };
      collect(*entry_resume);
      for (const auto& item : yields) collect(item.resume);
    }
    auto source_entry = prepared ? enter + 2 : first;
    bool verified_resume_registers = false;
    std::vector<analysis::ResumeWrite> resume_writes;
    std::vector<std::uint8_t> covered;
    const auto verify_resume_registers = [&] {
      failure = {Error::kKind, Check::kOriginalRegisters, entry_resume->origin.suspend};
      const auto& graph = original();
      if (!delegate_registers) delegate_registers.emplace(ReadOriginalRegisters(graph, frame));
      try {
        VerifyResumeRegisters(body, frame, graph, enter + 1,
            {enter, enter + kEntryPrefix, *entry_resume}, yields, delegates, retained, protocol,
            source_entry, failure, &*delegate_registers, original_normal ? &*original_normal : nullptr,
            replaced_exceptions, preserving_reloads, pending_transport, std::move(delegate_origins.values), resume_writes, covered,
            std::move(false_done), std::move(done_inputs));
      } catch (Error error) {
        // Reuse the failed check's original SSA. Only a proved private state
        // transfer changes the premise for a single fresh layout verification.
        if (state_copies && error == Error::kKind && failure.cause == Check::kStateDefinition)
          *state_copies = ProveAsyncStateCopies(body, frame, enter, state, graph, *delegate_registers);
        throw;
      }
      verified_resume_registers = true;
    };
    std::optional<GeneratorCompletionFailure> resume_failure;
    // Initial discriminators and delegated yields can carry source definitions.
    // Select them before emission, but keep projection failures first: an
    // unclaimed VM instruction cannot be diagnosed as ordinary source.
    if (entry_resume && (entry_resume->return_test || entry_resume->throw_test ||
        extended_throw || relocated_state || !pending_transport.empty() ||
        std::ranges::any_of(delegates, [](const auto& item) {
          return std::holds_alternative<analysis::DelegateErasedDefinitions>(*item.origin.private_registers);
        }))) {
      try { verify_resume_registers(); }
      catch (Error error) {
        if (error != Error::kKind) throw;
        resume_failure = failure;
      }
    }
    failure = {Error::kKind, Check::kProjection, {}};
    std::size_t next_protocol = 0;
    // The native yield result must survive the synthetic NEXT test. The
    // original iterator spill is private on every retained path. RETURN
    // payloads stay native, including when the inner method changes them.
    std::optional<abc::DecodedInstruction> spill;
    std::optional<std::size_t> next_predicate;
    for (std::size_t i = 0; i < handler; ++i) {
      if (!retained[i]) continue;
      failure.pc = code[i].offset;
      const bool yield = next_protocol < result.yields.size() && code[i].offset == result.yields[next_protocol].origin.create;
      if (yield) ++next_protocol;
      const auto transport = pending_transport.empty() ? std::uint8_t{} : pending_transport[i];
      if (ProjectedReturn(protocol[i])) {
        retain(i);
        auto& site = result.body.instructions.back();
        const auto size = site.decoded.size;
        if (protocol[i] == ProtocolPart::kDelegateSave) {
          // Synchronous SSA is checked above. Async delegates must pass
          // VerifyAsyncResumeModes before this projection can be published.
          Require(!spill && (verified_resume_registers || resume_failure || (asynchronous && async_registers)));
          spill = site.decoded;
        } else if (protocol[i] == ProtocolPart::kDelegateReload) {
          Require(spill.has_value());
          site.branch_target.reset();
          site.decoded = *spill;
          site.decoded.opcode = Opcode::kLDA_V8;
          site.decoded.operands[0].access = abc::OperandAccess::kRead;
          site.decoded.accumulator_read = false;
          site.decoded.accumulator_write = true;
          spill.reset();
        } else if (protocol[i] == ProtocolPart::kDelegatePredicate) {
          site.branch_target.reset();
          next_predicate = result.body.instructions.size() - 1;
          site.decoded = {.opcode = Opcode::kLDFALSE, .size = size, .accumulator_write = true};
        } else if (protocol[i] == ProtocolPart::kDelegateBranch) {
          Require(site.decoded.conditional && site.branch_target);
          const auto condition = analysis::LiftBranchCondition(site.decoded);
          const auto* test = std::get_if<analysis::UnaryExpression>(&condition);
          Require(test && std::holds_alternative<analysis::Accumulator>(test->input) &&
              (test->op == analysis::UnaryOperator::kFalseOrZero ||
               test->op == analysis::UnaryOperator::kTrueOrNonzeroNumber));
          // Retain the original branch encoding and polarity. NEXT takes
          // the edge, while the completion tree owns the fallthrough.
          Require(next_predicate.has_value());
          auto& predicate = result.body.instructions[*next_predicate].decoded;
          next_predicate.reset();
          Require(predicate.opcode == Opcode::kLDFALSE);
          if (test->op == analysis::UnaryOperator::kTrueOrNonzeroNumber) predicate.opcode = Opcode::kLDTRUE;
        } else {
          site.branch_target.reset();
          site.decoded = {.opcode = protocol[i] == ProtocolPart::kPayloadCopy ?
              Opcode::kNOP : Opcode::kRETURNUNDEFINED, .size = size};
        }
        continue;
      }
      const bool private_copy = transport == kPendingCopy;
      if (!private_copy && protocol[i] != ProtocolPart::kResume && protocol[i] != ProtocolPart::kNextTransfer &&
          protocol[i] != ProtocolPart::kAsyncBareReturn) {
        const auto access = abc::GetRegisterAccesses(code[i].decoded, frame.registers);
        const auto* known = std::get_if<abc::RegisterAccesses>(&access); Require(known != nullptr);
        for (std::size_t j = 0; j < known->count; ++j) {
          const auto& window = known->windows[j];
          if (i >= enter && state.value >= window.first.value && state.value - window.first.value < window.count) {
            // A local can be recycled for a source value, including on an
            // abrupt exit. The raw SSA must exclude observation of the old
            // generator object and prove its identity at every resume.
            Require(entry_resume.has_value());
            needs_original = true;
          }
          if (asynchronous && initial_observed && i >= first && i < handler - kAsyncExitSize) {
            // Initial resumed values/mode have no source counterpart. Reuse
            // of these locals is admitted only when no path reads them before
            // an overwrite (InitialSlotsObserved); otherwise refuse.
            for (const auto slot : initial_slots)
              Require(!slot || slot->value < window.first.value || slot->value - window.first.value >= window.count);
          }
        }
        const auto control = abc::GetControlTransfer(code[i].decoded.opcode);
        Require(control && *control != abc::ControlTransfer::kSuspend);
        if (asynchronous) Require(*control != abc::ControlTransfer::kReturn);
        Require(!Op(code[i], Opcode::kCREATEGENERATOROBJ_V8) && !Op(code[i], Opcode::kRESUMEGENERATOR) &&
            !Op(code[i], Opcode::kGETRESUMEMODE));
        // Only the exact certified create instruction survives as a native yield.
        if (Op(code[i], Opcode::kCREATEITERRESULTOBJ_V8_V8))
          Require(yield);
      }
      retain(i);
      if (private_copy) {
        auto& copy = result.body.instructions.back().decoded;
        copy = {.opcode = Opcode::kNOP, .size = copy.size};
      }
      // Preserve the completion without an evaluated return operand.
      if (protocol[i] == ProtocolPart::kAsyncBareReturn) {
        auto& completion = result.body.instructions.back();
        completion.decoded = {.opcode = Opcode::kRETURNUNDEFINED, .size = completion.decoded.size};
        completion.branch_target.reset();
      }
      if (explicit_exit == i)
        result.body.instructions.back().decoded = code[handler - 1].decoded;
      // Completion-tree composition owns this preserving endpoint. Its
      // placeholder must carry no ordinary frame read: the native yield
      // settles the actual awaited payload independently of slot reuse.
      if (transport == kPendingSettlement)
        result.body.instructions.back().decoded = {
            .opcode = Opcode::kLDUNDEFINED, .size = code[i].decoded.size, .accumulator_write = true};
      if (protocol[i] == ProtocolPart::kNextTransfer) {
        auto& transfer = result.body.instructions.back();
        ProjectNextTransfer(transfer.decoded);
        if (asynchronous) {
          Require(next_protocol != 0 && result.yields[next_protocol - 1].origin.branch == code[i].offset);
          transfer.branch_target = result.yields[next_protocol - 1].origin.continuation;
        }
      }
    }
    if (resume_failure) {
      failure = *resume_failure;
      throw Error::kKind;
    }
    Require(!spill);
    // Rewritten RETURN dispatch bypasses the erased VM THROW/NEXT handshake.
    std::size_t next_return = 0;
    for (auto& site : result.body.instructions) {
      while (next_return < result.yields.size() && (!result.yields[next_return].origin.return_route ||
          result.yields[next_return].origin.return_route->branch < site.offset)) ++next_return;
      if (next_return < result.yields.size() && result.yields[next_return].origin.return_route &&
          result.yields[next_return].origin.return_route->branch == site.offset)
        site.branch_target = result.yields[next_return].origin.continuation;
    }
    Require(!result.body.instructions.empty());
    std::vector<abc::CodeOffset> await_joins;
    // Selected catch must be identical at the native yield and VM THROW site;
    // result/mode writes lost on native THROW must be dead at handler entry.
    const auto catch_inputs = [&] {
      if (entry_resume && !verified_resume_registers && needs_original)
        verify_resume_registers();
      delegate_registers.reset();
      if (asynchronous && (!async_mode_tests.empty() || !bare_exits.empty() || !async_cleanups.empty() ||
                           !delegates.empty() || async_registers)) {
        const auto& graph = original();
        const auto& ssa = async_ssa();
        if (!bare_exits.empty())
          VerifyBareAsyncExits(body, graph, ssa, enter + 1, bare_exits, failure);
        if (!async_mode_tests.empty() || !async_cleanups.empty() || !delegates.empty())
          VerifyAsyncResumeModes(body, frame, graph, ssa, async_mode_tests, async_cleanups, delegates,
              enter + 1, state, retained, protocol, pending_transport, failure,
              original_normal ? &*original_normal : nullptr, replaced_exceptions, covered);
        async_registers.reset();
      }
      std::vector<analysis::CompletionEdge>().swap(replaced_exceptions);
      if (original_normal) {
        original_normal.reset();
      }
      if (!copied_bare_exits.empty()) {
        const auto count = bare_exits.size() + copied_bare_exits.size();
        std::vector<analysis::CompletedAsyncExit> combined;
        combined.reserve(count);
        std::ranges::merge(bare_exits, copied_bare_exits, std::back_inserter(combined), {},
            &analysis::CompletedAsyncExit::first, &analysis::CompletedAsyncExit::first);
        bare_exits = std::move(combined);
        std::vector<analysis::CompletedAsyncExit>().swap(copied_bare_exits);
      }
      if (!await_regions.empty()) {
        // The original await proof admits a shared continuation. Verify its
        // source branch in the same exception context before permitting it to
        // bypass the normalized wait. Other protected entries remain sealed.
        std::optional<analysis::ExceptionDispatch> local;
        for (const auto& site : result.body.instructions) {
          if (!site.branch_target) continue;
          const auto* awaited = await_continuation(*site.branch_target);
          if (!awaited) continue;
          if (!original_flow && !local) {
            auto built = analysis::BuildExceptionDispatch(body, profile);
            if (const auto* error = std::get_if<analysis::DispatchFailure>(&built)) {
              if (error->kind == analysis::DispatchError::kResourceLimit) throw Error::kResourceLimit;
              throw Error::kKind;
            }
            local.emplace(std::get<analysis::ExceptionDispatch>(std::move(built)));
          }
          const auto& dispatch = local ? *local : original_dispatch;
          if (dispatch.Find(site.offset) == dispatch.Find(awaited->await)) {
            await_joins.push_back(site.offset);
          }
        }
      }
      failure = {Error::kKind, Check::kCatchInput, {}};
      // Release SSA before checking catch inputs and reuse its original graph.
      const auto implicit_exit = asynchronous
          ? std::optional{code[explicit_exit.value_or(handler - kAsyncExitSize)].offset} : std::nullopt;
      bool indexed_writes = false;
      const auto cover_retained_writes = [&] {
        if (indexed_writes) return;
        indexed_writes = true;
        if (!result.yields.empty()) {
          covered.resize(code.size());
          // Interior seals control entry, not ordinary writes within RETURN
          // cleanup. Their retained Commit kills the old value on that path
          // only. Before and injected THROW still follow their own edges.
          for (auto i = first; i < code.size(); ++i)
            covered[i] |= retained[i] && interior[i] && protocol[i] == ProtocolPart::kSource &&
                (pending_transport.empty() || !pending_transport[i]);
        }
        if (!asynchronous) return;
        // Only successful protocol commits can end a prior resume probe.
        // Delegate and settlement proofs own the reads. VerifyAsyncResumeModes
        // checked that no retained observer consumes the private definition.
        if (!private_sites.empty()) {
          covered.resize(code.size());
          for (auto i : private_sites)
            if (!retained[i] && protocol[i] == ProtocolPart::kResume) covered[i] = 1;
        }
        // A direct yield with no RETURN cleanup has no source observer
        // inside its protocol. Its role-specific NEXT and handler probes
        // independently cover native paths bypassing each private write.
        for (const auto& site : result.yields) {
          const auto& region = site.origin;
          if (region.return_route || !region.private_registers) continue;
          const auto* roles = std::get_if<analysis::AsyncYieldRegisters>(&*region.private_registers);
          if (!roles) continue;
          if (covered.empty()) covered.resize(code.size());
          auto at = std::ranges::lower_bound(code, region.create, {}, &abc::BodyInstruction::offset);
          for (; at != code.end() && at->offset < region.continuation; ++at) {
            const auto i = static_cast<std::size_t>(at - code.begin());
            if (protocol[i] != ProtocolPart::kResume) continue;
            const auto& write = original_flow->instructions[i].effects.normal_registers.write;
            const auto* slot = write ? std::get_if<abc::RegisterId>(&*write) : nullptr;
            if (slot && std::ranges::find(*roles, *slot) != roles->end()) covered[i] = 1;
          }
        }
      };
      if (implicit_exit && !await_regions.empty()) {
        const auto with_original_awaits = [&] {
          (void)original();
          cover_retained_writes();
          return analysis::ProveAwaitCatchInputsWithOriginalGraph(body, await_regions, profile, frame.registers,
              code[handler].offset, {*original_flow, original_dispatch, retained, interior, bare_exits, covered}, *implicit_exit);
        };
        const bool use_original = !bare_exits.empty() || !delegates.empty();
        auto proof = use_original ? with_original_awaits() :
            analysis::ProveAwaitCatchInputs(body, await_regions, profile, frame.registers,
                code[handler].offset, implicit_exit);
        if (const auto* error = std::get_if<analysis::AwaitCatchFailure>(&proof);
            !use_original && error && error->observation && error->observation->prefix == analysis::CatchInputPrefix::kUnprovedPaths) {
          proof = with_original_awaits();
        }
        if (std::holds_alternative<analysis::AwaitCatchFailure>(proof)) return proof;
      }
      const auto with_original = [&] {
        cover_retained_writes();
        // A sealed branch target need not be an omitted write. The retained
        // done initializer always runs before suspension. On successful resume
        // the retained result/mode stores also replace older values. Injected
        // THROW bypasses them, but its handler starts independent probes for
        // both slots at every yield, including a re-entry into the same loop.
        for (const auto& item : yields) {
          if (item.prefix + kCreateYieldResult == item.suspend - 1)
            covered[item.prefix + kSaveYieldDone] = retained[item.prefix + kSaveYieldDone];
          for (auto i : {item.suspend + kStoreResult, item.suspend + kStoreMode})
            covered[i] = retained[i];
        }
        // A range certificate probes every private slot again at the
        // continuation and the handler. Only an actual matching write can
        // end the older probe. SSA-owned delegates have no such range.
        for (const auto& item : delegates) {
          const auto* range = std::get_if<analysis::YieldPrivateRegisterRange>(&*item.origin.private_registers);
          if (!range) continue;
          for (auto i = item.begin; i < item.end; ++i) {
            const auto& write = original_flow->instructions[i].effects.normal_registers.write;
            const auto* slot = write ? std::get_if<abc::RegisterId>(&*write) : nullptr;
            if (slot && slot->value >= range->first.value && slot->value - range->first.value < range->count)
              covered[i] = 1;
          }
        }
        return analysis::ProveYieldCatchInputsWithOriginalGraph(body, result.yields, profile, frame.registers,
            code[handler].offset, {*original_flow, original_dispatch, retained, interior, bare_exits, covered, pending_transport, resume_writes},
            implicit_exit, await_regions);
      };
      if (original_flow && (body.handlers.size() > 1 || !bare_exits.empty()) && !result.yields.empty())
        return with_original();
      original_flow.reset();
      original_dispatch = {};
      auto proof = analysis::ProveYieldCatchInputs(body, result.yields, profile, frame.registers,
          code[handler].offset, implicit_exit, await_regions);
      if (const auto* error = std::get_if<analysis::AwaitCatchFailure>(&proof);
          error && error->observation &&
          error->observation->prefix == analysis::CatchInputPrefix::kUnprovedPaths) {
        // The linear catch scan can stop at a transfer or a branch for any
        // yield form. Reuse the raw path proof whenever the scan has not
        // found an actual read.
        (void)original();
        return with_original();
      }
      return proof;
    }();
    original_flow.reset();
    original_dispatch = {};
    std::vector<std::uint8_t>().swap(pending_transport);
    if (const auto* error = std::get_if<analysis::AwaitCatchFailure>(&catch_inputs)) {
      failure.pc = error->pc;
      throw error->kind == analysis::AwaitCatchError::kResourceLimit ? Error::kResourceLimit : Error::kKind;
    }
    failure = {Error::kKind, Check::kProjection, {}};
    std::vector<abc::TryRegion> filtered_tries;
    std::vector<abc::CatchHandler> filtered_handlers;
    auto tries = std::span(body.tries);
    auto handlers = std::span(body.handlers);
    if (!delegates.empty()) {
      // Rebase only handlers retained by the original interval proof.
      const auto& internal = delegate_handlers.catches;
      filtered_tries.reserve(body.tries.size()); filtered_handlers.reserve(body.handlers.size());
      std::vector<std::uint32_t> removed(body.handlers.size() + 1);

      for (std::size_t i = 0; i < body.handlers.size(); ++i) {
        removed[i + 1] = removed[i] + internal[i];
        if (!internal[i]) filtered_handlers.push_back(body.handlers[i]);
      }
      for (std::size_t i = 0; i < body.tries.size(); ++i) {
        if (delegate_handlers.tries[i]) continue;
        const auto& original = body.tries[i];
        Require(removed[original.first_handler] == removed[original.first_handler + original.handler_count]);
        auto region = original; region.first_handler -= removed[region.first_handler];
        filtered_tries.push_back(region);
      }
      tries = filtered_tries;
      handlers = filtered_handlers;
    }
    for (std::size_t i = 0; i + 1 < handlers.size(); ++i) {
      const auto target = handlers[i].offset;
      failure.pc = target;
      const auto site = std::lower_bound(code.begin(), code.end(), target,
          [](const auto& instruction, auto offset) { return instruction.offset < offset; });
      const auto* owner = cleanup_owner(target);
      Require(site != code.end() && site->offset == target &&
          (!interior[site - code.begin()] || (retained[site - code.begin()] &&
              ((owner && owner->has_local_handler) || delegate_handlers.cleanup_handlers.contains(target)))));
    }
    bool needs_widths = false;
    std::size_t next_owner = 0;
    const analysis::YieldRegion* owner = nullptr;
    for (std::size_t s = 0; s < result.body.instructions.size(); ++s) {
      auto& site = result.body.instructions[s];
      if (!site.branch_target) continue;
      const auto source = result.source_pcs[s];
      failure.pc = source;
      // Cleanup routes are disjoint. Inner yields have no route and cannot
      // steal the outer corridor's branch/tail ownership. One monotone cursor
      // visits each yield once, including arbitrarily many leaf suspensions.
      while (next_owner < result.yields.size() && result.yields[next_owner].origin.create <= source) {
        if (result.yields[next_owner].origin.return_route) owner = &result.yields[next_owner].origin;
        ++next_owner;
      }
      const auto* route = owner ? &*owner->return_route : nullptr;
      const bool owned_return = route && route->branch == source && site.branch_target == owner->continuation;
      const bool owned_cleanup = route && source >= route->cleanup && source < route->payload &&
          *site.branch_target >= route->cleanup && *site.branch_target <= route->payload;
      // A closed parameter-prefix edge enters Prepare, whose entire protocol
      // is owned here. Native entry continues at its first retained body port.
      const bool owned_entry = source < code[enter].offset && site.branch_target == code[enter].offset;
      if (owned_entry) site.branch_target = code[source_entry].offset;
      const auto target = *site.branch_target;
      const auto original = std::lower_bound(code.begin(), code.end(), target,
          [](const auto& instruction, auto offset) { return instruction.offset < offset; });
      Require(original != code.end() && original->offset == target &&
          (owned_entry || owned_return || (owned_cleanup && (protocol[original - code.begin()] == ProtocolPart::kSource ||
              protocol[original - code.begin()] == ProtocolPart::kPayloadCopy ||
              (protocol[original - code.begin()] == ProtocolPart::kResume &&
                  std::ranges::binary_search(result.yields, target, {}, [](const auto& y) { return y.origin.create; })) ||
              target == route->payload || is_await_boundary(target))) ||
           (!cleanup_owner(target) && std::ranges::binary_search(await_joins, source)) ||
           !interior[original - code.begin()]));
      if (!needs_widths && site.decoded.branch_delta != std::int64_t(target.value) - source.value) {
        auto trial = site.decoded;
        needs_widths = !abc::SetRelativeBranchOffset(trial, std::int64_t(target.value) - source.value);
      }
    }
    // Redirecting RETURN dispatch to the real NEXT continuation can turn
    // a short forward edge into a long loop backedge. Deletion alone never
    // increases distances. As in async completion, bound cascading growth
    // with one widest layout before assigning projected PCs and handlers.
    const auto& sites = result.body.instructions;
    if (needs_widths) {
      std::vector<std::int64_t> upper;
      upper.reserve(sites.size());
      std::int64_t offset = 0;
      for (const auto& site : sites) {
        upper.push_back(offset);
        auto decoded = site.decoded;
        if (site.branch_target)
          while (const auto wider = abc::WidenRelativeBranch(decoded, profile)) decoded = *wider;
        offset += decoded.size;
      }
      for (std::size_t i = 0; i < sites.size(); ++i) {
        auto& site = result.body.instructions[i];
        if (!site.branch_target) continue;
        failure.pc = site.offset;
        const auto target = std::ranges::lower_bound(result.source_pcs, *site.branch_target);
        Require(target != result.source_pcs.end() && *target == *site.branch_target);
        const auto distance = upper[target - result.source_pcs.begin()] - upper[i];
        auto trial = site.decoded;
        while (!abc::SetRelativeBranchOffset(trial, distance)) {
          const auto wider = abc::WidenRelativeBranch(site.decoded, profile);
          if (!wider) break;
          site.decoded = trial = *wider;
        }
      }
    }
    std::uint32_t pc = 0;
    std::size_t next_yield = 0, next_mode = 0, next_await = 0, next_await_mode = 0, next_capture = 0;
    for (auto& site : result.body.instructions) {
      if (next_await < result.awaits.size() && site.offset == result.awaits[next_await].origin.await)
        result.awaits[next_await++].pc = {pc};
      if (next_await_mode < result.awaits.size() && site.offset == result.awaits[next_await_mode].origin.mode)
        result.awaits[next_await_mode++].mode_pc = {pc};
      if (next_yield < result.yields.size() && site.offset == result.yields[next_yield].origin.create)
        result.yields[next_yield++].pc = {pc};
      while (next_mode < result.yields.size() && !result.yields[next_mode].mode_pc) ++next_mode;
      if (next_mode < result.yields.size() && site.offset == result.yields[next_mode].origin.mode)
        result.yields[next_mode++].mode_pc = {pc};
      while (next_capture < result.yields.size() && !result.yields[next_capture].return_test_capture) ++next_capture;
      if (next_capture < result.yields.size() && site.offset == result.yields[next_capture].return_test_capture)
        result.yields[next_capture++].return_test_capture = {pc};
      Require(site.decoded.size <= std::numeric_limits<std::uint32_t>::max() - pc);
      site.offset = {pc}; pc += site.decoded.size;
    }
    Require(next_capture == result.yields.size() && next_await == result.awaits.size() &&
        next_await_mode == result.awaits.size());
    for (std::size_t i = 0; i < sites.size(); ++i) {
      auto& site = result.body.instructions[i];
      if (!site.branch_target) continue;
      failure.pc = result.source_pcs[i];
      const auto target = *site.branch_target;
      const auto found = std::lower_bound(result.source_pcs.begin(), result.source_pcs.end(), target);
      Require(found != result.source_pcs.end() && *found == target);
      const auto destination = result.body.instructions[found - result.source_pcs.begin()].offset;
      const auto delta = std::int64_t(destination.value) - site.offset.value;
      Require(abc::SetRelativeBranchOffset(site.decoded, delta));
      site.branch_target = destination;
    }
    AsyncCompletionEvidence diagnostic;
    if (const auto error = RebaseAsyncHandlers(code, tries, handlers,
        result.source_pcs, result.body, &diagnostic)) {
      failure = {*error, Check::kHandlerRebase, diagnostic.location.pc};
      return failure;
    }
    return result;
  } catch (abc::MetadataError error) { return error;
  } catch (Error error) { failure.kind = error; return failure;
  } catch (const std::bad_alloc&) { failure.kind = Error::kResourceLimit; return failure;
  } catch (const std::length_error&) { failure.kind = Error::kResourceLimit; return failure; }
}

std::variant<GeneratorBody, GeneratorCompletionFailure, abc::MetadataError> NormalizeGenerator(
    const abc::MethodBody& body, const abc::FrameLayout& frame, abc::ProfileId profile,
    ResourceFailureScope resources, const GeneratorNames* names,
    GeneratorExecution execution, GeneratorEntry entry, analysis::ExternalExceptionPolicy exceptions) {
  std::optional<AsyncStateCopies> state_copies;
  auto first = NormalizeGeneratorLayout(body, frame, profile, resources, names, execution, entry, exceptions,
      {}, execution == GeneratorExecution::kSynchronous ? &state_copies : nullptr);
  const auto* failed = std::get_if<GeneratorCompletionFailure>(&first);
  if (!failed || failed->kind != Error::kKind)
    return first;
  const auto needs_await_branches = [](Check check) {
    return check == Check::kAwaitLayout || check == Check::kDelegateCleanup;
  };
  const bool synchronous = execution == GeneratorExecution::kSynchronous;
  const bool split_protocol = synchronous &&
      (failed->cause == Check::kYield || failed->cause == Check::kResumeDispatch);
  if (synchronous && !split_protocol && (failed->cause != Check::kStateDefinition || !state_copies ||
      !std::ranges::any_of(state_copies->removed, [](auto removed) { return removed != 0; }))) return first;
  const bool await_layout = needs_await_branches(failed->cause);
  if (!synchronous && !await_layout && failed->cause != Check::kResumePrefix && failed->cause != Check::kCompletionCatch)
    return first;
  const auto& code = body.instructions;
  GeneratorCompletionFailure proof_failure{Error::kKind, Check::kOriginalRegisters, failed->pc};
  try {
    std::vector<abc::CodeOffset> redundant;
    auto compacted = await_layout ? NormalizeAwaitBranches(body, profile, frame.registers)
                                  : [&]() -> std::optional<CoroutineLayout> {
      if (split_protocol) return NormalizeGeneratorCopies(body, profile, frame.registers);
      if (synchronous) return RewriteStateCopies(body, profile, *state_copies);
      const auto create = std::ranges::find_if(code, [](const auto& site) {
        return Op(site, Opcode::kCREATEASYNCGENERATOROBJ_V8);
      });
      if (create == code.end() || create + 1 == code.end() || !Op(*(create + 1), Opcode::kSTA_V8))
        return {};
      const auto enter = static_cast<std::size_t>(create - code.begin());
      const auto state = Reg(*(create + 1));
      proof_failure.pc = create->offset;
      // Only an original pure state transport triggers the raw-SSA proof.
      if (!std::ranges::any_of(std::span(code).subspan(enter + 2), [&](const auto& site) {
          const auto lifted = analysis::LiftScalarInstruction(site.decoded, frame.registers);
          const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted);
          const auto* source = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
          const auto* slot = source ? std::get_if<abc::RegisterId>(source) : nullptr;
          return slot && *slot == state &&
              std::holds_alternative<abc::RegisterId>(assignment->destination);
        })) return {};
      const auto copies = [&]() -> std::optional<AsyncStateCopies> {
        analysis::NormalFlow normal;
        const auto original = ReadOriginalFlow(body, frame, profile, proof_failure, nullptr, &normal);
        auto transport = [&] {
          const auto ssa = ReadOriginalRegisters(original, frame);
          return ProveAsyncStateCopies(body, frame, enter, state, original, ssa);
        }();
        if (!transport) return {};
        auto selected = SelectAwaitCopies(body, frame.registers, transport->removed);
        constexpr std::uint8_t kYieldCandidate = 2;
        const bool has_yield = std::ranges::any_of(code, [](const auto& site) {
          const auto& op = site.decoded;
          return op.opcode == Opcode::kSETGENERATORSTATE_IMM8 && op.operand_count == 1 &&
              op.operands[0].kind == abc::OperandKind::kImmediate &&
              op.operands[0].raw_bits == static_cast<std::uint8_t>(analysis::GeneratorState::kSuspendedYield);
        });
        if (has_yield) {
          if (selected.empty()) selected.resize(code.size());
          // The existing equality solve can also certify moves encountered
          // by the yield reader. Publish those moves unchanged unless they
          // belong to a proved yield or were already selected for await.
          for (std::size_t i = 0; i < code.size(); ++i) {
            if (transport->removed[i] || selected[i]) continue;
            const auto* assignment = std::get_if<analysis::ScalarAssignment>(&original.instructions[i].operation);
            const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
            if (value && assignment->completion == analysis::CompletionEffect::kNormal &&
                std::holds_alternative<abc::RegisterId>(*value) &&
                std::holds_alternative<abc::RegisterId>(assignment->destination))
              selected[i] = kYieldCandidate;
          }
        }
        if (!selected.empty()) {
          // State and redundant language moves are independent facts over the
          // same raw program. The ordinary await-layout proof still validates
          // the edited protocol and exact exception observations.
          const auto proved = ProveRedundantRegisterCopies(normal, original, frame.registers, selected);
          for (std::size_t i = 0; i < proved.size(); ++i) {
            if (!proved[i]) continue;
            if (selected[i] == kYieldCandidate) {
              redundant.push_back(code[i].offset);
            } else {
              transport->removed[i] = 1;
            }
          }
        }
        return transport;
      }();
      return copies ? RewriteStateCopies(body, profile, *copies) : std::nullopt;
    }();
    if (!compacted) return first;
    state_copies.reset();
    const auto verify = [&](const CoroutineLayout& layout) {
      std::vector<abc::CodeOffset> moves;
      if (!redundant.empty()) {
        moves.reserve(redundant.size());
        for (std::size_t i = 0; i < layout.original.size(); ++i) {
          if (std::ranges::binary_search(redundant, layout.original[i]))
            moves.push_back(layout.body.instructions[i].offset);
        }
        Require(moves.size() == redundant.size());
      }
      return NormalizeGeneratorLayout(layout.body, frame, profile, resources,
          names, execution, entry, exceptions, moves);
    };
    auto result = verify(*compacted);
    if (const auto* failure = std::get_if<GeneratorCompletionFailure>(&result);
        !synchronous && !await_layout && failure && failure->kind == Error::kKind && needs_await_branches(failure->cause)) {
      // State copies can separate a proved await's rejection and normal paths.
      // After removing the copies, apply the same edge proof as async functions.
      if (auto branches = NormalizeAwaitBranches(compacted->body, profile, frame.registers)) {
        branches->RebaseOrigins(*compacted);
        compacted = std::move(branches);
        result = verify(*compacted);
      }
    }
    const auto original = [&](abc::CodeOffset pc) { return compacted->Original(pc); };
    if (auto* failure = std::get_if<GeneratorCompletionFailure>(&result)) {
      if (failure->pc) failure->pc = original(*failure->pc);
      return result;
    }
    if (auto* normalized = std::get_if<GeneratorBody>(&result)) {
      normalized->creation = original(normalized->creation);
      for (auto& pc : normalized->source_pcs) pc = original(pc);
      for (auto& site : normalized->awaits) {
        auto& origin = site.origin;
        for (auto* pc : {&origin.await, &origin.suspend, &origin.resume, &origin.result_store,
            &origin.mode, &origin.mode_store, &origin.branch, &origin.reject, &origin.continuation})
          *pc = original(*pc);
        if (origin.instructions)
          for (auto& pc : *origin.instructions) pc = original(pc);
      }
      for (auto& site : normalized->yields) {
        auto& origin = site.origin;
        for (auto* pc : {&origin.create, &origin.suspend, &origin.resume, &origin.result_store,
            &origin.mode, &origin.mode_store, &origin.continuation, &origin.branch, &origin.reject})
          *pc = original(*pc);
        if (auto& route = origin.return_route) {
          route->branch = original(route->branch);
          route->cleanup = original(route->cleanup);
          route->payload = original(route->payload);
          if (route->completion) route->completion = original(*route->completion);
        }
        if (auto& rejection = origin.awaited_rejections) {
          rejection->value = original(rejection->value);
          rejection->returned = original(rejection->returned);
        }
        if (origin.return_iterator) origin.return_iterator = original(*origin.return_iterator);
      }
    }
    return result;
  } catch (Error error) {
    if (error != Error::kResourceLimit) return first;
    proof_failure.kind = error;
  } catch (const std::bad_alloc&) { proof_failure.kind = Error::kResourceLimit; }
  catch (const std::length_error&) { proof_failure.kind = Error::kResourceLimit; }
  return proof_failure;
}
}  // namespace abcd::source
