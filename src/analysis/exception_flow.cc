// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/exception_flow.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/analysis/coroutine.h"
#include "capture_flow.h"
#include "semantic_lifter.h"

namespace abcd::analysis {
namespace {
constexpr std::size_t kInstructionPhases = 2;
struct WorkLimit {};
ExceptionNodeId Before(std::size_t instruction) {
  return {static_cast<std::uint32_t>(instruction * kInstructionPhases)};
}
ExceptionNodeId Commit(std::size_t instruction) {
  return {static_cast<std::uint32_t>(instruction * kInstructionPhases + 1)};
}
SemanticFailure Resource() { return {SemanticError::kResourceLimit, {}}; }
enum class FlowUse { kSource, kCapture };

struct CoroutineObservation {
  std::uint8_t register_reads;
  bool reads_accumulator;
  bool defines_accumulator;
  SemanticEffects effects;
};

// These VM operations have no source equivalent. Register effects come from
// the pinned ISA and the interpreter handlers, including the distinction
// between the accumulator returned to the caller and the saved frame.
std::optional<CoroutineObservation> InternalCoroutine(abc::Opcode opcode) {
  using abc::Opcode;
  using enum LanguageEffect;
  constexpr auto settlement = kHeapWrite | kUserCode | kAllocation;
  switch (opcode) {
    case Opcode::kCREATEGENERATOROBJ_V8:
    case Opcode::kCREATEASYNCGENERATOROBJ_V8:
      return CoroutineObservation{1, false, true,
          {{}, kAllocation, kNone, ExceptionalCompletion::kMayThrow}};
    case Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8:
      // SaveFrameToContext precedes the settlement and its result. The
      // continuation accumulator is deliberately opaque: the C interpreter
      // saves the frame accumulator, not its current local accumulator.
      return CoroutineObservation{3, false, true,
          {{}, settlement | kSuspension, settlement, ExceptionalCompletion::kMayThrow}};
    case Opcode::kASYNCGENERATORREJECT_V8:
      return CoroutineObservation{1, true, true,
          {{}, settlement, settlement, ExceptionalCompletion::kMayThrow}};
    case Opcode::kDEPRECATED_ASYNCGENERATORREJECT_PREF_V8_V8:
      return CoroutineObservation{2, false, true,
          {{}, settlement, settlement, ExceptionalCompletion::kMayThrow}};
    case Opcode::kSETGENERATORSTATE_IMM8:
      // The handler preserves acc. RuntimeSetGeneratorState mutates the
      // object and does not call out or execute an exception dispatch.
      return CoroutineObservation{0, true, false, {{}, kHeapWrite}};
    default:
      return {};
  }
}
}  // namespace

std::optional<SemanticInstruction> ObserveCoroutine(
    const abc::BodyInstruction& site, std::uint64_t frame_size) {
  if (auto observed = InternalCoroutine(site.decoded.opcode)) {
    const auto accesses = abc::GetRegisterAccesses(site.decoded, frame_size);
    const auto* known = std::get_if<abc::RegisterAccesses>(&accesses);
    if (!known || known->count != observed->register_reads ||
        known->accumulator_read != observed->reads_accumulator ||
        known->accumulator_write != observed->defines_accumulator) return {};
    auto& registers = observed->effects.normal_registers;
    for (std::size_t i = 0; i < known->count; ++i) {
      const auto& window = known->windows[i];
      if (window.count != 1 || window.access != abc::OperandAccess::kRead) return {};
      registers.reads[registers.read_count++] = window.first;
    }
    // Keep a possible saved-accumulator dependency live even when the
    // continuation's accumulator has no portable SSA identity.
    if (known->accumulator_read ||
        site.decoded.opcode == abc::Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8)
      registers.reads[registers.read_count++] = Accumulator{};
    if (known->accumulator_write) registers.write = Accumulator{};
    return SemanticInstruction{site.offset, NoOperation{}, observed->effects};
  }
  const auto coroutine = LiftCoroutineInstruction(site.decoded, frame_size);
  if (std::holds_alternative<CoroutineError>(coroutine)) return {};
  const auto lifted = LiftRegisterEffect(site.decoded, frame_size);
  const auto* registers = std::get_if<RegisterEffect>(&lifted);
  if (!registers) return {};
  SemanticEffects effects{*registers};
  if (const auto* transfer = std::get_if<CoroutineTransfer>(&coroutine)) {
    effects.exceptional = ExceptionalCompletion::kMayThrow;
    if (transfer->kind == CoroutineTransferKind::kSuspend) {
      // The result delivered to the caller is not a write in the saved
      // frame. Pinned GeneratorReEnterInterpreter restores its saved registers,
      // accumulator and lexical environment on the resume edge.
      effects.normal_registers.write.reset();
    }
  }
  return SemanticInstruction{site.offset, NoOperation{}, effects};
}

namespace {
ExceptionFlowResult Build(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint64_t frame_size, ExceptionFlowBudget budget,
    std::span<const AwaitSite> awaits, const abc::FrameLayout* frame,
    std::span<const YieldSite> yields, std::span<const PatternSite> patterns,
    FlowUse use, PrivateNameUse private_names, ExceptionDispatch* retained_dispatch,
    std::span<const PrivateFieldSite> private_fields = {},
    std::span<const PrivateInstallationSite> private_installations = {},
    NormalFlow* retained_normal = nullptr,
    LexicalAllocationFailures lexical_allocations = LexicalAllocationFailures::kObservable) {
  if (frame && frame->registers != frame_size)
    return SemanticFailure{SemanticError::kMalformedInstruction, {}};
  auto normal = BuildNormalFlow(body, {budget.bytes});
  if (const auto* failure = std::get_if<FlowFailure>(&normal)) return *failure;
  const auto& graph = std::get<NormalFlow>(normal);
  const auto normal_bytes = graph.blocks.capacity() * sizeof(FlowBlock);
  if (normal_bytes > budget.bytes) return Resource();
  auto available = budget.bytes - normal_bytes;
  auto selected = BuildExceptionDispatch(body, profile, {available});
  if (const auto* failure = std::get_if<DispatchFailure>(&selected)) return *failure;
  auto& dispatch = std::get<ExceptionDispatch>(selected);
  const auto dispatch_bytes = dispatch.spans.capacity() * sizeof(DispatchSpan);
  if (dispatch_bytes > available) return Resource();
  available -= dispatch_bytes;
  if (awaits.size() > available / sizeof(AwaitSite)) return Resource();
  available -= awaits.size() * sizeof(AwaitSite);
  if (yields.size() > available / sizeof(YieldSite)) return Resource();
  available -= yields.size() * sizeof(YieldSite);
  if (patterns.size() > available / sizeof(PatternSite)) return Resource();
  available -= patterns.size() * sizeof(PatternSite);
  const auto count = body.instructions.size();
  const auto catches = std::min(count, body.handlers.size());
  constexpr auto kNodeLimit = std::numeric_limits<std::uint32_t>::max();
  if (catches > kNodeLimit || count > (kNodeLimit - catches) / kInstructionPhases)
    return Resource();
  const auto node_limit = count * kInstructionPhases + catches;
  if (node_limit > available / sizeof(ExceptionNode)) return Resource();
  available -= node_limit * sizeof(ExceptionNode);
  constexpr auto kInstructionBytes = sizeof(SemanticInstruction) +
      sizeof(std::optional<ExceptionNodeId>);
  if (count > available / kInstructionBytes) return Resource();
  try {
    auto work = budget.graph_work;
    const auto charge = [&](std::uint64_t units = 1) {
      if (units > work) throw WorkLimit{};
      work -= units;
    };
    ExceptionFlow result;
    result.awaits.assign(awaits.begin(), awaits.end());
    if (result.awaits.capacity() > awaits.size()) return Resource();
    result.yields.assign(yields.begin(), yields.end());
    result.patterns.assign(patterns.begin(), patterns.end());
    if (result.yields.capacity() > yields.size() || result.patterns.capacity() > patterns.size()) return Resource();
    charge(awaits.size() + yields.size() + patterns.size());
    if (frame) result.frame = *frame;
    result.nodes.reserve(node_limit);
    result.instructions.reserve(count);
    std::vector<std::optional<ExceptionNodeId>> entries(count);
    if (result.nodes.capacity() > node_limit ||
        result.instructions.capacity() > count || entries.capacity() > count)
      return Resource();
    detail::SemanticLifter lifter{profile, frame_size, awaits, frame, yields, patterns, private_names,
        private_fields, private_installations};
    for (std::size_t i = 0; i < count; ++i) {
      charge();
      const auto& site = body.instructions[i];
      auto lifted = lifter.Lift(site);
      if (auto* instruction = std::get_if<SemanticInstruction>(&lifted);
          instruction && lexical_allocations == LexicalAllocationFailures::kExcluded &&
          HasLexicalAllocationResourceFailure(*instruction)) {
        ExcludeLexicalAllocationResourceFailure(instruction->effects);
        result.has_exception_refinements = true;
      }
      if (auto* failure = std::get_if<SemanticFailure>(&lifted)) {
        const bool generator = failure->kind == SemanticError::kUnnormalizedGeneratorEntry;
        if (generator) {
          failure->allocated_bytes = budget.bytes - available + entries.capacity() * sizeof(entries[0]) +
              result.instructions.capacity() * sizeof(SemanticInstruction);
          failure->work_units = budget.graph_work - work;
        }
        if (use != FlowUse::kCapture ||
            (!generator && failure->kind != SemanticError::kUnsupportedInstruction))
          return *failure;
        const auto observation = ObserveCoroutine(site, frame_size);
        if (!observation) return *failure;
        result.instructions.push_back(*observation);
      } else {
        result.instructions.push_back(std::get<SemanticInstruction>(std::move(lifted)));
      }
      const InstructionId instruction{static_cast<std::uint32_t>(i)};
      result.nodes.push_back({instruction, ExceptionPhase::kBefore});
      result.nodes.push_back({instruction, ExceptionPhase::kCommit});
    }
    if (const auto unused = lifter.UnusedPrivatePremise()) return *unused;
    if (!lifter.Complete())
      return SemanticFailure{SemanticError::kMalformedInstruction, {}};
    const auto find = [&](abc::CodeOffset pc) -> std::optional<std::size_t> {
      const auto it = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
          [&](const auto& site, auto target) {
            charge();
            return site.offset < target;
          });
      if (it == body.instructions.end() || it->offset != pc) return {};
      return static_cast<std::size_t>(it - body.instructions.begin());
    };
    const auto connect = [&](ExceptionNodeId from, ExceptionNodeId to,
                              ExceptionArcKind kind) {
      charge();
      auto& node = result.nodes[from.value];
      node.successors[node.successor_count++] = {to, kind};
    };
    for (std::size_t i = 0; i < count; ++i) {
      charge(1 + std::bit_width(dispatch.spans.size()));
      const auto& instruction = result.instructions[i];
      const auto before = Before(i);
      const auto commit = Commit(i);
      if (instruction.effects.exceptional != ExceptionalCompletion::kAlwaysThrow)
        connect(before, commit, ExceptionArcKind::kNormal);
      if (const auto edge = ResolveExceptionEdge(instruction, dispatch)) {
        result.nodes[before.value].exception = edge;
        if (edge->target) {
          const auto target = find(edge->target->handler_pc);
          if (!target) return FlowFailure{FlowError::kInvalidTarget, instruction.pc};
          if (!entries[*target]) {
            if (result.nodes.size() == node_limit) return Resource();
            const ExceptionNodeId entry{static_cast<std::uint32_t>(result.nodes.size())};
            entries[*target] = entry;
            result.nodes.push_back({InstructionId{static_cast<std::uint32_t>(*target)},
                                    ExceptionPhase::kCatch});
            connect(entry, Before(*target), ExceptionArcKind::kNormal);
          }
          connect(before, *entries[*target], ExceptionArcKind::kException);
        }
      }
    }
    for (const auto& block : graph.blocks) {
      charge();
      const auto end = std::size_t(block.first_instruction) + block.instruction_count;
      for (std::size_t i = block.first_instruction; i + 1 < end; ++i)
        connect(Commit(i), Before(i + 1), ExceptionArcKind::kFallthrough);
      for (std::size_t e = 0; e < block.successor_count; ++e) {
        const auto& edge = block.successors[e];
        if (edge.kind == FlowEdgeKind::kResume && use != FlowUse::kCapture)
          return SemanticFailure{SemanticError::kUnsupportedInstruction, block.end};
        connect(Commit(end - 1), Before(graph.blocks[edge.target.value].first_instruction),
            edge.kind == FlowEdgeKind::kTaken ? ExceptionArcKind::kTaken
                                               : ExceptionArcKind::kFallthrough);
      }
    }
    result.allocated_bytes = result.nodes.capacity() * sizeof(ExceptionNode) +
        result.instructions.capacity() * sizeof(SemanticInstruction) +
        result.awaits.capacity() * sizeof(AwaitSite) + result.yields.capacity() * sizeof(YieldSite) +
        result.patterns.capacity() * sizeof(PatternSite);
    result.work_units = budget.graph_work - work;
    if (retained_dispatch) *retained_dispatch = std::move(dispatch);
    if (retained_normal) *retained_normal = std::get<NormalFlow>(std::move(normal));
    return result;
  } catch (const WorkLimit&) {
    return SemanticFailure{SemanticError::kSsa, {}, SsaError::kWorkLimit};
  } catch (const std::bad_alloc&) { return Resource();
  } catch (const std::length_error&) { return Resource(); }
}
}  // namespace

