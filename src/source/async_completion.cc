// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/async_completion.h"
#include "abcd/abc/branch_encoding.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <set>
#include <stdexcept>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/await_catch.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/semantic_ir.h"
#include "async_handlers.h"
#include "coroutine_layout.h"
#include "coroutine_try_index.h"
#include "method_timing.h"
#include "register_copy_facts.h"

namespace abcd::source {
bool IsCoroutineFunctionAllocation(const analysis::SemanticInstruction& instruction) {
  using analysis::LanguageEffect;
  constexpr auto reads = LanguageEffect::kHeapRead | LanguageEffect::kModuleRead |
      LanguageEffect::kAllocation | LanguageEffect::kEnvironmentRead;
  const auto* creation = std::get_if<analysis::FunctionCreation>(&instruction.operation);
  return creation && creation->kind == analysis::CreationKind::kFunction &&
      creation->home_object == analysis::HomeObjectInput::kCurrentFunction &&
      (static_cast<std::uint16_t>(instruction.effects.normal) & ~static_cast<std::uint16_t>(reads)) == 0 &&
      (static_cast<std::uint16_t>(instruction.effects.before_throw) & ~static_cast<std::uint16_t>(reads)) == 0;
}
namespace {
bool IsRegister(const abc::BodyInstruction& instruction,
                abc::Opcode opcode, abc::RegisterId* register_id) {
  const auto& decoded = instruction.decoded;
  if (decoded.opcode != opcode || decoded.operand_count != 1 ||
      decoded.operands[0].kind != abc::OperandKind::kRegister ||
      decoded.operands[0].raw_bits >
          std::numeric_limits<std::uint32_t>::max())
    return false;
  *register_id = abc::RegisterId{
      static_cast<std::uint32_t>(decoded.operands[0].raw_bits)};
  return true;
}
bool IsReturn(const abc::BodyInstruction& instruction) {
  return instruction.decoded.opcode == abc::Opcode::kRETURN &&
         instruction.decoded.operand_count == 0;
}
bool AllowsLexicalPrelude(abc::ProfileId profile, ResourceFailureScope resources) {
  if (resources != ResourceFailureScope::kExcluded) return false;
  // Same resume protocol as FindAwaitRegions: the pinned-runtime column of
  // the profile capability table, never an opcode spelling match.
  return abc::HasPinnedRuntimeSemantics(profile);
}
bool TouchesRegister(const abc::BodyInstruction& instruction,
                     abc::RegisterId register_id, std::uint32_t count) {
  const auto accesses = abc::GetRegisterAccesses(instruction.decoded, count);
  const auto* known = std::get_if<abc::RegisterAccesses>(&accesses);
  if (!known) return true;
  for (std::size_t i = 0; i < known->count; ++i) {
    const auto& window = known->windows[i];
    if (register_id.value >= window.first.value &&
        register_id.value - window.first.value < window.count)
      return true;
  }
  return false;
}
// The optimizer may settle through a register copy of the promise. Accept it
// only when the copy is the first instruction of the completion catch's
// protected range, every write to it there copies the promise again, the
// promise itself is never rewritten there, and ordinary control enters the
// range only at its start. The copy then holds the promise at every site the
// catch can be entered from, and at the final resolve.
bool IsPromiseCopy(const abc::BodyInstruction& site, abc::RegisterId alias,
                   abc::RegisterId promise, std::uint32_t registers) {
  const auto lifted = analysis::LiftScalarInstruction(site.decoded, registers);
  const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted);
  const auto* target = assignment ? std::get_if<abc::RegisterId>(&assignment->destination) : nullptr;
  const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
  const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
  return target && source && *target == alias && *source == promise;
}
bool PromiseCopy(std::span<const abc::BodyInstruction> sites, std::size_t begin,
                 std::size_t end, abc::RegisterId alias, abc::RegisterId promise,
                 std::uint32_t registers) {
  const auto copy = [&](const abc::BodyInstruction& site) {
    return IsPromiseCopy(site, alias, promise, registers);
  };
  if (alias == promise || begin >= end || end >= sites.size() || !copy(sites[begin])) return false;
  for (auto i = begin; i < end; ++i) {
    // The copy is private to the protocol: nothing else in the range reads it.
    if (copy(sites[i])) continue;
    if (TouchesRegister(sites[i], alias, registers)) return false;
    const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, registers);
    const auto* registers_effect = std::get_if<analysis::RegisterEffect>(&effect);
    if (!registers_effect) return false;
    if (!registers_effect->write) continue;
    const auto* written = std::get_if<abc::RegisterId>(&*registers_effect->write);
    if (written && *written == promise) return false;
  }
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (!sites[i].branch_target || (i >= begin && i < end)) continue;
    const auto target = sites[i].branch_target->value;
    if (target > sites[begin].offset.value && target < sites[end].offset.value) return false;
  }
  return true;
}
// Re-encodes the relative target at its possibly renumbered offset.
bool Retarget(abc::BodyInstruction& site, abc::CodeOffset destination) {
  const auto delta = std::int64_t(destination.value) - site.offset.value;
  if (!abc::SetRelativeBranchOffset(site.decoded, delta)) return false;
  site.branch_target = destination;
  return true;
}
// removed_copy marks protocol-only promise copies removed from the body; a
// branch to one continues at the next original instruction.
template <class RemovedCopy>
bool RebaseBranches(const abc::MethodBody& original,
                    std::span<const abc::CodeOffset> origins,
                    abc::MethodBody& source, AsyncCompletionEvidence& evidence,
                    const RemovedCopy& removed_copy) {
  for (auto& site : source.instructions) {
    if (!site.branch_target) continue;
    auto target = *site.branch_target;
    for (auto at = std::lower_bound(original.instructions.begin(), original.instructions.end(), target,
             [](const auto& instruction, auto pc) { return instruction.offset < pc; });
         at != original.instructions.end() && at->offset == target && removed_copy(*at) &&
         at + 1 != original.instructions.end(); ++at)
      target = (at + 1)->offset;
    evidence.check = AsyncCompletionCheck::kBranchRebase;
    evidence.location.working_pc = site.offset;
    const auto ordinal = static_cast<std::size_t>(&site - source.instructions.data());
    evidence.location.pc = origins[ordinal]; evidence.related_pc = target;
    const auto retained = std::lower_bound(origins.begin(), origins.end(), target);
    if (retained == origins.end()) return false;
    const auto target_index = static_cast<std::size_t>(retained - origins.begin());
    // A direct jump to RETURN would bypass the original promise settlement.
    // Only a jump to the removed RESOLVE may be redirected to that return.
    if (*retained == target && IsReturn(source.instructions[target_index]))
      return false;
    if (*retained != target) {
      const auto old = std::lower_bound(
          original.instructions.begin(), original.instructions.end(), target,
          [](const auto& instruction, auto pc) { return instruction.offset < pc; });
      // Only a proven settlement immediately followed by its retained return
      // can be a removed branch target. Never round into a deleted VM region.
      if (old == original.instructions.end() || old->offset != target ||
          old->decoded.opcode != abc::Opcode::kASYNCFUNCTIONRESOLVE_V8 ||
          std::uint64_t(target.value) + old->decoded.size != retained->value ||
          !IsReturn(source.instructions[target_index]))
        return false;
    }
    if (!Retarget(site, source.instructions[target_index].offset)) return false;
  }
  return true;
}
bool HasAwait(const abc::MethodBody& body, std::uint64_t registers) {
  using abc::Opcode;
  for (const auto& site : body.instructions) {
    if (site.decoded.opcode != Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8 &&
        site.decoded.opcode != Opcode::kDEPRECATED_ASYNCFUNCTIONAWAITUNCAUGHT_PREF_V8_V8)
      continue;
    const auto lifted = analysis::LiftCoroutineInstruction(site.decoded, registers);
    const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&lifted);
    if (transfer && transfer->kind == analysis::CoroutineTransferKind::kAwait) return true;
  }
  return false;
}

