#include "abcd/source/async_completion.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <array>
#include <climits>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/await_catch.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/semantic_ir.h"
#include "async_handlers.h"
#include "method_timing.h"
#include "register_copy_facts.h"

namespace abcd::source {
namespace {
// allocate_shared's implementation-owned control block is charged before its
// actual allocation, rather than guessing its size from the standard library.
template<class T> struct CatchDiagnosticAllocator {
  using value_type = T;
  std::size_t allowance;
  explicit CatchDiagnosticAllocator(std::size_t bytes) : allowance(bytes) {}
  template<class U> CatchDiagnosticAllocator(const CatchDiagnosticAllocator<U>& a) : allowance(a.allowance) {}
  T* allocate(std::size_t n) {
    if (n > allowance / sizeof(T)) throw std::bad_alloc{};
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, std::size_t n) { std::allocator<T>{}.deallocate(p,n); }
  template<class U> bool operator==(const CatchDiagnosticAllocator<U>& a) const { return allowance == a.allowance; }
};
// Allocation admission for a small diagnostic object and shared ownership;
// the rebound allocator checks the implementation's real request against it.
constexpr std::size_t kCatchDiagnosticBytes = 256;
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
// Re-encodes a single-operand branch at its (possibly renumbered) offset.
bool Retarget(abc::BodyInstruction& site, abc::CodeOffset destination) {
  const auto delta = std::int64_t(destination.value) - site.offset.value;
  if (site.decoded.operand_count != 1) return false;
  auto& operand = site.decoded.operands[0];
  const auto width = operand.width_bits;
  if (operand.kind != abc::OperandKind::kImmediate || !width ||
      width > sizeof(std::int32_t) * CHAR_BIT)
    return false;
  const auto magnitude = std::int64_t{1} << (width - 1);
  if (delta < -magnitude || delta >= magnitude) return false;
  operand.raw_bits = static_cast<std::uint64_t>(delta) &
                     ((std::uint64_t{1} << width) - 1);
  site.decoded.branch_delta = delta;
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
AsyncCompletion ProveCompletionLayout(const abc::MethodBody& body,
                                     const abc::FrameLayout& frame,
                                     std::size_t bytes,
                                     std::vector<abc::CodeOffset>* source_pcs,
                                     std::vector<analysis::AwaitSite>* awaits,
                                     abc::ProfileId profile,
                                     ResourceFailureScope resources) {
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
  // Function instantiation before ASYNCFUNCTIONENTER is retained verbatim in
  // the normalized prefix. Admit it by its typed semantics, not by opcode
  // layout: every instruction must lift through the common lifter, cannot
  // throw or transfer control, and is either an effect-free no-op/scalar
  // assignment (register/acc copy or constant) or, with a fresh environment,
  // a depth-0 store into it (e.g. a captured parameter). No user code,
  // heap access or throw precedes the promise. Promise storage is checked once
  // its register is known.
  const auto prefix_begin = enter;
  const bool allocation_only = AllowsLexicalPrelude(profile, resources);
  bool lexical_prelude = false;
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
    constexpr auto kCreationReads = analysis::LanguageEffect::kHeapRead | analysis::LanguageEffect::kModuleRead |
        analysis::LanguageEffect::kAllocation | analysis::LanguageEffect::kEnvironmentRead;
    const auto* creation = instruction ? std::get_if<analysis::FunctionCreation>(&instruction->operation) : nullptr;
    const bool hoisted = creation && creation->kind == analysis::CreationKind::kFunction &&
        creation->home_object == analysis::HomeObjectInput::kCurrentFunction &&
        allocation_only &&
        (static_cast<std::uint16_t>(instruction->effects.normal) & ~static_cast<std::uint16_t>(kCreationReads)) == 0 &&
        (static_cast<std::uint16_t>(instruction->effects.before_throw) & ~static_cast<std::uint16_t>(kCreationReads)) == 0 &&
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
  if (!IsRegister(sites[enter + 1], Opcode::kSTA_V8, &promise) ||
      promise.value >= frame.locals)
    return fail(Check::kPromiseStore, enter + 1);
  for (std::size_t i = prefix_begin; i < enter; ++i)
    if (TouchesRegister(sites[i], promise, frame.registers)) return fail(Check::kPromisePreludeUse, i);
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
    if (sites.size() > bytes / (sizeof(std::uint8_t) + sizeof(std::size_t))) return FunctionEmitError::kResourceLimit;
    std::vector<std::uint8_t> visited(sites.size());
    std::vector<std::size_t> pending;
    pending.reserve(sites.size());
    if (visited.capacity() > bytes / sizeof(std::uint8_t) ||
        pending.capacity() > (bytes - visited.capacity()) / sizeof(std::size_t))
      return FunctionEmitError::kResourceLimit;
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
  // Completion catch: `sta caught; [lda caught;] asyncfunctionreject p;
  // return`. The optimizer's optional reload of the same register leaves acc
  // unchanged (still the caught value), so the rejection reason is the same.
  abc::RegisterId caught, resolved, rejected, reloaded, saved;
  const bool reload = sites.size() >= 4 &&
      IsRegister(sites[sites.size() - 3], Opcode::kLDA_V8, &reloaded) &&
      IsRegister(sites[sites.size() - 4], Opcode::kSTA_V8, &saved) && reloaded == saved;
  const auto handler = sites.size() - (reload ? 4 : 3);
  const auto reject_at = handler + (reload ? 2 : 1);
  if (handler <= enter + 4) return fail(Check::kInput, handler);
  if (!IsRegister(sites[handler], Opcode::kSTA_V8, &caught)) return fail(Check::kCatchStore, handler);
  if (caught == promise || caught.value >= frame.locals) return fail(Check::kCatchRegister, handler);
  if (!IsRegister(sites[reject_at], Opcode::kASYNCFUNCTIONREJECT_V8, &rejected)) return fail(Check::kReject, reject_at);
  if (!IsReturn(sites[reject_at + 1])) return fail(Check::kRejectReturn, reject_at + 1);
  // The body normally ends `asyncfunctionresolve p; return`. When every path
  // through it already settles or throws, the compiler emits no trailing
  // settlement and the protected range ends at a `throw`: the body is kept
  // whole, and that throw reaches the completion catch as in the source.
  const bool settled_tail = sites[handler - 1].decoded.opcode != Opcode::kTHROW_PREF_NONE;
  const std::size_t body_end = settled_tail ? handler - 2 : handler;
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
  const auto site_bytes = sizeof(abc::BodyInstruction) + sizeof(abc::CodeOffset);
  if (retained > bytes / site_bytes)
    return FunctionEmitError::kResourceLimit;
  const std::uint64_t code_end =
      std::uint64_t(sites.back().offset.value) + sites.back().decoded.size;
  if (!HasAsyncCompletionCatch(body, sites[enter + 2].offset,
                               sites[handler].offset, code_end))
    return fail(Check::kCompletionCatch, handler);
  try {
  std::vector<analysis::AwaitRegion> regions;
  const bool has_await = awaits && std::any_of(sites.begin(), sites.end(),
      [&](const auto& site) {
        const auto lifted = analysis::LiftCoroutineInstruction(
            site.decoded, frame.registers);
        const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&lifted);
        return transfer && transfer->kind == analysis::CoroutineTransferKind::kAwait;
      });
  if (has_await) {
    auto found = analysis::FindAwaitRegions(body, profile, frame.registers, bytes);
    if (const auto* failure = std::get_if<analysis::AwaitRegionFailure>(&found)) {
      AsyncCompletionFailure result{Check::kAwaitRegion, failure->pc}; result.cause = failure->kind;
      if (failure->kind == analysis::AwaitRegionError::kResourceLimit) result.kind = FunctionEmitError::kResourceLimit;
      return result;
    }
    regions = std::get<std::vector<analysis::AwaitRegion>>(std::move(found));
  }
  const auto region_bytes = regions.capacity() * sizeof(analysis::AwaitRegion);
  if (region_bytes > bytes) return FunctionEmitError::kResourceLimit;
  bytes -= region_bytes;
  auto catch_inputs = analysis::ProveAwaitCatchInputs(
      body, regions, profile, frame.registers, sites[handler].offset, {bytes});
  bool catch_flow_proved = false;
  if (const auto* failure = std::get_if<analysis::AwaitCatchFailure>(&catch_inputs)) {
    AsyncCompletionFailure result{Check::kCatchInput, failure->pc}; result.cause = failure->kind;
    result.async.catch_input = failure->observation;
    // Supplement only fast-proof unknowns. Already accepted normalizations keep
    // their original path; raw-flow proof never authorizes close projection.
    if (failure->kind == analysis::AwaitCatchError::kObservedRegister) {
      constexpr auto overhead = kCatchDiagnosticBytes;
      if (bytes >= overhead) {
        const auto available = bytes - overhead;
        auto proven = analysis::ProveAwaitCatchFlow(body, regions, profile, frame.registers,
            sites[handler].offset, {available});
        auto report = std::allocate_shared<analysis::AwaitCatchFlowDiagnostic>(
            CatchDiagnosticAllocator<analysis::AwaitCatchFlowDiagnostic>{overhead});
        if (const auto* error = std::get_if<analysis::CatchFlowFailure>(&proven)) report->failure = *error;
        else {
          auto& proof = std::get<analysis::AwaitCatchFlowProof>(proven);
          const auto held = proof.states.capacity() * sizeof(analysis::CatchFlowState) +
              proof.queries.capacity() * sizeof(analysis::CatchFlowEvidence);
          if (held > available) report->failure = analysis::CatchFlowFailure{analysis::CatchFlowError::kResourceLimit, {}};
          else {
            const auto checked = analysis::VerifyAwaitCatchFlow(body, regions, profile,
                frame.registers, sites[handler].offset, proof, {available - held});
            if (const auto* error = std::get_if<analysis::CatchFlowFailure>(&checked)) report->failure = *error;
            else {
              report->verified = true;
              if (failure->observation && failure->observation->prefix == analysis::CatchInputPrefix::kUnprovedPaths) {
                auto supplemented = analysis::ProveAwaitCatchInputsWithFlow(body, regions, profile,
                    frame.registers, sites[handler].offset, proof, {available - held});
                // Failed supplementary proofs cannot erase the original witness.
                // Only successful proof composition authorizes normalization.
                if (std::holds_alternative<analysis::AwaitCatchProof>(supplemented))
                  catch_flow_proved = true;
              }
              report->queries = std::move(proof.queries);
            }
          }
        }
        result.async.catch_flow = std::move(report);
      }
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
    if (regions.size() > bytes / sizeof(analysis::AwaitSite))
      return FunctionEmitError::kResourceLimit;
    std::vector<analysis::AwaitSite> await_sites;
    await_sites.reserve(regions.size());
    if (await_sites.capacity() > bytes / sizeof(analysis::AwaitSite))
      return FunctionEmitError::kResourceLimit;
    bytes -= await_sites.capacity() * sizeof(analysis::AwaitSite);
    if (retained > bytes / site_bytes) return FunctionEmitError::kResourceLimit;
    abc::MethodBody source;
    source.instructions.reserve(retained);
    if (source.instructions.capacity() >
        bytes / sizeof(abc::BodyInstruction))
      return FunctionEmitError::kResourceLimit;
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
      const auto remaining = bytes - source.instructions.capacity() *
                                     sizeof(abc::BodyInstruction);
      if (retained > remaining / sizeof(abc::CodeOffset))
        return FunctionEmitError::kResourceLimit;
      origins.reserve(retained);
      if (origins.capacity() > remaining / sizeof(abc::CodeOffset))
        return FunctionEmitError::kResourceLimit;
      for (const auto& site : source.instructions) origins.push_back(site.offset);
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
      next_pc += site.decoded.size;
    }
    AsyncCompletionEvidence rebasing;
    if (!RebaseBranches(body, origins, source, rebasing, alias_copy)) {
      auto failure = fail(Check::kBranchRebase); failure.async = rebasing; return failure;
    }
    const auto retained_bytes = source.instructions.capacity() *
        sizeof(abc::BodyInstruction) + origins.capacity() * sizeof(abc::CodeOffset);
    if (retained_bytes > bytes) return FunctionEmitError::kResourceLimit;
    if (const auto error = RebaseAsyncHandlers(body, origins, source,
                                                 bytes - retained_bytes, &rebasing, removed_copies)) {
      AsyncCompletionFailure failure{*error};
      if (*error == FunctionEmitError::kKind) failure.async = rebasing;
      return failure;
    }
    if (source_pcs) *source_pcs = std::move(origins);
    if (awaits) *awaits = std::move(await_sites);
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
struct Normalized {
  abc::MethodBody body;
  std::vector<abc::CodeOffset> original;  // Per normalized instruction.
};
// Rebuilds a body with renumbered offsets: drops removed instructions,
// applies edit to each kept one and materializes each proved resume dispatch.
// Both layouts jump to the original normal destination after a local
// rethrow, which is copied only for an out-of-line rejection. A
// branch to a removed instruction continues at the next kept one; try and
// handler ranges are rebased the same way. The inserted jump reports the
// insertion site's original offset. A copied load/throw keeps its own origin.
template <class Edit>
std::optional<Normalized> Rebuild(const abc::MethodBody& body, std::span<const std::uint8_t> removed,
                                  std::span<const analysis::AwaitBranchEdit> joins, const Edit& edit) {
  const auto& sites = body.instructions;
  if (sites.empty()) return std::nullopt;
  const auto gone = [&](std::size_t i) { return !removed.empty() && removed[i]; };
  std::vector<const analysis::AwaitBranchEdit*> inserted(sites.size());
  std::size_t added = joins.size();
  for (std::size_t j = 0; j < joins.size(); ++j) {
    const auto& join = joins[j];
    if (join.branch >= sites.size() || join.insert_after >= sites.size() ||
        join.reject >= sites.size() || gone(join.branch) || gone(join.insert_after) ||
        inserted[join.insert_after] ||
        (j && joins[j - 1].branch >= join.branch))
      return std::nullopt;
    if (join.rejection_load) {
      if (*join.rejection_load >= sites.size()) return std::nullopt;
      added += 2;
    }
    inserted[join.insert_after] = &join;
  }
  std::vector<abc::CodeOffset> next(sites.size() + 1);
  std::vector<abc::CodeOffset> join_jump(sites.size());  // branch -> inserted jump
  std::uint32_t pc = 0;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    next[i] = abc::CodeOffset{pc};
    if (!gone(i)) pc += sites[i].decoded.size;
    if (const auto* join = inserted[i]) {
      if (join->rejection_load)
        pc += sites[*join->rejection_load].decoded.size + sites[join->reject].decoded.size;
      join_jump[join->branch] = abc::CodeOffset{pc};
      pc += sites[join->branch].decoded.size;
    }
  }
  next[sites.size()] = abc::CodeOffset{pc};
  for (auto i = sites.size(); i-- > 0;)
    if (gone(i)) next[i] = next[i + 1];
  const std::uint64_t code_end = std::uint64_t(sites.back().offset.value) + sites.back().decoded.size;
  const auto map = [&](std::uint64_t offset) -> std::optional<abc::CodeOffset> {
    if (offset == code_end) return next[sites.size()];
    const auto found = std::lower_bound(sites.begin(), sites.end(), offset,
        [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
    if (found == sites.end() || found->offset.value != offset) return std::nullopt;
    return next[found - sites.begin()];
  };
  Normalized out;
  out.body.instructions.reserve(sites.size() + added);
  out.original.reserve(sites.size() + added);
  auto join = joins.begin();
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (gone(i)) continue;
    auto site = sites[i];
    site.offset = next[i];
    if (!edit(site)) return std::nullopt;
    if (site.branch_target) {
      const bool relocated = join != joins.end() && join->branch == i;
      const auto target = relocated ? std::optional{join_jump[i]} : map(site.branch_target->value);
      if (!target || !Retarget(site, *target)) return std::nullopt;
      if (relocated) ++join;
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
    auto jump = sites[insertion->branch];
    switch (jump.decoded.opcode) {
      case abc::Opcode::kJEQZ_IMM8: jump.decoded.opcode = abc::Opcode::kJMP_IMM8; break;
      case abc::Opcode::kJEQZ_IMM16: jump.decoded.opcode = abc::Opcode::kJMP_IMM16; break;
      case abc::Opcode::kJEQZ_IMM32: jump.decoded.opcode = abc::Opcode::kJMP_IMM32; break;
      default: return std::nullopt;
    }
    jump.decoded.accumulator_read = false;
    jump.decoded.accumulator_write = false;
    jump.decoded.conditional = false;
    jump.decoded.jump = true;
    jump.offset = join_jump[insertion->branch];
    const auto target = map(sites[insertion->branch].branch_target->value);
    if (!target || !Retarget(jump, *target)) return std::nullopt;
    out.body.instructions.push_back(jump);
    out.original.push_back(sites[i].offset);
  }
  if (join != joins.end()) return std::nullopt;
  out.body.tries = body.tries;
  for (auto& region : out.body.tries) {
    const auto begin = map(region.offset.value);
    const auto end = map(std::uint64_t(region.offset.value) + region.length);
    if (!begin || !end) return std::nullopt;
    region.offset = *begin; region.length = end->value - begin->value;
  }
  out.body.handlers = body.handlers;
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
// Cannot raise: control without a throw, NOP, and scalar moves/constants.
bool CannotThrow(const abc::BodyInstruction& site, std::uint32_t registers) {
  if (site.decoded.opcode == abc::Opcode::kNOP) return true;
  const auto control = abc::GetControlTransfer(site.decoded.opcode);
  if (control && (*control == abc::ControlTransfer::kJump ||
                  *control == abc::ControlTransfer::kBranch))
    return true;
  const auto lifted = analysis::LiftScalarInstruction(site.decoded, registers);
  const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted);
  return assignment && assignment->completion == analysis::CompletionEffect::kNormal &&
         std::holds_alternative<analysis::ScalarValue>(assignment->expression);
}
// es2abc wraps iterator acquisition in a catch-all region of length zero:
// `jmp past; handler...; past:`. It protects nothing, so the handler is
// unreachable and may read registers no path has written. Drop all three.
std::optional<Normalized> DropEmptyTries(const abc::MethodBody& body) {
  const auto& sites = body.instructions;
  const auto index_of = [&](std::uint64_t pc) -> std::optional<std::size_t> {
    const auto found = std::lower_bound(sites.begin(), sites.end(), pc,
        [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
    if (found == sites.end() || found->offset.value != pc) return std::nullopt;
    return static_cast<std::size_t>(found - sites.begin());
  };
  std::vector<std::uint8_t> removed(sites.size()), dropped_try(body.tries.size()), dropped_handler(body.handlers.size());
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
    bool entered = false;
    for (std::size_t i = 0; i < sites.size() && !entered; ++i)
      if (sites[i].branch_target && (i < *begin || i >= *past)) {
        const auto target = sites[i].branch_target->value;
        entered = target > sites[*begin].offset.value && target < sites[*past].offset.value;
      }
    for (std::size_t other = 0; other < body.tries.size() && !entered; ++other) {
      if (other == r) continue;
      const auto& t = body.tries[other];
      for (std::uint32_t h = 0; h < t.handler_count && !entered; ++h) {
        const auto pc = body.handlers[t.first_handler + h].offset.value;
        entered = pc > sites[*begin].offset.value && pc < sites[*past].offset.value;
      }
    }
    if (entered) continue;
    for (auto i = *begin; i < *past; ++i) removed[i] = 1;
    dropped_try[r] = 1; dropped_handler[region.first_handler] = 1; any = true;
  }
  if (!any) return std::nullopt;
  abc::MethodBody trimmed = body;
  trimmed.handlers.clear();
  std::vector<std::uint32_t> remap(body.handlers.size());
  for (std::size_t h = 0; h < body.handlers.size(); ++h) {
    remap[h] = static_cast<std::uint32_t>(trimmed.handlers.size());
    if (!dropped_handler[h]) trimmed.handlers.push_back(body.handlers[h]);
  }
  trimmed.tries.clear();
  for (std::size_t r = 0; r < body.tries.size(); ++r) {
    if (dropped_try[r]) continue;
    auto region = body.tries[r];
    if (region.handler_count) region.first_handler = remap[region.first_handler];
    trimmed.tries.push_back(region);
  }
  return Rebuild(trimmed, removed, {}, [](abc::BodyInstruction&) { return true; });
}
// Only sites that can disrupt the existing protocol reader are candidates.
// Their erasure depends solely on the all-path register equality proof, not
// on adjacency to the await, spill slots, or the enclosing source construct.
std::optional<Normalized> RemoveAwaitSpills(const abc::MethodBody& body, abc::ProfileId profile,
                                           std::uint32_t registers, std::size_t bytes) {
  const auto& sites = body.instructions;
  if (sites.size() > bytes) return std::nullopt;
  std::vector<std::uint8_t> selected(sites.size());
  if (selected.capacity() > bytes) return std::nullopt;
  bool any = false;
  std::size_t remaining = 0;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    MethodTiming::Poll();
    const auto lifted = analysis::LiftCoroutineInstruction(sites[i].decoded, registers);
    const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&lifted);
    if (transfer && transfer->kind == analysis::CoroutineTransferKind::kAwait) {
      remaining = analysis::kAwaitProtocolInstructions - 1;
    } else if (remaining && RegisterMove(sites[i], registers)) {
      selected[i] = 1; any = true;
    } else if (remaining) --remaining;
  }
  if (!any) return std::nullopt;
  const auto removed = ProveRedundantRegisterCopies(body, profile, registers, selected,
                                                     bytes - selected.capacity());
  if (std::ranges::none_of(removed, [](auto copy) { return copy != 0; })) return std::nullopt;
  return Rebuild(body, removed, {}, [](abc::BodyInstruction&) { return true; });
}
// Spills between a resolve and its return are dead: nothing after them can
// throw or read a register, so no handler or later code observes them.
std::optional<Normalized> RemoveResolveSpills(const abc::MethodBody& body, std::uint32_t registers) {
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
  return Rebuild(body, removed, {}, [](abc::BodyInstruction&) { return true; });
}
std::optional<Normalized> NormalizePromiseRegisters(const abc::MethodBody& body,
                                                    const abc::FrameLayout& frame) {
  using abc::Opcode;
  const auto& sites = body.instructions;
  const auto registers = frame.registers;
  const auto enter_at = std::find_if(sites.begin(), sites.end(), [](const auto& site) {
    return site.decoded.opcode == Opcode::kASYNCFUNCTIONENTER; });
  abc::RegisterId promise;
  if (enter_at == sites.end() || enter_at + 1 == sites.end() ||
      !IsRegister(*(enter_at + 1), Opcode::kSTA_V8, &promise))
    return std::nullopt;
  const auto store = static_cast<std::size_t>(enter_at - sites.begin()) + 1;
  // Candidates: the promise and, transitively, destinations of moves from one.
  std::vector<abc::RegisterId> candidates{promise};
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto& site : sites) {
      const auto move = RegisterMove(site, registers);
      if (!move || std::find(candidates.begin(), candidates.end(), move->second) == candidates.end() ||
          std::find(candidates.begin(), candidates.end(), move->first) != candidates.end())
        continue;
      if (candidates.size() == 63) return std::nullopt;
      candidates.push_back(move->first); grew = true;
    }
  }
  if (candidates.size() == 1) return std::nullopt;
  const auto bit = [&](abc::RegisterId r) -> std::uint64_t {
    const auto at = std::find(candidates.begin(), candidates.end(), r);
    return at == candidates.end() ? 0 : std::uint64_t{1} << (at - candidates.begin());
  };
  const auto index_of = [&](std::uint64_t offset) -> std::optional<std::size_t> {
    const auto found = std::lower_bound(sites.begin(), sites.end(), offset,
        [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
    if (found == sites.end() || found->offset.value != offset) return std::nullopt;
    return static_cast<std::size_t>(found - sites.begin());
  };
  const std::uint64_t code_end = std::uint64_t(sites.back().offset.value) + sites.back().decoded.size;
  struct Range { std::size_t begin, end; std::vector<std::size_t> handlers; };
  std::vector<Range> ranges;
  for (const auto& region : body.tries) {
    const auto end_offset = std::uint64_t(region.offset.value) + region.length;
    const auto begin = index_of(region.offset.value);
    const auto end = end_offset == code_end ? std::optional{sites.size()} : index_of(end_offset);
    if (!begin || !end || std::uint64_t(region.first_handler) + region.handler_count > body.handlers.size())
      return std::nullopt;
    Range range{*begin, *end, {}};
    for (std::uint32_t h = 0; h < region.handler_count; ++h) {
      const auto handler = index_of(body.handlers[region.first_handler + h].offset.value);
      if (!handler) return std::nullopt;
      range.handlers.push_back(*handler);
    }
    ranges.push_back(std::move(range));
  }
  if (ranges.size() > 1024 || ranges.size() * sites.size() > (std::size_t{1} << 26)) return std::nullopt;
  // Must-hold state before each instruction; all-ones until reached.
  constexpr std::uint64_t kTop = ~std::uint64_t{0};
  std::vector<std::uint64_t> in(sites.size(), kTop);
  std::vector<std::uint8_t> queued(sites.size());
  std::vector<std::size_t> work;
  const auto meet = [&](std::size_t i, std::uint64_t state) {
    const auto merged = in[i] & state;
    if (merged == in[i]) return;  // Reached states never carry unused bits.
    in[i] = merged;
    if (!queued[i]) { queued[i] = 1; work.push_back(i); }
  };
  meet(0, 0);
  std::uint64_t visits = 0;
  while (!work.empty()) {
    const auto i = work.back(); work.pop_back(); queued[i] = 0;
    if (++visits > 66 * std::uint64_t(sites.size())) return std::nullopt;
    const auto& site = sites[i];
    const auto effect = analysis::LiftRegisterEffect(site.decoded, registers);
    const auto* known = std::get_if<analysis::RegisterEffect>(&effect);
    const auto control = abc::GetControlTransfer(site.decoded.opcode);
    if (!known || !control) return std::nullopt;
    auto state = in[i];
    if (i == store) {
      state |= bit(promise);
    } else if (const auto move = RegisterMove(site, registers)) {
      state = (state & ~bit(move->first)) | ((state & bit(move->second)) ? bit(move->first) : 0);
    } else if (known->write) {
      if (const auto* written = std::get_if<abc::RegisterId>(&*known->write)) state &= ~bit(*written);
    }
    if (!CannotThrow(site, registers))
      for (const auto& range : ranges)
        if (i >= range.begin && i < range.end)
          for (const auto handler : range.handlers) meet(handler, in[i]);
    if (*control == abc::ControlTransfer::kFallthrough || *control == abc::ControlTransfer::kBranch ||
        *control == abc::ControlTransfer::kSuspend) {
      if (i + 1 >= sites.size()) return std::nullopt;
      meet(i + 1, state);
    }
    if (*control == abc::ControlTransfer::kJump || *control == abc::ControlTransfer::kBranch) {
      const auto target = site.branch_target ? index_of(site.branch_target->value) : std::nullopt;
      if (!target) return std::nullopt;
      meet(*target, state);
    }
  }
  // Qualification is per register: the facts above describe values, so they
  // hold for any subset. A candidate read anywhere it may not hold the promise
  // (a reused temporary), or inside a register range, stays an ordinary
  // register. The promise register itself must qualify.
  std::uint64_t unqualified = 0;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (in[i] == kTop) continue;  // Unreachable: rewritten alike, never executed.
    const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, registers);
    const auto& known = std::get<analysis::RegisterEffect>(effect);
    for (std::uint8_t r = 0; r < known.read_count; ++r)
      if (const auto* read = std::get_if<abc::RegisterId>(&known.reads[r]); read && !(in[i] & bit(*read)))
        unqualified |= bit(*read);
    if (known.range)
      for (std::uint32_t r = 0; r < known.range->count; ++r)
        unqualified |= bit(abc::RegisterId{known.range->first.value + r});
  }
  const auto qualified = [&](abc::RegisterId r) { return (bit(r) & ~unqualified) != 0; };
  if (unqualified) {
    // The compiler also reuses these registers as ordinary temporaries.
    // Settle on a copy that only ever holds the promise, and redirect exactly
    // the reads that see the promise; other uses of the register stay as they
    // are. A read that holds it on only some paths cannot be told apart.
    std::vector<std::uint64_t> may(sites.size(), 0);
    std::vector<std::size_t> pending{std::size_t{0}};
    std::fill(queued.begin(), queued.end(), 0);
    std::uint64_t steps = 0;
    const auto join = [&](std::size_t i, std::uint64_t state) {
      if ((may[i] | state) == may[i] && queued[i] != 2) return;
      may[i] |= state; queued[i] = 2;
      pending.push_back(i);
    };
    queued[0] = 2;
    while (!pending.empty()) {
      const auto i = pending.back(); pending.pop_back();
      if (++steps > 66 * std::uint64_t(sites.size())) return std::nullopt;
      const auto& site = sites[i];
      const auto effect = analysis::LiftRegisterEffect(site.decoded, registers);
      const auto* known = std::get_if<analysis::RegisterEffect>(&effect);
      const auto control = abc::GetControlTransfer(site.decoded.opcode);
      if (!known || !control) return std::nullopt;
      auto state = may[i];
      if (i == store) state |= bit(promise);
      else if (const auto move = RegisterMove(site, registers)) state = (state & ~bit(move->first)) | ((state & bit(move->second)) ? bit(move->first) : 0);
      else if (known->write) { if (const auto* written = std::get_if<abc::RegisterId>(&*known->write)) state &= ~bit(*written); }
      if (!CannotThrow(site, registers))
        for (const auto& range : ranges)
          if (i >= range.begin && i < range.end)
            for (const auto handler : range.handlers) if ((may[handler] | may[i]) != may[handler]) join(handler, may[i]);
      if (*control == abc::ControlTransfer::kFallthrough || *control == abc::ControlTransfer::kBranch || *control == abc::ControlTransfer::kSuspend) {
        if (i + 1 >= sites.size()) return std::nullopt;
        if ((may[i + 1] | state) != may[i + 1]) join(i + 1, state);
      }
      if (*control == abc::ControlTransfer::kJump || *control == abc::ControlTransfer::kBranch) {
        const auto target = site.branch_target ? index_of(site.branch_target->value) : std::nullopt;
        if (!target) return std::nullopt;
        if ((may[*target] | state) != may[*target]) join(*target, state);
      }
    }
    std::optional<abc::RegisterId> pivot;
    for (const auto candidate : candidates) {
      if (!qualified(candidate) || pivot) continue;
      bool only_promise = true;
      for (std::size_t i = 0; i < sites.size() && only_promise; ++i) {
        if (in[i] == kTop) continue;
        const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, registers);
        const auto& known = std::get<analysis::RegisterEffect>(effect);
        const auto* written = known.write ? std::get_if<abc::RegisterId>(&*known.write) : nullptr;
        if (!written || *written != candidate || i == store) continue;
        const auto move = RegisterMove(sites[i], registers);
        only_promise = move && (in[i] & bit(move->second));
      }
      if (only_promise) pivot = candidate;
    }
    if (!pivot) return std::nullopt;
    std::vector<std::uint8_t> gone(sites.size());
    bool removed_any = false;
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (in[i] == kTop) continue;
      const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, registers);
      const auto& known = std::get<analysis::RegisterEffect>(effect);
      for (std::uint8_t r = 0; r < known.read_count; ++r)
        if (const auto* read = std::get_if<abc::RegisterId>(&known.reads[r]); read && (may[i] & bit(*read)) && !(in[i] & bit(*read)))
          return std::nullopt;
      // A call window has no per-register rewrite: it must not contain the promise.
      if (known.range)
        for (std::uint32_t r = 0; r < known.range->count; ++r)
          if (may[i] & bit(abc::RegisterId{known.range->first.value + r})) return std::nullopt;
      const auto move = RegisterMove(sites[i], registers);
      if (i != store && move && (in[i] & bit(move->second))) { gone[i] = 1; removed_any = true; }
    }
    if (!removed_any) return std::nullopt;
    std::size_t cursor = 0;
    return Rebuild(body, gone, {}, [&](abc::BodyInstruction& site) {
      while (cursor < sites.size() && gone[cursor]) ++cursor;
      const auto index = cursor++;
      for (std::uint8_t k = 0; k < site.decoded.operand_count; ++k) {
        auto& operand = site.decoded.operands[k];
        if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits > std::numeric_limits<std::uint32_t>::max()) continue;
        const abc::RegisterId reg{static_cast<std::uint32_t>(operand.raw_bits)};
        const bool holder_read = in[index] != kTop && (in[index] & bit(reg));
        const bool entry = index == store && reg == promise;
        if ((operand.access == abc::OperandAccess::kWrite && !entry) || (operand.access != abc::OperandAccess::kWrite && !holder_read)) continue;
        if (operand.access != abc::OperandAccess::kWrite && operand.access != abc::OperandAccess::kRead) return false;
        if (operand.width_bits < 64 && pivot->value >> operand.width_bits) return false;
        operand.raw_bits = pivot->value;
      }
      return true;
    });
  }
  // A move into a qualified register from one holding the promise is removed;
  // the promise is otherwise written only by its entry store.
  std::vector<std::uint8_t> removed(sites.size());
  bool any = false;
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (in[i] == kTop || i == store) continue;
    const auto move = RegisterMove(sites[i], registers);
    if (move && qualified(move->first) && (in[i] & bit(move->second))) { removed[i] = 1; any = true; continue; }
    const auto effect = analysis::LiftRegisterEffect(sites[i].decoded, registers);
    const auto& known = std::get<analysis::RegisterEffect>(effect);
    if (known.write)
      if (const auto* written = std::get_if<abc::RegisterId>(&*known.write); written && *written == promise)
        return std::nullopt;
  }
  if (!any) return std::nullopt;
  // Reads of a qualified register are renamed to the promise; its writes are
  // dead protocol stores and stay.
  return Rebuild(body, removed, {}, [&](abc::BodyInstruction& site) {
    for (std::uint8_t k = 0; k < site.decoded.operand_count; ++k) {
      auto& operand = site.decoded.operands[k];
      if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits > std::numeric_limits<std::uint32_t>::max() ||
          !qualified(abc::RegisterId{static_cast<std::uint32_t>(operand.raw_bits)}))
        continue;
      if (operand.access == abc::OperandAccess::kWrite) continue;
      if (operand.access != abc::OperandAccess::kRead ||
          (operand.width_bits < 64 && promise.value >> operand.width_bits))
        return false;
      operand.raw_bits = promise.value;
    }
    return true;
  });
}
}  // namespace
AsyncCompletion ProveAsyncCompletion(const abc::MethodBody& body,
                                     const abc::FrameLayout& frame,
                                     std::size_t bytes,
                                     std::vector<abc::CodeOffset>* source_pcs,
                                     std::vector<analysis::AwaitSite>* awaits,
                                     abc::ProfileId profile,
                                     ResourceFailureScope resources) {
  // The normalizations below apply only to bodies that move the promise
  // between registers or await; every other body takes the layout proof
  // directly, with its exact original budget.
  const auto& sites = body.instructions;
  const auto enter_at = std::find_if(sites.begin(), sites.end(), [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kASYNCFUNCTIONENTER; });
  abc::RegisterId promise;
  const bool moves = enter_at != sites.end() && enter_at + 1 != sites.end() &&
      IsRegister(*(enter_at + 1), abc::Opcode::kSTA_V8, &promise) &&
      std::any_of(enter_at + 2, sites.end(), [&](const auto& site) {
        const auto move = RegisterMove(site, frame.registers);
        return move && move->second == promise; });
  const bool waits = std::any_of(sites.begin(), sites.end(), [&](const auto& site) {
    const auto lifted = analysis::LiftCoroutineInstruction(site.decoded, frame.registers);
    const auto* transfer = std::get_if<analysis::CoroutineTransfer>(&lifted);
    return transfer && transfer->kind == analysis::CoroutineTransferKind::kAwait; });
  const bool empty_try = std::any_of(body.tries.begin(), body.tries.end(), [](const auto& region) { return region.length == 0; });
  if (!moves && !waits && !empty_try)
    return ProveCompletionLayout(body, frame, bytes, source_pcs, awaits, profile, resources);
  // Normalization scratch: per-instruction state, work list, maps and the
  // normalized copy; per-range handler lists.
  const auto scratch = body.instructions.size() *
      (sizeof(abc::BodyInstruction) + 2 * sizeof(abc::CodeOffset) + 2 * sizeof(std::uint8_t) +
       sizeof(std::uint64_t) + sizeof(std::size_t)) +
      body.tries.size() * (sizeof(abc::TryRegion) + 4 * sizeof(std::size_t)) +
      body.handlers.size() * (sizeof(abc::CatchHandler) + sizeof(std::size_t));
  if (scratch > bytes) return FunctionEmitError::kResourceLimit;
  // Two normalizations, each optional: promise registers, then far await
  // joins (whose protocol is only recognizable once copies are gone).
  std::optional<Normalized> compacted;
  try {
    compacted = DropEmptyTries(body);
    if (moves)
      if (auto tails = RemoveResolveSpills(compacted ? compacted->body : body, frame.registers)) {
        if (compacted)
          for (auto& pc : tails->original) {
            const auto& code = compacted->body.instructions;
            const auto found = std::lower_bound(code.begin(), code.end(), pc,
                [](const auto& site, abc::CodeOffset value) { return site.offset < value; });
            pc = compacted->original[found - code.begin()];
          }
        compacted = std::move(tails);
      }
    if (moves)
      if (auto promise = NormalizePromiseRegisters(compacted ? compacted->body : body, frame)) {
        if (compacted)
          for (auto& pc : promise->original) {
            const auto& code = compacted->body.instructions;
            const auto found = std::lower_bound(code.begin(), code.end(), pc,
                [](const auto& site, abc::CodeOffset value) { return site.offset < value; });
            pc = compacted->original[found - code.begin()];
          }
        compacted = std::move(promise);
      }
    if (waits)
      if (auto spills = RemoveAwaitSpills(compacted ? compacted->body : body, profile,
                                          frame.registers, bytes - scratch)) {
        if (compacted)
          for (auto& pc : spills->original) {
            const auto& code = compacted->body.instructions;
            const auto found = std::lower_bound(code.begin(), code.end(), pc,
                [](const auto& site, abc::CodeOffset value) { return site.offset < value; });
            pc = compacted->original[found - code.begin()];
          }
        compacted = std::move(spills);
      }
    const auto& base = compacted ? compacted->body : body;
    const auto layout = waits ? analysis::FindAwaitBranchLayout(base, profile, frame.registers, bytes - scratch)
                              : analysis::AwaitBranchLayout{};
    if (!layout.edits.empty())
      if (auto far = Rebuild(base, layout.removed, layout.edits, [](abc::BodyInstruction&) { return true; })) {
        if (compacted)
          for (auto& pc : far->original) {
            const auto& code = compacted->body.instructions;
            const auto found = std::lower_bound(code.begin(), code.end(), pc,
                [](const auto& site, abc::CodeOffset value) { return site.offset < value; });
            pc = compacted->original[found - code.begin()];
          }
        compacted = std::move(far);
      }
  } catch (const std::bad_alloc&) { return FunctionEmitError::kResourceLimit;
  } catch (const std::length_error&) { return FunctionEmitError::kResourceLimit; }
  if (!compacted)
    return ProveCompletionLayout(body, frame, bytes, source_pcs, awaits, profile, resources);
  const auto& code = compacted->body.instructions;
  const auto original = [&](abc::CodeOffset pc) {
    const auto found = std::lower_bound(code.begin(), code.end(), pc,
        [](const auto& site, abc::CodeOffset value) { return site.offset < value; });
    if (found == code.end() || found->offset != pc) return pc;  // Never produced by the proof.
    return compacted->original[found - code.begin()];
  };
  std::vector<abc::CodeOffset> pcs;
  auto result = ProveCompletionLayout(compacted->body, frame, bytes - scratch, &pcs, awaits, profile, resources);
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
