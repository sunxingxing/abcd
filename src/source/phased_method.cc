// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/module_initialization.h"
#include "phased_method.h"
#include "closure_frame.h"
#include "../analysis/phased_method_import.h"
#include "prefix_capture.h"
#include "../analysis/guarded_reads.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_captures.h"
#include "object_buffer.h"
#include "record_array.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/exception_modules.h"
#include "caller_exit.h"
#include "function_object.h"
#include "for_of_emission.h"
#include "for_of_evaluation.h"
#include "module_aliases.h"
#include "module_reads.h"
#include "method_timing.h"
#include "phased_parameter_defaults.h"
#include "../analysis/frame_entry.h"
#include "../analysis/numeric_completion.h"

namespace abcd::source {
namespace {
const IteratorOccurrence* UnstableAdvance(const CompletionPortFailure& failure) {
  const auto* close = std::get_if<CloseCompletionFailure>(&failure.cause);
  if (!close || !close->derivation ||
      close->derivation->kind != CloseEntryError::kAdvanceIdentity ||
      !close->derivation->protocol || !close->derivation->read ||
      !close->derivation->advance || close->derivation->node != close->derivation->advance->before)
    return nullptr;
  return &*close->derivation->advance;
}
bool InternalInputGap(const PhasedInputFailure& failure) {
  return failure.cause.kind == analysis::ExceptionInputError::kInternalValue &&
      failure.cause.node && failure.cause.value;
}
bool RequiresHomeObject(const analysis::SemanticOperation& operation) {
  using namespace analysis;
  if (const auto* read = std::get_if<NamedRead>(&operation)) return read->lookup == PropertyLookup::kSuper;
  if (const auto* write = std::get_if<NamedWrite>(&operation)) return write->lookup == PropertyLookup::kSuper;
  if (const auto* write = std::get_if<ValueWrite>(&operation)) return write->lookup == PropertyLookup::kSuper;
  if (const auto* assignment = std::get_if<ScalarAssignment>(&operation))
    if (const auto* read = std::get_if<PropertyRead>(&assignment->expression)) return read->lookup == PropertyLookup::kSuper;
  return false;
}
struct NumericExceptionPort {
  analysis::ExceptionNodeId before;
  analysis::ExceptionNodeId catch_phase;
  std::uint8_t ordinal;
  analysis::ExceptionEdge original;
};
}  // namespace
// A provisional close binding cannot redirect a lexical store or choose
// a different environment for a new closure. Check all continuations from
// the certified arrivals, including subsequent exceptions and back edges.
// Reads still require source selection or a visible approximation.
bool ReadOnlyCloseContinuation(const analysis::ExceptionFlow& flow,
    std::span<const FrameCloseArrival> arrivals,
    std::span<const analysis::EnvironmentFrameObservation> observations) {
  using namespace analysis;
  if (arrivals.empty()) return false;
  std::vector<bool> reached(flow.nodes.size());
  std::vector<ExceptionNodeId> pending;
  const auto visit = [&](ExceptionNodeId target) {
    if (target.value >= reached.size()) return false;
    if (!reached[target.value]) {
      reached[target.value] = true;
      pending.push_back(target);
    }
    return true;
  };
  bool failure = false;
  for (const auto& arrival : arrivals) {
    if (arrival.source.value >= flow.nodes.size()) return false;
    const auto& node = flow.nodes[arrival.source.value];
    if (node.successor_count > node.successors.size() || arrival.successor >= node.successor_count) return false;
    const auto& edge = node.successors[arrival.successor];
    if (edge.kind != ExceptionArcKind::kException || !visit(edge.target)) return false;
    failure |= arrival.kind == FrameCloseArrivalKind::kCloseFailure;
  }
  if (!failure) return false;
  while (!pending.empty()) {
    const auto& node = flow.nodes[pending.back().value];
    pending.pop_back();
    if (node.successor_count > node.successors.size()) return false;
    for (const auto& edge : std::span(node.successors).first(node.successor_count))
      if (!visit(edge.target)) return false;
  }
  for (const auto& site : observations) {
    if (site.phase.value >= reached.size()) return false;
    if (!reached[site.phase.value]) continue;
    const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&site.operation);
    if (!cell || cell->kind != EnvironmentFrameAccessKind::kRead) return false;
  }
  return true;
}
bool IsOmittablePhasedControl(const PhasedControlFailure& failure) {
  const auto* region = std::get_if<ExceptionControlRegionFailure>(&failure.cause);
  if (failure.kind != PhasedMethodError::kControl || !region ||
      region->kind != ExceptionControlError::kMultipleExits || !region->exception_region) return false;
  if (failure.input_gap && InternalInputGap(*failure.input_gap)) return true;
  if (!failure.completion_ports_failure) return false;
  if (failure.rest_store_gap) {
    const auto& gap = *failure.rest_store_gap;
    const auto& location = failure.completion_ports_failure->location;
    return gap.begin < gap.store && gap.store < gap.end && failure.pc == gap.store && failure.working_pc &&
        location && location->method == failure.method && location->pc &&
        *location->pc >= gap.begin && *location->pc < gap.end;
  }
  const auto& completion = *failure.completion_ports_failure;
  const auto* advance = UnstableAdvance(completion);
  return advance && completion.location && completion.location->method == failure.method &&
      completion.location->operation == advance->operation &&
      completion.location->pc == failure.pc && completion.location->working_pc == failure.working_pc &&
      failure.pc == advance->pc.value_or(advance->working_pc) && failure.working_pc == advance->working_pc;
}
bool IsOmittablePhasedFrame(const PhasedFlowFailure& failure) {
  const auto* cause = std::get_if<analysis::EnvironmentFlowFailure>(&failure.cause);
  if (failure.kind != PhasedMethodError::kEnvironment || !cause ||
      cause->kind != analysis::EnvironmentFlowError::kAmbiguousJoin ||
      !failure.renewal || failure.renewal->kind != analysis::EnvironmentRenewalError::kException ||
      !failure.renewal->frame_join || !failure.pc || failure.working_pc != failure.renewal->pc) return false;
  const auto& join = *failure.renewal->frame_join;
  if (!join.frames) return false;
  if (failure.framed_values) {
    const auto& phases = failure.framed_values->Graph().phases;
    if (failure.framed_values->Frames() != join.frames || join.phase.value >= phases.size() ||
        phases[join.phase.value].input != join.phase) return false;
  }
  const auto frame = join.frames->Before(join.phase);
  return frame && join.frames->Inputs(*frame).size() >= 2;
}
bool IsOmittablePhasedRefusal(const PhasedOmissionRefusal& refusal) {
  return std::visit([](const auto& f){
    if constexpr(std::is_same_v<std::decay_t<decltype(f)>,PhasedInputFailure>)return InternalInputGap(f);
    else if constexpr(std::is_same_v<std::decay_t<decltype(f)>,PhasedFlowFailure>)return IsOmittablePhasedFrame(f);
    else return IsOmittablePhasedControl(f);
  },refusal);
}
std::optional<PhasedFlowFailure> RetainFrameOmission(PhasedOmissionRefusal& earlier,
    const ConditionalFrameBinding& binding, ExceptionControlError later) {
  auto* frame = std::get_if<PhasedFlowFailure>(&earlier);
  if (!binding.ordinary_frame_approximation || later == ExceptionControlError::kResourceLimit ||
      later == ExceptionControlError::kWorkLimit || !frame || frame->method != binding.method ||
      frame->pc != binding.join || !IsOmittablePhasedFrame(*frame)) return {};
  // A rejected representative body still has the original, checked frame
  // omission. Preserve it with the cause of the failed refinement.
  frame->later_control_refusal = later;
  return std::move(*frame);
}
struct PhasedBody::Storage {
  RouteInputIdentity identity;
  abc::EntityOffset target;
  CallableKind callable;
  abc::FrameLayout frame;
  std::shared_ptr<const analysis::ExceptionFlow> flow;
  std::shared_ptr<const analysis::ExceptionSsa> ssa;
  analysis::EnvironmentFlow environments;
  analysis::ExceptionValueFlow values;
  analysis::ExceptionInputProof proof;
  std::vector<analysis::LanguageLoadFact> initialized_modules;
  std::vector<analysis::GuardedSendableSlot> guarded_sendable_slots;
  std::vector<analysis::InstructionId> initialized_sendable_loads;
  analysis::ValueProgram graph;
  PhasedClassSites classes;
  std::optional<analysis::ValueEnvironments> cell_environments;
  std::shared_ptr<const analysis::ValueEnvironments> sendable_environments;
  std::optional<CellPlan> cells;
  std::optional<ModuleGuards> modules;
  std::optional<ModuleAliases> aliases;
  ExceptionPlan regions;
  ExceptionControl control;
  ReceiverUses receiver_uses;
  std::optional<VerifiedProtocolRegionOwnership> protocols;
  std::optional<abc::MethodBody> protocol_body;
  std::shared_ptr<ConditionalFrameBinding> conditional_binding_join;
  std::optional<analysis::CapturedDepth> physical_sendable_class_ancestor;
  std::shared_ptr<const PhasedOmissionRefusal> omission_refusal;
  std::optional<abc::CodeOffset> generator_invocation_end;
  std::optional<abc::CodeOffset> signature_invocation_end;
  std::vector<ConstructorReturnPort> constructor_returns;
  analysis::PhasedValueInput Input() const {
    return {*flow, *ssa, environments, values, proof, frame, analysis::FreshFrameLocals(identity.profile)};
  }
};
struct PhasedBody::ContinuationRetry {
  ExceptionControl control;
};
struct PhasedMethod::Storage {
  PhasedBody body;
  EvaluationPlan evaluation;
};
namespace {
using Error = PhasedMethodError;
template <class T> Error PhaseError(const T& failure, Error stage) {
  if constexpr (std::is_enum_v<T>) {
    if constexpr (requires { T::kWorkLimit; })
      if (failure == T::kWorkLimit) return Error::kWorkLimit;
    if constexpr (requires { T::kResourceLimit; })
      if (failure == T::kResourceLimit) return Error::kResourceLimit;
    return stage;
  } else if constexpr (requires { failure.kind; }) return PhaseError(failure.kind, stage);
  else if constexpr (requires { failure.cause; })
    return std::visit([&](const auto& cause) { return PhaseError(cause, stage); }, failure.cause);
  else return std::visit([&](const auto& cause) { return PhaseError(cause, stage); }, failure.reason);
}
template <class T, class... Items> T PhaseResult(std::variant<Items...>&& result, Error stage) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  throw std::visit([&](const auto& error) -> Error {
    if constexpr (std::is_same_v<std::decay_t<decltype(error)>, T>) return stage;
    else return PhaseError(error, stage);
  }, result);
}
const analysis::UnaryExpression* NumericOperation(const analysis::SemanticInstruction& instruction) {
  using namespace analysis;
  const auto* assignment = std::get_if<ScalarAssignment>(&instruction.operation);
  const auto* unary = assignment ? std::get_if<UnaryExpression>(&assignment->expression) : nullptr;
  if (!unary || (unary->op != UnaryOperator::kToNumeric && unary->op != UnaryOperator::kIncrement &&
      unary->op != UnaryOperator::kDecrement)) return nullptr;
  return unary;
}

// Prove completion on the original phase graph. The value solver follows
// register copies and all reachable phi inputs. It gets no language, capture
// or pending-exception premises for this proof.
bool RefineNamedTdz(analysis::ExceptionFlow& flow, const analysis::ExceptionSsa& ssa, std::optional<analysis::ExceptionValueFlow>& retained) {
  using namespace analysis;

  auto facts = PhaseResult<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}), Error::kValues);
  bool changed = false;
  bool has_numeric_handlers = false;
  for (const auto& read : ssa.AllReads()) {
    auto& before = flow.nodes[read.instruction.value];
    auto& instruction = flow.instructions[before.instruction.value];
    if (!has_numeric_handlers && before.exception && before.exception->target && NumericOperation(instruction))
      has_numeric_handlers = true;
    if (facts.Facts()[read.value.value] != ValueKinds::Hole()) continue;
    const auto* operation = std::get_if<HoleGuard>(&instruction.operation);
    if (!AccumulatorGuard(operation)) continue;
    if (read.ordinal != 0 || before.phase != ExceptionPhase::kBefore ||
        !before.exception || before.exception->completion != ExceptionalCompletion::kMayThrow ||
        before.successor_count != (before.exception->target ? 2U : 1U) ||
        before.successors[0].kind != ExceptionArcKind::kNormal ||
        flow.nodes[before.successors[0].target.value].phase != ExceptionPhase::kCommit ||
        flow.nodes[before.successors[0].target.value].instruction != before.instruction)
      throw Error::kInput;
    const auto name = std::get<HoleNameSlot>(operation->name).slot;
    instruction.operation = ThrowOperation{SpecialValue::kUndefined, ThrowKind::kNamedTdz, name};
    instruction.effects.normal_registers = {};
    instruction.effects.normal = LanguageEffect::kNone;
    instruction.effects.exceptional = before.exception->completion = ExceptionalCompletion::kAlwaysThrow;
    instruction.effects.exception_refinement = ExceptionRefinement::kNamedTdz;
    // Preserve the original handler and pending exception; remove only the
    // proven impossible success edge. The caller rebuilds SSA before reuse.
    --before.successor_count;
    if (before.successor_count) before.successors[0] = before.successors[1];
    changed = true;
  }
  if (changed) flow.has_exception_refinements = true;
  if (!changed && has_numeric_handlers) {
    retained.emplace(std::move(facts));
  }
  return changed;
}

bool NumericCatch(const analysis::ExceptionFlow& flow, const analysis::ExceptionNode& node,
    abc::CodeOffset handler) {
  using namespace analysis;
  return node.phase == ExceptionPhase::kBefore && node.exception && node.exception->target &&
      node.exception->target->handler_pc == handler &&
      node.exception->completion == ExceptionalCompletion::kMayThrow &&
      NumericOperation(flow.instructions[node.instruction.value]);
}

std::optional<analysis::ExceptionValueFlow> BuildUnboundExceptionValues(const analysis::ExceptionFlow& flow,
    const analysis::ExceptionSsa& ssa) {
  using namespace analysis;

  auto solved = ExceptionValueFlow::Build(flow, ssa, {});
  if (auto* values = std::get_if<ExceptionValueFlow>(&solved)) return std::move(*values);
  return {};
}

std::vector<NumericExceptionPort> RefineNumericExceptions(analysis::ExceptionFlow& flow,
    const analysis::ExceptionSsa& ssa, abc::CodeOffset handler,
    std::optional<analysis::ExceptionValueFlow>& retained) {
  using namespace analysis;
  const auto count = static_cast<std::size_t>(std::ranges::count_if(flow.nodes, [&](const auto& node) {
    return NumericCatch(flow, node, handler);
  }));
  if (!count) return {};
  // These facts use the original phase arcs and no assumptions about captured
  // values or exception payloads. A Number stays a Number on the backedge.
  if (!retained) {
    retained = BuildUnboundExceptionValues(flow, ssa);
    if (!retained) return {};
  }
  const auto values = retained->Facts();
  std::vector<NumericExceptionPort> inactive;
  inactive.reserve(count);
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    auto& node = flow.nodes[n];
    if (!NumericCatch(flow, node, handler)) continue;
    auto& instruction = flow.instructions[node.instruction.value];
    const auto reads = ssa.Reads({n});
    if (reads.size() != 1 || reads.front().ordinal ||
        !InertNumberOperand(NumericOperation(instruction)->op, values[reads.front().value.value])) continue;
    const auto arcs = std::span(node.successors).first(node.successor_count);
    const auto edge = std::ranges::find(arcs, ExceptionArcKind::kException, &ExceptionArc::kind);
    if (node.successor_count != 2 || edge == arcs.end()) throw Error::kInput;
    const auto ordinal = static_cast<std::uint8_t>(edge - arcs.begin());
    const auto normal = arcs[1 - ordinal];
    if (normal.kind != ExceptionArcKind::kNormal ||
        flow.nodes[normal.target.value].phase != ExceptionPhase::kCommit ||
        flow.nodes[normal.target.value].instruction != node.instruction ||
        flow.nodes[edge->target.value].phase != ExceptionPhase::kCatch) throw Error::kInput;
    inactive.push_back({{n}, edge->target, ordinal, *node.exception});
    node.successors[0] = normal;
    node.successor_count = 1;
    node.exception.reset();
    instruction.effects.normal = instruction.effects.before_throw = LanguageEffect::kNone;
    instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
    instruction.effects.exception_refinement = ExceptionRefinement::kInertNumeric;
    std::get<ScalarAssignment>(instruction.operation).completion = CompletionEffect::kNormal;
  }
  if (inactive.empty()) {
    return {};
  }
  flow.has_exception_refinements = true;
  return inactive;
}