AsyncCompletion ProveCompletionLayout(const abc::MethodBody& body,
                                     const abc::FrameLayout& frame,
                                     std::vector<abc::CodeOffset>* source_pcs,
                                     std::vector<analysis::AwaitSite>* awaits,
                                     abc::ProfileId profile,
                                     ResourceFailureScope resources, bool has_await, AsyncEntry entry,
                                     bool* approximate_prelude, bool* approximate_resume) {
  using abc::Opcode;
  const auto& sites = body.instructions;
  using Check = AsyncCompletionCheck;
  const auto fail = [&](Check check, std::optional<std::size_t> index = {}) {
    return AsyncCompletionFailure{check, index && *index < sites.size() ?
        std::optional{sites[*index].offset} : std::nullopt};
  };
  if (sites.size() < 7 || body.tries.empty() || body.handlers.empty())
    return fail(Check::kInput);
  std::size_t enter = 0;
  // NOPs carry no semantics; leading ones stay in the normalized prefix.
  while (enter < sites.size() && sites[enter].decoded.opcode == Opcode::kNOP) ++enter;
  // Module namespace imports are retained separately below. Ordinary
  // function instantiation before ASYNCFUNCTIONENTER is retained verbatim in
  // the normalized prefix. Admit it by its typed semantics, not by opcode
  // layout: for exact recovery every instruction must lift through the common lifter, cannot
  // throw or transfer control, and is either an effect-free no-op/scalar
  // assignment (register/acc copy or constant) or, with a fresh environment,
  // a depth-0 store into it (e.g. a captured parameter). No user code,
  // heap access or throw precedes the promise. Promise storage is checked once
  // its register is known.
  const auto prefix_begin = enter;
  const bool allocation_only = AllowsLexicalPrelude(profile, resources);
  bool lexical_prelude = false;
  bool synchronous_throw = false;
  while (enter < sites.size() &&
         sites[enter].decoded.opcode != Opcode::kASYNCFUNCTIONENTER) {
    const auto lifted = analysis::LiftSemanticInstruction(sites[enter], profile, frame.registers, &frame);
    const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
    const auto control = abc::GetControlTransfer(sites[enter].decoded.opcode);
    // The fresh frame may be preceded by scalar initialization. Its position
    // is preserved; stores are admitted only after that frame exists.
    if (allocation_only && !lexical_prelude && instruction &&
        std::holds_alternative<analysis::PushEnvironment>(instruction->operation) &&
        control == abc::ControlTransfer::kFallthrough) {
      lexical_prelude = true;
      ++enter;
      continue;
    }
    // A hoisted function declaration (DEFINEFUNC) is created before the
    // promise in Ark, after it in the spec (EvaluateAsyncFunctionBody runs
    // FunctionDeclarationInstantiation after NewPromiseCapability). Creation
    // runs no user code and its only throw is allocation failure, which the
    // same excluded-resource contract as the NEWLEXENV prelude covers; its
    // reads are of the method/module/environment being closed over.
    const bool hoisted = instruction && allocation_only && IsCoroutineFunctionAllocation(*instruction) &&
        control == abc::ControlTransfer::kFallthrough;
    if (hoisted) { ++enter; continue; }
    // GETUNMAPPEDARGS likewise: Ark snapshots the actual argument slots before
    // the promise, the spec in FunctionDeclarationInstantiation after it. It
    // runs no user code; its only throw is the same excluded allocation failure.
    constexpr auto kSnapshotReads = analysis::LanguageEffect::kArgumentsRead | analysis::LanguageEffect::kAllocation;
    const bool arguments = instruction && std::holds_alternative<analysis::ArgumentSnapshot>(instruction->operation) &&
        allocation_only &&
        (static_cast<std::uint16_t>(instruction->effects.normal) & ~static_cast<std::uint16_t>(kSnapshotReads)) == 0 &&
        (static_cast<std::uint16_t>(instruction->effects.before_throw) & ~static_cast<std::uint16_t>(kSnapshotReads)) == 0 &&
        control == abc::ControlTransfer::kFallthrough;
    if (arguments) { ++enter; continue; }
    // es2panda initializes namespace imports before the async entry. Keep
    // the read in the prefix. Module binding must still prove the exact
    // namespace request. Ordinary calls cannot move a throw before entry.
    if (entry == AsyncEntry::kModule && instruction && control == abc::ControlTransfer::kFallthrough) {
      const auto* load = std::get_if<analysis::ModuleLoad>(&instruction->operation);
      if (load && load->request_namespace && load->loading == analysis::ModuleLoading::kOrdinary &&
          load->domain == analysis::ModuleDomain::kOrdinary) {
        ++enter;
        continue;
      }
    }
    // Preserve the entire straight-line prefix, including potential
    // accessor calls. Promise creation now precedes these effects. Never absorb a
    // suspension or transfer a protected region across promise creation.
    // A module can publish bindings before its first await. Preserve the
    // writes in order. Their failure timing is not certified by the body
    // alone, so only the language route carrying the approximation may proceed.
    const bool publication = entry == AsyncEntry::kModule && instruction &&
        instruction->effects.normal == analysis::LanguageEffect::kModuleWrite &&
        instruction->effects.before_throw == analysis::LanguageEffect::kModuleWrite;
    if (approximate_prelude && (entry == AsyncEntry::kFunction || publication) &&
        allocation_only && instruction &&
        control == abc::ControlTransfer::kFallthrough &&
        instruction->effects.exceptional == analysis::ExceptionalCompletion::kMayThrow &&
        (static_cast<unsigned>(instruction->effects.normal | instruction->effects.before_throw) &
         static_cast<unsigned>(analysis::LanguageEffect::kSuspension)) == 0) {
      synchronous_throw = true;
      ++enter;
      continue;
    }
    if (!instruction || instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible ||
        control != abc::ControlTransfer::kFallthrough)
      return fail(Check::kPreludeEffects, enter);
    const auto& operation = instruction->operation;
    const auto* store = std::get_if<analysis::LexicalStore>(&operation);
    // A depth-0 store writes the fresh environment's own cell: its lexical
    // write and environment read are unobservable here, because no code runs
    // before the promise: a hoisted closure may exist, but no call is admitted.
    constexpr auto kFreshCellStore = analysis::LanguageEffect::kLexicalWrite | analysis::LanguageEffect::kEnvironmentRead;
    const bool cell = store && lexical_prelude && store->address.depth.value == 0 &&
        (static_cast<std::uint16_t>(instruction->effects.normal) & ~static_cast<std::uint16_t>(kFreshCellStore)) == 0;
    const bool pure = instruction->effects.normal == analysis::LanguageEffect::kNone &&
        (std::holds_alternative<analysis::NoOperation>(operation) ||
         std::holds_alternative<analysis::ScalarAssignment>(operation));
    if (!cell && !pure) return fail(Check::kPreludeOperation, enter);
    ++enter;
  }
  if (enter + 5 >= sites.size() ||
      sites[enter].decoded.operand_count != 0)
    return fail(Check::kEnter, enter);
  abc::RegisterId promise;
  if (synchronous_throw && std::ranges::any_of(body.tries, [&](const auto& region) {
        return region.length && region.offset < sites[enter].offset;
      })) return fail(Check::kPreludeEffects, prefix_begin);
  if (!IsRegister(sites[enter + 1], Opcode::kSTA_V8, &promise) ||
      promise.value >= frame.locals)
    return fail(Check::kPromiseStore, enter + 1);
  // The entry store kills any earlier temporary in the same local. When
  // storage overlaps, prove the retained straight-line prefix is self-contained:
  // arguments are live at entry, locals must be defined before each read.
  // Check all inputs before outputs, including overlapping moves.
  for (std::size_t first = prefix_begin; first < enter; ++first) {
    if (!TouchesRegister(sites[first], promise, frame.registers)) continue;
    std::set<std::uint32_t> defined;
    for (std::size_t i = prefix_begin; i < enter; ++i) {
      const auto accesses = abc::GetRegisterAccesses(sites[i].decoded, frame.registers);
      const auto* known = std::get_if<abc::RegisterAccesses>(&accesses);
      if (!known) return fail(Check::kPromisePreludeUse, i);
      for (bool writing : {false, true}) {
        for (std::size_t j = 0; j < known->count; ++j) {
          const auto& window = known->windows[j];
          if (window.access == (writing ? abc::OperandAccess::kRead : abc::OperandAccess::kWrite))
            continue;
          for (std::uint32_t k = 0; k < window.count; ++k) {
            const auto reg = window.first.value + k;
            if (reg >= frame.locals) break;
            if (writing) defined.insert(reg);
            else if (!defined.contains(reg)) return fail(Check::kPromisePreludeUse, i);
          }
        }
      }
    }
    break;
  }
  // Normalization erases ASYNCFUNCTIONENTER's accumulator definition (the
  // async object) with its `sta promise`. In the original, acc still holds
  // that object after the store; the normalized body would instead see the
  // prefix's last acc value. Prove on the normal CFG that this definition
  // reaches no read: propagate it from the instruction after the store along
  // fallthrough/jump/branch successors, stopping where acc is definitely
  // redefined. Exception edges are not followed: handler entry defines acc as
  // the caught value. A suspension or an unresolved target refuses. Each
  // instruction is visited once; targets are found by binary search.
  try {  // Scratch released before the normalization allocations below.
    std::vector<std::uint8_t> visited(sites.size());
    std::vector<std::size_t> pending;
    pending.reserve(sites.size());
    const auto index_of = [&](abc::CodeOffset target) -> std::optional<std::size_t> {
      const auto found = std::lower_bound(sites.begin(), sites.end(), target,
          [](const auto& site, auto pc) { return site.offset < pc; });
      if (found == sites.end() || found->offset != target) return std::nullopt;
      return static_cast<std::size_t>(found - sites.begin());
    };
    if (enter + 2 >= sites.size()) return fail(Check::kAccumulatorFallthrough, enter + 1);
    pending.push_back(enter + 2); visited[enter + 2] = 1;
    while (!pending.empty()) {
      const auto i = pending.back(); pending.pop_back();
      const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, frame.registers);
      const auto* registers = std::get_if<analysis::RegisterEffect>(&effect);
      if (!registers) return fail(Check::kAccumulatorEffect, i);
      for (std::uint8_t r = 0; r < registers->read_count; ++r)
        if (std::holds_alternative<analysis::Accumulator>(registers->reads[r])) return fail(Check::kAccumulatorRead, i);
      if (registers->write && std::holds_alternative<analysis::Accumulator>(*registers->write)) continue;
      const auto control = abc::GetControlTransfer(sites[i].decoded.opcode);
      if (!control || *control == abc::ControlTransfer::kSuspend) return fail(Check::kAccumulatorControl, i);
      std::array<std::optional<std::size_t>, 2> next{};
      if (*control == abc::ControlTransfer::kFallthrough || *control == abc::ControlTransfer::kBranch) {
        if (i + 1 >= sites.size()) return fail(Check::kAccumulatorFallthrough, i);
        next[0] = i + 1;
      }
      if (*control == abc::ControlTransfer::kJump || *control == abc::ControlTransfer::kBranch) {
        if (!sites[i].branch_target) return fail(Check::kAccumulatorTarget, i);
        next[1] = index_of(*sites[i].branch_target);
        if (!next[1]) return fail(Check::kAccumulatorTarget, i);
      }
      for (const auto successor : next)
        if (successor && !visited[*successor]) { visited[*successor] = 1; pending.push_back(*successor); }
    }
  } catch (const std::bad_alloc&) { return FunctionEmitError::kResourceLimit;
  } catch (const std::length_error&) { return FunctionEmitError::kResourceLimit; }
  // Catch entry defines the accumulator as the rejection reason. A direct
  // reject consumes that value without a spill. Only the actual outer catch
  // target can select this form, never a suffix following a user operation.
  abc::RegisterId caught, resolved, rejected, reloaded, saved;
  const auto reject_at = sites.size() - 2;
  const bool direct = body.handlers.back().offset == sites[reject_at].offset;
  const bool reload = !direct && sites.size() >= 4 &&
      IsRegister(sites[sites.size() - 3], Opcode::kLDA_V8, &reloaded) &&
      IsRegister(sites[sites.size() - 4], Opcode::kSTA_V8, &saved) && reloaded == saved;
  const auto handler = direct ? reject_at : reject_at - (reload ? 2 : 1);
  // A normal fallthrough into the completion handler is never a source exit.
  // The body can finish with settlement or close its last block with a throw
  // or an unconditional transfer. Keep that block and let the existing body
  // proof validate all settlement sites and rebase the transfer's target.
  const auto tail = abc::GetControlTransfer(sites[handler - 1].decoded.opcode);
  const bool settled_tail = tail != abc::ControlTransfer::kThrow && tail != abc::ControlTransfer::kJump;
  const std::size_t body_end = settled_tail ? handler - 2 : handler;
  if (body_end <= enter + 2) return fail(Check::kInput, handler);
  if (!direct) {
    if (!IsRegister(sites[handler], Opcode::kSTA_V8, &caught)) return fail(Check::kCatchStore, handler);
    if (caught == promise || caught.value >= frame.locals) return fail(Check::kCatchRegister, handler);
  }
  if (!IsRegister(sites[reject_at], Opcode::kASYNCFUNCTIONREJECT_V8, &rejected)) return fail(Check::kReject, reject_at);
  if (!IsReturn(sites[reject_at + 1])) return fail(Check::kRejectReturn, reject_at + 1);
  if (settled_tail) {
    if (!IsRegister(sites[handler - 2], Opcode::kASYNCFUNCTIONRESOLVE_V8, &resolved)) return fail(Check::kResolve, handler - 2);
    if (!IsReturn(sites[handler - 1])) return fail(Check::kResolveReturn, handler - 1);
  } else {
    resolved = promise;
  }
  // A proven private copy of the promise is protocol state: its copies are
  // removed with the settlement instead of reaching the source body.
  std::optional<abc::RegisterId> alias;
  const auto settles = [&](abc::RegisterId value) {
    if (value == promise) return true;
    if ((alias && *alias != value) || !PromiseCopy(sites, enter + 2, handler, value, promise, frame.registers)) return false;
    alias = value; return true;
  };
  if (!settles(resolved) || !settles(rejected)) return fail(Check::kPromiseIdentity, handler);
  const auto alias_copy = [&](const abc::BodyInstruction& site) {
    return alias && IsPromiseCopy(site, *alias, promise, frame.registers);
  };
  auto retained = settled_tail ? handler - 3 : handler - 2;
  if (!HasAsyncCompletionCatch(body, sites[enter + 2].offset, sites[handler].offset, profile, frame,
          CompletionCatchCoverage::kNonthrowingSuffix))
    return fail(Check::kCompletionCatch, handler);
  try {
  std::vector<analysis::AwaitRegion> regions;
  const bool explicit_resume = approximate_resume != nullptr;
  if (awaits && has_await) {
    auto found = explicit_resume ? analysis::FindExplicitResumes(body, profile, frame.registers)
                                 : analysis::FindAwaitRegions(body, profile, frame.registers);
    if (const auto* failure = std::get_if<analysis::AwaitRegionFailure>(&found)) {
      AsyncCompletionFailure result{Check::kAwaitRegion, failure->pc}; result.cause = failure->kind;
      if (failure->kind == analysis::AwaitRegionError::kResourceLimit) result.kind = FunctionEmitError::kResourceLimit;
      return result;
    }
    regions = std::get<std::vector<analysis::AwaitRegion>>(std::move(found));
  }
  auto catch_inputs = analysis::ProveAwaitCatchInputs(
      body, regions, profile, frame.registers, sites[handler].offset);
  bool catch_flow_proved = false;
  if (const auto* failure = std::get_if<analysis::AwaitCatchFailure>(&catch_inputs)) {
    AsyncCompletionFailure result{Check::kCatchInput, failure->pc}; result.cause = failure->kind;
    result.async.catch_input = failure->observation;
    // Supplement only fast-proof unknowns. Already accepted normalizations keep
    // their original path; raw-flow proof never authorizes close projection.
    if (failure->kind == analysis::AwaitCatchError::kObservedRegister) {
      auto proven = analysis::ProveAwaitCatchFlow(body, regions, profile, frame.registers,
          sites[handler].offset);
      auto report = std::make_shared<analysis::AwaitCatchFlowDiagnostic>();
      if (const auto* error = std::get_if<analysis::CatchFlowFailure>(&proven)) report->failure = *error;
      else {
        auto& proof = std::get<analysis::AwaitCatchFlowProof>(proven);
        const auto checked = analysis::VerifyAwaitCatchFlow(body, regions, profile,
            frame.registers, sites[handler].offset, proof);
        if (const auto* error = std::get_if<analysis::CatchFlowFailure>(&checked)) report->failure = *error;
        else {
          report->verified = true;
          if (failure->observation && failure->observation->prefix == analysis::CatchInputPrefix::kUnprovedPaths) {
            auto supplemented = analysis::ProveAwaitCatchInputsWithFlow(body, regions, profile,
                frame.registers, sites[handler].offset, proof);
            // Failed supplementary proofs cannot erase the original witness.
            // Only successful proof composition authorizes normalization.
            if (std::holds_alternative<analysis::AwaitCatchProof>(supplemented))
              catch_flow_proved = true;
          }
          report->queries = std::move(proof.queries);
        }
      }
      result.async.catch_flow = std::move(report);
    }
    if (failure->kind == analysis::AwaitCatchError::kResourceLimit) result.kind = FunctionEmitError::kResourceLimit;
    if (!catch_flow_proved) return result;
  }
  std::size_t next_region = 0;
  for (std::size_t i = enter + 2; i < body_end; ++i) {
    const auto& site = sites[i];
    if (next_region < regions.size() && site.offset == regions[next_region].await) {
      const auto& region = regions[next_region++];
      if (region.state != promise) return fail(Check::kAwaitState, i);
      if (region.continuation >= sites[body_end].offset) return fail(Check::kAwaitBounds, i);
      if (explicit_resume) {
        while (sites[i].offset < region.mode_store) ++i;
        continue;
      }
      while (i + 1 < body_end && sites[i + 1].offset < region.continuation) {
        ++i;
        if (sites[i].offset != region.result_store &&
            sites[i].offset != region.mode && sites[i].offset != region.mode_store)
          --retained;
      }
      continue;
    }
    if (alias_copy(site)) { --retained; continue; }
    abc::RegisterId settled;
    if (IsRegister(site, Opcode::kASYNCFUNCTIONRESOLVE_V8, &settled)) {
      if (settled != promise) return fail(Check::kResolveIdentity, i);
      if (i + 1 >= body_end || !IsReturn(sites[i + 1])) return fail(Check::kResolveSuccessor, i);
      --retained;
      continue;
    }
    const auto control = abc::GetControlTransfer(site.decoded.opcode);
    if (!control || *control == abc::ControlTransfer::kSuspend)
      return fail(Check::kBodyControl, i);
    if (*control == abc::ControlTransfer::kReturn) {
      if (!IsReturn(site) || i == enter + 2 ||
          !IsRegister(sites[i - 1], Opcode::kASYNCFUNCTIONRESOLVE_V8, &settled) ||
          settled != promise)
        return fail(Check::kReturnProtocol, i);
    }
    if (site.branch_target &&
        (*site.branch_target < sites[enter + 2].offset ||
         *site.branch_target > sites[handler - 1].offset))
      return fail(Check::kBranchBounds, i);
    if (TouchesRegister(site, promise, frame.registers))
      return fail(Check::kPromiseUse, i);
  }
    if (next_region != regions.size()) return fail(Check::kAwaitCoverage);
    std::vector<analysis::AwaitSite> await_sites;
    std::vector<std::size_t> explicit_sites;
    await_sites.reserve(regions.size());
    abc::MethodBody source;
    source.instructions.reserve(retained);
    // Removed protocol copies, sorted because sites are in PC order.
    std::vector<abc::CodeOffset> removed_copies;
    source.instructions.insert(source.instructions.end(), sites.begin(),
                               sites.begin() + enter);
    next_region = 0;
    for (std::size_t i = enter + 2; i < body_end; ++i) {
      if (alias_copy(sites[i])) { removed_copies.push_back(sites[i].offset); continue; }
      if (sites[i].decoded.opcode == Opcode::kASYNCFUNCTIONRESOLVE_V8) continue;
      source.instructions.push_back(sites[i]);
      if (next_region < regions.size() && sites[i].offset == regions[next_region].await) {
        const auto& region = regions[next_region++];
        await_sites.push_back({sites[i].offset, region, region.mode});
        if (explicit_resume) {
          explicit_sites.push_back(source.instructions.size() - 1);
          while (sites[i].offset < region.mode_store) source.instructions.push_back(sites[++i]);
          continue;
        }
        while (i + 1 < body_end && sites[i + 1].offset < region.continuation) {
          ++i;
          if (sites[i].offset == region.result_store ||
              sites[i].offset == region.mode || sites[i].offset == region.mode_store)
            source.instructions.push_back(sites[i]);
        }
      }
    }
    if (settled_tail) source.instructions.push_back(sites[handler - 1]);
    std::vector<abc::CodeOffset> origins;
    {
      origins.reserve(retained);
      for (const auto& site : source.instructions) origins.push_back(site.offset);
    }
    // Only the eight certified protocol sites are repurposed. Their raw
    // offsets index the projection in order; AwaitSite retains the real
    // result, mode and dispatch coordinates. No original instruction can
    // enter the interior. All user computation starts after the join.
    //
    // await; goto success
    // catch: result = reason; acc = THROW; goto join
    // success: result = value; acc = NEXT (GETRESUMEMODE lifted by AwaitSite)
    // join: mode = acc
    if (explicit_resume) {
      const auto op = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
      const auto jump = abc::DecodeInstruction(std::array<std::uint8_t, 2>{op(Opcode::kJMP_IMM8), 0}, profile);
      const auto literal = abc::DecodeInstruction(std::array<std::uint8_t, 5>{op(Opcode::kLDAI_IMM32),
          static_cast<std::uint8_t>(analysis::CoroutineResumeMode::kThrow), 0, 0, 0}, profile);
      const auto* go = std::get_if<abc::DecodedInstruction>(&jump);
      const auto* rejected = std::get_if<abc::DecodedInstruction>(&literal);
      if (!go || !rejected) return fail(Check::kAwaitRegion);
      for (const auto i : explicit_sites) {
        auto* prefix = source.instructions.data() + i;
        const auto save_result = prefix[4].decoded;
        prefix[1].decoded = *go;
        prefix[1].branch_target = prefix[5].offset;
        prefix[2].decoded = save_result;
        prefix[3].decoded = *rejected;
        prefix[4].decoded = *go;
        prefix[4].branch_target = prefix[7].offset;
        prefix[5].decoded = save_result;
      }
    }
    std::uint32_t next_pc = 0;
    next_region = 0;
    std::size_t next_mode = 0;
    for (auto& site : source.instructions) {
      if (next_mode < await_sites.size() &&
          site.offset == await_sites[next_mode].origin.mode)
        await_sites[next_mode++].mode_pc = abc::CodeOffset{next_pc};
      if (next_region < await_sites.size() &&
          site.offset == await_sites[next_region].origin.await)
        await_sites[next_region++].pc = abc::CodeOffset{next_pc};
      site.offset = abc::CodeOffset{next_pc};
      if (site.decoded.size > UINT32_MAX - next_pc) return fail(Check::kBranchRebase);
      next_pc += site.decoded.size;
    }
    AsyncCompletionEvidence rebasing;
    if (!RebaseBranches(body, origins, source, rebasing, alias_copy)) {
      auto failure = fail(Check::kBranchRebase); failure.async = rebasing; return failure;
    }
    if (const auto error = RebaseAsyncHandlers(body, origins, source, &rebasing, removed_copies)) {
      AsyncCompletionFailure failure{*error};
      if (*error == FunctionEmitError::kKind) failure.async = rebasing;
      return failure;
    }
    if (explicit_resume) {
      std::vector<abc::TryRegion> nested;
      std::vector<abc::CatchHandler> handlers;
      for (const auto i : explicit_sites) {
        const auto* prefix = source.instructions.data() + i;
        nested.push_back({prefix[0].offset, prefix[1].offset.value - prefix[0].offset.value,
            static_cast<std::uint32_t>(handlers.size()), 1});
        handlers.push_back({{}, prefix[2].offset, prefix[5].offset.value - prefix[2].offset.value});
      }
      if (handlers.size() > UINT32_MAX - source.handlers.size()) return fail(Check::kHandlerRange);
      for (auto& outer : source.tries) outer.first_handler += static_cast<std::uint32_t>(handlers.size());
      source.handlers.insert(source.handlers.begin(), handlers.begin(), handlers.end());
      source.tries.insert(source.tries.begin(), nested.begin(), nested.end());
    }
    if (source_pcs) *source_pcs = std::move(origins);
    if (awaits) *awaits = std::move(await_sites);
    if (approximate_prelude) *approximate_prelude = synchronous_throw;
    if (approximate_resume) *approximate_resume = explicit_resume;
    return source;
  } catch (const std::bad_alloc&) {
    return FunctionEmitError::kResourceLimit;
  } catch (const std::length_error&) {
    return FunctionEmitError::kResourceLimit;
  }
}
// Some compilers move the promise between registers: a private alias is
// re-copied before nearly every instruction (`mov alias, promise`), saved
// across a for-of close (`mov save, promise`) and restored in its handlers
// (`mov promise, save`, `mov alias, save`). Such registers are protocol state.
// A forward must-analysis over normal, suspension and exception edges finds
// the registers that definitely hold the promise before each instruction.
// A candidate register (the promise or a copy destination of one) qualifies
// when every read of it happens where it definitely holds the promise; the
// promise register must qualify and is only ever rewritten by such copies.
// Then every move of the promise into a qualified register is a no-op once
// all its reads go to the promise register: such moves are removed and
// qualified reads are renamed to the promise register.
// The layout proof below then runs on that body; offsets it reports are
// mapped back to the original. Anything unproved leaves the body unchanged.
struct HandlerLayout {
  std::vector<abc::TryRegion> tries;
  std::vector<abc::CatchHandler> handlers;
};
// Rebuilds a body with renumbered offsets: drops removed instructions,
// applies edit to each kept one and materializes each proved resume dispatch.
// Both layouts jump to the original normal destination after a local
// rethrow, which is copied only for an out-of-line rejection. A
// branch to a removed instruction continues at the next kept one; try and
// handler ranges are rebased the same way. The inserted jump reports the
// insertion site's original offset. A copied load/throw keeps its own origin.
template <class Edit>
std::optional<CoroutineLayout> Rebuild(const abc::MethodBody& body, std::span<const std::uint8_t> removed,
                                  std::span<const analysis::AwaitBranchEdit> joins,
                                  abc::ProfileId profile, const Edit& edit,
                                  HandlerLayout* handlers = nullptr) {
  const auto& sites = body.instructions;
  if (sites.empty()) return std::nullopt;
  const auto gone = [&](std::size_t i) { return !removed.empty() && removed[i]; };
  constexpr auto kComparisonSize = sizeof(std::uint8_t);  // Operand-free LDTRUE/LDFALSE.
  const auto jumps = [&](const analysis::AwaitBranchEdit& join) {
    const auto after = *join.insert_after + 1;
    return !join.fulfilled_comparison || after >= sites.size() || gone(after) ||
        sites[after].offset != join.continuation;
  };
  std::vector<const analysis::AwaitBranchEdit*> inserted(sites.size());
  std::size_t added = 0;
  for (std::size_t j = 0; j < joins.size(); ++j) {
    const auto& join = joins[j];
    if (join.branch >= sites.size() || join.reject >= sites.size() || !sites[join.branch].branch_target ||
        gone(join.branch) ||
        (j && joins[j - 1].branch >= join.branch))
      return std::nullopt;
    if (join.insert_after) {
      const auto after = *join.insert_after;
      if (after >= sites.size() || gone(after) || inserted[after]) return {};
      inserted[after] = &join;
      added += std::size_t{jumps(join)} + join.fulfilled_comparison.has_value();
    }
    if (join.rejection_load) {
      if (!join.insert_after || *join.rejection_load >= sites.size()) return {};
      added += 2;
    }
  }
  std::vector<abc::CodeOffset> next(sites.size() + 1);
  std::vector<abc::CodeOffset> join_entry(sites.size());  // branch -> inserted continuation
  const auto jump_offset = [&](const analysis::AwaitBranchEdit& join) {
    return abc::CodeOffset{join_entry[join.branch].value +
        static_cast<std::uint32_t>(join.fulfilled_comparison ? kComparisonSize : 0)};
  };
  std::optional<abc::DecodedInstruction> wide_jump;
  std::vector<std::uint8_t> branch_sizes, bridge_sizes;
  const auto bridge = [&](std::size_t branch) -> std::optional<abc::DecodedInstruction> {
    if (wide_jump) return wide_jump;
    auto jump = sites[branch].decoded;
    switch (jump.opcode) {
      case abc::Opcode::kJEQZ_IMM8:
      case abc::Opcode::kJNEZ_IMM8: jump.opcode = abc::Opcode::kJMP_IMM8; break;
      case abc::Opcode::kJEQZ_IMM16:
      case abc::Opcode::kJNEZ_IMM16: jump.opcode = abc::Opcode::kJMP_IMM16; break;
      case abc::Opcode::kJEQZ_IMM32:
      case abc::Opcode::kJNEZ_IMM32: jump.opcode = abc::Opcode::kJMP_IMM32; break;
      default: return {};
    }
    jump.accumulator_read = false;
    jump.accumulator_write = false;
    jump.conditional = false;
    jump.jump = true;
    return jump;
  };
  const auto place = [&] {
    std::uint64_t pc = 0;
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (pc > UINT32_MAX) return false;
      next[i] = abc::CodeOffset{static_cast<std::uint32_t>(pc)};
      if (!gone(i)) pc += branch_sizes.empty() ? sites[i].decoded.size : branch_sizes[i];
      if (const auto* join = inserted[i]) {
        if (join->rejection_load)
          pc += sites[*join->rejection_load].decoded.size + sites[join->reject].decoded.size;
        if (pc > UINT32_MAX) return false;
        join_entry[join->branch] = abc::CodeOffset{static_cast<std::uint32_t>(pc)};
        if (join->fulfilled_comparison) pc += kComparisonSize;
        if (jumps(*join))
          pc += !bridge_sizes.empty() ? bridge_sizes[join->branch] :
              wide_jump ? wide_jump->size : sites[join->branch].decoded.size;
      }
    }
    if (pc > UINT32_MAX) return false;
    next[sites.size()] = abc::CodeOffset{static_cast<std::uint32_t>(pc)};
    for (auto i = sites.size(); i-- > 0;)
      if (gone(i)) next[i] = next[i + 1];
    return true;
  };
  if (!place()) return {};
  const std::uint64_t code_end = std::uint64_t(sites.back().offset.value) + sites.back().decoded.size;
  const auto map = [&](std::uint64_t offset) -> std::optional<abc::CodeOffset> {
    if (offset == code_end) return next[sites.size()];
    const auto found = std::lower_bound(sites.begin(), sites.end(), offset,
        [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
    if (found == sites.end() || found->offset.value != offset) return std::nullopt;
    return next[found - sites.begin()];
  };
  // A continuation bridge starts after the rejection. Its distance can
  // exceed the original conditional's width. Widen synthesized jumps together
  // in that case so moving one cannot force another narrow bridge to widen.
  for (const auto& entry : joins) {
    if (!entry.insert_after || !jumps(entry)) continue;
    auto bridge = sites[entry.branch];
    bridge.offset = jump_offset(entry);
    const auto target = map(entry.continuation.value);
    if (!target) return std::nullopt;
    if (Retarget(bridge, *target)) continue;
    constexpr std::array<std::uint8_t, 1 + sizeof(std::int32_t)> encoded{
        static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32)};
    const auto decoded = abc::DecodeInstruction(encoded, profile);
    const auto* jump = std::get_if<abc::DecodedInstruction>(&decoded);
    if (!jump) return std::nullopt;
    wide_jump = *jump;
    if (!place()) return {};
    break;
  }
  const auto branch_target = [&](std::size_t i, const analysis::AwaitBranchEdit* join) {
    if (!join) return map(sites[i].branch_target->value);
    return join->insert_after ? std::optional{join_entry[i]} : map(join->continuation.value);
  };
  const auto choose_widths = [&] {
    // An inserted bridge can make an original edge overflow. Compute the
    // largest possible size at each site once, then use that layout's
    // displacement to bound every narrower encoding. This accounts for
    // cascading growth without repeated whole-body relaxation.
    branch_sizes.resize(sites.size());
    bridge_sizes.resize(sites.size());
    const auto widest = [&](abc::DecodedInstruction decoded) {
      while (const auto wider = abc::WidenRelativeBranch(decoded, profile)) decoded = *wider;
      return decoded.size;
    };
    for (std::size_t i = 0; i < sites.size(); ++i) {
      branch_sizes[i] = sites[i].branch_target && !gone(i) ? widest(sites[i].decoded) : sites[i].decoded.size;
    }
    for (const auto& join : joins) {
      if (!join.insert_after || !jumps(join)) continue;
      const auto decoded = bridge(join.branch);
      if (!decoded) return false;
      bridge_sizes[join.branch] = widest(*decoded);
    }
    if (!place()) return false;
    const auto enough = [&](abc::DecodedInstruction decoded, auto from, auto target) {
      const auto delta = std::int64_t(target.value) - from.value;
      while (!abc::SetRelativeBranchOffset(decoded, delta)) {
        const auto wider = abc::WidenRelativeBranch(decoded, profile);
        if (!wider) break;
        decoded = *wider;
      }
      return decoded.size;
    };
    auto join = joins.begin();
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (gone(i) || !sites[i].branch_target) continue;
      const auto* relocated = join != joins.end() && join->branch == i ? &*join : nullptr;
      if (relocated) ++join;
      const auto target = branch_target(i, relocated);
      if (!target) return false;
      branch_sizes[i] = enough(sites[i].decoded, next[i], *target);
    }
    for (const auto& insertion : joins) {
      if (!insertion.insert_after || !jumps(insertion)) continue;
      const auto target = map(insertion.continuation.value);
      if (!target) return false;
      bridge_sizes[insertion.branch] =
          enough(*bridge(insertion.branch), jump_offset(insertion), *target);
    }
    return place();
  };
  const auto widen_to = [&](abc::DecodedInstruction& decoded, std::uint8_t size) {
    while (decoded.size < size) {
      const auto wider = abc::WidenRelativeBranch(decoded, profile);
      if (!wider) return false;
      decoded = *wider;
    }
    return decoded.size == size;
  };
  CoroutineLayout out;
  out.body.instructions.reserve(sites.size() + added);
  out.original.reserve(sites.size() + added);
  auto join = joins.begin();
  bool needs_widening = false;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (gone(i)) continue;
    auto site = sites[i];
    site.offset = next[i];
    if (!edit(site)) return std::nullopt;
    if (site.branch_target) {
      const auto* relocated = join != joins.end() && join->branch == i ? &*join : nullptr;
      if (relocated) ++join;
      const auto target = branch_target(i, relocated);
      if (!target) return {};
      if (!Retarget(site, *target)) {
        if (joins.empty()) return {};
        needs_widening = true;
      }
    }
    out.body.instructions.push_back(site);
    out.original.push_back(sites[i].offset);
    const auto* insertion = inserted[i];
    if (!insertion) continue;
    if (insertion->rejection_load) {
      auto load = sites[*insertion->rejection_load];
      auto reject = sites[insertion->reject];
      out.original.push_back(load.offset);
      out.original.push_back(reject.offset);
      load.offset.value = site.offset.value + site.decoded.size;
      reject.offset.value = load.offset.value + load.decoded.size;
      out.body.instructions.push_back(load);
      out.body.instructions.push_back(reject);
    }
    if (insertion->fulfilled_comparison) {
      const auto opcode = *insertion->fulfilled_comparison ? abc::Opcode::kLDTRUE : abc::Opcode::kLDFALSE;
      out.body.instructions.push_back({join_entry[insertion->branch],
          {.opcode = opcode, .size = kComparisonSize, .accumulator_write = true}, {}});
      out.original.push_back(sites[i].offset);
    }
    if (!jumps(*insertion)) continue;
    const auto decoded = bridge(insertion->branch);
    if (!decoded) return {};
    abc::BodyInstruction jump{jump_offset(*insertion), *decoded, {}};
    const auto target = map(insertion->continuation.value);
    if (!target) return {};
    needs_widening |= !Retarget(jump, *target);
    out.body.instructions.push_back(jump);
    out.original.push_back(sites[i].offset);
  }
  if (join != joins.end()) return std::nullopt;
  if (needs_widening) {
    if (!choose_widths()) return {};
    // The ordinary emission discovered overflow while encoding its own
    // edges. Update that same draft in place, without applying instruction
    // edits again or copying its topology.
    std::size_t at = 0;
    join = joins.begin();
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (gone(i)) continue;
      auto& site = out.body.instructions[at++];
      site.offset = next[i];
      if (sites[i].branch_target) {
        const auto* relocated = join != joins.end() && join->branch == i ? &*join : nullptr;
        if (relocated) ++join;
        const auto target = branch_target(i, relocated);
        if (!target || !widen_to(site.decoded, branch_sizes[i]) || !Retarget(site, *target)) return {};
      }
      const auto* insertion = inserted[i];
      if (!insertion) continue;
      if (insertion->rejection_load) {
        auto& load = out.body.instructions[at++];
        auto& reject = out.body.instructions[at++];
        load.offset.value = site.offset.value + site.decoded.size;
        reject.offset.value = load.offset.value + load.decoded.size;
      }
      if (insertion->fulfilled_comparison) out.body.instructions[at++].offset = join_entry[insertion->branch];
      if (!jumps(*insertion)) continue;
      auto& jump = out.body.instructions[at++];
      jump.offset = jump_offset(*insertion);
      const auto target = map(insertion->continuation.value);
      if (!target || !widen_to(jump.decoded, bridge_sizes[insertion->branch]) || !Retarget(jump, *target)) return {};
    }
  }
  out.body.tries = handlers ? std::move(handlers->tries) : body.tries;
  for (auto& region : out.body.tries) {
    const auto begin = map(region.offset.value);
    const auto end = map(std::uint64_t(region.offset.value) + region.length);
    if (!begin || !end) return std::nullopt;
    region.offset = *begin; region.length = end->value - begin->value;
  }
  out.body.handlers = handlers ? std::move(handlers->handlers) : body.handlers;
  for (auto& handler : out.body.handlers) {
    const auto begin = map(handler.offset.value);
    const auto end = map(std::uint64_t(handler.offset.value) + handler.length);
    if (!begin || !end) return std::nullopt;
    handler.offset = *begin; handler.length = end->value - begin->value;
  }
  return out;
}
// A plain register move: `mov dst, src`.
std::optional<std::pair<abc::RegisterId, abc::RegisterId>> RegisterMove(
    const abc::BodyInstruction& site, std::uint32_t registers) {
  const auto lifted = analysis::LiftScalarInstruction(site.decoded, registers);
  const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted);
  const auto* target = assignment ? std::get_if<abc::RegisterId>(&assignment->destination) : nullptr;
  const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
  const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
  if (!target || !source) return std::nullopt;
  return std::pair{*target, *source};
}
// es2abc wraps iterator acquisition in a catch-all region of length zero:
// `jmp past; handler...; past:`. It protects nothing, so the handler is
// unreachable and may read registers no path has written. Drop all three.
std::optional<CoroutineLayout> DropEmptyTries(const abc::MethodBody& body, abc::ProfileId profile) {
  const auto& sites = body.instructions;
  const auto index_of = [&](std::uint64_t pc) -> std::optional<std::size_t> {
    const auto found = std::lower_bound(sites.begin(), sites.end(), pc,
        [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
    if (found == sites.end() || found->offset.value != pc) return std::nullopt;
    return static_cast<std::size_t>(found - sites.begin());
  };
  std::vector<std::uint8_t> removed(sites.size()), dropped_try(body.tries.size()), dropped_handler(body.handlers.size());
  std::optional<EmptyTryEntries> entries;
  bool any = false;
  for (std::size_t r = 0; r < body.tries.size(); ++r) {
    const auto& region = body.tries[r];
    if (region.length != 0 || region.handler_count != 1 || region.first_handler >= body.handlers.size()) continue;
    const auto begin = index_of(region.offset.value);
    const auto handler = index_of(body.handlers[region.first_handler].offset.value);
    if (!begin || !handler || *handler != *begin + 1) continue;
    const auto& jump = sites[*begin];
    const auto control = abc::GetControlTransfer(jump.decoded.opcode);
    if (!control || *control != abc::ControlTransfer::kJump || !jump.branch_target) continue;
    const auto past = index_of(jump.branch_target->value);
    if (!past || *past <= *handler) continue;
    // Nothing else may enter the dead range.
    if (!entries) entries.emplace(body);
    if (entries->Entered(jump.offset, sites[*past].offset, *begin, *past)) continue;
    for (auto i = *begin; i < *past; ++i) removed[i] = 1;
    dropped_try[r] = 1; dropped_handler[region.first_handler] = 1; any = true;
  }
  if (!any) return std::nullopt;
  HandlerLayout layout;
  std::vector<std::uint32_t> remap(body.handlers.size());
  for (std::size_t h = 0; h < body.handlers.size(); ++h) {
    remap[h] = static_cast<std::uint32_t>(layout.handlers.size());
    if (!dropped_handler[h]) layout.handlers.push_back(body.handlers[h]);
  }
  for (std::size_t r = 0; r < body.tries.size(); ++r) {
    if (dropped_try[r]) continue;
    auto region = body.tries[r];
    if (region.handler_count) region.first_handler = remap[region.first_handler];
    layout.tries.push_back(region);
  }
  return Rebuild(body, removed, {}, profile, [](abc::BodyInstruction&) { return true; }, &layout);
}
// Only sites that can disrupt the existing protocol reader are candidates.
// Their erasure depends solely on the all-path register equality proof, not
// on adjacency to the await, spill slots, or the enclosing source construct.
std::optional<CoroutineLayout> RemoveProvedCopies(const abc::MethodBody& body, abc::ProfileId profile,
    std::uint32_t registers, std::span<const std::uint8_t> selected) {
  if (selected.empty()) return std::nullopt;
  const auto removed = ProveRedundantRegisterCopies(body, profile, registers, selected);
  if (std::ranges::none_of(removed, [](auto copy) { return copy != 0; })) return std::nullopt;
  return Rebuild(body, removed, {}, profile, [](abc::BodyInstruction&) { return true; });
}
std::optional<CoroutineLayout> RemoveAwaitSpills(const abc::MethodBody& body, abc::ProfileId profile,
                                           std::uint32_t registers) {
  return RemoveProvedCopies(body, profile, registers, SelectAwaitCopies(body, registers));
}
// Spills between a resolve and its return are dead: nothing after them can
// throw or read a register, so no handler or later code observes them.
std::optional<CoroutineLayout> RemoveResolveSpills(const abc::MethodBody& body, abc::ProfileId profile,
                                             std::uint32_t registers) {
  const auto& sites = body.instructions;
  std::vector<std::uint32_t> entered;
  for (const auto& site : sites)
    if (site.branch_target) entered.push_back(site.branch_target->value);
  for (const auto& handler : body.handlers) entered.push_back(handler.offset.value);
  std::sort(entered.begin(), entered.end());
  const auto is_entered = [&](const abc::BodyInstruction& site) {
    return std::binary_search(entered.begin(), entered.end(), site.offset.value); };
  std::vector<std::uint8_t> removed(sites.size());
  bool any = false;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (sites[i].decoded.opcode != abc::Opcode::kASYNCFUNCTIONRESOLVE_V8) continue;
    auto end = i + 1;
    while (end < sites.size() && RegisterMove(sites[end], registers) && !is_entered(sites[end])) ++end;
    if (end == i + 1 || end == sites.size() || !IsReturn(sites[end]) || is_entered(sites[end])) continue;
    std::fill(removed.begin() + i + 1, removed.begin() + end, std::uint8_t{1});
    any = true;
  }
  if (!any) return std::nullopt;
  return Rebuild(body, removed, {}, profile, [](abc::BodyInstruction&) { return true; });
}
std::optional<CoroutineLayout> ApplyStateCopies(const abc::MethodBody& body,
    abc::ProfileId profile, const AsyncStateCopies& proof, HandlerLayout* handlers) {
  if (proof.removed.size() != body.instructions.size() || proof.operands.size() != proof.removed.size() ||
      std::ranges::none_of(proof.removed, [](auto removed) { return removed != 0; })) return {};
  std::size_t i = 0;
  return Rebuild(body, proof.removed, {}, profile, [&](abc::BodyInstruction& site) {
    while (proof.removed[i]) ++i;
    const auto operands = proof.operands[i++];
    for (std::size_t k = 0; k < site.decoded.operand_count; ++k) {
      if (!(operands & (std::uint8_t{1} << k))) continue;
      auto& operand = site.decoded.operands[k];
      if (operand.width_bits < std::numeric_limits<std::uint32_t>::digits &&
          proof.state.value >> operand.width_bits) return false;
      operand.raw_bits = proof.state.value;
    }
    return true;
  }, handlers);
}
// A dead await can still be present in the decoded body because exception
// metadata alone does not establish entry to its handler. Use the complete
// original reachability proof, including selected throws and resumes, to
// remove dormant source instructions before requiring await certificates.
std::optional<HandlerLayout> OmitUnreachableProtocol(const abc::MethodBody& body,
    std::size_t first, AsyncStateCopies& proof, abc::ProfileId profile, const abc::FrameLayout& frame) {
  const auto& sites = body.instructions;
  if (proof.unreachable.size() != sites.size() || body.handlers.empty() || first >= sites.size()) return {};
  const auto site_at = [&](abc::CodeOffset pc) {
    return std::ranges::lower_bound(sites, pc, {}, &abc::BodyInstruction::offset);
  };
  const auto handler_pc = body.handlers.back().offset;
  const auto handler = site_at(handler_pc);
  if (handler == sites.end() || handler->offset != handler_pc || handler - sites.begin() < 2 ||
      !HasAsyncCompletionCatch(body, sites[first].offset, handler_pc, profile, frame,
          CompletionCatchCoverage::kNonthrowingSuffix)) return {};
  // Keep the outer settlement and handler for the normal completion proof,
  // even when the source path always returns or always throws.
  auto end = static_cast<std::size_t>(handler - sites.begin());
  const auto tail = abc::GetControlTransfer(sites[end - 1].decoded.opcode);
  if (tail == abc::ControlTransfer::kThrow || tail == abc::ControlTransfer::kJump) {
    --end;
  } else {
    if (!IsReturn(sites[end - 1]) || sites[end - 2].decoded.opcode != abc::Opcode::kASYNCFUNCTIONRESOLVE_V8) return {};
    end -= 2;
  }
  bool dead_protocol = false;
  for (auto i = first; i < end; ++i) {
    dead_protocol |= proof.unreachable[i] && sites[i].decoded.opcode == abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8;
    // No register identity can be recovered for a dead settlement. Prune
    // it only when the original proof excludes both it and its return.
    abc::RegisterId destination;
    dead_protocol |= proof.unreachable[i] && i + 1 < end && proof.unreachable[i + 1] &&
        IsRegister(sites[i], abc::Opcode::kASYNCFUNCTIONRESOLVE_V8, &destination) &&
        destination != proof.state && destination.value < frame.locals && IsReturn(sites[i + 1]);
  }
  if (!dead_protocol) return {};
  HandlerLayout layout;
  layout.tries.reserve(body.tries.size());
  layout.handlers.reserve(body.handlers.size());
  std::vector<std::uint32_t> retained(body.handlers.size() + 1);
  for (std::size_t i = 0; i < body.handlers.size(); ++i) {
    const auto& original = body.handlers[i];
    const auto entry = site_at(original.offset);
    if (entry == sites.end() || entry->offset != original.offset) return {};
    if (i + 1 == body.handlers.size() || !proof.unreachable[entry - sites.begin()])
      layout.handlers.push_back(original);
    retained[i + 1] = static_cast<std::uint32_t>(layout.handlers.size());
  }
  for (auto region : body.tries) {
    const auto index = retained[region.first_handler];
    region.handler_count = retained[region.first_handler + region.handler_count] - index;
    if (!region.handler_count) continue;
    region.first_handler = index;
    layout.tries.push_back(region);
  }
  for (auto i = first; i < end; ++i) {
    proof.removed[i] |= proof.unreachable[i];
  }
  return layout;
}
std::optional<CoroutineLayout> NormalizePromiseRegisters(
    const abc::MethodBody& body, abc::ProfileId profile,
    const abc::FrameLayout& frame, bool require_pruning = false) {
  const auto& sites = body.instructions;
  const auto enter = std::ranges::find_if(sites, [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kASYNCFUNCTIONENTER;
  });
  abc::RegisterId promise;
  if (enter == sites.end() || enter + 1 == sites.end() ||
      !IsRegister(*(enter + 1), abc::Opcode::kSTA_V8, &promise)) return {};
  const auto entry = static_cast<std::size_t>(enter - sites.begin());
  auto proof = ProveAsyncStateCopies(body, profile, frame, entry, promise);
  if (!proof) return {};
  auto handlers = OmitUnreachableProtocol(body, entry + 2, *proof, profile, frame);
  if (require_pruning && !handlers) return {};
  std::vector<std::uint8_t>().swap(proof->unreachable);
  return ApplyStateCopies(body, profile, *proof, handlers ? &*handlers : nullptr);
}
}  // namespace

