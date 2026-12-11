// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/module_initialization.h"
#include "phased_method.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/analysis/detail/prepaid_shared.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_captures.h"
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
bool IsOmittablePhasedControl(const PhasedControlFailure& failure) {
  const auto* region = std::get_if<ExceptionControlRegionFailure>(&failure.cause);
  if (failure.kind != PhasedMethodError::kControl || !region ||
      region->kind != ExceptionControlError::kMultipleExits || !region->exception_region) return false;
  if (failure.input_gap && InternalInputGap(*failure.input_gap)) return true;
  if (!failure.completion_ports_failure || !failure.allocated_bytes || !failure.work) return false;
  if (failure.rest_store_gap) {
    const auto& gap = *failure.rest_store_gap;
    return gap.begin < gap.store && gap.store < gap.end && failure.pc == gap.store && failure.working_pc &&
        region->exception_region->body_pc && *region->exception_region->body_pc >= gap.begin &&
        *region->exception_region->body_pc < gap.end;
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
      !failure.renewal->frame_join || !failure.pc || failure.working_pc != failure.renewal->pc ||
      !failure.allocated_bytes || !failure.work) return false;
  const auto& join = *failure.renewal->frame_join;
  if (!join.frames || !join.allocated_bytes || !join.work) return false;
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
    const ConditionalFrameBinding& binding, ExceptionControlError later, std::size_t bytes, std::uint64_t work) {
  auto* frame = std::get_if<PhasedFlowFailure>(&earlier);
  if (!binding.ordinary_frame_approximation || later == ExceptionControlError::kResourceLimit ||
      later == ExceptionControlError::kWorkLimit || !frame || frame->method != binding.method ||
      frame->pc != binding.join || !IsOmittablePhasedFrame(*frame)) return {};
  // A rejected representative body still has the original, checked frame
  // omission. Preserve it with the cost and cause of the failed refinement.
  frame->later_control_refusal = later;
  frame->allocated_bytes = bytes;
  frame->work = work;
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
  std::shared_ptr<const PhasedOmissionRefusal> omission_refusal;
  std::size_t bytes;
  std::uint64_t work;
  std::optional<abc::CodeOffset> generator_invocation_end;
  std::vector<ConstructorReturnPort> constructor_returns;
  analysis::PhasedValueInput Input() const {
    return {*flow, *ssa, environments, values, proof, frame};
  }
};
struct PhasedBody::ContinuationRetry {
  ExceptionControl control;
  std::size_t bytes;
  std::uint64_t work;
};
struct PhasedMethod::Storage {
  PhasedBody body;
  EvaluationPlan evaluation;
  std::size_t bytes;
  std::uint64_t work;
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
class PhaseBudget {
 public:
  explicit PhaseBudget(analysis::SemanticBudget limit) : initial_(limit), remaining_(limit) {}
  void Admit(std::size_t count, std::size_t width = 1) {
    if (count > remaining_.bytes / width) throw Error::kResourceLimit;
    remaining_.bytes -= count * width;
  }
  void Release(std::size_t bytes) { remaining_.bytes += bytes; }
  void Step(std::uint64_t work = 1) {
    MethodTiming::Poll();
    if (work > remaining_.work) throw Error::kWorkLimit;
    remaining_.work -= work;
  }
  template<class T, class... Args> std::shared_ptr<T> Shared(Args&&... args) {
    analysis::detail::IdfScratch memory{remaining_.bytes}; std::size_t bytes = 0;
    auto owner = std::allocate_shared<T>(analysis::detail::PrepaidSharedAllocator<T>{memory,bytes},
        std::forward<Args>(args)...);
    Admit(bytes); return owner;
  }
  analysis::SemanticBudget Remaining() const { return remaining_; }
  std::size_t Bytes() const { return initial_.bytes - remaining_.bytes; }
  std::uint64_t Work() const { return initial_.work - remaining_.work; }
 private:
  analysis::SemanticBudget initial_, remaining_;
};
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
bool RefineNamedTdz(analysis::ExceptionFlow& flow, const analysis::ExceptionSsa& ssa,
    PhaseBudget& quota, std::optional<analysis::ExceptionValueFlow>& retained) {
  using namespace analysis;
  auto budget = quota.Remaining();
  if (ssa.AllocatedBytes() > budget.bytes) throw Error::kResourceLimit;
  budget.bytes -= ssa.AllocatedBytes();
  IdfQuota work{budget.work};
  auto facts = PhaseResult<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}, work, {budget.bytes}), Error::kValues);
  quota.Step(work.Consumed());
  bool changed = false;
  bool has_numeric_handlers = false;
  for (const auto& read : ssa.AllReads()) {
    quota.Step();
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
    quota.Admit(facts.AllocatedBytes());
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
    const analysis::ExceptionSsa& ssa, PhaseBudget& quota) {
  using namespace analysis;
  const auto scratch = quota.Remaining();
  IdfQuota work{scratch.work};
  auto solved = ExceptionValueFlow::Build(flow, ssa, {}, work, {scratch.bytes});
  quota.Step(work.Consumed());
  if (auto* values = std::get_if<ExceptionValueFlow>(&solved)) return std::move(*values);
  return {};
}

std::vector<NumericExceptionPort> RefineNumericExceptions(analysis::ExceptionFlow& flow,
    const analysis::ExceptionSsa& ssa, abc::CodeOffset handler, PhaseBudget& quota,
    std::optional<analysis::ExceptionValueFlow>& retained) {
  using namespace analysis;
  const auto count = static_cast<std::size_t>(std::ranges::count_if(flow.nodes, [&](const auto& node) {
    quota.Step();
    return NumericCatch(flow, node, handler);
  }));
  if (!count) return {};
  // These facts use the original phase arcs and no assumptions about captured
  // values or exception payloads. A Number stays a Number on the backedge.
  if (!retained) {
    retained = BuildUnboundExceptionValues(flow, ssa, quota);
    if (!retained) return {};
    quota.Admit(retained->AllocatedBytes());
  }
  const auto values = retained->Facts();
  std::vector<NumericExceptionPort> inactive;
  quota.Admit(count, sizeof(NumericExceptionPort));
  inactive.reserve(count);
  quota.Admit(inactive.capacity() - count, sizeof(NumericExceptionPort));
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    quota.Step();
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
    quota.Release(inactive.capacity() * sizeof(NumericExceptionPort));
    return {};
  }
  flow.has_exception_refinements = true;
  return inactive;
}