void VerifyNumericExceptions(const analysis::ExceptionFlow& flow, const analysis::ExceptionSsa& ssa,
    const analysis::EnvironmentFlow& environments, const analysis::ExceptionValueFlow& values,
    std::span<const NumericExceptionPort> inactive) {
  using namespace analysis;
  for (const auto& port : inactive) {
    const auto& before = flow.nodes[port.before.value];
    const auto& instruction = flow.instructions[before.instruction.value];
    const auto& caught = flow.nodes[port.catch_phase.value];
    const auto& handler = flow.instructions[caught.instruction.value];
    const auto* unary = NumericOperation(instruction);
    if (!unary || port.ordinal >= 2 || before.phase != ExceptionPhase::kBefore || before.exception ||
        before.successor_count != 1 || before.successors[0].kind != ExceptionArcKind::kNormal ||
        caught.phase != ExceptionPhase::kCatch || !port.original.target ||
        port.original.target->handler_pc != handler.pc || port.original.before != instruction.pc ||
        port.original.completion != ExceptionalCompletion::kMayThrow) throw Error::kInput;
    const auto& commit = flow.nodes[before.successors[0].target.value];
    if (commit.phase != ExceptionPhase::kCommit || commit.instruction != before.instruction ||
        instruction.effects.exceptional != ExceptionalCompletion::kImpossible ||
        instruction.effects.exception_refinement != ExceptionRefinement::kInertNumeric) throw Error::kInput;
    if (!environments.Reachable(port.before.value)) continue;
    const auto reads = ssa.Reads(port.before);
    if (reads.size() != 1 || reads.front().ordinal ||
        !InertNumberOperand(unary->op, values.Facts()[reads.front().value.value])) throw Error::kInput;
  }
}

std::optional<CloseFrameArrivals> CloseArrivals(const abc::MethodBody& body,
    const PhasedModuleBinding& binding, abc::EntityOffset method, SourceContract contract,
    const analysis::FramedValueInput& framed, const analysis::FramedValueProgram& values,
    analysis::ExceptionNodeId join) {
  using namespace analysis;
  if (framed.flow.nodes[join.value].phase != ExceptionPhase::kCatch ||
      ExternalExceptionNoHole(contract) != ExternalExceptionPolicy::kNoHoleV1) return {};
  const auto& graph = values.Graph();

  const auto has_iterator = std::ranges::any_of(graph.ops, [&](const auto& op) {
    return op.life == ValueLife::kLive && IsSyncIteratorAcquire(op.operation);
  });
  if (!has_iterator) return {};
  auto exceptions = BuildExceptionPlan(body, graph, framed);
  const auto* plan = std::get_if<ExceptionPlan>(&exceptions);
  if (!plan) return {};

  auto resolved = ResolveIteratorKeys({binding.file, binding.header, binding.index}, method, graph);
  const auto* keys = std::get_if<IteratorKeys>(&resolved);
  if (!keys) return {};

  auto scanned = ScanIteratorProtocols(graph, framed, *plan, *keys);
  const auto* scan = std::get_if<IteratorProtocolScan>(&scanned);
  if (!scan) return {};

  CloseFrameArrivals result{*framed.frames, join};
  auto analyzed = AnalyzeCloseCompletion(body, binding.header.profile, graph, framed, *plan, *keys, *scan, contract, {}, CompletionReplay::kAwaits, nullptr, &result);
  const auto* completion = std::get_if<CloseCompletionSummary>(&analyzed);
  if (!completion) return {};

  return result;
}

std::optional<analysis::ExceptionBindingView> RepresentativeBindings(
    const analysis::FramedValueInput& framed, std::span<const analysis::EnvironmentFrameEdge> alternatives, std::optional<FrameBindingRefusal>& refusal) {
  using namespace analysis;
  // ExceptionBindingView shares the imported graph's phase coordinates. Its
  // chosen declarations cannot certify the physical slot selected on a close
  // failure. The exact frame graph and its slot facts stay with framed_values.
  auto built = ExceptionBindingView::Build(framed.flow, *framed.frames, alternatives);
  if (auto* view = std::get_if<ExceptionBindingView>(&built)) {

    return std::move(*view);
  }
  const auto& failure = std::get<EnvironmentFlowFailure>(built);
  if (failure.kind == EnvironmentFlowError::kAmbiguousJoin) {
    // This conflict belongs to the binding projection selected downstream
    // from the physical frame join. Keep both places for omission diagnostics.
    const auto& instructions = framed.flow.instructions;
    const auto site = std::ranges::lower_bound(instructions, failure.offset, {}, &SemanticInstruction::pc);
    refusal = FrameBindingRefusal{failure, std::nullopt};
    if (site != instructions.end() && site->pc == failure.offset)
      refusal->pc = site->origin.value_or(site->pc);
  }
  return {};
}

std::optional<analysis::CapturedDepth> ProvePhysicalSendableClassAncestor(
    const analysis::EnvironmentFrames& frames, const analysis::EnvironmentFlow& representative) {
  using namespace analysis;
  std::vector<EnvironmentFrameAncestor> selections;
  std::optional<CapturedDepth> entry;
  for (const auto& site : frames.Observations()) {
    const auto* load = std::get_if<SendableClassLoad>(&site.operation);
    if (!load) continue;
    if (site.phase.value >= representative.before.size() || !representative.before[site.phase.value]) return {};
    const auto selected = representative.environments.Ancestor(*representative.before[site.phase.value], load->depth);
    const auto* selected_frame = std::get_if<EnvironmentRef>(&selected);
    const auto* depth = selected_frame ? std::get_if<CapturedDepth>(selected_frame) : nullptr;
    if (!depth || (entry && entry != *depth)) return {};
    entry = *depth;
    selections.push_back(site.ancestor);
  }
  if (!entry) return {};
  // The declaration view proposes an address. The original SSA checks that
  // address on every arrival before we retire its observations.
  const auto verified = frames.VerifyEntryAncestors(selections, *entry);
  if (const auto* failure = std::get_if<EnvironmentFrameError>(&verified)) {
    if (*failure == EnvironmentFrameError::kResourceLimit) throw Error::kResourceLimit;
    if (*failure == EnvironmentFrameError::kWorkLimit) throw Error::kWorkLimit;
    return {};
  }
  return entry;
}

std::optional<analysis::ExceptionBindingView> BindCloseArrivals(
    const analysis::FramedValueInput& framed, std::span<const FrameCloseArrival> arrivals, std::optional<FrameBindingRefusal>& refusal) {
  using namespace analysis;
  if (arrivals.empty()) return {};
  std::vector<EnvironmentFrameEdge> alternatives;
  alternatives.reserve(arrivals.size());
  for (const auto& arrival : arrivals) {
    alternatives.push_back({arrival.source, arrival.successor, ExceptionArcKind::kException});
  }
  auto result = RepresentativeBindings(framed, alternatives, refusal);
  return result;
}

std::vector<FrameCloseArrival> MergeCloseArrivals(std::span<const FrameCloseArrival> first,
    std::span<const FrameCloseArrival> other) {
  std::vector<FrameCloseArrival> combined;
  const auto count = first.size() + other.size();
  combined.reserve(count);
  std::ranges::merge(first, other, std::back_inserter(combined), [](const auto& left, const auto& right) {
    return std::pair{left.source, left.successor} < std::pair{right.source, right.successor};
  });
  return combined;
}

std::optional<PhasedCaptureGap> ModuleFrameReadGap(const analysis::FramedValueInput& framed,
    const analysis::EnvironmentCaptureTransitions& paths, analysis::EntryFrameCount entry_frames) {
  using namespace analysis;
  if (entry_frames.coverage != EntryFrameCoverage::kModuleChain) return {};
  for (const auto& site : paths.sites) {
    const auto* shallow = site.after_transition.Fixed();
    const auto* ordinary = site.before_transition.Fixed();
    if (!shallow || !ordinary) continue;
    const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
    const auto* load = std::get_if<LexicalLoad>(&insn.operation);
    if (!load) continue;
    const auto depth = load->address.depth.value;
    const bool ordinary_in_chain = depth < ordinary->locals ||
        std::uint64_t{ordinary->outer.value} + depth - ordinary->locals < entry_frames.value;
    if (ordinary_in_chain && depth >= shallow->locals &&
        std::uint64_t{shallow->outer.value} + depth - shallow->locals >= entry_frames.value)
      return PhasedCaptureGap{insn.origin.value_or(insn.pc), insn.pc, load->address,
          PhasedCaptureGapKind::kModuleChain};
  }
  return {};
}

std::optional<PhasedCaptureGap> FindModuleFrameReadGap(const analysis::FramedValueInput& framed,
    std::span<const analysis::EnvironmentFrameEdge> alternatives, analysis::EntryFrameCount entry_frames) {
  using namespace analysis;
  const auto observations = framed.frames->Observations();

  std::vector<ExceptionNodeId> reads;
  reads.reserve(observations.size());
  for (const auto& observation : observations) {
    const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observation.operation);
    if (access && access->kind == EnvironmentFrameAccessKind::kRead) reads.push_back(observation.phase);
  }
  if (reads.empty()) return {};
  // Reuse the original route replay when declaration inference cannot bind
  // the handler. An exact depth outside the loader's lexical chain marks a
  // recovery boundary only. No value or exception behavior is inferred.
  const auto traced = AnalyzeEnvironmentCaptureTransitions(framed.flow, alternatives, {}, reads);
  const auto* paths = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!paths) return {};
  return ModuleFrameReadGap(framed, *paths, entry_frames);
}

// Buffered methods capture an environment. Only the
// checked data-only format excludes captures. Keep allocation effects and
// exception edges intact in both physical and projected frame replay.
bool PreservesFrameSelection(const analysis::FramedValueInput& framed,
    const analysis::EnvironmentFrameObservation& site, const MethodConstants& constants) {
  const auto* observer = std::get_if<analysis::EnvironmentFrameObserver>(&site.operation);
  if (!observer) return false;
  // Normalized suspension carries the selected frame across resume edges.
  // Both replays still check all subsequent reads, writes and captures.
  if (*observer == analysis::EnvironmentFrameObserver::kAwait ||
      *observer == analysis::EnvironmentFrameObserver::kYield) return true;
  if (*observer == analysis::EnvironmentFrameObserver::kCreateArray) {
    const auto& instruction = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
    const auto* array = std::get_if<analysis::BufferedArrayCreation>(&instruction.operation);
    if (!array) return false;
    const auto decoded = ReadBufferedArray(constants.file, constants.header, constants.index, constants.method, *array);
    if (const auto* error = std::get_if<BufferedArrayError>(&decoded); error && *error == BufferedArrayError::kResourceLimit)
      throw Error::kResourceLimit;
    if (const auto* error = std::get_if<abc::MetadataError>(&decoded); error && *error == abc::MetadataError::kResourceLimit)
      throw Error::kResourceLimit;
    if (const auto* error = std::get_if<abc::LiteralFailure>(&decoded); error && error->kind == abc::LiteralError::kResourceLimit)
      throw Error::kResourceLimit;
    return std::holds_alternative<BufferedArray>(decoded);
  }
  if (*observer != analysis::EnvironmentFrameObserver::kCreateObject) return false;
  const auto& instruction = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
  const auto* object = std::get_if<analysis::BufferedObjectCreation>(&instruction.operation);
  if (!object) return false;
  const auto decoded = ReadObjectBuffer(*object, instruction.origin.value_or(instruction.pc), constants);
  if (std::holds_alternative<ObjectBuffer>(decoded)) return true;
  const auto error = std::get<BodyEmitFailure>(decoded).kind;
  if (error == BodyEmitError::kResourceLimit) throw Error::kResourceLimit;
  if (error == BodyEmitError::kWorkLimit) throw Error::kWorkLimit;
  return false;
}

// Replay the physical exception arcs against an independently checked
// ordinary binding view. Identify local alternatives by their original
// allocations so a later source proof can check their actual lifetimes.
enum class FrameReplayGap { kSlotRange, kClosureSelection };
struct FrameClosureReplay {
  bool captured = false;
  std::optional<PhasedCaptureGap> differing_read;

  void Observe(const analysis::ExceptionFlow& flow, analysis::ExceptionNodeId phase,
      analysis::LexicalAddress address) {
    if (differing_read) return;
    const auto& insn = flow.instructions[flow.nodes[phase.value].instruction.value];
    differing_read = PhasedCaptureGap{insn.origin.value_or(insn.pc), insn.pc, address,
        PhasedCaptureGapKind::kFrameSelection};
    differing_read->approximate_from_join = true;
  }
};

bool ReplayFrameReads(const analysis::FramedValueInput& framed, const MethodConstants& constants,
    const analysis::ExceptionBindingView& view, std::span<const analysis::EnvironmentFrameEdge> alternatives,
    FrameReadArrivals& selection, std::optional<PhasedCaptureGap>* capture_gap,
    FrameReplayGap mode = FrameReplayGap::kSlotRange) {
  using namespace analysis;
  const auto observations = framed.frames->Observations();
  std::vector<ExceptionNodeId> phases;
  phases.reserve(observations.size());
  for (const auto& site : observations) { phases.push_back(site.phase); }
  auto traced = AnalyzeEnvironmentBindingTransitions(framed.flow, view, alternatives, phases);
  const auto* routes = std::get_if<EnvironmentBindingTransitions>(&traced);
  if (!routes) return false;
  std::vector<std::optional<ExceptionNodeId>> allocations;
  allocations.resize(view.Environments().Size());
  for (const auto& allocation : view.Allocations()) {
    if (allocation.environment.value >= allocations.size() || allocations[allocation.environment.value]) return false;
    allocations[allocation.environment.value] = ExceptionNodeId{allocation.instruction};
  }
  const auto declaration = [&](const auto& resolved, bool alternate) -> std::optional<FrameReadBinding> {
    const auto* storage = std::get_if<LexicalBinding>(&resolved);
    if (!storage) return {};
    FrameReadBinding result{*storage, {}};
    if (const auto* local = std::get_if<EnvironmentId>(&storage->environment)) {
      if (local->value >= allocations.size() || !allocations[local->value] ||
          local->value >= routes->initial_allocations.size() || local->value >= routes->later_allocations.size()) return {};
      result.allocation = allocations[local->value];
      if (!routes->initial_allocations[local->value]) {
        // A catch can read the local retained by the selected throw even
        // after leaving its scope. The source placement still has to capture
        // that activation before the throw and verify every use.
        if (!alternate || routes->later_allocations[local->value]) return {};
        result.capture_at_throw = true;
      }
    }
    return result;
  };
  auto& reads = selection.reads;
  const auto reached = std::ranges::count_if(routes->sites, [&](const auto& site) {
    return site.after.has_value();
  });
  reads.reserve(reached);
  bool exact_reads = true;
  FrameClosureReplay closure;
  // A frame allocated by this invocation has a known slot capacity even
  // when the method's inherited frame chain reaches the module.
  const bool check_slot_range = capture_gap && mode == FrameReplayGap::kSlotRange;
  const bool check_closure = capture_gap && mode == FrameReplayGap::kClosureSelection;
  for (std::size_t i = 0; i < routes->sites.size(); ++i) {
    const auto& site = routes->sites[i];
    if (site.phase != observations[i].phase || !site.before || view.Before()[site.phase.value] != site.before)
      return false;
    if (!site.after) continue;
    const auto* observer = std::get_if<EnvironmentFrameObserver>(&observations[i].operation);
    if (PreservesFrameSelection(framed, observations[i], constants)) continue;
    // A deferred GetValue has an exact source projection. Other observations
    // still leave the representative binding view available for a later,
    // independently proved slot-range approximation.
    const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&observations[i].operation);
    if (!cell || cell->kind != EnvironmentFrameAccessKind::kRead) {
      if (observer && *observer == EnvironmentFrameObserver::kCreateFunction && check_closure) {
        closure.captured = true;
        continue;
      }
      exact_reads = false;
      if (!check_slot_range) return false;
      continue;
    }
    const auto ordinary = declaration(view.Environments().Resolve(*site.before, cell->address), false);
    const auto alternate_storage = view.Environments().Resolve(*site.after, cell->address);
    if (check_slot_range && ordinary) {
      const auto* error = std::get_if<EnvironmentError>(&alternate_storage);
      if (error && *error == EnvironmentError::kSlotRange) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        PhasedCaptureGap gap{insn.origin.value_or(insn.pc), insn.pc, cell->address};
        const auto ancestor = view.Environments().Ancestor(*site.after, cell->address.depth);
        const auto* frame = std::get_if<EnvironmentRef>(&ancestor);
        const auto* local = frame ? std::get_if<EnvironmentId>(frame) : nullptr;
        if (local && local->value < allocations.size() && allocations[local->value]) {
          const auto* definition = view.Environments().Find(*local);
          const auto& node = framed.flow.nodes[allocations[local->value]->value];
          const auto& install = framed.flow.instructions[node.instruction.value];
          if (definition && cell->address.slot.value >= definition->allocation.slots)
            gap.slot_range = FrameSlotRangeEvidence{gap.pc, constants.method, install.origin.value_or(install.pc),
                cell->address.slot, definition->allocation.slots};
        }
        gap.approximate_from_join = !exact_reads || !reads.empty();
        *capture_gap = gap;
        // A known out-of-range physical read has no JavaScript value proof.
        // Keep the checked ordinary view as an explicit approximation; unknown
        // capacity still takes the partial-source route. Scalar effects remain.
        if (gap.slot_range) return true;
        return false;
      }
    }
    const auto alternate = declaration(alternate_storage, true);
    if (!ordinary || !alternate) {
      exact_reads = false;
      if (!check_slot_range) return false;
    }
    if (check_closure && ordinary && alternate &&
        ordinary->storage.environment != alternate->storage.environment)
      closure.Observe(framed.flow, site.phase, cell->address);
    if (exact_reads) reads.push_back({site.phase, *ordinary, *alternate});
  }
  // A read selector cannot redirect the environment captured by a new
  // function. Only a complete replay with a concrete binding difference
  // can anchor the ordinary-frame approximation at the original join.
  if (closure.captured) {
    if (exact_reads && closure.differing_read) *capture_gap = closure.differing_read;
    return false;
  }
  if (!exact_reads || reads.empty()) return false;
  return true;
}