std::vector<std::uint8_t> SelectAwaitCopies(const abc::MethodBody& body, std::uint32_t registers, std::span<const std::uint8_t> removed) {
  const auto& sites = body.instructions;
  if ((!removed.empty() && removed.size() != sites.size())) return {};
  std::vector<std::uint8_t> selected(sites.size());
  // The rejection load/throw may be out of line, behind a chain of
  // transfers. Select spill candidates on both successors. Register
  // equality and the await decoder still prove erasure and dispatch.
  bool any = false;
  std::vector<std::uint8_t> visited;
  std::vector<std::size_t> pending;
  const auto follow = [&](std::size_t at) {
    pending.clear();
    if (visited.empty()) visited.resize(sites.size());
    while (at < sites.size() && !visited[at]) {
      visited[at] = 1;
      const auto& site = sites[at];
      if (!removed.empty() && removed[at]) {
        ++at;
      } else if (RegisterMove(site, registers)) {
        pending.push_back(at++);
      } else if (site.branch_target &&
                 abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kJump) {
        const auto target = std::ranges::lower_bound(sites, *site.branch_target, {}, &abc::BodyInstruction::offset);
        if (target == sites.end() || target->offset != *site.branch_target) break;
        at = target - sites.begin();
      } else {
        // Do not remove spills in the fulfilled continuation. They can
        // serve as anchors for later expression and handler recovery.
        if (!pending.empty() && site.decoded.opcode == abc::Opcode::kLDA_V8 &&
            at + 1 < sites.size() && sites[at + 1].decoded.opcode == abc::Opcode::kTHROW_PREF_NONE) {
          for (auto index : pending) selected[index] = 1;
          any = true;
        }
        break;
      }
    }
  };
  std::size_t remaining = 0;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (!removed.empty() && removed[i]) continue;
    const auto lifted = analysis::LiftCoroutineInstruction(sites[i].decoded, registers);
    const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&lifted);
    if (transfer && transfer->kind == analysis::CoroutineTransferKind::kAwait) {
      remaining = analysis::kAwaitProtocolInstructions - 1;
    } else if (remaining && RegisterMove(sites[i], registers)) {
      selected[i] = 1;
      any = true;
    } else if (remaining) {
      --remaining;
      // The remaining protocol slots are load, throw and continuation.
      if (remaining == 3 && sites[i].branch_target && sites[i].decoded.conditional) {
        follow(i + 1);
        const auto target = std::ranges::lower_bound(sites, *sites[i].branch_target, {}, &abc::BodyInstruction::offset);
        if (target != sites.end() && target->offset == *sites[i].branch_target) follow(target - sites.begin());
      }
    }
  }
  if (!any) return {};
  return selected;
}

