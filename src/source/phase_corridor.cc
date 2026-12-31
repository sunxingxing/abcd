// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_corridor.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_operation.h"
#include "phase_snapshot_reads.h"
#include "exception_snapshot_index.h"
#include "exception_result_stages.h"
#include "checked_read_event.h"
#include "assignment_values.h"
#include "evaluation_liveness.h"
#include "evaluation_aliases.h"
#include "call_plan.h"
#include "literal_field_forest.h"
#include "object_rest_plan.h"
#include "for_of_evaluation.h"

#include <limits>
#include <type_traits>

namespace abcd::source {
namespace {
using namespace analysis;
constexpr std::size_t kGuardedReadEffects = 2;  // Original module load and TDZ guard.
enum class CorridorEntry : std::uint8_t { kNone, kSingle, kMultiple, kLinked };
struct CorridorLink {
  using Ordinal = decltype(WorkBlock::edge_count);
  // A block's edge count is exclusive, so the maximum cannot be an ordinal.
  static constexpr auto kNoSuccessor = std::numeric_limits<Ordinal>::max();

  CorridorEntry entry = CorridorEntry::kNone;
  Ordinal successor = kNoSuccessor;
  bool copies = false;

  std::optional<EdgeId> Next(const WorkBlock& block) const {
    if (successor == kNoSuccessor) return std::nullopt;
    return EdgeId{block.first_edge.value + successor};
  }
};
// A pointer to an empty scope means both sites are outside a try.
// A null pointer means the lexical placement cannot be shared.
const std::optional<CatchScope>* CommonCatchScope(const ValueProgram& graph,
    const ExceptionRegions& layout, OpId producer, OpId consumer) {
  const auto source = graph.ops[producer.value].block.value;
  const auto target = graph.ops[consumer.value].block.value;
  if (source >= graph.phases.size() || target >= graph.phases.size()) return nullptr;
  const auto from = graph.phases[source].instruction.value;
  const auto to = graph.phases[target].instruction.value;
  if (from >= layout.scopes.size() || to >= layout.scopes.size() ||
      layout.scopes[from] != layout.scopes[to]) return nullptr;
  return &layout.scopes[from];
}
bool SameOperand(const ValueOperand& a, const ValueOperand& b) {
  if (a.index() != b.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, SpecialValue>) return value == std::get<T>(b);
    else return value.value == std::get<T>(b).value;
  }, a);
}
}  // namespace
ScopedExceptionLayout::ScopedExceptionLayout(const analysis::ValueProgram& graph,
    const analysis::ExceptionRegions* layout)
    : previous_(active_), graph_(graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision),
      layout_(layout ? layout : Find(graph)) {
  active_ = this;
}

const analysis::ExceptionRegions* ScopedExceptionLayout::Find(const analysis::ValueProgram& graph) {
  if (!active_ || &active_->graph_ != &graph || active_->revision_ != graph.revision ||
      active_->cfg_revision_ != graph.cfg_revision) return nullptr;
  return active_->layout_;
}