std::optional<analysis::ExceptionBindingView> SelectFrameReads(const analysis::FramedValueInput& framed,
    const MethodConstants& constants, analysis::ExceptionNodeId join, FrameReadArrivals& selection,
    std::optional<FrameBindingRefusal>& refusal, std::optional<PhasedCaptureGap>* capture_gap,
    analysis::EntryFrameCount entry_frames, std::vector<analysis::EnvironmentFrameEdge>* renewal_arrivals) {
  using namespace analysis;
  auto grouped = framed.frames->NestedExceptionArrivals(framed.flow, join);
  auto* partition = std::get_if<EnvironmentFramePartition>(&grouped);
  if (!partition) return {};
  auto alternatives = std::move(partition->nested);
  if (alternatives.empty()) return {};
  auto view = RepresentativeBindings(framed, alternatives, refusal);
  if (!view && refusal) {
    // The shallow projection may disagree with an independently entered
    // handler after the shared catch pops its frame. Try representing the
    // other side of the same verified partition, without altering raw arcs.
    const auto frame = framed.frames->Before(join);
    if (!frame) return {};
    const auto inputs = framed.frames->Inputs(*frame);
    const auto count = inputs.size() - alternatives.size();
    if (!count) return {};
    std::vector<EnvironmentFrameEdge> shallow;
    shallow.reserve(count);
    for (const auto& input : inputs) {
      const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
      if (!std::ranges::binary_search(alternatives, edge)) shallow.push_back(edge);
    }
    std::sort(shallow.begin(), shallow.end(), [&](auto left, auto right) {
      return left < right;
    });
    std::optional<FrameBindingRefusal> alternate_refusal;
    view = RepresentativeBindings(framed, shallow, alternate_refusal);
    if (view) {
      const auto retired = alternatives.capacity() * sizeof(EnvironmentFrameEdge);
      alternatives = std::move(shallow);
      refusal.reset();
    } else {
      if (capture_gap && !*capture_gap && entry_frames.coverage == EntryFrameCoverage::kModuleChain)
        *capture_gap = FindModuleFrameReadGap(framed, shallow, entry_frames);
      if (renewal_arrivals && alternate_refusal) *renewal_arrivals = std::move(shallow);

    }
  }
  if (!view || !ReplayFrameReads(framed, constants, *view, alternatives, selection, capture_gap)) return {};
  if (!capture_gap || !*capture_gap || !(*capture_gap)->slot_range)
    selection.alternatives = std::move(alternatives);
  return view;
}

bool ShiftedClosureOutOfRange(const analysis::FramedValueInput& framed,
    std::span<const analysis::EnvironmentFrameEdge> alternatives, const abc::MethodBody& body,
    const PhasedModuleBinding& binding) {
  using namespace analysis;
  const auto observations = framed.frames->Observations();
  std::vector<ExceptionNodeId> phases;
  phases.reserve(observations.size());
  for (const auto& observation : observations) phases.push_back(observation.phase);
  auto traced = AnalyzeEnvironmentCaptureTransitions(framed.flow, alternatives, {}, phases, {}, &framed.ssa);
  const auto* paths = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!paths) return false;
  const auto phase = ShiftedClosureSite(observations, *paths);
  if (!phase || phase->value >= framed.flow.nodes.size()) return false;
  const auto index = framed.flow.nodes[phase->value].instruction.value;
  if (index >= framed.flow.instructions.size()) return false;
  const auto& instruction = framed.flow.instructions[index];
  const auto* creation = std::get_if<FunctionCreation>(&instruction.operation);
  if (!creation || creation->kind != CreationKind::kFunction) return false;
  const auto at = std::ranges::lower_bound(body.instructions, instruction.pc, {}, &abc::BodyInstruction::offset);
  if (at == body.instructions.end() || at->offset != instruction.pc) return false;
  const auto decoded = LiftFunctionCreation(at->decoded);
  const auto* original = std::get_if<FunctionCreation>(&decoded);
  return original && *creation == *original && binding.shifted_closure_out_of_range(*at);
}

// A declaration view can span concrete generations and alternate throws.
// Replay the original arrivals against either kind of verified topology.
// Exact alternate reads need a fixed entry-relative cell. Captures and
// writes still need their own placement proofs.
std::optional<FrameReadArrivals> ProjectFrameReads(const analysis::FramedValueInput& framed,
    const MethodConstants& constants,
    const analysis::EnvironmentTopologyView& topology, std::span<const analysis::EnvironmentFrameEdge> alternatives,
    std::span<const analysis::EnvironmentFrameEdge> inactive, analysis::EntryFrameCount entry_frames,
    std::optional<PhasedCaptureGap>& gap, const CapturedRangeLookup& lookup_range,
    std::vector<FrameWriteAssumption>* assumed_writes) {
  using namespace analysis;
  if (alternatives.empty()) return {};
  const auto observations = framed.frames->Observations();
  std::vector<ExceptionNodeId> phases;
  phases.reserve(observations.size());
  for (const auto& site : observations) { phases.push_back(site.phase); }
  auto traced = AnalyzeEnvironmentCaptureTransitions(framed.flow, alternatives, {}, phases, inactive, &framed.ssa);
  const auto* paths = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!paths) return {};
  // Per-read selectors can refer to loader intrinsics, but cannot redirect
  // a newly captured environment. Reuse the same physical arrivals to locate
  // a proven chain crossing. Only the ordinary topology is asserted from the
  // join onwards, subject to full family binding and lifetime verification.
  if (entry_frames.coverage == EntryFrameCoverage::kModuleChain) {
    for (std::size_t i = 0; i < paths->sites.size(); ++i) {
      const auto* observer = std::get_if<EnvironmentFrameObserver>(&observations[i].operation);
      if (!observer || *observer != EnvironmentFrameObserver::kCreateFunction ||
          !paths->sites[i].after_transition.Witness()) continue;
      if (auto crossing = ModuleFrameReadGap(framed, *paths, entry_frames)) {
        crossing->kind = PhasedCaptureGapKind::kFrameSelection;
        crossing->approximate_from_join = true;
        gap = *crossing;
        return {};
      }
      break;
    }
  }
  FrameReadArrivals result;
  FrameClosureReplay closure;
  const auto count = std::ranges::count_if(paths->sites, [&](const auto& site) {
    return site.after_transition.Witness() != nullptr;
  });
  result.reads.reserve(count);
  struct AllocationSite {
    std::optional<ExceptionNodeId> phase;
    bool shared = false;
  };
  std::vector<AllocationSite> allocations;
  for (std::size_t i = 0; i < paths->sites.size(); ++i) {
    const auto& site = paths->sites[i];
    if (!site.after_transition.Witness()) continue;
    if (PreservesFrameSelection(framed, observations[i], constants)) continue;
    if (const auto* observer = std::get_if<EnvironmentFrameObserver>(&observations[i].operation);
        observer && *observer == EnvironmentFrameObserver::kCreateFunction) {
      closure.captured = true;
      continue;
    }
    const auto* before = site.before_transition.Fixed();
    const auto* after = site.after_transition.Fixed();
    const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&observations[i].operation);
    const auto head = topology.before[site.phase.value];
    if (!cell || !head) return {};
    const auto ordinary = topology.environments->Resolve(*head, cell->address);
    const auto* binding = std::get_if<LexicalBinding>(&ordinary);
    if (!binding) return {};
    if (cell->kind != EnvironmentFrameAccessKind::kRead) {
      if (cell->kind == EnvironmentFrameAccessKind::kWrite && !closure.captured && !result.reads.empty()) {
        gap = GuardedModuleStoreGap(framed.flow, *paths, i, entry_frames, result.reads.back().observation,
            observations, &topology, lookup_range, assumed_writes);
        if (gap) return {};
      }
      // Re-entering a loop can reach a fresh local write with a varying
      // outer chain. A read selector cannot redirect a store. Keep the
      // checked ordinary binding only as an explicit approximation from
      // the join, never as an exact replay or a truncated read prefix.
      if (cell->kind == EnvironmentFrameAccessKind::kWrite && before && !after &&
          entry_frames.coverage == EntryFrameCoverage::kModuleChain &&
          cell->address.depth.value < before->locals &&
          std::holds_alternative<EnvironmentId>(binding->environment)) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        gap = PhasedCaptureGap{insn.origin.value_or(insn.pc), insn.pc, cell->address,
            PhasedCaptureGapKind::kFrameSelection};
        gap->approximate_from_join = true;
      }
      return {};
    }
    if (!before || !after ||
        cell->address.depth.value < after->locals) {
      // A varying physical selection supplies no value proof. A verified
      // ordinary binding can still mark the boundary of an approximation.
      const auto* captured = std::get_if<CapturedDepth>(&binding->environment);
      if (!closure.captured && before && !after && (!captured || captured->value < entry_frames.value)) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        gap = PhasedCaptureGap{insn.origin.value_or(insn.pc), insn.pc, cell->address,
            PhasedCaptureGapKind::kFrameSelection};
      }
      return {};
    }
    const auto depth = [&](const CaptureChain& chain) {
      return std::uint64_t{chain.outer.value} + cell->address.depth.value - chain.locals;
    };
    const auto shifted = depth(*after);
    if (shifted > entry_frames.value ||
        (entry_frames.coverage == EntryFrameCoverage::kKnownPrefix && shifted == entry_frames.value)) return {};
    FrameReadBinding original{*binding, {}};
    if (cell->address.depth.value < before->locals) {
      const auto* local = std::get_if<EnvironmentId>(&binding->environment);
      if (!local) return {};
      if (allocations.empty()) {
        allocations.resize(topology.environments->Size());
        for (const auto& allocation : topology.allocations) {
          if (allocation.environment.value >= allocations.size()) return {};
          auto& location = allocations[allocation.environment.value];
          if (location.phase) location.shared = true;
          else location.phase = ExceptionNodeId{allocation.instruction};
        }
      }
      if (local->value >= allocations.size()) return {};
      const auto& allocation = allocations[local->value];
      if (!allocation.phase || allocation.shared) return {};
      original.allocation = allocation.phase;
    } else {
      const auto* captured = std::get_if<CapturedDepth>(&binding->environment);
      if (!captured || captured->value != depth(*before) || captured->value >= entry_frames.value) return {};
      if (shifted == captured->value) continue;
      // Query at most one creator chain per replay. A measured invalid
      // access permits only an ordinary-path assumption from the join.
      if (result.reads.empty() && !closure.captured) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        gap = ShiftedCaptureGap(insn, cell->address, *captured, shifted, entry_frames, lookup_range);
        if (gap) return {};
      }
    }
    closure.Observe(framed.flow, site.phase, cell->address);
    result.reads.push_back({site.phase, original,
          {{CapturedDepth{static_cast<std::uint32_t>(shifted)}, cell->address.slot}, {}}});
  }
  if (closure.captured) {
    gap = closure.differing_read;
    return {};
  }
  // No differing reads is a successful observation census. The physical
  // pop sequence still needs its own proof before claiming exact recovery.
  result.alternatives.assign(alternatives.begin(), alternatives.end());
  return result;
}

std::optional<FrameReadArrivals> ProjectRenewedFrameReads(const analysis::FramedValueInput& framed,
    const MethodConstants& constants,
    const analysis::EnvironmentRenewalEvidence& owner, analysis::EntryFrameCount entry_frames,
    std::optional<PhasedCaptureGap>& gap, const CapturedRangeLookup& lookup_range,
    std::vector<FrameWriteAssumption>* assumed_writes) {
  using namespace analysis;
  const auto topology = owner.VerifiedTopology();
  if (!topology || owner.flow.get() != &framed.flow || owner.ssa.get() != &framed.ssa) return {};
  std::vector<EnvironmentFrameEdge> inactive, alternatives;
  inactive.reserve(owner.proof.excluded.size());
  for (const auto& failure : owner.proof.excluded) {
    const auto& node = framed.flow.nodes[failure.source.value];
    for (std::uint8_t ordinal = 0; ordinal < node.successor_count; ++ordinal) {
      const auto& edge = node.successors[ordinal];
      if (edge.kind == ExceptionArcKind::kException && edge.target == failure.target)
        inactive.push_back({failure.source, ordinal, edge.kind});
    }
  }
  alternatives.reserve(owner.proof.alternative_arrivals.size());
  std::ranges::set_difference(owner.proof.alternative_arrivals, inactive, std::back_inserter(alternatives));
  return ProjectFrameReads(framed, constants, *topology, alternatives, inactive, entry_frames, gap, lookup_range,
      assumed_writes);
}

std::vector<CloseCaptureDemand> CloseCaptureDemands(const analysis::ExceptionFlow& flow,
    const analysis::ExceptionBindingView& view, std::span<const FrameCloseArrival> arrivals) {
  using namespace analysis;
  if (view.CaptureAncestry() != EnvironmentCaptureAncestry::kPreserveChain) return {};

  std::vector<EnvironmentFrameEdge> transitions, inactive;
  std::vector<ExceptionNodeId> observations;
  const auto reserve = [&]<class T>(std::vector<T>& rows, std::size_t count) {
    rows.reserve(count);
  };
  reserve(transitions, arrivals.size());
  reserve(inactive, arrivals.size());
  for (const auto& arrival : arrivals) {
    auto& edges = arrival.kind == FrameCloseArrivalKind::kCloseFailure ? transitions : inactive;
    edges.push_back({arrival.source, arrival.successor, ExceptionArcKind::kException});
  }
  if (transitions.empty()) return {};
  reserve(observations, view.Bindings().size());
  for (const auto& binding : view.Bindings()) {
    observations.push_back({binding.instruction});
  }
  auto traced = AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, observations, inactive);
  const auto* proof = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!proof) return {};
  if (!proof->exact) {
    return {};
  }

  std::vector<CloseCaptureDemand> reads;
  reserve(reads, proof->sites.size());
  for (std::size_t i = 0; i < proof->sites.size(); ++i) {
    const auto& site = proof->sites[i];
    const auto* after = site.after_transition.Fixed();
    if (!after) continue;
    const auto& insn = flow.instructions[flow.nodes[site.phase.value].instruction.value];
    const auto* load = std::get_if<LexicalLoad>(&insn.operation);
    const auto* store = std::get_if<LexicalStore>(&insn.operation);
    if (!load && !store) return {};
    const auto& address = load ? load->address : store->address;
    const auto [locals, outer] = *after;
    if (address.depth.value < locals) continue;
    const auto selected = std::uint64_t{outer.value} + address.depth.value - locals;
    const auto* nominal = std::get_if<CapturedDepth>(&view.Bindings()[i].binding.environment);
    if (selected > UINT32_MAX || (nominal && nominal->value == selected)) continue;
    reads.push_back({insn.origin.value_or(insn.pc), {{static_cast<std::uint32_t>(selected)}, address.slot}});
  }
  std::sort(reads.begin(), reads.end(), [&](const auto& a, const auto& b) {
    return std::pair{a.selection.depth, a.pc} < std::pair{b.selection.depth, b.pc};
  });
  return reads;
}
}  // namespace

PhasedMethod::PhasedMethod(std::unique_ptr<const Storage> storage) : storage_(std::move(storage)) {}
PhasedMethod::PhasedMethod(PhasedMethod&&) noexcept = default;
PhasedMethod& PhasedMethod::operator=(PhasedMethod&&) noexcept = default;
PhasedMethod::~PhasedMethod() = default;
const analysis::ValueProgram& PhasedMethod::Graph() const { return storage_->body.Graph(); }
const EvaluationPlan& PhasedMethod::Evaluation() const { return storage_->evaluation; }
const ControlPlan& PhasedMethod::Control() const { return storage_->body.Control(); }
const ModuleAliases* PhasedMethod::Modules() const { return storage_->body.Modules(); }
ExceptionTreeInput PhasedMethod::TreeInput(const abc::MethodBody& body) const {
  return storage_->body.TreeInput(body);
}