abc::CodeOffset CoroutineLayout::Original(abc::CodeOffset pc) const {
  const auto it = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
  if (it == body.instructions.end() || it->offset != pc) return pc;
  return original[it - body.instructions.begin()];
}

void CoroutineLayout::RebaseOrigins(const CoroutineLayout& input) {
  for (auto& pc : original) pc = input.Original(pc);
}

// Old emitters branch on !(mode == THROW). Fuse the negation into the
// comparison, retaining its Boolean value on both edges. The existing await
// normalizer and verifier still own dispatch, spill and exception proofs.
std::optional<CoroutineLayout> FoldResumeNegations(const abc::MethodBody& body,
                                                    abc::ProfileId profile) {
  using abc::Opcode;
  const auto& sites = body.instructions;
  std::vector<std::uint8_t> removed;
  for (std::size_t i = 4; i + 1 < sites.size(); ++i) {
    if (sites[i].decoded.opcode != Opcode::kISFALSE ||
        sites[i - 1].decoded.opcode != Opcode::kEQ_IMM8_V8 ||
        sites[i - 4].decoded.opcode != Opcode::kGETRESUMEMODE ||
        !sites[i + 1].branch_target) continue;
    if (removed.empty()) removed.resize(sites.size());
    removed[i] = 1;
  }
  if (removed.empty()) return {};
  const auto external = [&](abc::CodeOffset target) {
    const auto at = std::ranges::lower_bound(sites, target, {}, &abc::BodyInstruction::offset);
    return at != sites.end() && removed[at - sites.begin()];
  };
  for (const auto& site : sites)
    if (site.branch_target && external(*site.branch_target)) return {};
  for (const auto& handler : body.handlers)
    if (external(handler.offset)) return {};
  std::size_t i = 0;
  return Rebuild(body, removed, {}, profile, [&](abc::BodyInstruction& site) {
    while (removed[i]) ++i;
    if (++i < removed.size() && removed[i]) site.decoded.opcode = Opcode::kNOTEQ_IMM8_V8;
    return true;
  });
}