void VerifyNumericExceptions(const analysis::ExceptionFlow& flow, const analysis::ExceptionSsa& ssa,
    const analysis::EnvironmentFlow& environments, const analysis::ExceptionValueFlow& values,
    std::span<const NumericExceptionPort> inactive, PhaseBudget& quota) {
  using namespace analysis;
  for (const auto& port : inactive) {
    quota.Step();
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
// Delegated analysis scratch is destroyed on return. Transfer only its live
// result buffers into the owner ledger; peak_bytes includes exclusive scratch
// grants and must never be mistaken for retained storage.
void RetainCloseSummary(PhaseBudget& quota,const CloseCompletionSummary& summary) {
  const auto retain=[&](const auto& v){quota.Admit(v.capacity(),sizeof(typename std::decay_t<decltype(v)>::value_type));};
  retain(summary.entries);retain(summary.regions);retain(summary.iterations);retain(summary.mixed_advances);
  for(const auto& region:summary.regions) {
    quota.Step();retain(region.members);retain(region.edges);
    if(region.outcomes) {
      const auto& o=*region.outcomes;retain(o.arrivals);retain(o.leaving);retain(o.comparisons);retain(o.catch_payloads);retain(o.events);
    }
    if(region.boundary) {
      const auto& b=*region.boundary;retain(b.ports);retain(b.unreachable_entries);retain(b.private_slots);retain(b.regions);retain(b.enclosures);retain(b.forwarding_enclosures);retain(b.protected_ranges);
      for(const auto& range:b.protected_ranges) {
        quota.Step();retain(range.ordinary);retain(range.transport);retain(range.protocol);
        retain(range.dispatch);retain(range.closed_dispatch);retain(range.exits);
      }
    }
  }
}

std::optional<CloseFrameArrivals> CloseArrivals(const abc::MethodBody& body,
    const PhasedModuleBinding& binding, abc::EntityOffset method, SourceContract contract,
    const analysis::FramedValueInput& framed, const analysis::FramedValueProgram& values,
    analysis::ExceptionNodeId join, PhaseBudget& owner) {
  using namespace analysis;
  if (framed.flow.nodes[join.value].phase != ExceptionPhase::kCatch ||
      ExternalExceptionNoHole(contract) != ExternalExceptionPolicy::kNoHoleV1) return {};
  const auto& graph = values.Graph();
  PhaseBudget quota(owner.Remaining());
  const auto has_iterator = std::ranges::any_of(graph.ops, [&](const auto& op) {
    quota.Step();
    return op.life == ValueLife::kLive && IsSyncIteratorAcquire(op.operation);
  });
  if (!has_iterator) return {};
  auto exceptions = BuildExceptionPlan(body, graph, framed, quota.Remaining());
  const auto* plan = std::get_if<ExceptionPlan>(&exceptions);
  if (!plan) return {};
  quota.Admit(plan->allocated_bytes); quota.Step(plan->work);
  auto resolved = ResolveIteratorKeys({binding.file, binding.header, binding.index}, method, graph, quota.Remaining());
  const auto* keys = std::get_if<IteratorKeys>(&resolved);
  if (!keys) return {};
  quota.Admit(keys->retained_bytes); quota.Step(keys->work);
  auto scanned = ScanIteratorProtocols(graph, framed, *plan, *keys, quota.Remaining());
  const auto* scan = std::get_if<IteratorProtocolScan>(&scanned);
  if (!scan) return {};
  quota.Admit(scan->retained_bytes); quota.Step(scan->work);
  CloseFrameArrivals result{*framed.frames, join};
  auto analyzed = AnalyzeCloseCompletion(body, binding.header.profile, graph, framed, *plan, *keys, *scan,
      quota.Remaining(), contract, {}, CompletionReplay::kAwaits, nullptr, &result);
  const auto* completion = std::get_if<CloseCompletionSummary>(&analyzed);
  if (!completion) return {};
  quota.Step(completion->work);
  RetainCloseSummary(quota, *completion);
  owner.Admit(result.arrivals.capacity(), sizeof(FrameCloseArrival));
  owner.Admit(result.other_arrivals.capacity(), sizeof(FrameCloseArrival));
  owner.Step(quota.Work());
  return result;
}

std::optional<analysis::ExceptionBindingView> RepresentativeBindings(
    const analysis::FramedValueInput& framed, std::span<const analysis::EnvironmentFrameEdge> alternatives,
    PhaseBudget& quota, std::optional<FrameBindingRefusal>& refusal) {
  using namespace analysis;
  // ExceptionBindingView shares the imported graph's phase coordinates. Its
  // chosen declarations cannot certify the physical slot selected on a close
  // failure. The exact frame graph and its slot facts stay with framed_values.
  constexpr auto kVisitsPerPhase = 10 + 2 * (std::numeric_limits<std::uint32_t>::digits + kMaxNormalSuccessors);
  if (framed.flow.nodes.size() > quota.Remaining().work / kVisitsPerPhase)
    return {};
  auto built = ExceptionBindingView::Build(framed.flow, *framed.frames, alternatives,
      {quota.Remaining().bytes});
  if (auto* view = std::get_if<ExceptionBindingView>(&built)) {
    quota.Admit(view->AllocatedBytes()); quota.Step(view->Work());
    return std::move(*view);
  }
  quota.Step(framed.flow.nodes.size() * kVisitsPerPhase);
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

std::optional<analysis::ExceptionBindingView> BindCloseArrivals(
    const analysis::FramedValueInput& framed, std::span<const FrameCloseArrival> arrivals,
    PhaseBudget& quota, std::optional<FrameBindingRefusal>& refusal) {
  using namespace analysis;
  if (arrivals.empty()) return {};
  std::vector<EnvironmentFrameEdge> alternatives;
  quota.Admit(arrivals.size(), sizeof(EnvironmentFrameEdge));
  alternatives.reserve(arrivals.size());
  quota.Admit(alternatives.capacity() - arrivals.size(), sizeof(EnvironmentFrameEdge));
  for (const auto& arrival : arrivals) {
    quota.Step();
    alternatives.push_back({arrival.source, arrival.successor, ExceptionArcKind::kException});
  }
  auto result = RepresentativeBindings(framed, alternatives, quota, refusal);
  quota.Release(alternatives.capacity() * sizeof(EnvironmentFrameEdge));
  return result;
}

std::vector<FrameCloseArrival> MergeCloseArrivals(std::span<const FrameCloseArrival> first,
    std::span<const FrameCloseArrival> other, PhaseBudget& quota) {
  std::vector<FrameCloseArrival> combined;
  const auto count = first.size() + other.size();
  quota.Admit(count, sizeof(FrameCloseArrival));
  combined.reserve(count);
  quota.Admit(combined.capacity() - count, sizeof(FrameCloseArrival));
  quota.Step(count);
  std::ranges::merge(first, other, std::back_inserter(combined), [](const auto& left, const auto& right) {
    return std::pair{left.source, left.successor} < std::pair{right.source, right.successor};
  });
  return combined;
}

std::optional<PhasedCaptureGap> FindModuleFrameReadGap(const analysis::FramedValueInput& framed,
    std::span<const analysis::EnvironmentFrameEdge> alternatives, analysis::EntryFrameCount entry_frames,
    PhaseBudget& quota) {
  using namespace analysis;
  const auto observations = framed.frames->Observations();
  PhaseBudget scratch(quota.Remaining());
  std::vector<ExceptionNodeId> reads;
  scratch.Admit(observations.size(), sizeof(ExceptionNodeId));
  reads.reserve(observations.size());
  scratch.Admit(reads.capacity() - observations.size(), sizeof(ExceptionNodeId));
  for (const auto& observation : observations) {
    scratch.Step();
    const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observation.operation);
    if (access && access->kind == EnvironmentFrameAccessKind::kRead) reads.push_back(observation.phase);
  }
  if (reads.empty()) return {};
  // Reuse the original route replay when declaration inference cannot bind
  // the handler. An exact depth outside the loader's lexical chain marks a
  // recovery boundary only. No value or exception behavior is inferred.
  const auto traced = AnalyzeEnvironmentCaptureTransitions(framed.flow, alternatives, {}, reads, scratch.Remaining());
  const auto* paths = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!paths) return {};
  quota.Step(scratch.Work() + paths->work);
  for (const auto& site : paths->sites) {
    quota.Step();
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

std::optional<analysis::ExceptionBindingView> SelectFrameReads(const analysis::FramedValueInput& framed,
    abc::EntityOffset method, analysis::ExceptionNodeId join, FrameReadArrivals& selection, PhaseBudget& quota,
    std::optional<FrameBindingRefusal>& refusal, std::optional<PhasedCaptureGap>* capture_gap,
    analysis::EntryFrameCount entry_frames, std::vector<analysis::EnvironmentFrameEdge>* renewal_arrivals) {
  using namespace analysis;
  auto grouped = framed.frames->NestedExceptionArrivals(framed.flow, join, quota.Remaining());
  auto* partition = std::get_if<EnvironmentFramePartition>(&grouped);
  if (!partition) return {};
  quota.Step(partition->work);
  auto alternatives = std::move(partition->nested);
  quota.Admit(alternatives.capacity(), sizeof(EnvironmentFrameEdge));
  if (alternatives.empty()) return {};
  auto view = RepresentativeBindings(framed, alternatives, quota, refusal);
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
    quota.Admit(count, sizeof(EnvironmentFrameEdge));
    shallow.reserve(count);
    quota.Admit(shallow.capacity() - count, sizeof(EnvironmentFrameEdge));
    for (const auto& input : inputs) {
      quota.Step(1 + std::bit_width(alternatives.size()));
      const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
      if (!std::ranges::binary_search(alternatives, edge)) shallow.push_back(edge);
    }
    std::sort(shallow.begin(), shallow.end(), [&](auto left, auto right) {
      quota.Step();
      return left < right;
    });
    std::optional<FrameBindingRefusal> alternate_refusal;
    view = RepresentativeBindings(framed, shallow, quota, alternate_refusal);
    if (view) {
      const auto retired = alternatives.capacity() * sizeof(EnvironmentFrameEdge);
      alternatives = std::move(shallow);
      quota.Release(retired);
      refusal.reset();
    } else {
      if (capture_gap && !*capture_gap && entry_frames.coverage == EntryFrameCoverage::kModuleChain)
        *capture_gap = FindModuleFrameReadGap(framed, shallow, entry_frames, quota);
      if (renewal_arrivals && alternate_refusal) *renewal_arrivals = std::move(shallow);
      else quota.Release(shallow.capacity() * sizeof(EnvironmentFrameEdge));
    }
  }
  if (!view) return {};
  const auto observations = framed.frames->Observations();
  std::vector<ExceptionNodeId> phases;
  quota.Admit(observations.size(), sizeof(ExceptionNodeId));
  phases.reserve(observations.size());
  quota.Admit(phases.capacity()-observations.size(), sizeof(ExceptionNodeId));
  for (const auto& site : observations) { quota.Step(); phases.push_back(site.phase); }
  auto traced = AnalyzeEnvironmentBindingTransitions(framed.flow, *view, alternatives, phases,
      quota.Remaining());
  const auto* routes = std::get_if<EnvironmentBindingTransitions>(&traced);
  if (!routes) return {};
  quota.Step(routes->work);
  quota.Admit(routes->initial_allocations.capacity());
  quota.Admit(routes->sites.capacity(), sizeof(EnvironmentBindingTransitionSite));
  std::vector<std::optional<ExceptionNodeId>> allocations;
  quota.Admit(view->Environments().Size(), sizeof(allocations[0]));
  allocations.resize(view->Environments().Size());
  for (const auto& allocation : view->Allocations()) {
    quota.Step();
    if (allocation.environment.value >= allocations.size() || allocations[allocation.environment.value]) return {};
    allocations[allocation.environment.value] = ExceptionNodeId{allocation.instruction};
  }
  const auto declaration = [&](const auto& resolved) -> std::optional<FrameReadBinding> {
    const auto* storage = std::get_if<LexicalBinding>(&resolved);
    if (!storage) return {};
    FrameReadBinding result{*storage, {}};
    if (const auto* local = std::get_if<EnvironmentId>(&storage->environment)) {
      // A source-level invocation binding names one frame for the whole call.
      // A later installation may also be unique, but needs its own occurrence proof.
      if (local->value >= allocations.size() || !allocations[local->value] ||
          local->value >= routes->initial_allocations.size() || !routes->initial_allocations[local->value]) return {};
      result.allocation = allocations[local->value];
    }
    return result;
  };
  auto& reads = selection.reads;
  const auto reached = std::ranges::count_if(routes->sites, [&](const auto& site) {
    quota.Step(); return site.after.has_value();
  });
  quota.Admit(reached, sizeof(FrameReadChoice));
  reads.reserve(reached);
  quota.Admit(reads.capacity()-reached, sizeof(FrameReadChoice));
  bool exact_reads = true;
  // A frame allocated by this invocation has a known slot capacity even
  // when the method's inherited frame chain reaches the module.
  const bool check_slot_range = capture_gap != nullptr;
  for (std::size_t i = 0; i < routes->sites.size(); ++i) {
    quota.Step();
    const auto& site = routes->sites[i];
    if (site.phase != observations[i].phase || !site.before || view->Before()[site.phase.value] != site.before)
      return {};
    if (!site.after) continue;
    // A deferred GetValue has an exact source projection. Other observations
    // still leave the representative binding view available for a later,
    // independently proved slot-range approximation.
    const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&observations[i].operation);
    if (!cell || cell->kind != EnvironmentFrameAccessKind::kRead) {
      exact_reads = false;
      if (!check_slot_range) return {};
      continue;
    }
    const auto ordinary = declaration(view->Environments().Resolve(*site.before, cell->address));
    const auto alternate_storage = view->Environments().Resolve(*site.after, cell->address);
    if (check_slot_range && ordinary) {
      const auto* error = std::get_if<EnvironmentError>(&alternate_storage);
      if (error && *error == EnvironmentError::kSlotRange) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        PhasedCaptureGap gap{insn.origin.value_or(insn.pc), insn.pc, cell->address};
        const auto ancestor = view->Environments().Ancestor(*site.after, cell->address.depth);
        const auto* frame = std::get_if<EnvironmentRef>(&ancestor);
        const auto* local = frame ? std::get_if<EnvironmentId>(frame) : nullptr;
        if (local && local->value < allocations.size() && allocations[local->value]) {
          const auto* definition = view->Environments().Find(*local);
          const auto& node = framed.flow.nodes[allocations[local->value]->value];
          const auto& install = framed.flow.instructions[node.instruction.value];
          if (definition && cell->address.slot.value >= definition->allocation.slots)
            gap.slot_range = FrameSlotRangeEvidence{gap.pc, method, install.origin.value_or(install.pc),
                cell->address.slot, definition->allocation.slots};
        }
        gap.approximate_from_join = !exact_reads || !reads.empty();
        *capture_gap = gap;
        // A known out-of-range physical read has no JavaScript value proof.
        // Keep the checked ordinary view as an explicit approximation; unknown
        // capacity still takes the partial-source route. Scalar effects remain.
        if (gap.slot_range) return view;
        return {};
      }
    }
    const auto alternate = declaration(alternate_storage);
    if (!ordinary || !alternate) {
      exact_reads = false;
      if (!check_slot_range) return {};
    }
    if (exact_reads) reads.push_back({site.phase, *ordinary, *alternate});
  }
  if (!exact_reads || reads.empty()) return {};
  selection.alternatives = std::move(alternatives);
  return view;
}