bool PhaseCorridors::Expression(const ValueOperation& operation) {
  // Guarded modules are paired by the caller's independently checked module
  // index; their two original effects form one subtree, never a pure name read.
  return Aggregate(operation) || analysis::IsValueOperation<ValueBranch>(operation) ||
      analysis::IsValueOperation<ValueCopy>(operation) ||
      analysis::IsValueOperation<ValueString>(operation) ||
      analysis::IsValueOperation<ValueUnary>(operation) ||
      analysis::IsValueOperation<ValueBinary>(operation) ||
      // Cell evaluation proves initialization; the read remains ordered so
      // callbacks, cell writes and catch snapshots still prevent relocation.
      analysis::IsValueOperation<ValueLexicalLoad>(operation) ||
      // The tree independently binds the physical SFunctionEnv read to the
      // actual class name. Scheduling still preserves its ordered read.
      analysis::IsValueOperation<SendableClassLoad>(operation) ||
      // Checked by the native module-slot owner. Treat it as an ordered read
      // when composing a Reference's arguments with its property lookup.
      analysis::IsValueOperation<SendableLoad>(operation) ||
      analysis::IsValueOperation<ValueModuleRead>(operation) ||
      analysis::IsValueOperation<ValueGlobalRead>(operation) ||
      analysis::IsValueOperation<ValueNamedRead>(operation) ||
      analysis::IsValueOperation<ValuePropertyRead>(operation) ||
      analysis::IsValueOperation<ValuePropertyDelete>(operation) ||
      analysis::IsValueOperation<ValueIterResult>(operation) ||
      // Creation remains an ordered event. Fuse only a single-use callback
      // inside the same no-copy corridor, effect suffix and catch snapshot;
      // environment barriers and the final-root epoch check remain binding.
      analysis::IsValueOperation<ValueFunctionCreation>(operation) ||
      // The import action queues one job and produces its promise at Commit.
      // The job can reject later; only a separate await suspends this frame.
      analysis::IsValueOperation<ValueDynamicImport>(operation) ||
      analysis::IsValueOperation<ValueInvoke>(operation) ||
      analysis::IsValueOperation<ValueConstruct>(operation) ||
      analysis::IsValueOperation<ValueConstructApply>(operation);
}
bool PhaseCorridors::ArgumentExpression(const ValueOperation& operation, const EvaluationShape* known) {
  if (Expression(operation)) return true;
  if (!analysis::IsValueOperation<ValuePrivateField>(operation)) return false;
  if (known) return known->expression && !known->assignment_result;
  const auto shape = DescribeEvaluation(operation);
  return shape && shape->expression && !shape->assignment_result;
}
bool PhaseCorridors::PureLanguageExpression(OpId id, const EvaluationShape& shape) const {
  const auto& op = graph_.ops[id.value];
  return shape.expression && shape.inputs == InputEvaluation::kEager &&
      op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      !EvaluationMayThrow(graph_, plan_, id) && op.result &&
      graph_.values[op.result->value].domain.IsLanguage();
}
bool PhaseCorridors::ClosedLanguageValue(OpId id) const {
  const auto& op = graph_.ops[id.value];
  if (op.use_count != 0) return false;
  const auto shape = DescribeEvaluation(op.operation);
  return shape && shape->Count() == 0 && PureLanguageExpression(id, *shape);
}
bool PhaseCorridors::Aggregate(const ValueOperation& operation) {
  return analysis::IsValueOperation<ValueObjectAllocation>(operation) ||
      analysis::IsValueOperation<ValueArrayAllocation>(operation);
}
bool PhaseCorridors::ConsumesOperands(const ValueOperation& operation) {
  const auto shape = DescribeEvaluation(operation);
  if (!shape || shape->inputs != InputEvaluation::kEager) return false;
  switch (shape->source) {
    case SourceEvaluation::kDirect: case SourceEvaluation::kPure:
    case SourceEvaluation::kSnapshotInputs:
    // Await/yield evaluate their operand before suspension and may own the
    // preceding effect suffix. Moving a suspension into another expression
    // also needs its own completion proof and the final owner's catch proof.
    case SourceEvaluation::kSuspending: return true;
    case SourceEvaluation::kInvocation:
    case SourceEvaluation::kUnsupported: return false;
  }
  return false;
}
bool PhaseCorridors::Event(const ValueOp& op, const OpEvaluation& placement) {
  // Proven guards retain their raw origin/anchor, with neither a source
  // observation nor a language effect in the native expression corridor.
  // Private template arrays have no observable writes or escaping identities.
  // VerifyTemplateConstructions checks their raw events and exception ports.
  // Keep the intrinsic, substitutions and invocation in the language order.
  return op.life == ValueLife::kLive && placement.kind != EvaluationKind::kAlias &&
      placement.kind != EvaluationKind::kElidedPure && placement.kind != EvaluationKind::kCellGuard &&
      placement.kind != EvaluationKind::kReceiverGuard &&
      placement.kind != EvaluationKind::kTemplateConstruction && OrderedEvaluation(op);
}
PhaseCorridors::PhaseCorridors(const ValueProgram& graph, const EvaluationPlan& plan,
    PhaseLiteralIntervals literals, CheckedReadFusion checked)
    : PhaseCorridors(graph, plan, literals, checked, nullptr) {}
PhaseCorridors::PhaseCorridors(const ValueProgram& graph, const EvaluationPlan& plan,
    std::size_t& effect_extent)
    : PhaseCorridors(graph, plan, PhaseLiteralIntervals::kInclude, CheckedReadFusion::kStandalone, &effect_extent) {}