std::optional<CoroutineLayout> NormalizeAwaitBranches(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint32_t registers) {
  const auto layout = analysis::FindAwaitBranchLayout(body, profile, registers);
  if (layout.edits.empty()) return {};
  auto step = layout.edits.begin();
  std::size_t i = 0;
  return Rebuild(body, layout.removed, layout.edits, profile, [&](abc::BodyInstruction& site) {
    while (!layout.removed.empty() && layout.removed[i]) ++i;
    const auto original = i++;
    if (step == layout.edits.end()) return true;
    using abc::Opcode;
    auto& opcode = site.decoded.opcode;
    if (step->equality_compare == original) {
      if (opcode != Opcode::kNOTEQ_IMM8_V8) return false;
      // The canonical branch uses equality; the fulfilled edge restores the
      // original Boolean wherever later source execution could observe it.
      opcode = Opcode::kEQ_IMM8_V8;
    }
    if (step->branch == original) {
      switch (opcode) {
        case Opcode::kJNEZ_IMM8: opcode = Opcode::kJEQZ_IMM8; break;
        case Opcode::kJNEZ_IMM16: opcode = Opcode::kJEQZ_IMM16; break;
        case Opcode::kJNEZ_IMM32: opcode = Opcode::kJEQZ_IMM32; break;
        case Opcode::kJEQZ_IMM8:
        case Opcode::kJEQZ_IMM16:
        case Opcode::kJEQZ_IMM32: break;
        default: return false;
      }
      ++step;
    }
    return true;
  });
}