ExceptionFlowResult BuildExceptionFlow(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint64_t frame_size, ExceptionFlowBudget budget,
    std::span<const AwaitSite> awaits, const abc::FrameLayout* frame,
    std::span<const YieldSite> yields, std::span<const PatternSite> patterns,
    PrivateNameUse private_names, ExceptionDispatch* retained_dispatch,
    std::span<const PrivateFieldSite> private_fields,
    std::span<const PrivateInstallationSite> private_installations,
    LexicalAllocationFailures lexical_allocations) {
  return Build(body, profile, frame_size, budget, awaits, frame, yields, patterns,
               FlowUse::kSource, private_names, retained_dispatch, private_fields, private_installations,
               nullptr, lexical_allocations);
}

ExceptionFlowResult BuildCaptureFlow(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint64_t frame_size, ExceptionFlowBudget budget,
    const abc::FrameLayout* frame, ExceptionDispatch* retained_dispatch, PrivateNameUse private_names) {
  return BuildCaptureFlow(body, profile, frame_size, budget, frame, retained_dispatch, private_names, nullptr);
}

ExceptionFlowResult BuildCaptureFlow(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint64_t frame_size, ExceptionFlowBudget budget,
    const abc::FrameLayout* frame, ExceptionDispatch* retained_dispatch, PrivateNameUse private_names,
    NormalFlow* retained_normal) {
  return Build(body, profile, frame_size, budget, {}, frame, {}, {},
               FlowUse::kCapture, private_names, retained_dispatch, {}, {}, retained_normal);
}
}  // namespace abcd::analysis