PhasedBody::PhasedBody(std::unique_ptr<const Storage> storage) : storage_(std::move(storage)) {}
PhasedBody::PhasedBody(PhasedBody&&) noexcept = default;
PhasedBody& PhasedBody::operator=(PhasedBody&&) noexcept = default;
PhasedBody::~PhasedBody() = default;
const analysis::ValueProgram& PhasedBody::Graph() const { return storage_->graph; }
std::shared_ptr<const ConditionalFrameBinding> PhasedBody::ConditionalBindingJoin() const { return storage_->conditional_binding_join; }
std::optional<analysis::CapturedDepth> PhasedBody::PhysicalSendableClassAncestor() const {
  return storage_->physical_sendable_class_ancestor;
}
void PhasedBody::RecordCloseSlotRange(FrameSlotRangeEvidence range) {
  const auto& join = storage_->conditional_binding_join;
  // The creator resolves the diagnostic before its family publishes the
  // binding proof. Previously shared proof snapshots remain immutable.
  if (join && join.use_count() == 1) join->frame_slot_range = range;
}
std::shared_ptr<const PhasedOmissionRefusal> PhasedBody::OmissionRefusal() const { return storage_->omission_refusal; }
const PhasedClassSites& PhasedBody::Classes() const {
  return storage_->classes;
}
const RouteInputIdentity& PhasedBody::Identity() const { return storage_->identity; }
abc::EntityOffset PhasedBody::Target() const { return storage_->target; }
const ControlPlan& PhasedBody::Control() const { return ExceptionControlPlan().skeleton; }
std::optional<abc::CodeOffset> PhasedBody::GeneratorInvocationEnd() const {
  return storage_->generator_invocation_end;
}
const ExceptionControl& PhasedBody::ExceptionControlPlan() const {
  return continuation_ ? continuation_->control : storage_->control;
}
const analysis::ExceptionRegions& PhasedBody::ExceptionLayout() const { return storage_->regions.layout; }
std::span<const ConstructorReturnPort> PhasedBody::ConstructorReturns() const { return storage_->constructor_returns; }
ReceiverUses PhasedBody::InvocationReceiverUses() const { return storage_->receiver_uses; }
const ModuleAliases* PhasedBody::Modules() const { return storage_->aliases ? &*storage_->aliases : nullptr; }
const analysis::ValueEnvironments* PhasedBody::CellEnvironments() const {
  return storage_->cell_environments ? &*storage_->cell_environments : nullptr;
}
const std::shared_ptr<const analysis::ValueEnvironments>& PhasedBody::SendableEnvironments() const {
  return storage_->sendable_environments;
}
std::span<const analysis::GuardedSendableSlot> PhasedBody::GuardedSendableSlots() const {
  return storage_->guarded_sendable_slots;
}
std::span<const analysis::InstructionId> PhasedBody::InitializedSendableLoads() const {
  return storage_->initialized_sendable_loads;
}
const CellPlan* PhasedBody::Cells() const { return storage_->cells ? &*storage_->cells : nullptr; }
ExceptionTreeInput PhasedBody::TreeInput(const abc::MethodBody& body) const {
  return {body, storage_->Input(), storage_->regions, ExceptionControlPlan(), ForOfInput(), {}, storage_->generator_invocation_end};
}
std::optional<ForOfEvaluationInput> PhasedBody::ForOfInput() const {
  if(!storage_->protocols)return {};
  ForOfEvaluationInput input{*storage_->protocol_body, storage_->Input(), storage_->regions,
      ExceptionControlPlan(), *storage_->protocols, storage_->identity.contract};
  input.prepared_control_ = &input.control;
  return input;
}
PhasedParameterSource PhasedBody::ParameterSource() const {
  return {storage_->identity, storage_->target, storage_->callable, storage_->graph, storage_->Input(),
      storage_->regions, Cells(), &ExceptionControlPlan(),
      storage_->protocols ? &*storage_->protocols : nullptr, storage_->signature_invocation_end,
      storage_->aliases ? &*storage_->aliases : nullptr};
}
PhasedParameterPrelude::PhasedParameterPrelude(std::unique_ptr<const PhasedBody::Storage> storage,
    const abc::MethodBody& body, PhasedParameterCertificate certificate)
    : storage_(std::move(storage)), instructions_(body.instructions),
      tries_(body.tries), handlers_(body.handlers), certificate_(std::move(certificate)) {}