std::optional<CoroutineLayout> NormalizeGeneratorCopies(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint32_t registers) {
  // Repeated allocator moves may split every step, including the mode
  // comparison and its branch. A move is only a candidate, never a proof.
  std::vector<std::uint8_t> selected;
  for (std::size_t i = 0; i < body.instructions.size(); ++i) {
    if (!RegisterMove(body.instructions[i], registers)) continue;
    if (selected.empty()) selected.resize(body.instructions.size());
    selected[i] = 1;
  }
  return RemoveProvedCopies(body, profile, registers, selected);
}

std::optional<CoroutineLayout> RewriteStateCopies(const abc::MethodBody& body,
    abc::ProfileId profile, const AsyncStateCopies& proof) {
  return ApplyStateCopies(body, profile, proof, nullptr);
}
AsyncCompletion ProveAsyncCompletion(const abc::MethodBody& body,
                                     const abc::FrameLayout& frame,
                                     std::vector<abc::CodeOffset>* source_pcs,
                                     std::vector<analysis::AwaitSite>* awaits,
                                     abc::ProfileId profile,
                                     ResourceFailureScope resources, AsyncEntry entry,
                                     bool* approximate_prelude, bool* approximate_resume) {
  if (approximate_prelude) *approximate_prelude = false;
  if (approximate_resume) *approximate_resume = false;
  // Discover terminal copies in the same scan that checks promise-register
  // transport. A copy after resolution can be dead without moving the promise.
  const auto& sites = body.instructions;
  const auto enter_at = std::find_if(sites.begin(), sites.end(), [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kASYNCFUNCTIONENTER;
  });
  abc::RegisterId promise;
  bool moves = false, resolve_spills = false;
  if (enter_at != sites.end() && enter_at + 1 != sites.end() &&
      IsRegister(*(enter_at + 1), abc::Opcode::kSTA_V8, &promise)) {
    for (auto site = enter_at + 2; site != sites.end(); ++site) {
      const auto move = RegisterMove(*site, frame.registers);
      if (move && move->second == promise) { moves = true; break; }
      resolve_spills |= move && (site - 1)->decoded.opcode == abc::Opcode::kASYNCFUNCTIONRESOLVE_V8;
      const auto coroutine = analysis::LiftCoroutineInstruction(site->decoded, frame.registers);
      const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&coroutine);
      const auto* state = transfer ? std::get_if<abc::RegisterId>(&transfer->state) : nullptr;
      if (state && *state != promise) { moves = true; break; }
    }
  }
  const bool waits = HasAwait(body, frame.registers);
  const bool empty_try = std::any_of(body.tries.begin(), body.tries.end(), [](const auto& region) { return region.length == 0; });
  if (!moves && !resolve_spills && !waits && !empty_try)
    return ProveCompletionLayout(body, frame, source_pcs, awaits, profile, resources, waits, entry, approximate_prelude, nullptr);
  // Compact only the applicable protocol changes. Each rebase composes with
  // the already retained original offsets.
  std::optional<CoroutineLayout> compacted;
  const auto working = [&]() -> const abc::MethodBody& { return compacted ? compacted->body : body; };
  const auto adopt = [&](std::optional<CoroutineLayout> edit) {
    if (!edit) return false;
    if (compacted) edit->RebaseOrigins(*compacted);
    compacted = std::move(edit);
    return true;
  };
  const auto normalize_awaits = [&] {
    adopt(RemoveAwaitSpills(working(), profile, frame.registers));
    if (profile == abc::ProfileId::kDynamic9) adopt(FoldResumeNegations(working(), profile));
    adopt(NormalizeAwaitBranches(working(), profile, frame.registers));
  };
  std::vector<abc::CodeOffset> pcs;
  const auto prove = [&](bool* explicit_resume = nullptr) {
    // Compaction can drop an unreachable await or change its state register.
    const bool has_await = compacted ? awaits && HasAwait(working(), frame.registers) : waits;
    return ProveCompletionLayout(working(), frame,
        compacted ? &pcs : source_pcs, awaits, profile, resources, has_await, entry, approximate_prelude, explicit_resume);
  };
  AsyncCompletion result;
  try {
    if (empty_try) adopt(DropEmptyTries(body, profile));
    if (moves || resolve_spills) adopt(RemoveResolveSpills(working(), profile, frame.registers));
    if (moves) adopt(NormalizePromiseRegisters(working(), profile, frame));
    if (waits) normalize_awaits();
    result = prove();
    const auto* failure = std::get_if<AsyncCompletionFailure>(&result);
    // Bodies without promise copies do not normally need the raw frame
    // proof. An unrecognized await can still be unreachable in such a body.
    if (!moves && failure && failure->kind == FunctionEmitError::kKind &&
        failure->async.check == AsyncCompletionCheck::kAwaitRegion &&
        adopt(NormalizePromiseRegisters(working(), profile, frame, true))) {
      normalize_awaits();
      result = prove();
    }
    // Exhaust exact normalization first, including unreachable state
    // elimination. An explicit resume cannot repair an invalid wrapper,
    // interior entry, catch boundary or unsupported profile.
    const auto* refusal = std::get_if<AsyncCompletionFailure>(&result);
    if (approximate_resume && awaits && entry == AsyncEntry::kFunction &&
        resources == ResourceFailureScope::kExcluded && refusal &&
        refusal->async.check == AsyncCompletionCheck::kAwaitRegion &&
        std::get_if<analysis::AwaitRegionError>(&refusal->cause) &&
        std::get<analysis::AwaitRegionError>(refusal->cause) == analysis::AwaitRegionError::kUnsupportedShape) {
      auto retry = prove(approximate_resume);
      const auto* failure = std::get_if<AsyncCompletionFailure>(&retry);
      if (!failure || failure->kind == FunctionEmitError::kResourceLimit) result = std::move(retry);
    }
  } catch (const std::bad_alloc&) { return FunctionEmitError::kResourceLimit; }
  catch (const std::length_error&) { return FunctionEmitError::kResourceLimit; }
  if (!compacted) return result;
  const auto original = [&](abc::CodeOffset pc) { return compacted->Original(pc); };
  if (auto* failure = std::get_if<AsyncCompletionFailure>(&result)) {
    auto& location = failure->async.location.pc;
    if (location) location = original(*location);
    if (failure->async.related_pc) failure->async.related_pc = original(*failure->async.related_pc);
    return result;
  }
  for (auto& pc : pcs) pc = original(pc);
  if (source_pcs) *source_pcs = std::move(pcs);
  if (awaits)
    for (auto& site : *awaits) {
      auto& o = site.origin;
      for (auto* offset : {&o.await, &o.suspend, &o.resume, &o.result_store, &o.mode,
                           &o.mode_store, &o.branch, &o.reject, &o.continuation})
        *offset = original(*offset);
      if (o.instructions)
        for (auto& pc : *o.instructions) pc = original(pc);
    }
  return result;
}
}  // namespace abcd::source