// A renewed declaration can span concrete loop generations. An alternate
// path must select a fixed entry-relative cell. The ordinary path may read
// an allocated cell whose physical installation the source verifier can name.
// Captures and writes still need their own placement proofs.
std::optional<FrameReadArrivals> ProjectRenewedFrameReads(const analysis::FramedValueInput& framed,
    const analysis::EnvironmentRenewalEvidence& owner, analysis::EntryFrameCount entry_frames,
    PhaseBudget& quota, std::optional<PhasedCaptureGap>* gap) {
  using namespace analysis;
  const auto topology = owner.VerifiedTopology();
  if (!topology || owner.flow.get() != &framed.flow || owner.ssa.get() != &framed.ssa) return {};
  const auto reserve = [&]<class T>(std::vector<T>& rows, std::size_t size) {
    quota.Admit(size, sizeof(T));
    rows.reserve(size);
    quota.Admit(rows.capacity() - size, sizeof(T));
  };
  std::vector<EnvironmentFrameEdge> inactive;
  reserve(inactive, owner.proof.excluded.size());
  for (const auto& failure : owner.proof.excluded) {
    const auto& node = framed.flow.nodes[failure.source.value];
    for (std::uint8_t ordinal = 0; ordinal < node.successor_count; ++ordinal) {
      quota.Step();
      const auto& edge = node.successors[ordinal];
      if (edge.kind == ExceptionArcKind::kException && edge.target == failure.target)
        inactive.push_back({failure.source, ordinal, edge.kind});
    }
  }
  FrameReadArrivals result;
  reserve(result.alternatives, owner.proof.alternative_arrivals.size());
  std::ranges::set_difference(owner.proof.alternative_arrivals, inactive,
      std::back_inserter(result.alternatives), [&](auto a, auto b) { quota.Step(); return a < b; });
  if (result.alternatives.empty()) return {};
  const auto observations = framed.frames->Observations();
  std::vector<ExceptionNodeId> phases;
  reserve(phases, observations.size());
  for (const auto& site : observations) { quota.Step(); phases.push_back(site.phase); }
  auto traced = AnalyzeEnvironmentCaptureTransitions(framed.flow, result.alternatives, {}, phases,
      quota.Remaining(), inactive, &framed.ssa);
  const auto* paths = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!paths) return {};
  quota.Step(paths->work);
  quota.Admit(paths->sites.capacity(), sizeof(EnvironmentCaptureTransitionSite));
  const auto count = std::ranges::count_if(paths->sites, [&](const auto& site) {
    quota.Step(); return site.after_transition.Witness() != nullptr;
  });
  reserve(result.reads, count);
  struct AllocationSite {
    std::optional<ExceptionNodeId> phase;
    bool shared = false;
  };
  std::vector<AllocationSite> allocations;
  for (std::size_t i = 0; i < paths->sites.size(); ++i) {
    quota.Step();
    const auto& site = paths->sites[i];
    if (!site.after_transition.Witness()) continue;
    const auto* before = site.before_transition.Fixed();
    const auto* after = site.after_transition.Fixed();
    const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&observations[i].operation);
    const auto head = topology->before[site.phase.value];
    if (!cell || cell->kind != EnvironmentFrameAccessKind::kRead || !head) return {};
    const auto ordinary = topology->environments->Resolve(*head, cell->address);
    const auto* binding = std::get_if<LexicalBinding>(&ordinary);
    if (!binding) return {};
    if (!before || !after ||
        cell->address.depth.value < after->locals) {
      // A varying physical selection supplies no value proof. A verified
      // ordinary binding can still mark the boundary of an approximation.
      const auto* captured = std::get_if<CapturedDepth>(&binding->environment);
      if (gap && before && !after && (!captured || captured->value < entry_frames.value)) {
        const auto& insn = framed.flow.instructions[framed.flow.nodes[site.phase.value].instruction.value];
        *gap = PhasedCaptureGap{insn.origin.value_or(insn.pc), insn.pc, cell->address,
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
        reserve(allocations, topology->environments->Size());
        quota.Step(topology->environments->Size());
        allocations.resize(topology->environments->Size());
        for (const auto& allocation : topology->allocations) {
          quota.Step();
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
    }
    result.reads.push_back({site.phase, original,
          {{CapturedDepth{static_cast<std::uint32_t>(shifted)}, cell->address.slot}, {}}});
  }
  if (result.reads.empty()) return {};
  quota.Release(inactive.capacity() * sizeof(EnvironmentFrameEdge) + phases.capacity() * sizeof(ExceptionNodeId) +
      paths->sites.capacity() * sizeof(EnvironmentCaptureTransitionSite) +
      allocations.capacity() * sizeof(AllocationSite));
  return result;
}

std::vector<CloseCaptureDemand> CloseCaptureDemands(const analysis::ExceptionFlow& flow,
    const analysis::ExceptionBindingView& view, std::span<const FrameCloseArrival> arrivals, PhaseBudget& owner) {
  using namespace analysis;
  if (view.CaptureAncestry() != EnvironmentCaptureAncestry::kPreserveChain) return {};
  PhaseBudget scratch(owner.Remaining());
  std::vector<EnvironmentFrameEdge> transitions, inactive;
  std::vector<ExceptionNodeId> observations;
  const auto reserve = [&]<class T>(std::vector<T>& rows, std::size_t count) {
    scratch.Admit(count, sizeof(T));
    rows.reserve(count);
    scratch.Admit(rows.capacity() - count, sizeof(T));
  };
  reserve(transitions, arrivals.size());
  reserve(inactive, arrivals.size());
  for (const auto& arrival : arrivals) {
    scratch.Step();
    auto& edges = arrival.kind == FrameCloseArrivalKind::kCloseFailure ? transitions : inactive;
    edges.push_back({arrival.source, arrival.successor, ExceptionArcKind::kException});
  }
  if (transitions.empty()) return {};
  reserve(observations, view.Bindings().size());
  for (const auto& binding : view.Bindings()) {
    scratch.Step();
    observations.push_back({binding.instruction});
  }
  auto traced = AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, observations, scratch.Remaining(), inactive);
  const auto* proof = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!proof) return {};
  scratch.Admit(proof->sites.capacity(), sizeof(EnvironmentCaptureTransitionSite));
  scratch.Step(proof->work);
  if (!proof->exact) {
    owner.Step(scratch.Work());
    return {};
  }

  std::vector<CloseCaptureDemand> reads;
  reserve(reads, proof->sites.size());
  for (std::size_t i = 0; i < proof->sites.size(); ++i) {
    scratch.Step();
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
    scratch.Step();
    return std::pair{a.selection.depth, a.pc} < std::pair{b.selection.depth, b.pc};
  });
  owner.Admit(reads.capacity(), sizeof(CloseCaptureDemand));
  owner.Step(scratch.Work());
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
std::size_t PhasedMethod::AllocatedBytes() const { return storage_->bytes; }
std::uint64_t PhasedMethod::Work() const { return storage_->work; }

PhasedBody::PhasedBody(std::unique_ptr<const Storage> storage) : storage_(std::move(storage)) {}
PhasedBody::PhasedBody(PhasedBody&&) noexcept = default;
PhasedBody& PhasedBody::operator=(PhasedBody&&) noexcept = default;
PhasedBody::~PhasedBody() = default;
const analysis::ValueProgram& PhasedBody::Graph() const { return storage_->graph; }
std::shared_ptr<const ConditionalFrameBinding> PhasedBody::ConditionalBindingJoin() const { return storage_->conditional_binding_join; }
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
      storage_->protocols ? &*storage_->protocols : nullptr};
}
PhasedParameterPrelude::PhasedParameterPrelude(std::unique_ptr<const PhasedBody::Storage> storage,
    const abc::MethodBody& body, PhasedParameterCertificate certificate)
    : storage_(std::move(storage)), instructions_(body.instructions),
      tries_(body.tries), handlers_(body.handlers), certificate_(std::move(certificate)) {}