PhasedParameterPrelude::~PhasedParameterPrelude() = default;
PhasedParameterSource PhasedParameterPrelude::Source() const {
  return {storage_->identity, storage_->target, storage_->callable, storage_->graph, storage_->Input(),
      storage_->regions, storage_->cells ? &*storage_->cells : nullptr,
      nullptr, nullptr, storage_->signature_invocation_end,
      storage_->aliases ? &*storage_->aliases : nullptr};
}
bool PhasedParameterPrelude::Matches(const abc::MethodBody& body, const abc::FrameLayout& frame) const {
  const auto same = [](auto input, const auto& owned) {
    return input.data() == owned.data() && input.size() == owned.size();
  };
  return storage_->frame == frame && same(instructions_, body.instructions) &&
      same(tries_, body.tries) && same(handlers_, body.handlers);
}
std::variant<std::uint64_t, ExceptionControlError> PhasedBody::RetryLexicalScope(
    const abc::MethodBody& body, LexicalScopeDemand scope) {
  using Error = ExceptionControlError;
  try {
    if (continuation_)
      return Error::kStructure;

    const auto* protocols = storage_->protocols ? &*storage_->protocols : nullptr;
    const auto& original = protocols && storage_->protocol_body ? *storage_->protocol_body : body;
    auto result = BuildExceptionControl(original, storage_->graph, storage_->Input(), storage_->regions,
        protocols, storage_->control.continuations, storage_->control.single_pass, TryExitMode::kLexical, scope);
    if (const auto* error = std::get_if<Error>(&result)) return *error;
    auto* control = std::get_if<ExceptionControl>(&result);
    if (!control) return Error::kStructure;
    continuation_ = std::make_unique<ContinuationRetry>(ContinuationRetry{std::move(*control)});
    return std::uint64_t{0};
  } catch (PhasedMethodError error) {
    return error == PhasedMethodError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, ForOfPlacementFailure> PhasedBody::RetryIteratorContinuation(
    const abc::MethodBody& body, const TreeCensusFailure& activation) {
  using E = ForOfPlacementError;
  try {
    if (continuation_ || !storage_->protocols) return ForOfPlacementFailure{E::kActivation, {}, {}, activation};

    const auto& original = storage_->protocol_body ? *storage_->protocol_body : body;
    auto result = ProveIteratorContinuations(original, storage_->graph, storage_->Input(), storage_->regions,
        *storage_->protocols, storage_->control, activation);
    if (const auto* f = std::get_if<ForOfPlacementFailure>(&result)) return *f;
    auto proof = std::get<IteratorContinuationProof>(std::move(result));
    auto shared = std::make_shared<IteratorContinuationProof>(std::move(proof));
    auto planned = BuildExceptionControl(original, storage_->graph, storage_->Input(), storage_->regions, &*storage_->protocols, shared,storage_->control.single_pass);
    if (!std::holds_alternative<ExceptionControl>(planned)) {
      const auto kind = std::visit([](const auto& f) {
        using T = std::decay_t<decltype(f)>;
        if constexpr (std::is_same_v<T,ExceptionControl>) return E::kCorrespondence;
        else {
          const auto e = [&] { if constexpr(std::is_enum_v<T>) return f; else return f.kind; }();
          return e == ExceptionControlError::kResourceLimit ? E::kResourceLimit :
              e == ExceptionControlError::kWorkLimit ? E::kWorkLimit : E::kContinuation;
        }
      }, planned);
      return ForOfPlacementFailure{kind, {}, {}, activation};
    }
    auto control = std::get<ExceptionControl>(std::move(planned));
    continuation_ = std::make_unique<ContinuationRetry>(ContinuationRetry{std::move(control)});
    return std::uint64_t{0};
  } catch (PhasedMethodError e) {
    return ForOfPlacementFailure{e == PhasedMethodError::kWorkLimit ? E::kWorkLimit : E::kResourceLimit, {}, {}, activation};
  } catch (const std::bad_alloc&) { return ForOfPlacementFailure{E::kResourceLimit, {}, {}, activation};
  } catch (const std::length_error&) { return ForOfPlacementFailure{E::kResourceLimit, {}, {}, activation}; }
}

std::variant<PhasedBody, PhasedMethodError, PhasedInputFailure, PhasedFlowFailure, PhasedModuleFailure,
    PhasedImportFailure, PhasedControlFailure, std::shared_ptr<PhasedParameterPrelude>> PhasedBody::Build(
    const FunctionContext& context, const abc::MethodBody& body,
    const PhasedModuleBinding* binding, analysis::CapturedValues capture_mode,
    analysis::ClosureWrites writes, std::span<const analysis::AwaitSite> awaits,
    std::span<const abc::CodeOffset> source_pcs, std::span<const analysis::YieldSite> yields,
    std::span<const analysis::LanguageLoadFact> initialized_modules, const ModuleSlotSet* entry_modules,
    std::span<const analysis::PatternSite> patterns,
    analysis::EnvironmentCarryMode carry, IteratorSurface iterator_surface,
    LexicalBindingMode lexical_bindings, analysis::SendableSlotInputs sendable_slots,
    analysis::EntryFrameCount entry_frames, std::optional<abc::CodeOffset> generator_invocation_end,
    std::span<const analysis::PrivateFieldSite> private_fields, bool allow_caller_cleanup,
    bool prepare_parameter_prelude, ConstructorReturnRetry* constructor_returns,
    const ArrayRestStoreGap* raw_rest, analysis::LexicalAllocationFailures lexical_allocations,
    PhasedSignatureInput signature) {
  MethodPerformanceScope performance(MethodPhase::kPrepare);
  using namespace analysis;
  try {
    if (!IsSourceContract(context.Identity().contract)) return Error::kContract;

    const auto frame = context.Frame();
    const bool ordinary_generator = generator_invocation_end && !IsGeneratorCallable(context.Callable());
    if (generator_invocation_end && source_pcs.empty()) return Error::kInput;
    if (ordinary_generator) {
      const auto* method = context.ClassContext();
      if (!method || !method->MayHavePrivateGeneratorBody() || !awaits.empty() || source_pcs.empty())
        return Error::kInput;
    }
    const bool generator_body = IsGeneratorCallable(context.Callable()) || generator_invocation_end.has_value();
    // Normalized suspension facts come from the same file owner's completion
    // normalization, not from opcode resemblance or provenance alone.
    // Array-pattern folding rebases any callable kind's body.
    if ((!source_pcs.empty() || !awaits.empty() || !yields.empty()) &&
        ((!IsAsyncCallable(context.Callable()) && !generator_body && patterns.empty()) ||
         source_pcs.size() != body.instructions.size())) return Error::kInput;
    if ((!awaits.empty() && !IsAsyncCallable(context.Callable())) ||
        (!yields.empty() && !generator_body)) return Error::kInput;
    for (const auto& yield : yields) {
      const auto execution = IsAsyncCallable(context.Callable()) ? YieldExecution::kAsynchronous : YieldExecution::kSynchronous;
      if (yield.origin.execution != execution) return Error::kInput;
    }
    // The caller binds original bytecode occurrences. Suspension/array
    // normalization may change working coordinates but not their class owner.
    std::vector<PrivateFieldSite> projected_fields;
    if (!private_fields.empty()) {
      const auto owner = context.PrivateFieldOwner();
      if (!owner) return Error::kInput;
      if (!source_pcs.empty()) {
        for (std::size_t i = 1; i < source_pcs.size(); ++i) {
          if (source_pcs[i] <= source_pcs[i - 1]) return Error::kInput;
        }
        projected_fields.reserve(private_fields.size());
      }
      for (const auto& field : private_fields) {
        if (field.action == PrivateFieldAction::kDefine ||
            *owner != std::pair{field.field.creator, field.field.creation}) return Error::kInput;
        if (source_pcs.empty()) continue;
        const auto original = std::ranges::lower_bound(source_pcs, field.pc, [&](auto left, auto right) {
          return left < right;
        });
        if (original == source_pcs.end() || *original != field.pc) return Error::kInput;
        auto& projected = projected_fields.emplace_back(field);
        projected.pc = body.instructions[original - source_pcs.begin()].offset;
      }
    }
    const bool remapped_fields = !projected_fields.empty();
    if (constructor_returns && (!constructor_returns->unpublished_flow ||
        constructor_returns->unpublished_flow.use_count() != 1 ||
        context.Callable() != CallableKind::kDerivedConstructor)) return Error::kInput;
    auto flow_result = constructor_returns
        ? ExceptionFlowResult{std::move(*constructor_returns->unpublished_flow)}
        : BuildExceptionFlow(body, context.Identity().profile,
        frame.registers, awaits, &frame, yields, patterns,
        PrivateNameUse::kRejectUnproved, nullptr,
        remapped_fields ? std::span<const PrivateFieldSite>{projected_fields} : private_fields, signature.installations,
        lexical_allocations);
    std::vector<PrivateFieldSite>{}.swap(projected_fields);
    if (!std::holds_alternative<ExceptionFlow>(flow_result)) {
      return std::visit([&](const auto& failure) -> PhasedFlowFailure {
        using T = std::decay_t<decltype(failure)>;
        if constexpr (std::is_same_v<T, ExceptionFlow>) {
          // Not visited: keeps the success graph out of the failure envelope.
          throw Error::kInput;
        } else {
          PhasedFlowFailure result{PhaseError(failure, Error::kInput), failure, context.Target(), {}, {}};
          // Quota/whole-input failures own no instruction, including PC zero.
          if (result.kind == Error::kResourceLimit || result.kind == Error::kWorkLimit) return result;
          abc::CodeOffset pc;
          if constexpr (requires { failure.pc; }) pc = failure.pc;
          else pc = failure.offset;
          const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
              [](const auto& site, auto target) { return site.offset < target; });
          if (at != body.instructions.end() && at->offset == pc) {
            result.working_pc = pc;
            const auto i = static_cast<std::size_t>(at - body.instructions.begin());
            if (source_pcs.empty()) result.pc = pc;
            else if (i < source_pcs.size()) result.pc = source_pcs[i];
          }
          return result;
        }
      }, flow_result);
    }
    auto lifted = std::get<ExceptionFlow>(std::move(flow_result));
    if (constructor_returns) {
      if (lifted.frame != std::optional{frame} || lifted.instructions.size() != body.instructions.size())
        return Error::kInput;
      for (const auto& port : constructor_returns->ports) {
        if (port.guard.value >= lifted.nodes.size() || port.completion.value >= lifted.nodes.size())
          return Error::kInput;
        auto& guard = lifted.nodes[port.guard.value];
        const auto& completion = lifted.nodes[port.completion.value];
        auto& instruction = lifted.instructions[guard.instruction.value];
        const auto* check = std::get_if<SuperCheck>(&instruction.operation);
        if (!check || check->kind != SuperCheckKind::kRequireInitialized ||
            guard.phase != ExceptionPhase::kBefore || completion.phase != ExceptionPhase::kBefore ||
            !std::holds_alternative<ReturnOperation>(lifted.instructions[completion.instruction.value].operation) ||
            !guard.exception || guard.exception->target != std::optional{port.original} ||
            guard.exception->completion != ExceptionalCompletion::kMayThrow || guard.successor_count != 2)
          return Error::kInput;
        const auto edges = std::span(guard.successors).first(guard.successor_count);
        const auto normal = std::ranges::find(edges, ExceptionArcKind::kNormal, &ExceptionArc::kind);
        const auto raised = std::ranges::find(edges, ExceptionArcKind::kException, &ExceptionArc::kind);
        if (normal == edges.end() || raised == edges.end()) return Error::kInput;
        // Its failed check becomes the native constructor's abrupt completion
        // on return. Keep the instruction as a receiver proof anchor; the
        // constructor's later projection owns the mandatory bare return.
        guard.successors[0] = *normal;
        guard.successor_count = 1;
        guard.exception.reset();
        instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
      }
      // File preparation already paid for the unchanged topology on attempt one.
      lifted.work_units = 0;
    }
    auto module_storage = ModuleStorage::kUnproved;
    const auto method_position = context.Position().value;
    if (binding && method_position < binding->index.methods.size()) {
      const auto& method = binding->index.methods[method_position];
      if (method.offset == context.Target())
        module_storage = binding->record.Storage(binding->file, method.owner_offset);
    }
    bool hole_marker = false, named_guard = false;
    for(std::size_t i=0;i<lifted.instructions.size();++i) {
      const auto& instruction=lifted.instructions[i];
      if (ordinary_generator && RequiresHomeObject(instruction.operation)) {
        // The private generator is not a method and has no lexical super.
        // Keep this member as the same typed input gap until that binding can
        // be represented without changing reference or argument evaluation.
        PhasedFlowFailure result{Error::kInput,
            SemanticFailure{SemanticError::kUnnormalizedGeneratorEntry, source_pcs[i]},
            context.Target(), source_pcs[i], instruction.pc};
        return result;
      }
      hole_marker |= std::holds_alternative<LoadHole>(instruction.operation);
      named_guard |= AccumulatorGuard(std::get_if<HoleGuard>(&instruction.operation));
      if (const auto* load = std::get_if<ModuleLoad>(&instruction.operation);
          load && (load->domain == ModuleDomain::kSendable || context.ModuleDomain() == ModuleDomain::kSendable)) {
        if (SendableOutput(context.Identity().contract) != SendableOutputPolicy::kArkDirectiveV1)
          return PhasedFlowFailure{Error::kInput, SemanticFailure{SemanticError::kUnsupportedInstruction, instruction.pc},
              context.Target(), source_pcs.empty() ? instruction.pc : source_pcs[i], instruction.pc};
        if (!CanProjectModuleRead(context.Identity().profile, context.ModuleDomain(),
            load->space, load->domain, module_storage) &&
            !AssumesStableImport(context.Identity().profile, context.Identity().contract, context.ModuleDomain(),
                load->space, load->domain, load->loading, module_storage))
          return Error::kModules;
      }
    }
    for (std::size_t i = 0; i < source_pcs.size(); ++i) {
      if (i && !remapped_fields && source_pcs[i] <= source_pcs[i - 1]) return Error::kInput;
      lifted.instructions[i].origin = source_pcs[i];
    }
    const auto build_ssa = [&](const ExceptionFlow& phases) {
      auto result = PhaseResult<ExceptionSsa>(ExceptionSsa::Build(phases, frame.registers), Error::kSsa);
      return result;
    };
    std::optional<ExceptionSsa> ssa_value{build_ssa(lifted)};
    std::optional<ExceptionValueFlow> original_values;
    if (hole_marker && named_guard && RefineNamedTdz(lifted, *ssa_value, original_values)) {
      ssa_value.reset();
      ssa_value.emplace(build_ssa(lifted));
    }
    auto working_flow = std::make_shared<ExceptionFlow>(std::move(lifted));
    const auto& flow = *working_flow;
    auto ssa_owner = std::make_shared<const ExceptionSsa>(std::move(*ssa_value));
    const auto release_original_values = [&] {
      if (original_values) {
        original_values.reset();
      }
    };
    std::shared_ptr<ConditionalFrameBinding> conditional_binding_join;
    std::shared_ptr<PhasedOmissionRefusal> frame_omission_refusal;
    std::optional<CapturedDepth> physical_sendable_class_ancestor;
    const auto prepare_environments = [&]() -> std::variant<EnvironmentFlow, PhasedFlowFailure> {
      const auto& ssa = *ssa_owner;
      std::shared_ptr<const EnvironmentDemand> unresolved_demand;
      auto environment_result = AnalyzeExceptionEnvironments(flow,
          entry_frames, unresolved_demand);
      if (const auto* failed =
              std::get_if<EnvironmentFlowFailure>(&environment_result)) {
        PhasedFlowFailure failure{PhaseError(*failed, Error::kEnvironment),
                                  *failed, context.Target(), failed->offset,
                                  failed->offset};
        const auto original = std::lower_bound(
            flow.instructions.begin(), flow.instructions.end(), failed->offset,
            [](const auto& i, auto pc) { return i.pc < pc; });
        if (original != flow.instructions.end() && original->pc == failed->offset)
          failure.pc = original->origin.value_or(failed->offset);
        if (failed->kind != EnvironmentFlowError::kAmbiguousJoin) return failure;
        // Legacy-first, typed admission. All physical definitions and original
        // exceptional ports remain in the owner-held, independently replayed
        // proof.
        constexpr auto renewal_resources = kSourceResourceFailures == ResourceFailureScope::kExcluded
            ? EnvironmentRenewalResources::kExcluded : EnvironmentRenewalResources::kObservable;
        // A renewal refusal can identify the offending slot access after
        // the original depth analysis stopped at an ambiguous loop join.
        // Preserve the original join in the cause and publish the leaf's
        // working and original locations only for a real lexical operation.
        const auto locate_slot = [&](const EnvironmentRenewalFailure& error) {
          if (error.kind != EnvironmentRenewalError::kSlotMap) return;
          const auto site = std::ranges::lower_bound(flow.instructions, error.pc, {}, &SemanticInstruction::pc);
          if (site == flow.instructions.end() || site->pc != error.pc ||
              (!std::holds_alternative<LexicalLoad>(site->operation) &&
               !std::holds_alternative<LexicalStore>(site->operation))) return;
          failure.working_pc = site->pc;
          failure.pc = site->origin.value_or(site->pc);
        };
        auto renewed = ProveEnvironmentRenewal(flow, ssa, renewal_resources, std::move(unresolved_demand));
        const auto* renewed_proof = std::get_if<EnvironmentRenewal>(&renewed);

        if (const auto* error =
                std::get_if<EnvironmentRenewalFailure>(&renewed)) {
          failure.renewal = *error;
          locate_slot(*error);
          // An unchanged flow/SSA can lend its raw facts to frame selection.
          // This scratch scope accounts for the table while importing values.
          auto values = std::move(original_values);
          original_values.reset();

          if (const auto& join = error->frame_join) {
            const auto& where = flow.instructions[flow.nodes[join->phase.value].instruction.value];
            failure.pc = where.origin.value_or(where.pc);
            failure.working_pc = where.pc;
            // Import the original scalar operations and frame selectors together
            // without granting any source binding or lexical value-domain premise.
            if (!values) values = BuildUnboundExceptionValues(flow, ssa);
            if (values) {
              const FramedValueInput framed{flow, ssa, *values, frame, join->frames};
              auto imported = BuildFramedValues(framed);
              if (auto* projected = std::get_if<FramedValueProgram>(&imported)) {
                if (binding) {
                  // The unbound value facts remain live with the projected
                  // graph while the close relation is checked.
                  bool terminal_scope_exit = false;
                  std::vector<FrameCloseArrival> other_close_arrivals;
                  try {
                    auto arrivals = CloseArrivals(body, *binding, context.Target(),
                        context.Identity().contract, framed, *projected, join->phase);

                    if (arrivals) {
                      failure.frame_close_arrivals = std::move(arrivals->arrivals);
                      other_close_arrivals = std::move(arrivals->other_arrivals);
                      terminal_scope_exit = arrivals->terminal_scope_exit;
                    }
                  } catch (Error error) {
                    if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
                  }
                  const bool partial = lexical_bindings == LexicalBindingMode::kPartialMember &&
                      context.ClassContext() && !context.ClassContext()->Constructor() && failure.pc;
                  const bool partial_closure = lexical_bindings == LexicalBindingMode::kPartialClosure;
                  const bool check_exact_reads = lexical_bindings == LexicalBindingMode::kStrict && failure.pc;
                  if (!failure.frame_close_arrivals.empty() || partial || partial_closure || check_exact_reads) {
                    try {
                      std::optional<FrameReadArrivals> reads;
                      const bool module_scope = (partial || partial_closure) && entry_frames.coverage == EntryFrameCoverage::kModuleChain;
                      auto* capture_gap = partial_closure || module_scope ? &failure.capture_gap : nullptr;
                      std::vector<EnvironmentFrameEdge> renewal_arrivals;
                      auto* renewal_input = partial && module_scope ? &renewal_arrivals : nullptr;
                      const MethodConstants constants(binding->file, binding->header, binding->index, context.Target());
                      auto candidate = failure.frame_close_arrivals.empty()
                          ? SelectFrameReads(framed, constants, join->phase, reads.emplace(),
                              failure.frame_binding_refusal, capture_gap, entry_frames, renewal_input)
                          : BindCloseArrivals(framed, failure.frame_close_arrivals,
                                              failure.frame_binding_refusal);
                      if (!candidate && failure.frame_binding_refusal &&
                          !failure.frame_close_arrivals.empty() && !other_close_arrivals.empty()) {
                        // The other handlers borrow the same checked close outcomes. Keep the
                        // union only if the representative analysis verifies the whole method.
                        auto combined = MergeCloseArrivals(failure.frame_close_arrivals,
                            other_close_arrivals);
                        std::optional<FrameBindingRefusal> combined_refusal;
                        candidate = BindCloseArrivals(framed, combined, combined_refusal);
                        if (candidate) {
                          failure.frame_close_arrivals = std::move(combined);
                          failure.frame_binding_refusal.reset();
                          terminal_scope_exit = false;
                        }
                      }
                      if (!candidate && !reads && failure.frame_binding_refusal && partial) {
                        // The close-only view can miss a handler reached by both
                        // iterator completion and ordinary abrupt evaluation.
                        // Keep the complete arrival partition for source validation.
                        std::optional<FrameBindingRefusal> alternate_refusal;
                        candidate = SelectFrameReads(framed, constants, join->phase, reads.emplace(),
                            alternate_refusal, module_scope ? capture_gap : nullptr, entry_frames, renewal_input);
                        if (candidate) {
                          failure.frame_binding_refusal.reset();
                          terminal_scope_exit = false;
                        } else reads.reset();
                      }
                      if (!candidate && !reads && failure.frame_binding_refusal && partial_closure && module_scope) {
                        // A close-only view may miss an ordinary throw to the
                        // same handler. Do not redirect any read or store when
                        // the alternate physical cell has no slot.
                        std::optional<FrameBindingRefusal> refusal;
                        std::optional<PhasedCaptureGap> gap;
                        FrameReadArrivals alternative;
                        auto ordinary = SelectFrameReads(framed, constants, join->phase, alternative,
                            refusal, &gap, entry_frames, nullptr);
                        if (ordinary && gap && MeasuredClosureSlotGap(*gap, context.Target(), entry_frames.coverage)) {
                          candidate = std::move(ordinary);
                          reads.emplace(std::move(alternative));
                          failure.capture_gap = std::move(gap);
                          failure.frame_binding_refusal.reset();
                          terminal_scope_exit = false;
                        }
                      }
                      // A closure may retain the same verified ordinary
                      // binding view as a class member when the physical
                      // alternatives are traced to iterator close or a
                      // measured slot-range violation. Keep that physical
                      // obligation attached to the published interpretation.
                      const bool out_of_range_read = candidate && capture_gap && *capture_gap &&
                          (*capture_gap)->slot_range.has_value();
                      const bool partial_binding = partial ||
                          (partial_closure && (!failure.frame_close_arrivals.empty() || out_of_range_read));
                      // Closure and strict families carry alternate reads to
                      // source verification, where their physical cells are bound.
                      // A class prepared for capture requirements may not yet have
                      // its creator's module seal. Keep the close partition pending
                      // so the bound family can prove the actual frame selection.
                      const auto pending_closure = [&] {
                        if (!candidate || !context.CreationSite() || context.HasClassCaptureRoot() ||
                            context.Identity().contract != SourceContract::kLanguageSourceV10 ||
                            !IsArrowCallable(context.Callable())) return false;
                        const auto position = context.Position().value;
                        if (position >= binding->index.methods.size()) return false;
                        const auto& method = binding->index.methods[position];
                        return method.offset == context.Target() &&
                            binding->record.OrdinarySynchronous(binding->file, method.owner_offset) &&
                            ReadOnlyCloseContinuation(flow, failure.frame_close_arrivals, framed.frames->Observations());
                      };
                      const bool pending_close = check_exact_reads && !reads && !failure.frame_close_arrivals.empty() &&
                          (context.ClassContext() || pending_closure());
                      const bool selected_reads = (check_exact_reads || partial_closure) && reads && !reads->reads.empty();
                      // The terminal proof covers the physical cleanup on every
                      // close failure. Keep it conditional until the final tree
                      // verifies the iterator and the sealed entry chain.
                      const bool terminal_binding = terminal_scope_exit &&
                          entry_frames.coverage == EntryFrameCoverage::kModuleChain;
                      const bool bind = partial_binding || selected_reads || pending_close || terminal_binding ||
                          lexical_bindings == LexicalBindingMode::kDraft;
                      if (candidate && !bind)
                        failure.frame_bindings = std::make_shared<const ExceptionBindingView>(std::move(*candidate));
                      if (candidate && (!bind || (partial_closure && !reads)) &&
                          context.CreationSite() && !context.ClassContext()) {
                        // Record physical close selections before publishing
                        // either the fallback refusal or the ordinary body.
                        // The creator family will resolve these capacities.
                        try {
                          const auto& view = bind ? *candidate : *failure.frame_bindings;
                          failure.close_capture_demands = CloseCaptureDemands(framed.flow, view,
                              failure.frame_close_arrivals);
                        } catch (Error error) {
                          if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
                        }
                      }
                      const bool local_partition = !renewal_arrivals.empty();
                      const bool check_closure = check_exact_reads && !local_partition && failure.frame_close_arrivals.empty() &&
                          entry_frames.coverage == EntryFrameCoverage::kKnownPrefix && entry_frames.value == 1 &&
                          binding->shifted_closure_out_of_range;
                      if (!candidate && (partial || partial_closure || check_closure) && !local_partition) {
                        // A rethrow can join handlers whose inputs have
                        // different physical frame tails. Members and
                        // closures both need a checked declaration view;
                        // the original exception arrivals still supply reads.
                        auto proposed = ProposeEnvironmentFrameArrivals(flow);
                        if (auto* partition = std::get_if<RepresentativeFrameArrivals>(&proposed)) {
                          renewal_arrivals = std::move(partition->alternatives);
                        }
                      }
                      if (!candidate && !renewal_arrivals.empty()) {
                        std::vector<FrameWriteAssumption> writes;
                        auto* assumed = partial_closure && context.Identity().contract == SourceContract::kLanguageSourceV10
                            ? &writes : nullptr;
                        const auto publish_projection = [&](EnvironmentFlow&& value,
                            std::optional<FrameReadArrivals> choices, std::optional<PhasedCaptureGap> gap) {
                          auto condition = std::make_shared<ConditionalFrameBinding>(ConditionalFrameBinding{
                              context.Target(), *failure.pc, value.bindings.size(), false, {}, std::move(choices)});
                          if (gap) {
                            condition->approximation_at_join = gap->approximate_from_join;
                            condition->frame_slot_range = gap->slot_range;
                            condition->assumed_writes = std::move(writes);
                            condition->ordinary_frame_approximation = gap->approximate_from_join ? condition->join : gap->pc;
                            condition->frame_reads.reset();
                            failure.capture_gap = std::move(gap);
                          }
                          conditional_binding_join = std::move(condition);
                          environment_result = std::move(value);
                        };
                        const auto admissible = [&](const std::optional<FrameReadArrivals>& choices,
                            const std::optional<PhasedCaptureGap>& gap) {
                          return (choices && (!choices->reads.empty() || module_scope)) || ((partial || module_scope) &&
                              gap && gap->kind == PhasedCaptureGapKind::kFrameSelection);
                        };
                        const auto recover_partition = [&] {
                          // Only declaration inference uses the alternate
                          // view. Replay physical frame choices separately
                          // and retain the original scalar graph for source checks.
                          auto retried = ProveEnvironmentRenewal(flow, ssa, renewal_resources, {}, renewal_arrivals);
                          // A handler-local partition can leave a second depth
                          // conflict on rethrow. Reuse the method-wide frame
                          // constraints once, only for a distinct partition.
                          const auto* conflict = std::get_if<EnvironmentRenewalFailure>(&retried);
                          if (local_partition && conflict && conflict->kind == EnvironmentRenewalError::kException &&
                              renewal_resources == EnvironmentRenewalResources::kExcluded) {
                            auto proposed = ProposeEnvironmentFrameArrivals(flow);
                            auto* global = std::get_if<RepresentativeFrameArrivals>(&proposed);
                            if (global && !global->alternatives.empty() && global->alternatives != renewal_arrivals) {
                              renewal_arrivals = std::move(global->alternatives);
                              retried = ProveEnvironmentRenewal(flow, ssa, renewal_resources, {}, renewal_arrivals);
                            }
                          }
                          if (const auto* refused = std::get_if<EnvironmentRenewalFailure>(&retried)) {
                            // A partition with no renewal events can still
                            // give a stable declaration view. Check it on the
                            // same arcs before replaying physical selections.
                            if ((module_scope || check_closure) && refused->kind == EnvironmentRenewalError::kSourceScope) {
                              auto ordinary = RepresentativeBindings(framed, renewal_arrivals, failure.frame_binding_refusal);
                              if (!ordinary) return;
                              if (check_closure) {
                                // The changed path would read past the class creator's frame.
                                // Preserve the ordinary declaration view as an explicit
                                // approximation at the join, never a proved read or write.
                                if (!ShiftedClosureOutOfRange(framed, renewal_arrivals, body, *binding)) return;
                                auto condition = std::make_shared<ConditionalFrameBinding>(ConditionalFrameBinding{
                                    context.Target(), *failure.pc, ordinary->bindings_.bindings.size(), false, {}, {}});
                                condition->approximation_at_join = true;
                                condition->ordinary_frame_approximation = condition->join;
                                conditional_binding_join = std::move(condition);
                                environment_result = std::move(ordinary->bindings_);
                                return;
                              }
                              std::optional<PhasedCaptureGap> gap;
                              auto choices = ProjectFrameReads(framed, constants, EnvironmentTopologyView{ordinary->bindings_},
                                  renewal_arrivals, {}, entry_frames, gap, binding->lookup_range, assumed);
                              if (!choices && !gap) {
                                FrameReadArrivals reads;
                                if (ReplayFrameReads(framed, constants, *ordinary, renewal_arrivals, reads, &gap,
                                                     FrameReplayGap::kClosureSelection)) {
                                  reads.alternatives = std::move(renewal_arrivals);
                                  choices = std::move(reads);
                                }
                              }
                              if (admissible(choices, gap))
                                publish_projection(std::move(ordinary->bindings_), std::move(choices), std::move(gap));
                            }
                            return;
                          }
                          if (check_closure) return;
                          auto& proof = std::get<EnvironmentRenewal>(retried);
                          auto prepared = carry == EnvironmentCarryMode::kTopologyOnly && !proof.carries.empty()
                              ? EnvironmentRenewalEvidence::PrepareCarry(
                                  working_flow, ssa_owner, std::move(proof))
                              : EnvironmentRenewalEvidence::PrepareConditional(
                                  working_flow, ssa_owner, std::move(proof));
                          auto* checked = std::get_if<EnvironmentRenewalEvidence>(&prepared);
                          if (!checked) return;
                          std::optional<PhasedCaptureGap> gap;
                          auto choices = ProjectRenewedFrameReads(framed, constants, *checked, entry_frames,
                              gap, binding->lookup_range, assumed);
                          if (!admissible(choices, gap)) return;
                          auto projected = checked->CopyTopology();
                          auto* value = std::get_if<EnvironmentFlow>(&projected);
                          if (!value) return;
                          value->renewal = std::make_shared<const EnvironmentRenewalEvidence>(std::move(*checked));
                          publish_projection(std::move(*value), std::move(choices), std::move(gap));
                        };
                        recover_partition();
                      }

                      if (candidate && bind) {
                        if (partial_binding || selected_reads || pending_close || terminal_binding) {
                          auto condition = std::make_shared<ConditionalFrameBinding>(
                              ConditionalFrameBinding{context.Target(), *failure.pc, candidate->Bindings().size(),
                                  // A live choice names each already bound cell directly. The legacy
                                  // close proof instead needs the creator's entire physical chain.
                                  !reads && candidate->CaptureAncestry() == EnvironmentCaptureAncestry::kPreserveChain,
                                  std::move(failure.frame_close_arrivals), std::move(reads), terminal_scope_exit});
                          if (out_of_range_read) {
                            condition->approximation_at_join = (*capture_gap)->approximate_from_join;
                            condition->ordinary_frame_approximation = condition->approximation_at_join
                                ? condition->join : (*capture_gap)->pc;
                            condition->frame_slot_range = (*capture_gap)->slot_range;
                            condition->frame_reads.reset();
                            condition->preserve_ancestry = false;
                          }
                          conditional_binding_join = std::move(condition);
                        }
                        environment_result = std::move(candidate->bindings_);
                      }
                    } catch (Error error) {
                      if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
                    }
                  }
                }
                if (!std::holds_alternative<EnvironmentFlow>(environment_result))
                  failure.framed_values = std::make_shared<const FramedValueProgram>(std::move(*projected));
              }
            }
          }
          if (const auto* draft = std::get_if<EnvironmentFlow>(&environment_result)) {
            if (conditional_binding_join && error->frame_join) {
              if (const auto& physical = error->frame_join->frames) {
                physical_sendable_class_ancestor = ProvePhysicalSendableClassAncestor(*physical, *draft);
              }
              if (IsOmittablePhasedFrame(failure)) {
                // Preserve the already-checked frame omission for this member.
                // The conditional import has no source lifetime proof yet.
                frame_omission_refusal = std::make_shared<PhasedOmissionRefusal>(std::move(failure));
              }
            }
            // Frame discovery ends here. The original flow/SSA and draft binding
            // tables survive; the unbound import and its scratch are released.
          } else {

            // The original frame and SSA identities still match here. Keep
            // the unbound value result for a possible numeric-port retry.
            if (values) {
              original_values = std::move(values);
            }
            return failure;
          }
        } else {
          release_original_values();
          auto proof = std::get<EnvironmentRenewal>(std::move(renewed));
          if (carry == EnvironmentCarryMode::kTopologyOnly && !proof.carries.empty()) {
            auto checked = EnvironmentRenewalEvidence::PrepareCarry(
                working_flow, ssa_owner, std::move(proof));
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&checked)) {
              failure.renewal = *error;
              return failure;
            }
            auto sealed = std::get<EnvironmentRenewalEvidence>(std::move(checked));
            auto evidence = std::make_shared<const EnvironmentRenewalEvidence>(std::move(sealed));
            auto projected = evidence->CopyTopology();
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&projected)) {
              failure.renewal = *error;
              return failure;
            }
            auto value = std::get<EnvironmentFlow>(std::move(projected));
            value.renewal = std::move(evidence);
            environment_result = std::move(value);
          } else {
            auto projected = ProjectRenewedEnvironments(flow, ssa, proof);
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&projected)) {
              failure.renewal = *error;
              return failure;
            }
            auto evidence = std::make_shared<const EnvironmentRenewalEvidence>(
                working_flow, ssa_owner, std::move(proof));
            auto value = std::get<EnvironmentFlow>(std::move(projected));
            value.renewal = std::move(evidence);
            environment_result = std::move(value);
          }
        }
      }
      return std::get<EnvironmentFlow>(std::move(environment_result));
    };
    auto environment_result = prepare_environments();
    std::vector<NumericExceptionPort> inactive_numeric_exceptions;
    if (const auto* refused = std::get_if<PhasedFlowFailure>(&environment_result);
        refused && IsOmittablePhasedFrame(*refused)) {
      // Any successful original binding route keeps its established shape.
      // Only after actual refusal can proved inactive numeric ports change
      // the private working graph and invalidate its register SSA.
      const auto handler = std::get<EnvironmentFlowFailure>(refused->cause).offset;
      try {
        inactive_numeric_exceptions = RefineNumericExceptions(*working_flow, *ssa_owner, handler,
            original_values);
        if (!inactive_numeric_exceptions.empty()) {
          release_original_values();
          ssa_owner.reset();
          auto rebuilt = build_ssa(flow);
          ssa_owner = std::make_shared<const ExceptionSsa>(std::move(rebuilt));
          auto retried = prepare_environments();
          if (std::holds_alternative<EnvironmentFlow>(retried)) environment_result = std::move(retried);
        }
      } catch (Error error) {
        if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
        return std::move(*refused);
      }
    }
    if (auto* failed = std::get_if<PhasedFlowFailure>(&environment_result)) return std::move(*failed);
    release_original_values();
    auto flow_owner = std::move(working_flow);
    const auto& ssa = *ssa_owner;
    auto environments = std::get<EnvironmentFlow>(std::move(environment_result));

    std::vector<LanguageLoadFact> initialized(initialized_modules.begin(), initialized_modules.end());
    if (context.IsModuleEntry()) {
      // The module entry owns its record's bindings: nothing is initialized at
      // its start, and its own stores initialize later local loads.
      if (!initialized.empty()) return Error::kModules;
      auto proved = ProveEntryModuleLoads(flow);
      if (const auto* error = std::get_if<ModuleInitializationError>(&proved))
        return *error == ModuleInitializationError::kWorkLimit ? Error::kWorkLimit :
            *error == ModuleInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kModules;
      initialized = std::get<std::vector<LanguageLoadFact>>(std::move(proved));
    }
    const auto module_reads = binding ? binding->record.ExternalReadPolicy(binding->file, binding->record.record())
                                      : ModuleReadPolicy::kExact;
    auto receiver = FrameReceiver::kUnknown;
    switch (context.Callable()) {
      case CallableKind::kFunction:
      case CallableKind::kMethod:
      case CallableKind::kBaseConstructor:
      case CallableKind::kAsyncFunction:
      case CallableKind::kAsyncMethod:
      case CallableKind::kGenerator:
      case CallableKind::kGeneratorMethod:
      case CallableKind::kAsyncGenerator:
        receiver = FrameReceiver::kInitialized;
        break;
      case CallableKind::kArrow:
      case CallableKind::kAsyncArrow:
      case CallableKind::kDerivedConstructor:
        break;
    }
    bool lexical_reads = false;
    std::optional<std::uint16_t> module_slots;
    bool multiple_heads = false;
    for (const auto& instruction : flow.instructions) {
      lexical_reads |= std::holds_alternative<LexicalLoad>(instruction.operation);
      if (const auto* allocation = std::get_if<PushSendableEnvironment>(&instruction.operation)) {
        multiple_heads |= module_slots.has_value();
        module_slots = allocation->slots;
      }
      // An entry premise cannot cover a receiver-changing super protocol.
      // Async await here is owner-normalized and restores this same frame;
      // raw suspend/resume is not admitted by the common semantic importer.
      // Pinned runtime: RuntimeStubs::SaveFrameToContext saves This/Method;
      // interpreter-inl.cpp restores state->thisObj/function on resume.
      if ((std::holds_alternative<SuperForward>(instruction.operation) || std::holds_alternative<SuperRange>(instruction.operation) ||
          std::holds_alternative<SuperSpread>(instruction.operation))) receiver = FrameReceiver::kUnknown;
    }
    // The module creates its own head. A unique capacity admits only guarded
    // load facts here. Publication still requires the exact environment,
    // class-store census and guard correspondence in the working graph.
    if (context.IsModuleEntry() && !multiple_heads) sendable_slots.class_slots = module_slots;
    sendable_slots.initialized_receiver = context.InitializerSite() ? context.InitializerSite()->sendable_receiver : std::nullopt;
    if (sendable_slots.initialized_receiver && receiver != FrameReceiver::kInitialized) return Error::kValues;
    auto modules = PhaseResult<ExceptionModules>(ProveExceptionModules(flow, ssa, initialized, module_reads, sendable_slots), Error::kValues);

    std::optional<ExceptionLocals> locals;
    if (lexical_reads) {
      locals = PhaseResult<ExceptionLocals>(ProveExceptionLocals(flow, environments, {}, writes), Error::kValues);

    }
    std::optional<ExceptionCaptures> captures;
    if (capture_mode == CapturedValues::kLanguage) {
      captures = PhaseResult<ExceptionCaptures>(PlanExceptionCaptures(flow, environments), Error::kValues);

    } else if (capture_mode != CapturedValues::kReject) return Error::kValues;
    auto loads = std::move(modules.loads);
    const auto additional_loads = (locals ? locals->loads.size() : 0) + (captures ? captures->loads.size() : 0);
    if (additional_loads > loads.capacity() - loads.size()) {
      const auto old_capacity = loads.capacity();
      const auto total = loads.size() + additional_loads;
      loads.reserve(total);
    }
    if (locals) loads.insert(loads.end(), locals->loads.begin(), locals->loads.end());
    if (captures) loads.insert(loads.end(), captures->loads.begin(), captures->loads.end());
    const auto frame_locals = FreshFrameLocals(context.Identity().profile);
    const auto entries = FrameEntryFacts(ssa.Values(), frame.locals, frame_locals);
    // Guarded module facts apply to the certified pair, never the raw load.
    // Preserve its source correspondence below before any evaluation/publication.
    // Local load facts require completed-store dominance. EVERY store is
    // validated below, including exceptional paths; these are not assumptions
    // about default undefined initialization. Conditional captured loads retain
    // their original occurrences in FilePhasedFunction; each parent must bind
    // them to initialized cells and complete-family writes close that premise.
    const auto globals = binding && context.Position().value < binding->index.methods.size() &&
        binding->index.methods[context.Position().value].owner_offset == binding->record.record() &&
        binding->record.Attributes(binding->file, binding->record.record()) &&
        !binding->record.ForOwner(binding->file, binding->record.record()) && GlobalScripts(context.Identity().contract)
        ? GlobalReadValues::kLanguage : GlobalReadValues::kUnknown;
    const auto build_values = [&](ExceptionThrowRefinement refinement) {
      const bool owner = refinement == ExceptionThrowRefinement::kGuardedCatchPayload;
      return ExceptionValueFlow::Build(flow, ssa, entries,
          kSourcePendingExceptions, loads, {}, kSourceCallResults, receiver, kSourceArithmetic,
          refinement, globals, owner ? flow_owner : nullptr, owner ? ssa_owner : nullptr);
    };
    std::optional<ExceptionControlRegionFailure> retry;
    for (;;) {
      auto values = PhaseResult<ExceptionValueFlow>(build_values(environments.renewal || retry
          ? ExceptionThrowRefinement::kGuardedCatchPayload : ExceptionThrowRefinement::kNone),
          Error::kValues);

      VerifyNumericExceptions(flow, ssa, environments, values, inactive_numeric_exceptions);
      const auto arguments = frame.extra_arguments ? std::optional{ArgumentFrameFact{frame}} : std::nullopt;
      const auto verify_inputs = [&] {
        return VerifyExceptionInputs(flow, ssa, environments, values,
            arguments ? &*arguments : nullptr, ExceptionInputDomain::kHoleTransport, initialized);
      };
      auto verified = verify_inputs();
      std::optional<PhasedInputFailure> input_gap;
      // Transport verification allows Hole. Source evaluation requires a used
      // catch binding to be a language value, including when carried by a phi.
      const auto needs_refinement = [&] {
        if (values.GuardedPayloads()) return false;
        if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified))
          return failure->kind == ExceptionInputError::kInternalValue;
        if (body.tries.empty()) return false;
        const auto hole_catch = [&](const auto& use) {
          const auto id = use.value.value;
          if (!values.Facts()[id].Contains(VmValueKind::kHole)) return false;
          const auto* written = std::get_if<InstructionValue>(&ssa.Values()[id].origin);
          return written && flow.nodes[written->instruction.value].phase == ExceptionPhase::kCatch;
        };
        return std::ranges::any_of(ssa.AllReads(), hole_catch) || std::ranges::any_of(ssa.AllInputs(), hole_catch);
      };
      if (needs_refinement()) {
        // Preserve every successful plan. A caught explicit throw may carry a
        // branch-proven subset of its unrefined SSA domain; never upgrade loads,
        // pending external exceptions, or the value's other uses globally.
        if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified)) {
          input_gap = PhasedInputFailure{*failure, failure->pc};
        }
        auto refined = PhaseResult<ExceptionValueFlow>(
            build_values(ExceptionThrowRefinement::kGuardedNonHole), Error::kValues);

        values = std::move(refined);
        verified = verify_inputs();
      }
      if (needs_refinement()) {
        // The small throw proof can miss a guarded exception on a loop lap or
        // after a phi. Hand off the activation-safe proof with the imported IR.
        auto current = build_values(ExceptionThrowRefinement::kGuardedCatchPayload);
        if (const auto* error = std::get_if<ValueFlowFailure>(&current)) {
          if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified); error->throw_domain && failure) {
            auto cause = *failure; cause.throw_domain = error->throw_domain;
            const auto working = cause.pc;
            if (cause.node && cause.node->value < flow.nodes.size()) {
              const auto instruction = flow.nodes[cause.node->value].instruction;
              if (instruction.value < flow.instructions.size())
                cause.pc = flow.instructions[instruction.value].origin.value_or(working);
            }
            return PhasedInputFailure{cause, working};
          }
          return PhaseError(*error, Error::kValues);
        }
        values = std::get<ExceptionValueFlow>(std::move(current));
        verified = verify_inputs();
      }
      if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified)) {
        auto original = *failure;
        if (original.node && original.node->value < flow.nodes.size()) {
          const auto site = flow.nodes[original.node->value].instruction;
          if (site.value < flow.instructions.size())
            original.pc = flow.instructions[site.value].origin.value_or(original.pc);
        }
        return PhasedInputFailure{original, failure->pc};
      }
      auto proof = std::get<ExceptionInputProof>(std::move(verified));
      proof.module_reads = module_reads;
      const PhasedValueInput input{flow, ssa, environments, values, proof, frame, frame_locals};
      analysis::detail::PhasedMethodImport built_import(input);
      if (const auto* failure = built_import.Failure()) {
        auto original = *failure;
        // Import PCs belong to the working body. A creation PC is never a
        // substitute for a failed child site, including site-less quota errors.
        if (failure->pc) {
          for (const auto& instruction : flow.instructions) {
            if (instruction.pc == *failure->pc) {
              original.pc = instruction.origin.value_or(instruction.pc);
              break;
            }
          }
        }
        return PhasedImportFailure{PhaseError(*failure, Error::kImport), original,
            context.Target(), failure->pc};
      }
      const auto& imported = built_import.Values();

      auto classes = PhaseResult<PhasedClassSites>(
          BuildPhasedClassSites(imported.graph),
          Error::kValues);
      bool needs_cells = false;
      bool needs_sendable_environment = false;
      for (const auto& op : imported.graph.ops) {
        needs_cells |= std::holds_alternative<ValueEnvironmentPush>(op.operation) ||
            std::holds_alternative<ValueEnvironmentPop>(op.operation) ||
            std::holds_alternative<ValueLexicalLoad>(op.operation) ||
            std::holds_alternative<ValueLexicalStore>(op.operation) ||
            CapturesEnvironment(op.operation);
        if (op.life == ValueLife::kLive && !needs_sendable_environment) {
          const auto* creation = std::get_if<ValueClassCreation>(&op.operation);
          needs_sendable_environment = (creation && creation->kind == abc::ClassKind::kSendable) ||
              std::holds_alternative<PushSendableEnvironment>(op.operation) ||
              std::holds_alternative<SendableLoad>(op.operation) ||
              std::holds_alternative<SendableStore>(op.operation);
        }
      }
      std::shared_ptr<const ValueEnvironments> sendable_environments;
      if (needs_sendable_environment) {
        auto topology = PhaseResult<ValueEnvironments>(BuildPhasedSendableEnvironments(
            imported.graph), Error::kEnvironment);
        sendable_environments = std::make_shared<const ValueEnvironments>(std::move(topology));
      }
      std::optional<ValueEnvironments> cell_environments;
      std::optional<CellPlan> cells;
      if (needs_cells || signature.retained_captures) {
        // Keep working IDs with their owner. Original phase EnvironmentIds are
        // a separate namespace; capture rebasing must use allocation provenance.
        cell_environments = PhaseResult<ValueEnvironments>(BuildPhasedValueEnvironments(
            imported.graph), Error::kEnvironment);

        cells = PhaseResult<CellPlan>(BuildPhasedCellPlan(imported.graph, *cell_environments), Error::kCells);

      }
      std::optional<ModuleGuards> guards;
      std::optional<ModuleAliases> aliases;
      if (!modules.reads.empty() || std::any_of(imported.graph.ops.begin(), imported.graph.ops.end(),
          [&](const auto& op) { return op.life == ValueLife::kLive &&
              std::holds_alternative<ValueModuleWrite>(op.operation); })) {
        auto guarded = BuildPhasedModuleGuards(input, imported.graph);
        if (const auto* failure = std::get_if<ModuleGuardError>(&guarded))
          return PhasedModuleFailure{PhaseError(*failure, Error::kImport), *failure};
        guards = std::get<ModuleGuards>(std::move(guarded));

        if (binding) {
          const auto position = context.Position().value;
          if (position >= binding->index.methods.size()) return Error::kModules;
          const auto& method = binding->index.methods[position];
          if (method.offset != context.Target() || method.owner_offset != binding->record.record())
            return Error::kModules;
          const PhasedModuleInput selected{context.Identity(), method.offset, method.owner_offset,
              input, imported.graph, *guards, entry_modules, context.IsModuleEntry()};
          auto bound = BindPhasedModuleAliases(binding->file, binding->header,
              binding->index, selected, binding->record, binding->owner, {});
          if (const auto* failure = std::get_if<ModuleAliasFailure>(&bound))
            return PhasedModuleFailure{PhaseError(*failure, Error::kModules), *failure};
          aliases = std::get<ModuleAliases>(std::move(bound));

        }
      }
      auto planned_regions = BuildExceptionPlan(body, imported.graph, input);
      if (const auto* failure=std::get_if<ExceptionPlanFailure>(&planned_regions)) {
        std::optional<abc::CodeOffset> original, working;
        if(failure->exception_region){original=failure->exception_region->body_pc;working=failure->exception_region->working_body_pc;}
        PhasedControlFailure stopped{Error::kRegion,*failure,context.Target(),original,working};
        const bool crossing = failure->cause.kind == CatchRegionError::kCrossingScopes;
        const bool normal_entry = failure->cause.kind == CatchRegionError::kNormalEntry;
        if (allow_caller_cleanup && !conditional_binding_join && (normal_entry || crossing)) {
          // The original input already verified the actual frame pops and
          // imported every live exception edge. Reuse it to prove caller
          // propagation before the file owner changes the working dispatch.

          try {
            const bool receiver_returns = crossing && context.Callable() == CallableKind::kDerivedConstructor &&
                inactive_numeric_exceptions.empty() && failure->cause.region.has_value();
            CallerExits exits(imported.graph, receiver_returns ? ForwardingReturns::kReceiverChecks :
                ForwardingReturns::kIgnore);
            // A backedge can enter a forwarding cleanup while a user catch
            // remains live. Preserve the whole-method proof for plain exits.
            if (normal_entry && awaits.empty() && yields.empty() && exits.AllLocalHandlersForward()) {
              stopped.retry_caller_cleanup = true;
            } else {
              stopped.caller_cleanup_regions = exits.CallerCleanupRegions(body);
              stopped.retry_caller_cleanup = !stopped.caller_cleanup_regions.empty();
            }
            if (receiver_returns && stopped.caller_cleanup_regions.empty()) {
              const auto ports = exits.CallerReceiverReturns();
              const auto matches = [&](const CallerReceiverReturn& port) {
                return port.dispatch.region == *failure->cause.region;
              };
              if (std::ranges::any_of(ports, matches)) {
                auto resume = std::make_shared<ConstructorReturnRetry>();
                resume->ports.reserve(ports.size());
                for (const auto& port : ports) {
                  const auto& graph = imported.graph;
                  const auto guard = graph.phases[graph.ops[port.sites.guard.value].block.value].input;
                  const auto completion = graph.phases[graph.ops[port.sites.completion.value].block.value].input;
                  resume->ports.push_back({guard, completion, port.dispatch});
                }
                resume->unpublished_flow = std::move(flow_owner);
                stopped.constructor_returns = std::move(resume);
                return stopped;
              }
            }
          } catch (const ForInFailure& error) {
            if (error.kind == ForInError::kWorkLimit) return Error::kWorkLimit;
            if (error.kind == ForInError::kResourceLimit) return Error::kResourceLimit;
          }
        }
        if (!binding || (!crossing && !normal_entry) || !failure->cause.conflicting_scope ||
            failure->cause.conflicting_scope->part != CatchPart::kProtected ||
            !stopped.caller_cleanup_regions.empty()) return stopped;
        if (normal_entry) {
          // Only a latch immediately preceding the failed handler can
          // justify an additional forwarding layout attempt.
          if (!failure->exception_region) return stopped;
          const auto at = std::ranges::lower_bound(flow.instructions, failure->cause.pc, {}, &SemanticInstruction::pc);
          if (at == flow.instructions.end() || at->pc != failure->cause.pc ||
              !std::holds_alternative<JumpOperation>(at->operation) ||
              at + 1 == flow.instructions.end() ||
              (at + 1)->pc != failure->exception_region->working_handler_pc) return stopped;
        }
        // The ordinary layout or caller-cleanup route takes precedence.
        // Retry the proposed layout on the same phases.
        // The original CFG, dispatch and lexical binding analysis stay live.
        auto proposed = BuildExceptionPlan(body, imported.graph, input,
            CatchRegionLayout::kProposeForwarding);
        if (const auto* error = std::get_if<ExceptionPlanError>(&proposed)) {
          const auto kind = PhaseError(*error, Error::kRegion);
          if (kind == Error::kWorkLimit || kind == Error::kResourceLimit) return kind;
        }
        if (!std::holds_alternative<ExceptionPlan>(proposed)) return stopped;
        planned_regions = std::move(proposed);
      }
      if(const auto* error=std::get_if<ExceptionPlanError>(&planned_regions))return PhaseError(*error,Error::kRegion);
      auto regions=std::get<ExceptionPlan>(std::move(planned_regions));

      std::optional<VerifiedProtocolRegionOwnership> protocols;
      std::shared_ptr<ForOfEvaluationPlan> checked_iteration;
      const auto publish_storage = [&](ExceptionControl control, ReceiverUses receiver_uses,
          std::optional<abc::MethodBody> protocol_body,
          std::shared_ptr<const PhasedOmissionRefusal> omission_refusal) {
        return std::make_unique<Storage>(Storage{context.Identity(),
                                              context.Target(),
                                              context.Callable(),
                                              frame,
                                              std::move(flow_owner),
                                              std::move(ssa_owner),
                                              std::move(environments),
                                              std::move(values),
                                              std::move(proof),
                                              std::move(initialized),
                                              std::move(modules.guarded_sendable_slots),
                                              std::move(modules.initialized_sendable_loads),
                                              std::move(built_import).TakeGraph(),
                                              std::move(classes),
                                              std::move(cell_environments),
                                              std::move(sendable_environments),
                                              std::move(cells),
                                              std::move(guards),
                                              std::move(aliases),
                                              std::move(regions),
                                              std::move(control),
                                              receiver_uses,
                                              std::move(protocols),
                                              std::move(protocol_body),
                                              conditional_binding_join,
                                              physical_sendable_class_ancestor,
                                              std::move(omission_refusal),
                                              generator_invocation_end,
                                              signature.generator_creation,
                                              constructor_returns ? std::move(constructor_returns->ports) :
                                                  std::vector<ConstructorReturnPort>{}});
      };
      if (prepare_parameter_prelude && context.Length() < frame.parameters &&
          !input_gap && !frame_omission_refusal && !conditional_binding_join) {
        // Pinned rest/super-frame syntax owns these ABI differences. Only
        // native independent default initializers can use the early handoff.
        const auto frame_syntax = [&](const auto& op) {
          if (op.life != ValueLife::kLive) return false;
          if (const auto* rest = std::get_if<ValueRestArguments>(&op.operation))
            return rest->first_argument == context.Length() &&
                static_cast<std::uint32_t>(rest->first_argument) + 1 == frame.parameters;
          const auto* super = std::get_if<ValueSuperCall>(&op.operation);
          return context.Callable() == CallableKind::kDerivedConstructor && super &&
              super->source == SuperArgumentSource::kInvocationFrame;
        };
        if (std::ranges::none_of(imported.graph.ops, frame_syntax)) {
          const auto source = PhasedParameterSource{context.Identity(), context.Target(),
              context.Callable(), imported.graph, input, regions, cells ? &*cells : nullptr,
              nullptr, nullptr, signature.generator_creation, aliases ? &*aliases : nullptr};
          auto proposed = ProvePhasedParameterDefaults(source, body, frame, context.Length());
          if (auto* proof = std::get_if<PhasedParameterCertificate>(&proposed); proof && !proof->defaults.empty()) {
            // This is a parameter input only. The residual must build and
            // verify its executable control with the rewritten entry paths.
            return std::shared_ptr<PhasedParameterPrelude>(new PhasedParameterPrelude(
                publish_storage({}, ReceiverUses::kMemberReference, {}, {}), body, std::move(*proof)));
          }
        }
      }
      const auto check_placement = [&](const ExceptionControl& control, bool provisional)
          -> std::optional<ForOfIterationFailure> {
        const ForOfEvaluationInput source{body, input, regions, control, *protocols,
                                         context.Identity().contract};
        const auto size = std::uint64_t(imported.graph.ops.size()) + imported.graph.uses.size() +
            imported.graph.edges.size() + 1;
        if (size > UINT32_MAX) return ForOfIterationFailure{ForOfIterationError::kResourceLimit};
        auto proposed = BuildForOfEvaluationPlan(imported.graph, source);
        if (const auto* error = std::get_if<ForOfIterationFailure>(&proposed)) return *error;
        auto& plan = std::get<ForOfEvaluationPlan>(proposed);

        {
          auto emission = BuildForOfEmissionView(imported.graph, source, plan);
          if (const auto* error = std::get_if<ForOfIterationFailure>(&emission)) return *error;

        }
        // Emission independently verified the exact proposal before consuming
        // it. Only the plan survives this check. The view is local scratch.
        checked_iteration = std::make_shared<ForOfEvaluationPlan>(std::move(plan));
        return {};
      };
      struct MixedAdvanceContext {
        MixedIteratorAdvance advance;
        std::vector<IteratorRegionCandidate> regions;
      };
      std::optional<MixedAdvanceContext> mixed_advance;
      // Only the method whose native construction failed may request
      // a physical replay. Other family members retain their native surface.
      const auto surface = iterator_surface.ForMethod(context.Target());
      bool explicit_steps = surface == IteratorSurface::kReplay;
      bool try_ark_iteration=false;
      bool acquisition=false;
      if(binding && ExternalExceptionNoHole(context.Identity().contract)==ExternalExceptionPolicy::kNoHoleV1) {
        for(const auto& op:imported.graph.ops) {
          acquisition|=op.life==ValueLife::kLive && std::holds_alternative<ValueIteratorAcquire>(op.operation);
        }
      }
      // The checked rest replay preserves a write in IteratorStep's handler.
      // A host with exact iterator operations can retain those physical
      // boundaries. Native for-of would close on the same write failure.
      const bool explicit_rest = acquisition && raw_rest && surface == IteratorSurface::kAllowHost;
      if(acquisition && !explicit_rest && !explicit_steps) {
        auto resolved=ResolveIteratorKeys({binding->file,binding->header,binding->index},context.Target(),imported.graph);
        auto* keys=std::get_if<IteratorKeys>(&resolved);
        if(!keys)return std::visit([](const auto& failure) {
          if constexpr(std::is_same_v<std::decay_t<decltype(failure)>,IteratorKeys>)return Error::kImport;
          else return PhaseError(failure,Error::kImport);
        },resolved);

        auto scanned=ScanIteratorProtocols(imported.graph,input,regions,*keys);
        if(auto* scan=std::get_if<IteratorProtocolScan>(&scanned)) {

          CloseEntries native_entries;
          auto analyzed=AnalyzeNativeCloseCompletion(body,binding->header.profile,imported.graph,input,regions,
              *keys,*scan,context.Identity().contract,native_entries);
          if(auto* summary=std::get_if<CloseCompletionSummary>(&analyzed)) {
            if(!summary->mixed_advances.empty()) {
              try_ark_iteration=surface==IteratorSurface::kNative &&
                  std::ranges::all_of(summary->mixed_advances,[&](const auto& advance) {
                    return SupportsArkAdvance(advance,context.Identity().contract);
                  });
              if(try_ark_iteration) {

                mixed_advance.emplace(summary->mixed_advances.front(),scan->regions);
              } else mixed_advance.emplace(summary->mixed_advances.front(),std::move(scan->regions));
            }
            if(!mixed_advance || try_ark_iteration) {

              auto sealed=VerifyProtocolRegionOwnership(body,binding->header.profile,imported.graph,input,regions,
                  std::move(*keys),std::move(*scan),std::move(*summary),context.Identity().contract,nullptr,&native_entries);
              if (auto* owner = std::get_if<VerifiedProtocolRegionOwnership>(&sealed)) {
                owner->prepared_ = true;
                protocols.emplace(std::move(*owner));
              }
              else if(const auto& failure=std::get<CloseCompletionFailure>(sealed);
                  failure.kind==CloseCompletionError::kResourceLimit || failure.kind==CloseCompletionError::kWorkLimit)
                return PhaseError(failure,Error::kControl);
            }
          } else {
            const auto& failure = std::get<CloseCompletionFailure>(analyzed);
            if (failure.kind == CloseCompletionError::kResourceLimit ||
                failure.kind == CloseCompletionError::kWorkLimit) return PhaseError(failure,Error::kControl);
            // Finite, unrolled advances may continue even after done. They
            // have no loop header and are not equivalent to destructuring.
            // Replay their original calls and handlers under explicit host
            // bindings, without installing a native protocol certificate.
            explicit_steps = surface == IteratorSurface::kAllowHost && failure.derivation &&
                failure.derivation->kind == CloseEntryError::kLoop;
          }
        } else return PhaseError(std::get<IteratorScanFailure>(scanned),Error::kControl);
      }
      auto omission_refusal = frame_omission_refusal;
      // Embeddings with exact raw-operation bindings can choose explicit
      // iteration. Ordinary publication proves the pinned Ark lowering.
      const bool explicit_iteration = explicit_rest || (acquisition && explicit_steps) ||
          (mixed_advance && surface == IteratorSurface::kAllowHost);
      const auto exit_mode = acquisition && !explicit_iteration ? TryExitMode::kSingleContinuation : TryExitMode::kLexical;
      auto controlled = BuildExceptionControl(body, imported.graph, input, regions,
          protocols ? &*protocols : nullptr, {}, {}, exit_mode);
      if(const auto* refused=std::get_if<ExceptionControlRegionFailure>(&controlled);
          refused && refused->kind==ExceptionControlError::kMultipleExits && acquisition && binding && !explicit_iteration) {
        const auto original=*refused;
        if(retry && (retry->region!=original.region || retry->exits!=original.exits)) {
          auto failed=PhasedControlFailure{Error::kControl,*retry,context.Target(),{},{},input_gap};
          failed.completion_ports_failure=CompletionPortFailure{CompletionPortError::kCorrespondence};return failed;
        }
        auto failed=PhasedControlFailure{Error::kControl,original,context.Target(),
            original.exception_region?original.exception_region->body_pc:std::nullopt,
            original.exception_region?std::optional{original.exception_region->working_body_pc}:std::nullopt,input_gap};
        const auto stop=[&](CompletionPortFailure failure) {
          auto result=failed;
          if(const auto limit=CompletionPortLimit(failure))result.kind=*limit==CompletionPortError::kResourceLimit?Error::kResourceLimit:Error::kWorkLimit;
          if (const auto* advance = UnstableAdvance(failure)) {
            result.pc = advance->pc.value_or(advance->working_pc);
            result.working_pc = advance->working_pc;
            failure.location = TreeLocation{.method = context.Target(), .operation = advance->operation,
                .pc = result.pc, .working_pc = result.working_pc};
          }
          const auto* close = std::get_if<CloseCompletionFailure>(&failure.cause);
          // The collector replay already established the Set completion and
          // its handler. Identify the failed close inside that collector,
          // even if the enclosing control region starts at an earlier action.
          if (result.kind == Error::kControl && surface == IteratorSurface::kNative && raw_rest &&
              close && close->kind == CloseCompletionError::kCompletion && close->derivation &&
              raw_rest->begin < raw_rest->store && raw_rest->store < raw_rest->end) {
            const auto original_pc = [](const SemanticInstruction& instruction) {
              return instruction.origin.value_or(instruction.pc);
            };
            auto location = failure.location.value_or(TreeLocation{
                .method = context.Target(), .pc = result.pc, .working_pc = result.working_pc});
            const auto& derivation = *close->derivation;
            if (derivation.node && derivation.node->value < flow.nodes.size()) {
              const auto& instruction = flow.instructions[flow.nodes[derivation.node->value].instruction.value];
              location = TreeLocation{.method = context.Target(),
                  .pc = original_pc(instruction), .working_pc = instruction.pc};
            } else if (derivation.read) {
              location = OperationLocation(imported.graph, *derivation.read, context.Target());
            }
            if (location.pc && *location.pc >= raw_rest->begin && *location.pc < raw_rest->end) {
              const auto store = std::ranges::lower_bound(flow.instructions, raw_rest->store, {}, original_pc);
              if (store != flow.instructions.end() && original_pc(*store) == raw_rest->store &&
                  std::holds_alternative<ValueWrite>(store->operation)) {
                failure.location = location;
                result.rest_store_gap = *raw_rest;
                result.pc = raw_rest->store;
                result.working_pc = store->pc;
              }
            }
          }
          result.completion_ports_failure=std::move(failure);return result;
        };
        if(mixed_advance && !try_ark_iteration &&
            std::ranges::any_of(mixed_advance->regions,[&](const auto& region) {
          return region.protocol==mixed_advance->advance.protocol &&
              region.region==original.region && region.role==IteratorRegionRole::kReturnProtection;
        })) {
          // A foreign cached callee cannot be re-lowered as an Ark iterator.
          // For proved sources, still compose the original multi-exit routes
          // even when guarded payloads were already available to the first seal.
          return stop({CompletionPortError::kPriority,{},{},NativeCloseAdvanceFailure(mixed_advance->advance)});
        }
        if(!retry && !values.GuardedPayloads()) {
          // A new catch domain changes value, import and control facts. The
          // original SSA, frame and load premises remain identical.
          retry = original;
          continue;
        }
        // Legacy sealing consumes its candidate buffers. Retry discovery is
        // charged separately while the immutable legacy input owners stay live.
        auto resolved=ResolveIteratorKeys({binding->file,binding->header,binding->index},context.Target(),imported.graph);
        if(!std::holds_alternative<IteratorKeys>(resolved)) {
          const auto limit=std::visit([](const auto& value){
            if constexpr(std::is_same_v<std::decay_t<decltype(value)>,IteratorKeys>)return Error::kControl;
            else return PhaseError(value,Error::kControl);
          },resolved);
          return stop(CompletionPortFailure{limit==Error::kResourceLimit?CompletionPortError::kResourceLimit:
              limit==Error::kWorkLimit?CompletionPortError::kWorkLimit:CompletionPortError::kInput});
        }
        auto retry_keys=std::get<IteratorKeys>(std::move(resolved));

        auto scanned=ScanIteratorProtocols(imported.graph,input,regions,retry_keys);
        if(!std::holds_alternative<IteratorProtocolScan>(scanned)) {
          const auto limit=PhaseError(std::get<IteratorScanFailure>(scanned),Error::kControl);
          return stop(CompletionPortFailure{limit==Error::kResourceLimit?CompletionPortError::kResourceLimit:
              limit==Error::kWorkLimit?CompletionPortError::kWorkLimit:CompletionPortError::kInput});
        }
        auto retry_scan=std::get<IteratorProtocolScan>(std::move(scanned));

        auto derived=VerifiedCompletionPorts::Build(body,binding->header.profile,imported.graph,input,regions,
            retry_keys,retry_scan,original,context.Identity().contract);
        if(const auto* error=std::get_if<CompletionPortFailure>(&derived)) {
          return stop(*error);
        }
        const auto& ports = std::get<VerifiedCompletionPorts>(derived);

        auto analyzed=AnalyzeCloseCompletion(body,binding->header.profile,imported.graph,input,regions,
            retry_keys,retry_scan,context.Identity().contract,ports.Ports(),
            CompletionReplay::kAllProtocols,&ports);
        if(const auto* error=std::get_if<CloseCompletionFailure>(&analyzed)) {
          return stop(CompletionPortFailure{CompletionPortError::kCorrespondence,{},{},*error});
        }
        auto summary=std::get<CloseCompletionSummary>(std::move(analyzed));

        auto sealed=VerifyProtocolRegionOwnership(body,binding->header.profile,imported.graph,input,regions,
            std::move(retry_keys),std::move(retry_scan),std::move(summary),context.Identity().contract,&ports);
        if(const auto* error=std::get_if<CloseCompletionFailure>(&sealed)) {
          return stop(CompletionPortFailure{CompletionPortError::kCoverage,{},{},*error});
        }
        auto owner=std::get<VerifiedProtocolRegionOwnership>(std::move(sealed));
        owner.prepared_ = true;
        protocols.emplace(std::move(owner));
        controlled=BuildExceptionControl(body,imported.graph,input,regions,&*protocols);
        if(!std::holds_alternative<ExceptionControl>(controlled)) {
          std::visit([&](const auto& error){
            if constexpr(!std::is_same_v<std::decay_t<decltype(error)>,ExceptionControl>)
              failed.completion_ports_failure=CompletionPortFailure{CompletionPortError::kTarget,{},{},error};
          },controlled);
          return stop(*failed.completion_ports_failure);
        }
        // Facts alone do not admit source. Ask the existing control-placement
        // consumer before replacing the legacy typed refusal/partial omission.
        // An acyclic iterator needs its own source representation; it cannot
        // borrow an enclosing loop's native wrapper.
        const auto& placement = std::get<ExceptionControl>(controlled);

        const auto placement_failure=[&](const ForOfIterationFailure& error) {
          CompletionPortFailure failure{CompletionPortError::kTarget,{},{},error.kind};
          failure.placement=error.scope;
          if(error.operation)failure.location=OperationLocation(imported.graph,*error.operation,context.Target());
          return stop(std::move(failure));
        };
        if (const auto missing = check_placement(placement, true)) {
          if(!missing->scope)return placement_failure(*missing);
          if(input_gap) {
            // Preserve the exact independently omittable legacy member outcome.
            // A later body proof must not erase already verified partial output.
            omission_refusal=std::make_shared<PhasedOmissionRefusal>(placement_failure(*missing));
          }
          auto proved=ProveSinglePassScopes(body,imported.graph,input,regions,placement,*protocols,*missing->scope);
          if(const auto* error=std::get_if<SinglePassFailure>(&proved)) {
            auto failure=placement_failure(*missing);failure.kind=PhaseError(*error,Error::kControl);failure.completion_ports_failure->single_pass=*error;return failure;
          }
          auto proof=std::get<SinglePassScopes>(std::move(proved));
          auto shared=std::make_shared<SinglePassScopes>(std::move(proof));
          auto planned=BuildExceptionControl(body,imported.graph,input,regions,&*protocols,placement.continuations,shared);
          if(!std::holds_alternative<ExceptionControl>(planned)) {
            auto failure=placement_failure(*missing);
            const auto kind=std::visit([](const auto& value){if constexpr(std::is_same_v<std::decay_t<decltype(value)>,ExceptionControl>)return Error::kControl;else return PhaseError(value,Error::kControl);},planned);
            if(kind==Error::kResourceLimit||kind==Error::kWorkLimit)failure.kind=kind;
            failure.completion_ports_failure->single_pass=SinglePassFailure{kind==Error::kResourceLimit?SinglePassError::kResourceLimit:kind==Error::kWorkLimit?SinglePassError::kWorkLimit:SinglePassError::kCorrespondence};return failure;
          }
          const auto& replacement = std::get<ExceptionControl>(planned);

          controlled = std::move(planned);
          if (const auto error = check_placement(std::get<ExceptionControl>(controlled), false))
            return placement_failure(*error);

        }
      }
      if (const auto* failure=std::get_if<ExceptionControlRegionFailure>(&controlled)) {
        return PhasedControlFailure{Error::kControl,*failure,context.Target(),
            failure->exception_region ? failure->exception_region->body_pc : std::nullopt,
            failure->exception_region ? std::optional{failure->exception_region->working_body_pc} : std::nullopt,
            input_gap};
      }
      if (const auto* failure = std::get_if<ExceptionControlFailure>(&controlled))
        return PhasedControlFailure{PhaseError(*failure, Error::kControl), *failure, context.Target(),
            failure->cause.control.node.pc, failure->cause.control.node.working_pc};
      if (const auto* error = std::get_if<ExceptionControlError>(&controlled)) {
        const auto kind = PhaseError(*error, Error::kControl);
        // Resource refusal keeps its established API alternative and class;
        // ownership/location evidence describes semantic control refusals only.
        if (kind == Error::kResourceLimit || kind == Error::kWorkLimit) return kind;
        if (frame_omission_refusal && conditional_binding_join) {
          if (auto omitted = RetainFrameOmission(*frame_omission_refusal,
                  *conditional_binding_join, *error)) return std::move(*omitted);
        }
        return PhasedControlFailure{kind, *error, context.Target()};
      }
      auto control = std::get<ExceptionControl>(std::move(controlled));
      if(protocols && !control.single_pass && !protocols->Summary().completion_ports) {
        bool absent=false;for(const auto& region:protocols->Summary().regions){absent|=!region.iteration.loop_header;}
        if(absent) {
          // Headerless facts select a query, never admission. Replay the actual
          // old placement first; only its typed missing/borrowed witness retries.
          const auto missing = check_placement(control, true);
          if(missing && missing->kind==ForOfIterationError::kResourceLimit)return Error::kResourceLimit;
          if(missing && missing->kind==ForOfIterationError::kWorkLimit)return Error::kWorkLimit;
          if(missing && missing->scope) {
            const auto stop=[&](SinglePassFailure error) {
              auto failure=PhasedControlFailure{Error::kControl,ForOfEvaluationFailure(imported.graph,*missing),context.Target()};
              failure.completion_ports_failure=CompletionPortFailure{CompletionPortError::kTarget,{},{},missing->kind};
              failure.completion_ports_failure->placement=missing->scope;failure.completion_ports_failure->single_pass=error;
              if(missing->operation)failure.completion_ports_failure->location=OperationLocation(imported.graph,*missing->operation,context.Target());
              if(error.kind==SinglePassError::kResourceLimit)failure.kind=Error::kResourceLimit;
              if(error.kind==SinglePassError::kWorkLimit)failure.kind=Error::kWorkLimit;
              return failure;
            };
            auto proved=ProveSinglePassScopes(body,imported.graph,input,regions,control,*protocols,*missing->scope);
            if(const auto* error=std::get_if<SinglePassFailure>(&proved))return stop(*error);
            auto proof=std::get<SinglePassScopes>(std::move(proved));
            auto shared=std::make_shared<SinglePassScopes>(std::move(proof));
            auto rebuilt=BuildExceptionControl(body,imported.graph,input,regions,&*protocols,control.continuations,shared);
            if (auto* next = std::get_if<ExceptionControl>(&rebuilt)) {

              control = std::move(*next);
            } else {
              const auto kind=std::visit([](const auto& value){if constexpr(std::is_same_v<std::decay_t<decltype(value)>,ExceptionControl>)return Error::kControl;else return PhaseError(value,Error::kControl);},rebuilt);
              return stop(SinglePassFailure{kind==Error::kResourceLimit?SinglePassError::kResourceLimit:kind==Error::kWorkLimit?SinglePassError::kWorkLimit:SinglePassError::kCorrespondence});
            }
          }
        }
      }
      if(protocols) {
        const auto verified=VerifyExceptionControl(body,imported.graph,input,regions,control,&*protocols);
        if(const auto* failure=std::get_if<ExceptionControlError>(&verified))return PhaseError(*failure,Error::kControl);
      }
      std::optional<abc::MethodBody> protocol_body;
      if(protocols) {
        const auto copy=[&](const auto& from,auto& to){using T=typename std::decay_t<decltype(to)>::value_type;to.reserve(from.size());to.assign(from.begin(),from.end());};
        protocol_body.emplace();copy(body.instructions,protocol_body->instructions);copy(body.tries,protocol_body->tries);copy(body.handlers,protocol_body->handlers);
        // The incoming body is borrowed only during preparation. Once this
        // capsule is published, accept only the copy owned by its const Storage.
        protocols->body_ = VerifiedProtocolRegionOwnership::BodyIdentity(*protocol_body);
      }
      if(!omission_refusal && input_gap)
        omission_refusal=std::make_shared<PhasedOmissionRefusal>(*input_gap);
      auto storage = publish_storage(std::move(control),
          explicit_iteration ? ReceiverUses::kExplicit : ReceiverUses::kMemberReference,
          std::move(protocol_body), std::move(omission_refusal));
      // The lexical control verifier above checked this exact plan. Bind the
      // receipt after moving into final storage. A continuation retry supplies
      // a different control object and must pass the independent verifier.
      if (storage->protocols) {
        storage->protocols->checked_control_.emplace(*storage->protocol_body,
            storage->graph, storage->Input(), storage->regions, storage->control);
        if (checked_iteration) {
          checked_iteration->sealed_ = checked_iteration.get();
          checked_iteration->graph_ = &storage->graph;
          checked_iteration->control_ = &storage->control;
          checked_iteration->ownership_ = &*storage->protocols;
          storage->protocols->checked_evaluation_ = std::move(checked_iteration);
        }
      }
      return PhasedBody(std::move(storage));
    }
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> PhasedMethod::Build(
    const FunctionContext& context, const abc::MethodBody& body,
    const PhasedModuleBinding* binding, std::span<const analysis::AwaitSite> awaits,
    std::span<const abc::CodeOffset> source_pcs, std::span<const analysis::YieldSite> yields,
    std::optional<abc::CodeOffset> generator_invocation_end,
    std::span<const analysis::PrivateFieldSite> private_fields,
    std::span<const PrefixCaptureBinding> prefix) {
  const auto captures = prefix.empty() ? analysis::CapturedValues::kReject : analysis::CapturedValues::kLanguage;
  auto built = PhasedBody::Build(context, body, binding, captures,
      analysis::ClosureWrites::kUnknown, awaits, source_pcs, yields, {}, nullptr, {},
      analysis::EnvironmentCarryMode::kReject, IteratorSurface::kNative, LexicalBindingMode::kStrict,
      {}, {}, generator_invocation_end, private_fields);
  if (const auto* error = std::get_if<PhasedMethodError>(&built)) return *error;
  if (const auto* failure = std::get_if<PhasedFlowFailure>(&built)) return failure->kind;
  if (std::holds_alternative<PhasedInputFailure>(built)) return PhasedMethodError::kValues;
  if (const auto* failure = std::get_if<PhasedModuleFailure>(&built)) return failure->kind;
  if (const auto* failure = std::get_if<PhasedImportFailure>(&built)) return failure->kind;
  if (const auto* failure = std::get_if<PhasedControlFailure>(&built)) {
    if(const auto* evaluation=std::get_if<EvaluationFailure>(&failure->cause))return *evaluation;
    return failure->kind;
  }
  auto phases = std::get<PhasedBody>(std::move(built));
  if (prefix.empty()) return Evaluate(std::move(phases));
  // A verified prefix authorizes only guarded loads. Match original Before
  // nodes to the checked graph after await removal, including exceptional uses.
  const auto tree = phases.TreeInput(body);
  const auto& input = tree.input;
  if (std::ranges::none_of(input.environments.bindings, [](const auto& binding) {
        return std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment);
      })) return Evaluate(std::move(phases), IncomingCells::kConditional);
  const auto& graph = phases.Graph();
  auto proof = analysis::ProveGuardedReads(graph);
  if (const auto* error = std::get_if<analysis::GuardedReadError>(&proof)) {
    if (*error == analysis::GuardedReadError::kResourceLimit) return Error::kResourceLimit;
    if (*error == analysis::GuardedReadError::kWorkLimit) return Error::kWorkLimit;
    return Error::kCells;
  }
  const auto& reads = std::get<analysis::GuardedReads>(proof).reads;
  for (const auto& binding : input.environments.bindings) {
    const auto* depth = std::get_if<analysis::CapturedDepth>(&binding.binding.environment);
    if (!depth) continue;
    if (binding.instruction >= input.flow.nodes.size() ||
        !FindPrefixCapture(prefix, {*depth, binding.binding.slot})) return Error::kCells;
    const auto& node = input.flow.nodes[binding.instruction];
    const auto site = node.instruction.value;
    if (node.phase != analysis::ExceptionPhase::kBefore || site >= input.flow.instructions.size() ||
        !std::holds_alternative<analysis::LexicalLoad>(input.flow.instructions[site].operation) ||
        site >= graph.input.sites.size()) return Error::kCells;
    const auto op = graph.input.sites[site];
    if (!op || !std::ranges::binary_search(reads, *op, {}, &analysis::GuardedRead::read)) return Error::kCells;
  }
  return Evaluate(std::move(phases), IncomingCells::kConditional);
}
std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> PhasedMethod::Evaluate(
    PhasedBody body) {
  return Evaluate(std::move(body), IncomingCells::kReject);
}
std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> PhasedMethod::Evaluate(
    PhasedBody body, IncomingCells incoming) {
  try {


    const auto* aliases = body.Modules();
    const auto for_of=body.ForOfInput();
    auto evaluated = BuildPhasedEvaluationPlan(body.Graph(), incoming, {},
        aliases ? std::span<const ModuleEvaluation>(aliases->evaluations) : std::span<const ModuleEvaluation>{},
        {}, {}, analysis::ClosureWrites::kUnknown, {}, {}, for_of ? &*for_of : nullptr,
        nullptr, {}, {}, {}, {},
        PhaseSelectionDomain{body.ExceptionControlPlan(), body.GeneratorInvocationEnd()},
        EvaluationPlan::CellCoverage::kAccesses, body.InvocationReceiverUses(), &body.ExceptionLayout(),
        body.SendableEnvironments());
    if (auto* failure = std::get_if<EvaluationFailure>(&evaluated)) {
      failure->evaluation.location.method = body.Target();
      if (failure->kind == EvaluationError::kResourceLimit) return Error::kResourceLimit;
      if (failure->kind == EvaluationError::kWorkLimit) return Error::kWorkLimit;
      return *failure;
    }
    auto evaluation = std::get<EvaluationPlan>(std::move(evaluated));

    return PhasedMethod(std::make_unique<Storage>(Storage{std::move(body), std::move(evaluation)}));
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