PhaseCorridors::PhaseCorridors(const ValueProgram& graph, const EvaluationPlan& plan,
    PhaseLiteralIntervals literals, CheckedReadFusion checked, std::size_t* effect_extent)
    : graph_(graph), plan_(plan), checked_(checked) {
  // At most one effect per operation and one separator per corridor contribute
  // to the coordinates. Use IDs reserve one extra value for multiple readers.
  constexpr auto max_index = std::numeric_limits<std::uint32_t>::max();
  if (graph.blocks.size() > max_index || graph.ops.size() > max_index - graph.blocks.size() ||
      graph.uses.size() >= CanonicalUse::kMultiple || graph.exceptional_exits.size() > max_index ||
      (plan.exceptions && (plan.phis->bundles.size() > max_index || plan.phis->copies.size() > max_index)))
    throw EvaluationError::kResourceLimit;
  positions_.resize(graph.blocks.size());
  uses_.resize(graph.values.size());
  for (const auto& selection : plan.phase_selections) {
    if (!selection.stages_literal_operand) continue;
    if (!selection.prefix_dispatch || selection.execution.value >= graph.ops.size() ||
        selection.prefix_dispatch->value >= graph.ops.size() || selection.Consumer().value >= graph.ops.size())
      throw EvaluationError::kOwnership;
    if (literal_stages_.empty()) literal_stages_.resize(graph.ops.size());
    auto& staged = literal_stages_[selection.execution.value];
    const LiteralOperandStage stage{*selection.prefix_dispatch, selection.Consumer()};
    if (staged && *staged != stage) throw EvaluationError::kOwnership;
    staged = stage;
  }
  if (literals == PhaseLiteralIntervals::kInclude && plan.literals) {
    literal_ends_.resize(graph.ops.size());
    // LiteralPlan already checked each complete laminar initializer interval.
    // Index once; native call arguments consume the entire creation subtree.
    if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
      if (array.composed) continue;
      if (array.allocation.value >= graph.ops.size() || !array.count || array.first > arrays->steps.size() ||
          array.count > arrays->steps.size() - array.first) throw EvaluationError::kOwnership;
      const auto last = arrays->steps[array.first + array.count - 1].operation;
      if (last.value >= graph.ops.size()) throw EvaluationError::kOwnership;
      literal_ends_[array.allocation.value] = last;
    }
    for (const auto& literal : plan.literals->objects) {
      if (literal.form != LiteralForm::kExpression) continue;
      // This index is also constructed while independently checking a proposed
      // LiteralPlan. Validate bounds before using any of its supplied IDs.
      if (literal.allocation.value >= graph.ops.size() || literal.count == 0 ||
          literal.first > plan.literals->definitions.size() ||
          literal.count > plan.literals->definitions.size() - literal.first)
        throw EvaluationError::kOwnership;
      const auto last = plan.literals->definitions[std::size_t(literal.first) + literal.count - 1];
      if (last.value >= graph.ops.size()) throw EvaluationError::kOwnership;
      literal_ends_[literal.allocation.value] = last;
    }
  }
  if (!plan.modules.empty()) {
    module_peers_.resize(graph.ops.size());
    for (const auto& module : plan.modules) {
      // An initialized read has one unchanged event; only guarded pairs fuse.
      if (!module.pair.guard) continue;
      module_peers_[module.pair.read.value] = module.pair.guard;
      module_peers_[module.pair.guard->value] = module.pair.read;
    }
  }
  {
    std::vector<CorridorLink> links;
    links.resize(graph.blocks.size());
    for (const auto& edge : graph.edges) {
      auto& entry = links[edge.target.value].entry;
      entry = entry == CorridorEntry::kNone ? CorridorEntry::kSingle : CorridorEntry::kMultiple;
    }
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      const auto& block = graph.blocks[b];
      const auto* returned = YieldReturnCommit(graph, plan, {static_cast<std::uint32_t>(b)});
      auto successor = CorridorLink::kNoSuccessor;
      std::size_t count = 0;
      for (CorridorLink::Ordinal e = 0; e < block.edge_count; ++e) {
        const EdgeId id{block.first_edge.value + e};
        if (graph.edges[id.value].kind == FlowEdgeKind::kException || (returned && returned->returned == id)) continue;
        ++count;
        successor = e;
      }
      if (count != 1 || graph.phases[b].phase == ExceptionPhase::kCatch) continue;
      const auto& flow = graph.edges[block.first_edge.value + successor];
      auto& entry = links[flow.target.value].entry;
      if ((flow.kind != FlowEdgeKind::kFallthrough && (!returned ||
          returned->next != EdgeId{block.first_edge.value + successor})) || entry != CorridorEntry::kSingle ||
          graph.phases[flow.target.value].phase == ExceptionPhase::kCatch) continue;
      links[b].successor = successor;
      entry = CorridorEntry::kLinked;
    }
    if (plan.exceptions) {
      for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
        const auto& placement = plan.exceptions->placements[b];
        if (const auto* normal = std::get_if<NormalCopies>(&placement)) {
          const auto source = graph.edges[normal->edge.value].source.value;
          auto& link = links[source];
          if (link.Next(graph.blocks[source]) == normal->edge)
            link.copies = !plan.phis->bundles[b].schedule.steps.empty();
        }
        if (const auto* raised = std::get_if<ThrowCopies>(&placement)) {
          // Empty staging and protocol-owned copies have the same snapshot
          // obligation as absence. Materialize this column only for a site
          // with executable staging, retaining the original bundle ID.
          const bool staged = StagedCopyCount(*plan.exceptions, *plan.phis, b) != 0;
          if (staged && throws_.empty()) throws_.resize(graph.ops.size());
          if (!throws_.empty()) throws_[raised->operation.value] = staged ? static_cast<std::uint32_t>(b + 1) : 0;
        }
      }
    }
    // Roots have no eligible predecessor. A closed cycle stays unindexed.
    std::uint32_t effect_base = 0;
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      if (links[root].entry == CorridorEntry::kLinked) continue;
      Position pos{WorkBlockId{static_cast<std::uint32_t>(root)}, effect_base};
      auto b = root;
      for (;;) {
        if (positions_[b].Indexed()) throw EvaluationError::kInvalidGraph;
        positions_[b] = pos;
        const auto& block = graph.blocks[b];
        for (std::size_t o = block.first_op.value; o < std::size_t(block.first_op.value) + block.op_count; ++o) {
          pos.effect_ordinal += IsEvent({static_cast<std::uint32_t>(o)});
        }
        const auto next = links[b].Next(block);
        if (!next) break;
        pos.copies += links[b].copies; ++pos.order;
        b = graph.edges[next->value].target.value;
      }
      effect_base = pos.effect_ordinal + 1;
    }
    if (effect_extent) *effect_extent = effect_base;
  }
  // The corridor coordinates own the result; none of the traversal columns
  // survive into the snapshot or expression proofs that consume them.
  if (plan.exception_stage_domain == ExceptionStageDomain::kUniform) {
    snapshots_ = IndexExceptionSnapshots(graph, plan);
  } else if (!throws_.empty()) {
    staged_.resize(plan.exceptions->slots.size());
  }
  if (!graph.exceptional_exits.empty()) exits_.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i) {
    exits_[graph.exceptional_exits[i].op.value] = static_cast<std::uint32_t>(i + 1);
  }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan,use)) continue;
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      if (IsArrayInitialization(plan, *owner) && use.role != OperandRole::kSource && use.role != OperandRole::kStoredValue) continue;
      const auto kind = plan.operations[owner->value].kind;
      if (graph.ops[owner->value].life != ValueLife::kLive ||
          kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure || kind == EvaluationKind::kCellGuard ||
          kind == EvaluationKind::kReceiverGuard || kind == EvaluationKind::kPostfixUpdate) continue;
      // Ignore the intrinsic arithmetic read of the old value. The exact
      // write remains indexed so replay can prove its single canonical use.
      if (kind == EvaluationKind::kCellUpdate &&
          !analysis::IsValueOperation<ValueLexicalStore>(graph.ops[owner->value].operation)) continue;
      // Only the independently paired guard dependency is absorbed. Catch
      // snapshots and every other canonical use still prevent duplication.
      if (kind == EvaluationKind::kModuleGuard && !module_peers_.empty() &&
          module_peers_[owner->value]) continue;
      if (checked_ == CheckedReadFusion::kCompose && kind == EvaluationKind::kGuardedCellRead &&
          GuardedPeer(plan, *owner)) continue;
      if (IsMemberReceiver(graph, plan, use)) continue;
      // Owned definitions consume the allocation as their implicit literal
      // base, not as a second source value. LiteralPlan proved that ownership.
      if (kind == EvaluationKind::kInitializer && use.role == OperandRole::kBase) continue;
    }
    if (MemberUpdateWire(plan,{static_cast<std::uint32_t>(i)}) || AssignmentProducer(plan, {static_cast<std::uint32_t>(i)})) continue;
    const auto operand = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) continue;
    if (plan.for_of && !plan.for_of->yield_returns.empty() &&
        IsForOfProjectedUse(graph, plan, {static_cast<std::uint32_t>(i)})) {
      const auto* definition = std::get_if<OpResult>(&graph.values[value->value].origin);
      if (definition && NativeYieldReturn(plan, definition->op)) continue;
    }
    uses_[value->value].Observe(UseId{static_cast<std::uint32_t>(i)});
  }
}
static bool MemberReceiverMatches(const ValueProgram& graph, const EvaluationPlan& plan,
    const OperandUse& use, bool follow_copies, std::span<const ValueId> identities) {
  // A native member call consumes its base once; the explicit VM receiver
  // supplies that same reference, not a second source evaluation. Mismatches
  // and other uses remain visible; CallPlan and TreeOperands check the syntax.
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || use.role != OperandRole::kReceiver) return false;
  const auto& operation = graph.ops[owner->value];
  const auto* invoke = std::get_if<ValueInvoke>(&operation.operation);
  if (!invoke || invoke->receiver != InvokeReceiver::kExplicit) return false;
  const auto callee = ResolveEvaluationOperand(plan, graph.uses[operation.first_use.value].operand);
  const auto* id = std::get_if<ValueId>(&callee);
  const auto* result = id ? std::get_if<OpResult>(&graph.values[id->value].origin) : nullptr;
  if (!result) return false;
  const auto& property = graph.ops[result->op.value];
  if (!analysis::IsValueOperation<ValueNamedRead>(property.operation) &&
      !analysis::IsValueOperation<ValuePropertyRead>(property.operation)) return false;
  const auto base = ResolveEvaluationOperand(plan, graph.uses[property.first_use.value].operand);
  const auto receiver = ResolveEvaluationOperand(plan, use.operand);
  if (SameOperand(base, receiver)) return true;
  const auto* base_value = std::get_if<ValueId>(&base);
  const auto* receiver_value = std::get_if<ValueId>(&receiver);
  if (!base_value || !receiver_value) return false;
  if (!identities.empty())
    return identities.size() == graph.values.size() &&
        identities[base_value->value] == identities[receiver_value->value];
  if (!follow_copies) return false;
  const auto root = CopyRoot(graph, *base_value);
  return root == CopyRoot(graph, *receiver_value);
}
bool IsMemberReceiver(const ValueProgram& graph, const EvaluationPlan& plan,
    const OperandUse& use, bool follow_copies) {
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || UsesExplicitReceiver(plan, *owner)) return false;
  // Keep a lexical snapshot across the call when staging every receiver
  // broke the schedule. CanHost still requires independently proved storage.
  if (plan.receiver_uses == ReceiverUses::kRetainLexical && use.role == OperandRole::kReceiver) {
    const auto receiver = ResolveEvaluationOperand(plan, use.operand);
    const auto* id = std::get_if<ValueId>(&receiver);
    const auto* result = id ? std::get_if<OpResult>(&graph.values[id->value].origin) : nullptr;
    if (result && analysis::IsValueOperation<ValueLexicalLoad>(graph.ops[result->op.value].operation)) return false;
  }
  return MemberReceiverMatches(graph, plan, use, follow_copies, {});
}
bool IsArrayMemberReceiver(const ValueProgram& graph, const EvaluationPlan& plan,
    const OperandUse& use, std::span<const ValueId> identities) {
  return MemberReceiverMatches(graph, plan, use, false, identities);
}
std::size_t PhaseCorridors::EffectsBefore(OpId op) const {
  const auto& position = positions_[graph_.ops[op.value].block.value];
  if (!position.Indexed()) return 0;
  return position.effect_ordinal - positions_[position.head.value].effect_ordinal;
}
PhaseEffectInterval PhaseCorridors::Interval(OpId op) const {
  auto last = !literal_ends_.empty() && literal_ends_[op.value] ? *literal_ends_[op.value] : op;
  // A verified pair consumes both original events once. The source update
  // remains separate in raw effect coordinates; only its native owner spans it.
  if (const auto update = PostfixUpdateOf(graph_, plan_, op)) last = *update;
  const auto begin = EffectsBefore(op);
  const auto end = (last == op ? begin : EffectsBefore(last)) + EffectCount(last);
  if (end < begin) throw EvaluationError::kOrder;
  return {end - begin, end};
}
std::optional<PhaseEffectInterval> PhaseCorridors::CheckedPrefixInterval(OpId read) const {
  if (!DiscardedCheckedRead(plan_, read)) return {};
  const auto guard = *GuardedPeer(plan_, read);
  if (!BeforeInSequence(read, guard)) return {};
  auto interval = Interval(read);
  const auto check = Interval(guard);
  if (!interval.count || !check.count || !interval.Append(check)) return {};
  return interval;
}
std::size_t PhaseCorridors::EffectCount(OpId op) const {
  const bool event = IsEvent(op);
  if (!event) return 0;
  if (analysis::IsValueOperation<ValueModuleRead>(graph_.ops[op.value].operation)) {
    // IndexModuleEvaluations proved adjacency through the read's empty Commit
    // phase; VerifyModuleCatchCopies also preserves both exception snapshots.
    // IndexModuleEvaluations covers every read. Initialized local reads keep
    // their single original event and do not consume a fictitious guard.
    if (module_peers_.empty() || !module_peers_[op.value]) return 1;
    return kGuardedReadEffects;
  }
  return 1;
}
bool PhaseCorridors::IsEvent(OpId op) const {
  return IsEvent(op, plan_.operations[op.value]);
}
bool PhaseCorridors::IsEvent(OpId op, const OpEvaluation& placement) const {
  return !YieldReturnDispatch(plan_, op) && Event(graph_.ops[op.value], placement);
}
PhaseCorridors::PhaseCorridors(const ValueProgram& graph, const EvaluationPlan& plan,
    const ExceptionResultStages& normal, WorkBlockId entry,
    PhaseLiteralIntervals literals, CheckedReadFusion checked)
    : PhaseCorridors(graph, plan, literals, checked) {
  try {
    const auto prefixes = BuildExceptionPrefixSnapshots(graph, plan, entry, normal);
    result_prefix_counts_.resize(graph.ops.size());
    if (snapshots_.empty()) snapshots_.resize(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto id = prefixes.remaining.operations[i];
      snapshots_[i] = id ? std::optional{id->value} : std::nullopt;
      if (id) result_prefix_counts_[i] = prefixes.remaining.snapshots[id->value].count;
    }
  } catch (TreeStructureError error) {
    if (error == TreeStructureError::kWorkLimit) throw EvaluationError::kWorkLimit;
    if (error == TreeStructureError::kResourceLimit) throw EvaluationError::kResourceLimit;
    throw EvaluationError::kCatchState;
  }
}
bool PhaseCorridors::PhiRoot(OpId operation) const {
  const auto& op = graph_.ops[operation.value];
  if (!op.result) return false;
  const auto use = UniqueUse(*op.result);
  return use && std::holds_alternative<ValueId>(graph_.uses[use->value].owner);
}
const ValueExceptionalExit* PhaseCorridors::Exit(OpId operation) const {
  const auto exit = exits_.empty() ? 0 : exits_[operation.value];
  return exit ? &graph_.exceptional_exits[exit - 1] : nullptr;
}
bool PhaseCorridors::SameDispatch(OpId producer, OpId consumer) const {
  const auto* first = Exit(producer);
  const auto* second = Exit(consumer);
  return first && second && first->handler == second->handler;
}
bool PhaseCorridors::SameCatch(OpId producer, OpId consumer, ExceptionStageDomain phi_staging) {
  producer = EvaluationThrowSite(plan_, producer); consumer = EvaluationThrowSite(plan_, consumer);
  // A consumer that cannot throw has no dispatch of its own. When its value
  // flows only into a phi (a selection-arm value), it is its own execution
  // root: no later root can carry the catch evidence. The original throw
  // must reach that operand in one copy-free corridor. In the uniform
  // domain, a certified Phi input can own the Before save. Exception copy
  // emission checks dispatch, snapshot equality and value availability for
  // the final expression owner.
  if (Exit(producer) && !Exit(consumer) && plan_.exceptions &&
      !EvaluationMayThrow(graph_, plan_, consumer) && PhiRoot(consumer)) {
    // A pure phi input has no exceptional edge to compare. Its lexical
    // placement still determines which handler receives a nested throw.
    // A copy-free path alone can cross a try boundary.
    if (const auto* layout = ScopedExceptionLayout::Find(graph_);
        layout && !CommonCatchScope(graph_, *layout, producer, consumer)) return false;
    const auto& start = positions_[graph_.ops[producer.value].block.value];
    const auto& end = positions_[graph_.ops[consumer.value].block.value];
    return start.Indexed() && start.head == end.head && start.order < end.order &&
        start.copies == end.copies && (!HasCatchCopies(producer) ||
            (phi_staging == ExceptionStageDomain::kUniform &&
             plan_.operations[consumer.value].kind == EvaluationKind::kPhiInput));
  }
  if (!SameDispatch(producer, consumer)) return false;
  if (!snapshots_.empty()) return snapshots_[producer.value] == snapshots_[consumer.value];
  const auto left = ThrowBundle(producer), right = ThrowBundle(consumer);
  if (!left || !right) return left == right;
  const auto& a = plan_.phis->bundles[left - 1];
  const auto& b = plan_.phis->bundles[right - 1];
  if (StagedCopyCount(*plan_.exceptions, *plan_.phis, left - 1) !=
      StagedCopyCount(*plan_.exceptions, *plan_.phis, right - 1)) return false;
  for (std::size_t c = a.first; c < std::size_t(a.first) + a.count; ++c) {
    if(ProtocolConsumedCopy(*plan_.exceptions,*plan_.phis,c))continue;
    staged_[plan_.exceptions->staging[c]->value] = static_cast<std::uint32_t>(c + 1);
  }
  for (std::size_t c = b.first; c < std::size_t(b.first) + b.count; ++c) {
    if(ProtocolConsumedCopy(*plan_.exceptions,*plan_.phis,c))continue;
    const auto previous = staged_[plan_.exceptions->staging[c]->value];
    if (!previous || previous - 1 < a.first || previous - 1 >= std::size_t(a.first) + a.count ||
        !SameOperand(ResolveEvaluationOperand(plan_, plan_.phis->copies[previous - 1].source),
                     ResolveEvaluationOperand(plan_, plan_.phis->copies[c].source))) return false;
  }
  return true;
}
bool PhaseCorridors::HasCatchCopies(OpId operation) const {
  if (!result_prefix_counts_.empty()) return result_prefix_counts_[EvaluationThrowSite(plan_, operation).value] != 0;
  return ThrowBundle(EvaluationThrowSite(plan_, operation)) != 0;
}
bool PhaseCorridors::PreservesCatchAt(OpId producer, OpId anchor) {
  if (SameCatch(producer, anchor)) return true;
  producer = EvaluationThrowSite(plan_, producer);
  const auto* exit = Exit(producer);
  if (!exit || Exit(EvaluationThrowSite(plan_, anchor)) ||
      EvaluationMayThrow(graph_, plan_, anchor) || HasCatchCopies(producer)) return false;
  const auto* layout = ScopedExceptionLayout::Find(graph_);
  if (!layout) return false;
  const auto* shared = CommonCatchScope(graph_, *layout, producer, anchor);
  if (!shared) return false;
  const auto& scope = *shared;
  // A forwarded protected tail may dispatch outside its lexical owner.
  std::optional<TryId> handler;
  if (scope) {
    if (scope->region.value >= layout->regions.size()) return false;
    const auto& region = layout->regions[scope->region.value];
    handler = scope->part == CatchPart::kProtected ? std::optional{scope->region} : region.outer_dispatch;
  }
  return handler == (exit->handler ? std::optional{exit->handler->dispatch.region} : std::nullopt);
}
std::optional<OpId> PhaseCorridors::SharedPrefix(OpId operation, const ExceptionCopyEmission& emission) const {
  const auto bundle = ThrowBundle(EvaluationThrowSite(plan_, operation));
  if (!bundle || bundle > emission.bundles.size()) return {};
  const auto group = emission.bundles[bundle - 1];
  if (!group || *group >= emission.groups.size()) return {};
  const auto& stage = emission.groups[*group];
  return stage.position == StagePosition::kPrefix ? std::optional{stage.entry} : std::nullopt;
}
bool PhaseCorridors::KeepsOriginalSave(OpId operation, const ExceptionCopyEmission& emission) const {
  operation = EvaluationThrowSite(plan_, operation);
  const auto bundle = ThrowBundle(operation);
  if (!bundle) return false;
  if (emission.bundles.empty()) return true;
  if (bundle > emission.bundles.size()) return false;
  const auto group = emission.bundles[bundle - 1];
  if (!group) return true;
  if (*group >= emission.groups.size()) return false;
  const auto& stage = emission.groups[*group];
  return stage.root == operation && stage.entry == operation && stage.position == StagePosition::kPrefix;
}
const LiteralOperandStage* PhaseCorridors::LiteralStage(OpId field) const {
  if (field.value >= literal_stages_.size() || !literal_stages_[field.value]) return nullptr;
  return &*literal_stages_[field.value];
}
bool PhaseCorridors::CoversOperandStage(OpId operation, OpId tail, const ExceptionCopyEmission& emission) const {
  const auto bundle = ThrowBundle(EvaluationThrowSite(plan_, operation));
  if (!bundle || bundle > emission.bundles.size()) return false;
  const auto group = emission.bundles[bundle - 1];
  if (!group || *group >= emission.groups.size()) return false;
  const auto& stage = emission.groups[*group];
  return stage.root == tail && stage.entry == tail && stage.position == StagePosition::kAfterOperands;
}
bool PhaseCorridors::EmbeddableSuspension(OpId operation) const {
  const auto& op = graph_.ops[operation.value].operation;
  if (const auto* yield = std::get_if<ValueYield>(&op)) {
    // A native yield preserves NEXT, THROW and RETURN inside an expression.
    // An explicit RETURN cleanup still needs the standalone statement that
    // CompletionTree encloses. Exception staging likewise needs its own root.
    return (!yield->origin.Get().return_route || NativeYieldReturn(plan_, operation)) && !HasCatchCopies(operation);
  }
  // A uniform save can cover an await and its consumer. The emission proof
  // checks the successful resume boundary and the original catch state.
  return analysis::IsValueOperation<ValueAwait>(op) && !NeedsLocalStage(operation);
}
std::optional<bool> PhaseCorridors::FuseSemantics(OpId producer, OpId consumer, UseId use) const {
  return FusionSemantics(producer, consumer, use, false);
}
std::optional<bool> PhaseCorridors::SavedSemantics(OpId producer, OpId consumer, UseId use,
    const PhaseSnapshotReads& reads) const {
  if (!reads.Matches(graph_, plan_) || !reads.Available(producer, use) ||
      graph_.uses[use.value].owner != decltype(graph_.uses[use.value].owner){consumer}) return {};
  return FusionSemantics(producer, consumer, use, true);
}
std::optional<bool> PhaseCorridors::FusionSemantics(OpId producer, OpId consumer, UseId use, bool saved) const {
  if (GuardedPeer(plan_, consumer)) return {};
  const auto guard = GuardedPeer(plan_, producer);
  const bool checked_read = guard && checked_ == CheckedReadFusion::kCompose && GuardedInput(plan_, producer);
  if (guard && !checked_read) return {};
  // Native literals have their own verified operand forest. An external value
  // read by that forest must remain available at construction; ordinary phase
  // fusion cannot attach a new child to an already owned expression.
  if (IsArrayInitialization(plan_, producer) || IsArrayInitialization(plan_, consumer) ||
      NestedLiteralUse(plan_, producer) || NestedLiteralUse(plan_, consumer)) return {};
  // Native rest reads its saved operands at the pattern without repeating
  // their original producers. Both targets and snapshots own their schedule.
  if (IsObjectRestRetained(plan_, producer)) return {};
  if (HasArraySelections(plan_)) {
    const auto* array = ArrayLiteralFor(plan_, producer);
    if (array && array->composed) return {};
  }
  const auto& child = graph_.ops[producer.value];
  const auto& parent = graph_.ops[consumer.value];
  // A member lookup and its invocation can require different catch
  // snapshots. If the await owns the later save it would run before the
  // lookup. Keep the invocation at its own commit so its operand can
  // install the later snapshot after the lookup.
  if (analysis::IsValueOperation<ValueAwait>(parent.operation) &&
      analysis::IsValueOperation<ValueInvoke>(child.operation) &&
      HasCatchCopies(producer) && HasCatchCopies(consumer)) {
    const auto member = MemberProperty(graph_, plan_, producer);
    // A throwing argument can install its own snapshot inside the call.
    // Keep that save after the lookup and before the suspension prefix.
    if (member && !snapshots_.empty() && child.use_count == 3 &&
        std::get<ValueInvoke>(child.operation).arguments == 1) {
      const auto arg = EvaluationProducer(graph_, plan_, UseId{child.first_use.value + 2});
      if (arg && EvaluationMayThrow(graph_, plan_, *arg) && HasCatchCopies(*arg)) return {};
    }
    if (member && !snapshots_.empty() &&
        snapshots_[EvaluationThrowSite(plan_, *member).value] !=
            snapshots_[EvaluationThrowSite(plan_, producer).value]) return {};
  }
  // A language expression is pure here when its shared evaluation shape is
  // eager and it has no effect or abrupt completion. With no input at all it
  // is a closed value (e.g. the realm's global object): admit it by these
  // semantics rather than by the operation-kind list in Expression().
  const auto shape = DescribeEvaluation(child.operation);
  const bool pure = shape && PureLanguageExpression(producer, *shape);
  const bool closed = pure && child.use_count == 0 && shape->Count() == 0;
  const bool argument_expression = plan_.phase_prefix_domain == PhasePrefixDomain::kSelection
      ? ArgumentExpression(child.operation, shape ? &*shape : nullptr) : Expression(child.operation);
  const bool suspending = shape && shape->source == SourceEvaluation::kSuspending;
  if (suspending && !EmbeddableSuspension(producer))
    return std::nullopt;
  const bool assignment = AssignmentProducer(plan_, use) == producer &&
      (MemberUpdateAt(plan_,producer) || (shape && shape->assignment_result &&
      producer.value < plan_.assignment_consumers.size() && plan_.assignment_consumers[producer.value] == use));
  // Operation IDs are storage identities. CanFuse checks CFG coordinates;
  // composition checks the original ordered events. Neither proof needs an
  // additional numeric-ID ordering condition here.
  // The checked pair is a source read even if the raw operation has
  // no standalone spelling. Composition still visits both original events
  // with their observed use, exception route and pre-throw state.
  if (child.life != ValueLife::kLive ||
      (!child.result && !assignment) ||
      (!argument_expression && !checked_read && !closed && !assignment && !suspending) ||
      (!Expression(parent.operation) && !ConsumesOperands(parent.operation))) return std::nullopt;
  if (!assignment && !saved) {
    if (!SoleUse(*child.result, use)) return std::nullopt;
  }
  // A pure language expression with only literal inputs has no binding state,
  // receiver identity or catch timing to preserve across a CFG split. Original
  // SSA availability still applies. Use shared evaluation semantics, never an
  // opcode list; mutable/phi/catch reads retain the corridor rules.
  if (pure) {
    bool invariant = true;
    for (std::uint32_t i = 0; i < child.use_count; ++i) {
      invariant &= !std::holds_alternative<ValueId>(graph_.uses[child.first_use.value + i].operand);
    }
    if (invariant) return true;
  }
  // A transported read of retained storage needs its original value and scope,
  // not a second private slot. The caller's no-copy interval proves no phi slot
  // changes before the use; unique def-use/availability and effect suffixes are
  // checked by the caller/verifier. Do not restore an unconditional SSA-copy
  // ban. Catch-parameter relocation still lacks handler-scope evidence here;
  // keep that materializer until common scope ownership supplies it.
  if (analysis::IsValueOperation<ValueCopy>(child.operation)) {
    const auto input = ResolveEvaluationOperand(plan_, graph_.uses[child.first_use.value].operand);
    if (const auto* value = std::get_if<ValueId>(&input)) {
      const auto lifetime = RetainedEvaluationLifetime(graph_, plan_, *value);
      if (!lifetime || *lifetime != EvaluationStorageLifetime::kInvocation) return std::nullopt;
    }
  }
  return false;
}
bool PhaseCorridors::CanFuse(OpId producer, OpId consumer, UseId use) const {
  const auto semantics = FuseSemantics(producer, consumer, use);
  if (!semantics) return false;
  if (*semantics) return true;
  return BeforeInSequence(producer, consumer);
}
std::optional<OpId> PhaseCorridors::ArgumentPrefixStart(OpId call, UseId input) const {
  if (!EagerCallArgument(graph_.ops[call.value], graph_.uses[input.value])) return {};
  return MemberProperty(graph_, plan_, call);
}
bool PhaseCorridors::MatchesArgumentPrefix(OpId prior, OpId call, UseId input,
    std::span<const OpId> prefixes, std::size_t position, ReceiverArgumentUses& receiver_uses) const {
  const auto prefix = prefixes[position];
  if (!(prefix < call && plan_.argument_prefixes.Owns(prefix) &&
      plan_.argument_prefixes.owners[prefix.value] == input &&
      BeforeInSequence(prior, prefix) && BeforeInSequence(prefix, call) && !NeedsLocalStage(prefix))) return false;
  if (NormalDiscardedExpression(graph_.ops[prefix.value], plan_.operations[prefix.value]) ||
      ArgumentWriteEffect(graph_, plan_, prefix) || CheckedPrefixInterval(prefix)) return true;
  if (position + 1 < prefixes.size() &&
      (ArgumentPrefixSnapshot(graph_, plan_, prefixes[position + 1],
          [&](OpId save) { return save == prefix; }) ||
       ArgumentAssignmentSave(graph_, plan_, input) == prefix) &&
      ArgumentSnapshotReadsFollow(graph_, plan_, prefix, input)) {
    return true;
  }
  return receiver_uses.MatchesPrefix(prefixes, position, input);
}
bool PhaseCorridors::BeforeInSequence(OpId producer, OpId consumer) const {
  const auto& start = positions_[graph_.ops[producer.value].block.value];
  const auto& end = positions_[graph_.ops[consumer.value].block.value];
  return start.Indexed() && start.head == end.head && start.order < end.order && start.copies == end.copies &&
      graph_.blocks[graph_.ops[producer.value].block.value].op_count == 1 &&
      graph_.blocks[graph_.ops[consumer.value].block.value].op_count == 1;
}
}  // namespace abcd::source