PhasedParameterPrelude::~PhasedParameterPrelude() = default;
PhasedParameterSource PhasedParameterPrelude::Source() const {
  return {storage_->identity, storage_->target, storage_->callable, storage_->graph, storage_->Input(),
      storage_->regions, storage_->cells ? &*storage_->cells : nullptr};
}
bool PhasedParameterPrelude::Matches(const abc::MethodBody& body, const abc::FrameLayout& frame) const {
  const auto same = [](auto input, const auto& owned) {
    return input.data() == owned.data() && input.size() == owned.size();
  };
  return storage_->frame == frame && same(instructions_, body.instructions) &&
      same(tries_, body.tries) && same(handlers_, body.handlers);
}
std::size_t PhasedParameterPrelude::AllocatedBytes() const { return storage_->bytes; }
std::uint64_t PhasedParameterPrelude::Work() const { return storage_->work; }
std::size_t PhasedBody::AllocatedBytes() const { return storage_->bytes + (continuation_ ? continuation_->bytes : 0); }
std::uint64_t PhasedBody::Work() const { return storage_->work + (continuation_ ? continuation_->work : 0); }
std::variant<std::uint64_t, ExceptionControlError> PhasedBody::RetryLexicalScope(
    const abc::MethodBody& body, LexicalScopeDemand scope, analysis::SemanticBudget budget) {
  using Error = ExceptionControlError;
  try {
    if (continuation_ || storage_->protocols) return Error::kStructure;
    if (std::holds_alternative<ForwardCaptureScopeDemand>(scope) && !storage_->control.skeleton.loops.empty())
      return Error::kStructure;
    PhaseBudget quota(budget);
    quota.Admit(sizeof(ContinuationRetry));
    auto result = BuildExceptionControl(body, storage_->graph, storage_->Input(), storage_->regions,
        quota.Remaining(), nullptr, {}, {}, TryExitMode::kLexical, scope);
    if (const auto* error = std::get_if<Error>(&result)) return *error;
    auto* control = std::get_if<ExceptionControl>(&result);
    if (!control) return Error::kStructure;
    quota.Admit(control->allocated_bytes);
    quota.Step(control->work);
    continuation_ = std::make_unique<ContinuationRetry>(ContinuationRetry{
        std::move(*control), quota.Bytes(), quota.Work()});
    return quota.Work();
  } catch (PhasedMethodError error) {
    return error == PhasedMethodError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, ForOfPlacementFailure> PhasedBody::RetryIteratorContinuation(
    const abc::MethodBody& body, const TreeCensusFailure& activation, analysis::SemanticBudget budget) {
  using E = ForOfPlacementError;
  try {
    if (continuation_ || !storage_->protocols) return ForOfPlacementFailure{E::kActivation, {}, {}, activation};
    PhaseBudget q(budget); q.Admit(sizeof(ContinuationRetry));
    const auto& original = storage_->protocol_body ? *storage_->protocol_body : body;
    auto result = ProveIteratorContinuations(original, storage_->graph, storage_->Input(), storage_->regions,
        *storage_->protocols, storage_->control, activation, q.Remaining());
    if (const auto* f = std::get_if<ForOfPlacementFailure>(&result)) return *f;
    auto proof = std::get<IteratorContinuationProof>(std::move(result)); q.Admit(proof.allocated_bytes); q.Step(proof.work);
    auto shared = q.Shared<IteratorContinuationProof>(std::move(proof));
    auto planned = BuildExceptionControl(original, storage_->graph, storage_->Input(), storage_->regions,
        q.Remaining(), &*storage_->protocols, shared,storage_->control.single_pass);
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
    auto control = std::get<ExceptionControl>(std::move(planned)); q.Admit(control.allocated_bytes); q.Step(control.work);
    auto retry = std::make_unique<ContinuationRetry>(ContinuationRetry{std::move(control), q.Bytes(), q.Work()});
    const auto work = retry->work; continuation_ = std::move(retry); return work;
  } catch (PhasedMethodError e) {
    return ForOfPlacementFailure{e == PhasedMethodError::kWorkLimit ? E::kWorkLimit : E::kResourceLimit, {}, {}, activation};
  } catch (const std::bad_alloc&) { return ForOfPlacementFailure{E::kResourceLimit, {}, {}, activation};
  } catch (const std::length_error&) { return ForOfPlacementFailure{E::kResourceLimit, {}, {}, activation}; }
}

std::variant<PhasedBody, PhasedMethodError, PhasedInputFailure, PhasedFlowFailure, PhasedModuleFailure,
    PhasedImportFailure, PhasedControlFailure, std::shared_ptr<PhasedParameterPrelude>> PhasedBody::Build(
    const FunctionContext& context, const abc::MethodBody& body, analysis::SemanticBudget budget,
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
    const ArrayRestStoreGap* raw_rest, analysis::LexicalAllocationFailures lexical_allocations) {
  MethodPerformanceScope performance(MethodPhase::kPrepare);
  using namespace analysis;
  try {
    if (!IsSourceContract(context.Identity().contract)) return Error::kContract;
    PhaseBudget quota(budget);
    quota.Admit(sizeof(Storage));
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
          quota.Step();
          if (source_pcs[i] <= source_pcs[i - 1]) return Error::kInput;
        }
        quota.Admit(private_fields.size(), sizeof(PrivateFieldSite));
        projected_fields.reserve(private_fields.size());
        quota.Admit(projected_fields.capacity() - private_fields.size(), sizeof(PrivateFieldSite));
      }
      for (const auto& field : private_fields) {
        quota.Step();
        if (field.action == PrivateFieldAction::kDefine ||
            *owner != std::pair{field.field.creator, field.field.creation}) return Error::kInput;
        if (source_pcs.empty()) continue;
        const auto original = std::ranges::lower_bound(source_pcs, field.pc, [&](auto left, auto right) {
          quota.Step();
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
        frame.registers, {quota.Remaining().bytes, quota.Remaining().work}, awaits, &frame, yields, patterns,
        PrivateNameUse::kRejectUnproved, nullptr,
        remapped_fields ? std::span<const PrivateFieldSite>{projected_fields} : private_fields, {},
        lexical_allocations);
    const auto field_storage = projected_fields.capacity() * sizeof(PrivateFieldSite);
    std::vector<PrivateFieldSite>{}.swap(projected_fields);
    quota.Release(field_storage);
    if (!std::holds_alternative<ExceptionFlow>(flow_result)) {
      return std::visit([&](const auto& failure) -> PhasedFlowFailure {
        using T = std::decay_t<decltype(failure)>;
        if constexpr (std::is_same_v<T, ExceptionFlow>) {
          // Not visited: keeps the success graph out of the failure envelope.
          throw Error::kInput;
        } else {
          PhasedFlowFailure result{PhaseError(failure, Error::kInput), failure, context.Target(), {}, {}};
          if (const auto* generator = result.UnnormalizedGeneratorEntry()) {
            result.allocated_bytes = budget.bytes - quota.Remaining().bytes + generator->allocated_bytes;
            result.work = budget.work - quota.Remaining().work + generator->work_units;
          }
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
    quota.Admit(std::get<ExceptionFlow>(flow_result).allocated_bytes);
    auto lifted = std::get<ExceptionFlow>(std::move(flow_result));
    if (constructor_returns) {
      if (lifted.frame != std::optional{frame} || lifted.instructions.size() != body.instructions.size())
        return Error::kInput;
      quota.Admit(constructor_returns->ports.capacity(), sizeof(ConstructorReturnPort));
      for (const auto& port : constructor_returns->ports) {
        quota.Step();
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
      quota.Step();const auto& instruction=lifted.instructions[i];
      if (ordinary_generator && RequiresHomeObject(instruction.operation)) {
        // The private generator is not a method and has no lexical super.
        // Keep this member as the same typed input gap until that binding can
        // be represented without changing reference or argument evaluation.
        quota.Step(lifted.work_units);
        PhasedFlowFailure result{Error::kInput,
            SemanticFailure{SemanticError::kUnnormalizedGeneratorEntry, source_pcs[i]},
            context.Target(), source_pcs[i], instruction.pc};
        result.allocated_bytes = budget.bytes - quota.Remaining().bytes;
        result.work = quota.Work();
        return result;
      }
      hole_marker |= std::holds_alternative<LoadHole>(instruction.operation);
      named_guard |= AccumulatorGuard(std::get_if<HoleGuard>(&instruction.operation));
      if (const auto* load = std::get_if<ModuleLoad>(&instruction.operation);
          load && (load->domain == ModuleDomain::kSendable || context.ModuleDomain() == ModuleDomain::kSendable)) {
        if (SendableOutput(context.Identity().contract) != SendableOutputPolicy::kArkDirectiveV1)
          return PhasedFlowFailure{Error::kInput, SemanticFailure{SemanticError::kUnsupportedInstruction, instruction.pc},
              context.Target(), source_pcs.empty() ? instruction.pc : source_pcs[i], instruction.pc};
        if (!MatchesModuleReadOwner(context.Identity().profile, context.ModuleDomain(),
            load->space, load->domain, module_storage))
          return Error::kModules;
      }
    }
    for (std::size_t i = 0; i < source_pcs.size(); ++i) {
      if (i && !remapped_fields && source_pcs[i] <= source_pcs[i - 1]) return Error::kInput;
      lifted.instructions[i].origin = source_pcs[i];
    }
    quota.Step(lifted.work_units);
    const auto build_ssa = [&](const ExceptionFlow& phases) {
      IdfQuota work{quota.Remaining().work};
      auto result = PhaseResult<ExceptionSsa>(ExceptionSsa::Build(phases, frame.registers,
          work, {quota.Remaining().bytes}), Error::kSsa);
      quota.Step(work.Consumed());
      return result;
    };
    std::optional<ExceptionSsa> ssa_value{build_ssa(lifted)};
    std::optional<ExceptionValueFlow> original_values;
    if (hole_marker && named_guard && RefineNamedTdz(lifted, *ssa_value, quota, original_values)) {
      ssa_value.reset();
      ssa_value.emplace(build_ssa(lifted));
    }
    auto working_flow = quota.Shared<ExceptionFlow>(std::move(lifted));
    const auto& flow = *working_flow;
    const auto ssa_begin = quota.Bytes();
    quota.Admit(ssa_value->AllocatedBytes());
    auto ssa_owner = quota.Shared<const ExceptionSsa>(std::move(*ssa_value));
    const auto ssa_bytes = quota.Bytes() - ssa_begin;
    constexpr std::uint64_t kLegacyEnvironmentVisitBound =
        4 + 2 * std::numeric_limits<std::uint32_t>::digits;
    const auto release_original_values = [&] {
      if (original_values) {
        quota.Release(original_values->AllocatedBytes());
        original_values.reset();
      }
    };
    std::shared_ptr<ConditionalFrameBinding> conditional_binding_join;
    std::shared_ptr<PhasedOmissionRefusal> frame_omission_refusal;
    const auto prepare_environments = [&]() -> std::variant<EnvironmentFlow, PhasedFlowFailure> {
      const auto& ssa = *ssa_owner;
      std::shared_ptr<const EnvironmentDemand> unresolved_demand;
      auto environment_result = AnalyzeExceptionEnvironments(flow,
          {quota.Remaining().bytes}, entry_frames, unresolved_demand);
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
        // The failed legacy scratch is gone; retain only its bounded census work
        // alongside the already charged immutable flow/SSA during the retry.
        if (flow.nodes.size() >
            quota.Remaining().work / kLegacyEnvironmentVisitBound)
          throw Error::kWorkLimit;
        quota.Step(flow.nodes.size() * kLegacyEnvironmentVisitBound);
        const auto demand_bytes = unresolved_demand ? unresolved_demand->RetainedBytes() : 0;
        quota.Admit(demand_bytes);
        // Legacy-first, typed admission. All physical definitions and original
        // exceptional ports remain in the owner-held, independently replayed
        // proof.
        constexpr auto renewal_resources = kSourceResourceFailures == ResourceFailureScope::kExcluded
            ? EnvironmentRenewalResources::kExcluded : EnvironmentRenewalResources::kObservable;
        auto renewed = ProveEnvironmentRenewal(flow, ssa, renewal_resources,
            quota.Remaining(), std::move(unresolved_demand));
        const auto* renewed_proof = std::get_if<EnvironmentRenewal>(&renewed);
        if (!renewed_proof || !renewed_proof->pop_demand) quota.Release(demand_bytes);
        if (const auto* error =
                std::get_if<EnvironmentRenewalFailure>(&renewed)) {
          failure.renewal = *error;
          // An unchanged flow/SSA can lend its raw facts to frame selection.
          // This scratch scope accounts for the table while importing values.
          auto values = std::move(original_values);
          original_values.reset();
          if (values) quota.Release(values->AllocatedBytes());
          auto physical = PhaseBudget(quota.Remaining());
          if (const auto& join = error->frame_join) {
            physical.Admit(join->allocated_bytes);
            physical.Step(join->work);
            const auto& where = flow.instructions[flow.nodes[join->phase.value].instruction.value];
            failure.pc = where.origin.value_or(where.pc);
            failure.working_pc = where.pc;
            // Import the original scalar operations and frame selectors together
            // without granting any source binding or lexical value-domain premise.
            if (!values) values = BuildUnboundExceptionValues(flow, ssa, physical);
            if (values) {
              auto remaining = physical.Remaining();
              if (values->AllocatedBytes() <= remaining.bytes) {
                remaining.bytes -= values->AllocatedBytes();
                const FramedValueInput framed{flow, ssa, *values, frame, join->frames};
                auto imported = BuildFramedValues(framed, remaining);
                if (auto* projected = std::get_if<FramedValueProgram>(&imported)) {
                  physical.Admit(projected->AllocatedBytes());
                  physical.Step(projected->Work());
                  if (binding) {
                    // The unbound value facts remain live with the projected
                    // graph while the close relation is checked.
                    auto allowance = physical.Remaining();
                    if (values->AllocatedBytes() <= allowance.bytes) {
                      allowance.bytes -= values->AllocatedBytes();
                      PhaseBudget close(allowance);
                      bool terminal_scope_exit = false;
                      std::vector<FrameCloseArrival> other_close_arrivals;
                      try {
                        auto arrivals = CloseArrivals(body, *binding, context.Target(),
                            context.Identity().contract, framed, *projected, join->phase, close);
                        physical.Admit(close.Bytes()); physical.Step(close.Work());
                        if (arrivals) {
                          failure.frame_close_arrivals = std::move(arrivals->arrivals);
                          other_close_arrivals = std::move(arrivals->other_arrivals);
                          terminal_scope_exit = arrivals->terminal_scope_exit;
                        }
                      } catch (Error error) {
                        if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
                      }
                      allowance = physical.Remaining();
                      const bool partial = lexical_bindings == LexicalBindingMode::kPartialMember &&
                          context.ClassContext() && !context.ClassContext()->Constructor() && failure.pc;
                      const bool partial_closure = lexical_bindings == LexicalBindingMode::kPartialClosure;
                      if ((!failure.frame_close_arrivals.empty() || partial || partial_closure) &&
                          values->AllocatedBytes() <= allowance.bytes) {
                        allowance.bytes -= values->AllocatedBytes();
                        PhaseBudget bindings(allowance);
                        try {
                          std::optional<FrameReadArrivals> reads;
                          const bool module_class_gap = partial && entry_frames.coverage == EntryFrameCoverage::kModuleChain;
                          auto* capture_gap = partial_closure || module_class_gap ? &failure.capture_gap : nullptr;
                          std::vector<EnvironmentFrameEdge> renewal_arrivals;
                          auto* renewal_input = module_class_gap ? &renewal_arrivals : nullptr;
                          auto candidate = failure.frame_close_arrivals.empty()
                              ? SelectFrameReads(framed, context.Target(), join->phase, reads.emplace(), bindings,
                                  failure.frame_binding_refusal, capture_gap, entry_frames, renewal_input)
                              : BindCloseArrivals(framed, failure.frame_close_arrivals, bindings,
                                                  failure.frame_binding_refusal);
                          if (!candidate && failure.frame_binding_refusal &&
                              !failure.frame_close_arrivals.empty() && !other_close_arrivals.empty()) {
                            // The other handlers borrow the same checked close outcomes. Keep the
                            // union only if the representative analysis verifies the whole method.
                            auto combined = MergeCloseArrivals(failure.frame_close_arrivals,
                                other_close_arrivals, bindings);
                            std::optional<FrameBindingRefusal> combined_refusal;
                            candidate = BindCloseArrivals(framed, combined, bindings, combined_refusal);
                            if (candidate) {
                              physical.Release(failure.frame_close_arrivals.capacity() * sizeof(FrameCloseArrival));
                              failure.frame_close_arrivals = std::move(combined);
                              failure.frame_binding_refusal.reset();
                              terminal_scope_exit = false;
                            } else bindings.Release(combined.capacity() * sizeof(FrameCloseArrival));
                          }
                          if (!candidate && !reads && failure.frame_binding_refusal && partial) {
                            // The close-only view can miss a handler reached by both
                            // iterator completion and ordinary abrupt evaluation.
                            // Keep the complete arrival partition for source validation.
                            std::optional<FrameBindingRefusal> alternate_refusal;
                            candidate = SelectFrameReads(framed, context.Target(), join->phase, reads.emplace(), bindings,
                                alternate_refusal, module_class_gap ? capture_gap : nullptr, entry_frames, renewal_input);
                            if (candidate) {
                              failure.frame_binding_refusal.reset();
                              terminal_scope_exit = false;
                            } else reads.reset();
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
                          const bool bind = partial_binding || lexical_bindings == LexicalBindingMode::kDraft;
                          if (candidate && !bind)
                            failure.frame_bindings = bindings.Shared<const ExceptionBindingView>(std::move(*candidate));
                          if (candidate && (!bind || (partial_closure && !reads)) &&
                              context.CreationSite() && !context.ClassContext()) {
                            // Record physical close selections before publishing
                            // either the fallback refusal or the ordinary body.
                            // The creator family will resolve these capacities.
                            try {
                              const auto& view = bind ? *candidate : *failure.frame_bindings;
                              failure.close_capture_demands = CloseCaptureDemands(framed.flow, view,
                                  failure.frame_close_arrivals, bindings);
                            } catch (Error error) {
                              if (error != Error::kResourceLimit && error != Error::kWorkLimit) throw;
                            }
                          }
                          if (!candidate && partial && renewal_arrivals.empty()) {
                            // A handler's own operands can have different
                            // unresolved frame tails after another handler
                            // rethrows. Discover a declaration-only partition
                            // from the original phase arcs in this case.
                            auto proposed = ProposeEnvironmentFrameArrivals(flow, bindings.Remaining(),
                                MethodTiming::Poll<>);
                            if (auto* partition = std::get_if<RepresentativeFrameArrivals>(&proposed)) {
                              bindings.Step(partition->work);
                              bindings.Admit(partition->alternatives.capacity(), sizeof(EnvironmentFrameEdge));
                              renewal_arrivals = std::move(partition->alternatives);
                            }
                          }
                          if (!candidate && !renewal_arrivals.empty()) {
                            const auto recover_renewed_bindings = [&] {
                              // Only declaration inference uses the alternate
                              // view. Replay physical frame choices separately
                              // and retain the original scalar graph for source checks.
                              auto retried = ProveEnvironmentRenewal(flow, ssa, renewal_resources,
                                  bindings.Remaining(), {}, renewal_arrivals);
                              auto* proof = std::get_if<EnvironmentRenewal>(&retried);
                              if (!proof) return;
                              bindings.Admit(proof->allocated_bytes); bindings.Step(proof->work);
                              auto prepared = carry == EnvironmentCarryMode::kTopologyOnly && !proof->carries.empty()
                                  ? EnvironmentRenewalEvidence::PrepareCarry(
                                      working_flow, ssa_owner, std::move(*proof), bindings.Remaining())
                                  : EnvironmentRenewalEvidence::PrepareConditional(
                                      working_flow, ssa_owner, std::move(*proof), bindings.Remaining());
                              auto* checked = std::get_if<EnvironmentRenewalEvidence>(&prepared);
                              if (!checked) return;
                              const auto topology = *checked->VerifiedTopology();
                              bindings.Admit(topology.allocated_bytes); bindings.Step(topology.work);
                              auto choices = ProjectRenewedFrameReads(framed, *checked, entry_frames, bindings,
                                  &failure.capture_gap);
                              // Approximation keeps the ordinary declaration hypothesis.
                              // It never certifies physical reads on alternate arrivals.
                              const bool approximate = !choices &&
                                  lexical_bindings == LexicalBindingMode::kPartialMember &&
                                  failure.capture_gap &&
                                  failure.capture_gap->kind == PhasedCaptureGapKind::kFrameSelection;
                              if (!choices && !approximate) return;
                              auto projected = checked->CopyTopology(bindings.Remaining());
                              auto* value = std::get_if<EnvironmentFlow>(&projected);
                              if (!value) return;
                              bindings.Admit(value->allocated_bytes); bindings.Step(value->instruction_visits);
                              auto evidence = bindings.Shared<const EnvironmentRenewalEvidence>(std::move(*checked));
                              auto condition = bindings.Shared<ConditionalFrameBinding>(ConditionalFrameBinding{
                                  context.Target(), *failure.pc, value->bindings.size(), false, {}, std::move(choices)});
                              if (approximate) condition->ordinary_frame_approximation = failure.capture_gap->pc;
                              value->renewal = std::move(evidence);
                              conditional_binding_join = std::move(condition);
                              environment_result = std::move(*value);
                            };
                            recover_renewed_bindings();
                          }
                          physical.Admit(bindings.Bytes()); physical.Step(bindings.Work());
                          if (candidate && bind) {
                            if (partial_binding) {
                              auto condition = physical.Shared<ConditionalFrameBinding>(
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
                      physical.Release(other_close_arrivals.capacity() * sizeof(FrameCloseArrival));
                    }
                  }
                  if (!std::holds_alternative<EnvironmentFlow>(environment_result))
                    failure.framed_values = physical.Shared<const FramedValueProgram>(std::move(*projected));
                }
              }
            }
          }
          if (const auto* draft = std::get_if<EnvironmentFlow>(&environment_result)) {
            if (conditional_binding_join && error->frame_join) {
              failure.allocated_bytes = quota.Bytes() + physical.Bytes();
              failure.work = quota.Work() + physical.Work();
              if (IsOmittablePhasedFrame(failure)) {
                // Preserve the already-checked frame omission for this member.
                // The conditional import has no source lifetime proof yet.
                const auto before = physical.Bytes();
                const auto demand_bytes = failure.close_capture_demands.capacity() * sizeof(CloseCaptureDemand);
                frame_omission_refusal = physical.Shared<PhasedOmissionRefusal>(std::move(failure));
                quota.Admit(demand_bytes);
                quota.Admit(error->frame_join->allocated_bytes + physical.Bytes() - before);
              }
            }
            // Frame discovery ends here. The original flow/SSA and draft binding
            // tables survive; the unbound import and its scratch are released.
            quota.Step(physical.Work() - draft->instruction_visits);
          } else {
            quota.Admit(physical.Bytes()); quota.Step(physical.Work());
            if (error->frame_join) {
              failure.allocated_bytes = quota.Bytes();
              failure.work = quota.Work();
            }
            // The original frame and SSA identities still match here. Keep
            // the unbound value result for a possible numeric-port retry.
            if (values && values->AllocatedBytes() <= quota.Remaining().bytes) {
              quota.Admit(values->AllocatedBytes());
              original_values = std::move(values);
            }
            return failure;
          }
        } else {
          release_original_values();
          auto proof = std::get<EnvironmentRenewal>(std::move(renewed));
          quota.Admit(proof.allocated_bytes);
          quota.Step(proof.work);
          if (carry == EnvironmentCarryMode::kTopologyOnly && !proof.carries.empty()) {
            auto checked = EnvironmentRenewalEvidence::PrepareCarry(
                working_flow, ssa_owner, std::move(proof), quota.Remaining());
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&checked)) {
              failure.renewal = *error;
              return failure;
            }
            auto sealed = std::get<EnvironmentRenewalEvidence>(std::move(checked));
            quota.Admit(sealed.CarriedTopology()->allocated_bytes);
            quota.Step(sealed.CarriedTopology()->work);
            auto evidence = quota.Shared<const EnvironmentRenewalEvidence>(std::move(sealed));
            auto projected = evidence->CopyTopology(quota.Remaining());
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&projected)) {
              failure.renewal = *error;
              return failure;
            }
            auto value = std::get<EnvironmentFlow>(std::move(projected));
            value.renewal = std::move(evidence);
            environment_result = std::move(value);
          } else {
            auto projected = ProjectRenewedEnvironments(flow, ssa, proof, quota.Remaining());
            if (const auto* error = std::get_if<EnvironmentRenewalFailure>(&projected)) {
              failure.renewal = *error;
              return failure;
            }
            auto evidence = quota.Shared<const EnvironmentRenewalEvidence>(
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
        inactive_numeric_exceptions = RefineNumericExceptions(*working_flow, *ssa_owner, handler, quota,
            original_values);
        if (!inactive_numeric_exceptions.empty()) {
          release_original_values();
          quota.Release(ssa_bytes);
          ssa_owner.reset();
          auto rebuilt = build_ssa(flow);
          quota.Admit(rebuilt.AllocatedBytes());
          ssa_owner = quota.Shared<const ExceptionSsa>(std::move(rebuilt));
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
    quota.Admit(environments.allocated_bytes); quota.Step(environments.instruction_visits);
    quota.Admit(initialized_modules.size(), sizeof(LanguageLoadFact));
    std::vector<LanguageLoadFact> initialized(initialized_modules.begin(), initialized_modules.end());
    quota.Admit(initialized.capacity() - initialized_modules.size(), sizeof(LanguageLoadFact));
    if (context.IsModuleEntry()) {
      // The module entry owns its record's bindings: nothing is initialized at
      // its start, and its own stores initialize later local loads.
      if (!initialized.empty()) return Error::kModules;
      auto proved = ProveEntryModuleLoads(flow, quota.Remaining());
      if (const auto* error = std::get_if<ModuleInitializationError>(&proved))
        return *error == ModuleInitializationError::kWorkLimit ? Error::kWorkLimit :
            *error == ModuleInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kModules;
      initialized = std::get<std::vector<LanguageLoadFact>>(std::move(proved));
      quota.Admit(initialized.capacity(), sizeof(LanguageLoadFact));
    }
    quota.Step(initialized.size());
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
    for (const auto& instruction : flow.instructions) {
      quota.Step();
      lexical_reads |= std::holds_alternative<LexicalLoad>(instruction.operation);
      // An entry premise cannot cover a receiver-changing super protocol.
      // Async await here is owner-normalized and restores this same frame;
      // raw suspend/resume is not admitted by the common semantic importer.
      // Pinned runtime: RuntimeStubs::SaveFrameToContext saves This/Method;
      // interpreter-inl.cpp restores state->thisObj/function on resume.
      if ((std::holds_alternative<SuperForward>(instruction.operation) || std::holds_alternative<SuperRange>(instruction.operation) ||
          std::holds_alternative<SuperSpread>(instruction.operation))) receiver = FrameReceiver::kUnknown;
    }
    sendable_slots.initialized_receiver = context.InitializerSite() ? context.InitializerSite()->sendable_receiver : std::nullopt;
    if (sendable_slots.initialized_receiver && receiver != FrameReceiver::kInitialized) return Error::kValues;
    auto modules = PhaseResult<ExceptionModules>(ProveExceptionModules(flow, ssa,
        quota.Remaining(), initialized, module_reads, sendable_slots), Error::kValues);
    quota.Admit(modules.AllocatedBytes()); quota.Step(modules.work_units);
    std::optional<ExceptionLocals> locals;
    if (lexical_reads) {
      locals = PhaseResult<ExceptionLocals>(ProveExceptionLocals(flow, environments,
          quota.Remaining(), {}, writes), Error::kValues);
      quota.Admit(locals->AllocatedBytes()); quota.Step(locals->plan.work_units);
    }
    std::optional<ExceptionCaptures> captures;
    if (capture_mode == CapturedValues::kLanguage) {
      captures = PhaseResult<ExceptionCaptures>(PlanExceptionCaptures(flow, environments,
          quota.Remaining()), Error::kValues);
      quota.Admit(captures->AllocatedBytes()); quota.Step(captures->work_units);
    } else if (capture_mode != CapturedValues::kReject) return Error::kValues;
    auto loads = std::move(modules.loads);
    const auto additional_loads = (locals ? locals->loads.size() : 0) + (captures ? captures->loads.size() : 0);
    if (additional_loads > loads.capacity() - loads.size()) {
      const auto old_capacity = loads.capacity();
      const auto total = loads.size() + additional_loads;
      quota.Admit(total, sizeof(ExceptionLoadFact)); loads.reserve(total);
      quota.Admit(loads.capacity() - total, sizeof(ExceptionLoadFact));
      quota.Release(old_capacity * sizeof(ExceptionLoadFact));
    }
    quota.Step(additional_loads);
    if (locals) loads.insert(loads.end(), locals->loads.begin(), locals->loads.end());
    if (captures) loads.insert(loads.end(), captures->loads.begin(), captures->loads.end());
    std::vector<EntryValueFact> entries;
    quota.Admit(ssa.Values().size(), sizeof(EntryValueFact));
    entries.reserve(ssa.Values().size());
    quota.Admit(entries.capacity() - ssa.Values().size(), sizeof(EntryValueFact));
    for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
      quota.Step();
      const auto& value = ssa.Values()[i];
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
        entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
    }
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
    const auto build_values = [&](ExceptionThrowRefinement refinement, IdfQuota& work) {
      const bool owner = refinement == ExceptionThrowRefinement::kGuardedCatchPayload;
      return ExceptionValueFlow::Build(flow, ssa, entries, work, {quota.Remaining().bytes},
          kSourcePendingExceptions, loads, {}, kSourceCallResults, receiver, kSourceArithmetic,
          refinement, globals, owner ? flow_owner : nullptr, owner ? ssa_owner : nullptr);
    };
    const auto fixed_inputs = quota;
    std::optional<ExceptionControlRegionFailure> retry;
    std::size_t previous_peak = 0;
    const auto peak_bytes = [&] { return std::max(previous_peak, quota.Bytes()); };
    for (;;) {
      if (retry) {
        // The first attempt's downstream owners went out of scope. Keep its
        // peak and charged work while admitting a fresh set of value facts.
        previous_peak = quota.Bytes();
        const auto spent_work = quota.Work() - fixed_inputs.Work();
        quota = fixed_inputs;
        quota.Step(spent_work);
      }
      IdfQuota value_work{quota.Remaining().work};
      auto values = PhaseResult<ExceptionValueFlow>(build_values(environments.renewal || retry
          ? ExceptionThrowRefinement::kGuardedCatchPayload : ExceptionThrowRefinement::kNone, value_work),
          Error::kValues);
      quota.Admit(values.AllocatedBytes()); quota.Step(value_work.Consumed());
      VerifyNumericExceptions(flow, ssa, environments, values, inactive_numeric_exceptions, quota);
      const auto arguments = frame.extra_arguments ? std::optional{ArgumentFrameFact{frame}} : std::nullopt;
      const auto verify_inputs = [&] {
        return VerifyExceptionInputs(flow, ssa, environments, values, quota.Remaining().work,
            arguments ? &*arguments : nullptr, ExceptionInputDomain::kHoleTransport, initialized,
            quota.Remaining().bytes);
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
          quota.Step();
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
          input_gap = PhasedInputFailure{*failure, peak_bytes(), quota.Work() + failure->work_units, failure->pc};
        }
        quota.Step(std::visit([](const auto& result) { return result.work_units; }, verified));
        IdfQuota refined_work{quota.Remaining().work};
        auto refined = PhaseResult<ExceptionValueFlow>(
            build_values(ExceptionThrowRefinement::kGuardedNonHole, refined_work), Error::kValues);
        quota.Admit(refined.AllocatedBytes()); quota.Step(refined_work.Consumed());
        values = std::move(refined);
        verified = verify_inputs();
      }
      if (needs_refinement()) {
        // The small throw proof can miss a guarded exception on a loop lap or
        // after a phi. Hand off the activation-safe proof with the imported IR.
        quota.Step(std::visit([](const auto& result) { return result.work_units; }, verified));
        IdfQuota current_work{quota.Remaining().work};
        auto current = build_values(ExceptionThrowRefinement::kGuardedCatchPayload, current_work);
        if (const auto* error = std::get_if<ValueFlowFailure>(&current)) {
          if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified); error->throw_domain && failure) {
            auto cause = *failure; cause.throw_domain = error->throw_domain;
            const auto working = cause.pc;
            if (cause.node && cause.node->value < flow.nodes.size()) {
              const auto instruction = flow.nodes[cause.node->value].instruction;
              if (instruction.value < flow.instructions.size())
                cause.pc = flow.instructions[instruction.value].origin.value_or(working);
            }
            return PhasedInputFailure{cause, peak_bytes(), quota.Work() + current_work.Consumed(), working};
          }
          return PhaseError(*error, Error::kValues);
        }
        quota.Step(current_work.Consumed());
        values = std::get<ExceptionValueFlow>(std::move(current));
        quota.Admit(values.AllocatedBytes());
        verified = verify_inputs();
      }
      if (const auto* failure = std::get_if<ExceptionInputFailure>(&verified)) {
        auto original = *failure;
        if (original.node && original.node->value < flow.nodes.size()) {
          const auto site = flow.nodes[original.node->value].instruction;
          if (site.value < flow.instructions.size())
            original.pc = flow.instructions[site.value].origin.value_or(original.pc);
        }
        return PhasedInputFailure{original, peak_bytes(), quota.Work() + failure->work_units, failure->pc};
      }
      auto proof = std::get<ExceptionInputProof>(std::move(verified));
      proof.module_reads = module_reads;
      quota.Step(proof.work_units);
      const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
      auto built_import = BuildPhasedValues(input, quota.Remaining());
      if (const auto* failure = std::get_if<ValueImportFailure>(&built_import)) {
        auto original = *failure;
        // Import PCs belong to the working body. A creation PC is never a
        // substitute for a failed child site, including site-less quota errors.
        if (failure->pc) {
          for (const auto& instruction : flow.instructions) {
            quota.Step();
            if (instruction.pc == *failure->pc) {
              original.pc = instruction.origin.value_or(instruction.pc);
              break;
            }
          }
        }
        return PhasedImportFailure{PhaseError(*failure, Error::kImport), original,
            context.Target(), failure->pc};
      }
      auto imported = std::get<ImportedPhases>(std::move(built_import));
      quota.Admit(imported.allocated_bytes); quota.Step(imported.work);
      auto classes = PhaseResult<PhasedClassSites>(
          BuildPhasedClassSites(imported.graph, quota.Remaining()),
          Error::kValues);
      quota.Admit(classes.allocated_bytes);
      quota.Step(classes.work);
      bool needs_cells = false;
      bool needs_sendable_environment = false;
      for (const auto& op : imported.graph.ops) {
        quota.Step();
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
            imported.graph, quota.Remaining()), Error::kEnvironment);
        quota.Admit(topology.allocated_bytes - sizeof(ValueEnvironments));
        quota.Step(topology.work);
        sendable_environments = quota.Shared<const ValueEnvironments>(std::move(topology));
      }
      std::optional<ValueEnvironments> cell_environments;
      std::optional<CellPlan> cells;
      if (needs_cells) {
        // Keep working IDs with their owner. Original phase EnvironmentIds are
        // a separate namespace; capture rebasing must use allocation provenance.
        cell_environments = PhaseResult<ValueEnvironments>(BuildPhasedValueEnvironments(
            imported.graph, quota.Remaining()), Error::kEnvironment);
        quota.Admit(cell_environments->allocated_bytes); quota.Step(cell_environments->work);
        cells = PhaseResult<CellPlan>(BuildPhasedCellPlan(imported.graph, *cell_environments,
            quota.Remaining()), Error::kCells);
        quota.Admit(cells->allocated_bytes); quota.Step(cells->work);
      }
      std::optional<ModuleGuards> guards;
      std::optional<ModuleAliases> aliases;
      if (!modules.reads.empty() || std::any_of(imported.graph.ops.begin(), imported.graph.ops.end(),
          [&](const auto& op) { quota.Step(1); return op.life == ValueLife::kLive &&
              std::holds_alternative<ValueModuleWrite>(op.operation); })) {
        auto guarded = BuildPhasedModuleGuards(input, imported.graph, quota.Remaining());
        if (const auto* failure = std::get_if<ModuleGuardError>(&guarded))
          return PhasedModuleFailure{PhaseError(*failure, Error::kImport), *failure};
        guards = std::get<ModuleGuards>(std::move(guarded));
        quota.Admit(guards->allocated_bytes); quota.Step(guards->work);
        if (binding) {
          const auto position = context.Position().value;
          if (position >= binding->index.methods.size()) return Error::kModules;
          const auto& method = binding->index.methods[position];
          if (method.offset != context.Target() || method.owner_offset != binding->record.record())
            return Error::kModules;
          const PhasedModuleInput selected{context.Identity(), method.offset, method.owner_offset,
              input, imported.graph, *guards, entry_modules, context.IsModuleEntry()};
          auto bound = BindPhasedModuleAliases(binding->file, binding->header,
              binding->index, selected, binding->record, binding->owner, {}, quota.Remaining());
          if (const auto* failure = std::get_if<ModuleAliasFailure>(&bound))
            return PhasedModuleFailure{PhaseError(*failure, Error::kModules), *failure};
          aliases = std::get<ModuleAliases>(std::move(bound));
          quota.Admit(aliases->allocated_bytes); quota.Step(aliases->work);
        }
      }
      auto planned_regions = BuildExceptionPlan(body, imported.graph, input, quota.Remaining());
      if (const auto* failure=std::get_if<ExceptionPlanFailure>(&planned_regions)) {
        std::optional<abc::CodeOffset> original, working;
        if(failure->exception_region){original=failure->exception_region->body_pc;working=failure->exception_region->working_body_pc;}
        PhasedControlFailure stopped{Error::kRegion,*failure,context.Target(),original,working};
        const bool crossing = failure->cause.kind == CatchRegionError::kCrossingScopes;
        const bool normal_entry = failure->cause.kind == CatchRegionError::kNormalEntry &&
            awaits.empty() && yields.empty();
        if (allow_caller_cleanup && !conditional_binding_join && (normal_entry || crossing)) {
          // The original input already verified the actual frame pops and
          // imported every live exception edge. Reuse it to prove caller
          // propagation before the file owner changes the working dispatch.
          auto grant = quota.Remaining();
          const auto original_work = grant.work;
          try {
            const bool receiver_returns = crossing && context.Callable() == CallableKind::kDerivedConstructor &&
                inactive_numeric_exceptions.empty() && failure->cause.region.has_value();
            CallerExits exits(imported.graph, receiver_returns ? ForwardingReturns::kReceiverChecks :
                ForwardingReturns::kIgnore);
            if (crossing) stopped.caller_cleanup_regions = exits.CallerCleanupRegions(body, grant);
            if (crossing ? !stopped.caller_cleanup_regions.empty() : exits.AllLocalHandlersForward(grant))
              stopped.caller_cleanup_work = quota.Work() + (quota.Remaining().work - grant.work);
            if (receiver_returns && stopped.caller_cleanup_regions.empty()) {
              const auto ports = exits.CallerReceiverReturns(grant);
              const auto matches = [&](const CallerReceiverReturn& port) {
                return port.dispatch.region == *failure->cause.region;
              };
              if (std::ranges::any_of(ports, matches)) {
                auto resume = quota.Shared<ConstructorReturnRetry>();
                quota.Admit(ports.size(), sizeof(ConstructorReturnPort));
                resume->ports.reserve(ports.size());
                quota.Admit(resume->ports.capacity() - ports.size(), sizeof(ConstructorReturnPort));
                for (const auto& port : ports) {
                  quota.Step();
                  const auto& graph = imported.graph;
                  const auto guard = graph.phases[graph.ops[port.sites.guard.value].block.value].input;
                  const auto completion = graph.phases[graph.ops[port.sites.completion.value].block.value].input;
                  resume->ports.push_back({guard, completion, port.dispatch});
                }
                resume->unpublished_flow = std::move(flow_owner);
                resume->work = quota.Work() + (original_work - grant.work);
                stopped.constructor_returns = std::move(resume);
                return stopped;
              }
            }
          } catch (const ForInFailure& error) {
            if (error.kind == ForInError::kWorkLimit) return Error::kWorkLimit;
            if (error.kind == ForInError::kResourceLimit) return Error::kResourceLimit;
          }
        }
        if (!binding || !crossing || !failure->cause.conflicting_scope ||
            failure->cause.conflicting_scope->part != CatchPart::kProtected ||
            !stopped.caller_cleanup_regions.empty()) return stopped;
        // The ordinary layout or caller-cleanup route takes precedence.
        // On a protected-range crossing, retry layout on the same phases.
        // The original CFG, dispatch and lexical binding analysis stay live.
        auto proposed = BuildExceptionPlan(body, imported.graph, input, quota.Remaining(),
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
      quota.Admit(regions.allocated_bytes); quota.Step(regions.work);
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
                                              std::move(imported.graph),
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
                                              std::move(omission_refusal),
                                              peak_bytes(),
                                              quota.Work(),
                                              generator_invocation_end,
                                              constructor_returns ? std::move(constructor_returns->ports) :
                                                  std::vector<ConstructorReturnPort>{}});
      };
      if (prepare_parameter_prelude && context.Length() < frame.parameters &&
          !input_gap && !frame_omission_refusal && !conditional_binding_join) {
        // Pinned rest/super-frame syntax owns these ABI differences. Only
        // native independent default initializers can use the early handoff.
        const auto frame_syntax = [&](const auto& op) {
          quota.Step();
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
              context.Callable(), imported.graph, input, regions, cells ? &*cells : nullptr};
          auto proposed = ProvePhasedParameterDefaults(source, body, frame, context.Length(), quota.Remaining());
          if (auto* proof = std::get_if<PhasedParameterCertificate>(&proposed); proof && !proof->defaults.empty()) {
            // This is a parameter input only. The residual must build and
            // verify its executable control with the rewritten entry paths.
            quota.Admit(sizeof(PhasedParameterPrelude));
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
        constexpr std::uint64_t kPlacementWorkPerInput = 65536;
        const auto grant = [&] {
          auto allowance = quota.Remaining();
          if (provisional) {
            allowance.work = std::min(allowance.work, kPlacementWorkPerInput * size * (1 + std::bit_width(size)));
            quota.Step(allowance.work);
          }
          return allowance;
        };
        auto proposed = BuildForOfEvaluationPlan(imported.graph, source, grant());
        if (const auto* error = std::get_if<ForOfIterationFailure>(&proposed)) return *error;
        auto& plan = std::get<ForOfEvaluationPlan>(proposed);
        if (!provisional) quota.Step(plan.work);
        {
          auto allowance = grant();
          allowance.bytes -= plan.allocated_bytes;
          auto emission = BuildForOfEmissionView(imported.graph, source, plan, allowance);
          if (const auto* error = std::get_if<ForOfIterationFailure>(&emission)) return *error;
          if (!provisional) quota.Step(std::get<ForOfEmissionView>(emission).work);
        }
        // Emission independently verified the exact proposal before consuming
        // it. Only the plan survives this check. The view is local scratch.
        quota.Admit(plan.allocated_bytes);
        const auto admitted = quota.Bytes();
        checked_iteration = quota.Shared<ForOfEvaluationPlan>(std::move(plan));
        checked_iteration->allocated_bytes += quota.Bytes() - admitted;
        return {};
      };
      struct MixedAdvanceContext {
        MixedIteratorAdvance advance;
        std::vector<IteratorRegionCandidate> regions;
      };
      std::optional<MixedAdvanceContext> mixed_advance;
      bool try_ark_iteration=false;
      bool acquisition=false;
      if(binding && ExternalExceptionNoHole(context.Identity().contract)==ExternalExceptionPolicy::kNoHoleV1) {
        for(const auto& op:imported.graph.ops) {
          quota.Step();acquisition|=op.life==ValueLife::kLive && std::holds_alternative<ValueIteratorAcquire>(op.operation);
        }
      }
      // The checked rest replay preserves a write in IteratorStep's handler.
      // A host with exact iterator operations can retain those physical
      // boundaries. Native for-of would close on the same write failure.
      const bool explicit_rest = acquisition && raw_rest && iterator_surface == IteratorSurface::kAllowHost;
      if(acquisition && !explicit_rest) {
        auto resolved=ResolveIteratorKeys({binding->file,binding->header,binding->index},context.Target(),imported.graph,quota.Remaining());
        auto* keys=std::get_if<IteratorKeys>(&resolved);
        if(!keys)return std::visit([](const auto& failure) {
          if constexpr(std::is_same_v<std::decay_t<decltype(failure)>,IteratorKeys>)return Error::kImport;
          else return PhaseError(failure,Error::kImport);
        },resolved);
        quota.Admit(keys->retained_bytes);quota.Step(keys->work);
        auto scanned=ScanIteratorProtocols(imported.graph,input,regions,*keys,quota.Remaining());
        if(auto* scan=std::get_if<IteratorProtocolScan>(&scanned)) {
          quota.Admit(scan->retained_bytes);quota.Step(scan->work);
          auto analyzed=AnalyzeCloseCompletion(body,binding->header.profile,imported.graph,input,regions,*keys,*scan,
              quota.Remaining(),context.Identity().contract);
          if(auto* summary=std::get_if<CloseCompletionSummary>(&analyzed)) {
            quota.Step(summary->work);
            if(!summary->mixed_advances.empty()) {
              try_ark_iteration=iterator_surface==IteratorSurface::kNative &&
                  std::ranges::all_of(summary->mixed_advances,[&](const auto& advance) {
                    quota.Step();return SupportsArkAdvance(advance,context.Identity().contract);
                  });
              if(try_ark_iteration) {
                quota.Admit(scan->regions.size(),sizeof(IteratorRegionCandidate));quota.Step(scan->regions.size());
                mixed_advance.emplace(summary->mixed_advances.front(),scan->regions);
              } else mixed_advance.emplace(summary->mixed_advances.front(),std::move(scan->regions));
            }
            if(!mixed_advance || try_ark_iteration) {
              RetainCloseSummary(quota,*summary);
              auto sealed=VerifyProtocolRegionOwnership(body,binding->header.profile,imported.graph,input,regions,
                  std::move(*keys),std::move(*scan),std::move(*summary),quota.Remaining(),context.Identity().contract);
              if (auto* owner = std::get_if<VerifiedProtocolRegionOwnership>(&sealed)) {
                quota.Step(owner->VerificationWork());
                owner->prepared_ = true;
                protocols.emplace(std::move(*owner));
              }
              else if(const auto& failure=std::get<CloseCompletionFailure>(sealed);
                  failure.kind==CloseCompletionError::kResourceLimit || failure.kind==CloseCompletionError::kWorkLimit)
                return PhaseError(failure,Error::kControl);
            }
          } else if(const auto& failure=std::get<CloseCompletionFailure>(analyzed);
              failure.kind==CloseCompletionError::kResourceLimit || failure.kind==CloseCompletionError::kWorkLimit)
            return PhaseError(failure,Error::kControl);
        } else return PhaseError(std::get<IteratorScanFailure>(scanned),Error::kControl);
      }
      auto omission_refusal = frame_omission_refusal;
      // Embeddings with exact raw-operation bindings can choose explicit
      // iteration. Ordinary publication proves the pinned Ark lowering.
      const bool explicit_iteration = explicit_rest ||
          (mixed_advance && iterator_surface == IteratorSurface::kAllowHost);
      const auto exit_mode = acquisition && !explicit_iteration ? TryExitMode::kSingleContinuation : TryExitMode::kLexical;
      bool retained_control = false;
      auto controlled = BuildExceptionControl(body, imported.graph, input, regions, quota.Remaining(),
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
            result.allocated_bytes = peak_bytes();
            result.work = quota.Work();
          }
          result.completion_ports_failure=std::move(failure);return result;
        };
        if(mixed_advance && !try_ark_iteration &&
            std::ranges::any_of(mixed_advance->regions,[&](const auto& region) {
          quota.Step();return region.protocol==mixed_advance->advance.protocol &&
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
        auto resolved=ResolveIteratorKeys({binding->file,binding->header,binding->index},context.Target(),imported.graph,quota.Remaining());
        if(!std::holds_alternative<IteratorKeys>(resolved)) {
          const auto limit=std::visit([](const auto& value){
            if constexpr(std::is_same_v<std::decay_t<decltype(value)>,IteratorKeys>)return Error::kControl;
            else return PhaseError(value,Error::kControl);
          },resolved);
          return stop(CompletionPortFailure{limit==Error::kResourceLimit?CompletionPortError::kResourceLimit:
              limit==Error::kWorkLimit?CompletionPortError::kWorkLimit:CompletionPortError::kInput});
        }
        auto retry_keys=std::get<IteratorKeys>(std::move(resolved));
        quota.Admit(retry_keys.retained_bytes);quota.Step(retry_keys.work);
        auto scanned=ScanIteratorProtocols(imported.graph,input,regions,retry_keys,quota.Remaining());
        if(!std::holds_alternative<IteratorProtocolScan>(scanned)) {
          const auto limit=PhaseError(std::get<IteratorScanFailure>(scanned),Error::kControl);
          return stop(CompletionPortFailure{limit==Error::kResourceLimit?CompletionPortError::kResourceLimit:
              limit==Error::kWorkLimit?CompletionPortError::kWorkLimit:CompletionPortError::kInput});
        }
        auto retry_scan=std::get<IteratorProtocolScan>(std::move(scanned));
        quota.Admit(retry_scan.retained_bytes);quota.Step(retry_scan.work);
        auto derived=VerifiedCompletionPorts::Build(body,binding->header.profile,imported.graph,input,regions,
            retry_keys,retry_scan,original,quota.Remaining(),context.Identity().contract);
        if(const auto* error=std::get_if<CompletionPortFailure>(&derived)) {
          return stop(*error);
        }
        const auto& ports = std::get<VerifiedCompletionPorts>(derived);
        quota.Admit(ports.AllocatedBytes()); quota.Step(ports.Work());
        auto analyzed=AnalyzeCloseCompletion(body,binding->header.profile,imported.graph,input,regions,
            retry_keys,retry_scan,quota.Remaining(),context.Identity().contract,ports.Ports(),
            CompletionReplay::kAllProtocols,&ports);
        if(const auto* error=std::get_if<CloseCompletionFailure>(&analyzed)) {
          return stop(CompletionPortFailure{CompletionPortError::kCorrespondence,{},{},*error});
        }
        auto summary=std::get<CloseCompletionSummary>(std::move(analyzed));
        RetainCloseSummary(quota,summary);quota.Step(summary.work);
        auto sealed=VerifyProtocolRegionOwnership(body,binding->header.profile,imported.graph,input,regions,
            std::move(retry_keys),std::move(retry_scan),std::move(summary),quota.Remaining(),context.Identity().contract,&ports);
        if(const auto* error=std::get_if<CloseCompletionFailure>(&sealed)) {
          return stop(CompletionPortFailure{CompletionPortError::kCoverage,{},{},*error});
        }
        auto owner=std::get<VerifiedProtocolRegionOwnership>(std::move(sealed));
        quota.Step(owner.VerificationWork());
        owner.prepared_ = true;
        protocols.emplace(std::move(owner));
        controlled=BuildExceptionControl(body,imported.graph,input,regions,quota.Remaining(),&*protocols);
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
        quota.Admit(placement.allocated_bytes); quota.Step(placement.work);
        retained_control = true;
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
            omission_refusal=quota.Shared<PhasedOmissionRefusal>(placement_failure(*missing));
          }
          auto proved=ProveSinglePassScopes(body,imported.graph,input,regions,placement,*protocols,*missing->scope,quota.Remaining());
          if(const auto* error=std::get_if<SinglePassFailure>(&proved)) {
            auto failure=placement_failure(*missing);failure.kind=PhaseError(*error,Error::kControl);failure.completion_ports_failure->single_pass=*error;return failure;
          }
          auto proof=std::get<SinglePassScopes>(std::move(proved));quota.Admit(proof.allocated_bytes);quota.Step(proof.work);
          auto shared=quota.Shared<SinglePassScopes>(std::move(proof));
          auto planned=BuildExceptionControl(body,imported.graph,input,regions,quota.Remaining(),&*protocols,placement.continuations,shared);
          if(!std::holds_alternative<ExceptionControl>(planned)) {
            auto failure=placement_failure(*missing);
            const auto kind=std::visit([](const auto& value){if constexpr(std::is_same_v<std::decay_t<decltype(value)>,ExceptionControl>)return Error::kControl;else return PhaseError(value,Error::kControl);},planned);
            if(kind==Error::kResourceLimit||kind==Error::kWorkLimit)failure.kind=kind;
            failure.completion_ports_failure->single_pass=SinglePassFailure{kind==Error::kResourceLimit?SinglePassError::kResourceLimit:kind==Error::kWorkLimit?SinglePassError::kWorkLimit:SinglePassError::kCorrespondence};return failure;
          }
          const auto replaced_bytes = placement.allocated_bytes;
          const auto& replacement = std::get<ExceptionControl>(planned);
          quota.Admit(replacement.allocated_bytes); quota.Step(replacement.work);
          controlled = std::move(planned);
          quota.Release(replaced_bytes);
          if (const auto error = check_placement(std::get<ExceptionControl>(controlled), false))
            return placement_failure(*error);

        }
      }
      if (const auto* failure=std::get_if<ExceptionControlRegionFailure>(&controlled)) {
        if (input_gap) { input_gap->allocated_bytes = peak_bytes(); input_gap->work = quota.Work(); }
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
                  *conditional_binding_join, *error, peak_bytes(), quota.Work())) return std::move(*omitted);
        }
        return PhasedControlFailure{kind, *error, context.Target()};
      }
      auto control = std::get<ExceptionControl>(std::move(controlled));
      if (!retained_control) {
        quota.Admit(control.allocated_bytes); quota.Step(control.work);
      }
      if(protocols && !control.single_pass && !protocols->Summary().completion_ports) {
        bool absent=false;for(const auto& region:protocols->Summary().regions){quota.Step();absent|=!region.iteration.loop_header;}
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
            auto proved=ProveSinglePassScopes(body,imported.graph,input,regions,control,*protocols,*missing->scope,quota.Remaining());
            if(const auto* error=std::get_if<SinglePassFailure>(&proved))return stop(*error);
            auto proof=std::get<SinglePassScopes>(std::move(proved));quota.Admit(proof.allocated_bytes);quota.Step(proof.work);
            auto shared=quota.Shared<SinglePassScopes>(std::move(proof));
            auto rebuilt=BuildExceptionControl(body,imported.graph,input,regions,quota.Remaining(),&*protocols,control.continuations,shared);
            if (auto* next = std::get_if<ExceptionControl>(&rebuilt)) {
              const auto replaced_bytes = control.allocated_bytes;
              quota.Admit(next->allocated_bytes); quota.Step(next->work);
              control = std::move(*next);
              quota.Release(replaced_bytes);
            } else {
              const auto kind=std::visit([](const auto& value){if constexpr(std::is_same_v<std::decay_t<decltype(value)>,ExceptionControl>)return Error::kControl;else return PhaseError(value,Error::kControl);},rebuilt);
              return stop(SinglePassFailure{kind==Error::kResourceLimit?SinglePassError::kResourceLimit:kind==Error::kWorkLimit?SinglePassError::kWorkLimit:SinglePassError::kCorrespondence});
            }
          }
        }
      }
      if(protocols) {
        const auto verified=VerifyExceptionControl(body,imported.graph,input,regions,control,quota.Remaining(),&*protocols);
        if(const auto* failure=std::get_if<ExceptionControlError>(&verified))return PhaseError(*failure,Error::kControl);
        quota.Step(std::get<std::uint64_t>(verified));
      }
      std::optional<abc::MethodBody> protocol_body;
      if(protocols) {
        const auto copy=[&](const auto& from,auto& to){using T=typename std::decay_t<decltype(to)>::value_type;quota.Admit(from.size(),sizeof(T));quota.Step(from.size());to.reserve(from.size());quota.Admit(to.capacity()-from.size(),sizeof(T));to.assign(from.begin(),from.end());};
        protocol_body.emplace();copy(body.instructions,protocol_body->instructions);copy(body.tries,protocol_body->tries);copy(body.handlers,protocol_body->handlers);
        // The incoming body is borrowed only during preparation. Once this
        // capsule is published, accept only the copy owned by its const Storage.
        protocols->body_ = VerifiedProtocolRegionOwnership::BodyIdentity(*protocol_body);
      }
      if(!omission_refusal && input_gap)
        omission_refusal=quota.Shared<PhasedOmissionRefusal>(*input_gap);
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
    const FunctionContext& context, const abc::MethodBody& body, analysis::SemanticBudget budget,
    const PhasedModuleBinding* binding, std::span<const analysis::AwaitSite> awaits,
    std::span<const abc::CodeOffset> source_pcs, std::span<const analysis::YieldSite> yields,
    std::optional<abc::CodeOffset> generator_invocation_end,
    std::span<const analysis::PrivateFieldSite> private_fields) {
  auto built = PhasedBody::Build(context, body, budget, binding, analysis::CapturedValues::kReject,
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
  return Evaluate(std::get<PhasedBody>(std::move(built)), budget);
}
std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> PhasedMethod::Evaluate(
    PhasedBody body, analysis::SemanticBudget budget) {
  try {
    PhaseBudget quota(budget);
    quota.Admit(sizeof(Storage)); quota.Admit(body.AllocatedBytes()); quota.Step(body.Work());
    const auto* aliases = body.Modules();
    const auto for_of=body.ForOfInput();
    auto evaluated = BuildPhasedEvaluationPlan(body.Graph(), quota.Remaining(), IncomingCells::kReject, {},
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
    quota.Admit(evaluation.allocated_bytes); quota.Step(evaluation.work);
    return PhasedMethod(std::make_unique<Storage>(Storage{std::move(body), std::move(evaluation),
        quota.Bytes(), quota.Work()}));
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
