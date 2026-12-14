// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_copy_emission.h"
#include "exception_snapshot_index.h"
#include "exception_result_stages.h"

#include <algorithm>
#include <bit>

#include "call_plan.h"
#include "checked_read_event.h"
#include "effect_order.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "literal_event_view.h"
#include "logical_regions.h"
#include "phase_predicate_prefix.h"

namespace abcd::source {
namespace {
using namespace analysis;
constexpr std::uint32_t kEmptySnapshot = 0;
void Require(bool condition) {
  if (!condition) throw EvaluationError::kCatchState;
}
template<class T> void Reserve(std::vector<T>& rows, std::size_t count) {
  rows.reserve(count);
}
bool Ordinary(const EvaluationPlan& plan, std::size_t copy) {
  return plan.exceptions->staging[copy].has_value();
}
bool HasNativeSnapshot(const EvaluationPlan& plan) {
  if (!plan.for_of) return false;
  for (std::size_t b = 0; b < plan.exceptions->placements.size(); ++b) {
    const auto* stage = std::get_if<ThrowCopies>(&plan.exceptions->placements[b]);
    if (!stage) continue;
    const auto& member = plan.for_of->identity.operations[stage->operation.value];
    if (!member || member->role == ForOfRole::kAcquisition || member->role == ForOfRole::kClose ||
        member->role == ForOfRole::kTransport) continue;
    const auto& bundle = plan.phis->bundles[b];
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      if (Ordinary(plan, i)) return true;
    }
  }
  return false;
}
enum class NativeSnapshotScope : std::uint8_t { kNone, kSetup, kIteration };
bool Covers(NativeSnapshotScope scope, ForOfEventKind event) {
  return scope == NativeSnapshotScope::kIteration || (scope == NativeSnapshotScope::kSetup &&
      (event == ForOfEventKind::kAcquire || event == ForOfEventKind::kNextRead));
}
std::vector<NativeSnapshotScope> MatchNativeSnapshots(const ForOfEvaluationPlan& iteration,
    std::span<const std::optional<std::uint32_t>> snapshots) {
  const auto& loops = iteration.identity.loops;
  std::vector<NativeSnapshotScope> compatible;
  compatible.resize(loops.size());
  for (const auto& loop : loops) {
    const auto snapshot = snapshots[loop.acquisition.value];
    if (snapshot && *snapshot != kEmptySnapshot)
      compatible[loop.protocol.value] = NativeSnapshotScope::kIteration;
  }
  for (const auto& event : iteration.events.events) {
    const auto acquire = loops[event.protocol.value].acquisition;
    if (!event.exception_exit || snapshots[event.operation.value] == snapshots[acquire.value]) continue;
    // Acquisition and cached next lookup happen once per loop activation.
    // They can share a save even when later iterations require another value.
    auto& scope = compatible[event.protocol.value];
    if (Covers(NativeSnapshotScope::kSetup, event.kind)) scope = NativeSnapshotScope::kNone;
    else if (scope == NativeSnapshotScope::kIteration) scope = NativeSnapshotScope::kSetup;
  }
  return compatible;
}
ValueOperand SnapshotOperand(const EvaluationPlan& plan, std::size_t copy,
    std::span<const std::optional<ValueId>> equivalents) {
  const auto source = ResolveEvaluationOperand(plan, plan.phis->copies[copy].source);
  if (const auto* value = std::get_if<ValueId>(&source);
      value && !equivalents.empty() && equivalents[value->value])
    return ResolveEvaluationOperand(plan, *equivalents[value->value]);
  return source;
}
// A pure eager inline operand has no independent execution point after the
// schedule has proved its relocation. Its old SSA definition must not pull a
// catch save before unrelated definitions. Control, effects and retained
// snapshots still anchor the group; the verifier rebuilds this classification.
bool StagingBoundary(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  const auto& op = graph.ops[id.value];
  if (plan.operations[id.value].kind != EvaluationKind::kInline || HasOrderedEffect(op)) return true;
  const auto shape = DescribeEvaluation(op.operation);
  return !shape || !shape->expression || shape->inputs != InputEvaluation::kEager ||
      shape->control != ControlEvaluation::kNone ||
      (shape->source != SourceEvaluation::kDirect && shape->source != SourceEvaluation::kPure);
}
// A throwing allocation can host an array's initializer save or a uniform
// checked read's single GetValue save only if its handler and snapshot
// cover the entire literal, including the allocation itself.
std::vector<std::optional<OpId>> LiteralStageOwners(const ValueProgram& graph,
    const EvaluationPlan& plan, std::vector<std::optional<std::uint32_t>>& snapshots,
    std::vector<LiteralCloseOwner>& close_owners) try {
  std::vector<std::optional<OpId>> owners;
  if (!plan.literals || plan.exceptions->slots.empty()) return owners;
  {
    bool native = ArrayInitializations(plan) != nullptr;
    for (const auto& object : plan.literals->objects) {
      native |= object.form == LiteralForm::kExpression;
    }
    if (!native) return owners;
    const bool uniform = plan.exception_stage_domain == ExceptionStageDomain::kUniform;
    const auto literals = uniform ? BuildLiteralEventView(graph, plan) :
        BuildLiteralEventView(graph, *plan.literals);
    enum class Save : std::uint8_t { kNone, kInitializer, kShared };
    std::vector<Save> needed;
    std::size_t staged = 0;
    bool shared = false;
    for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
      const auto* stage = std::get_if<ThrowCopies>(&plan.exceptions->placements[b]);
      if (!stage) continue;
      const auto& event = literals.events[stage->operation.value];
      if (!event || event->allocation == event->operation) continue;
      const auto& allocation = graph.ops[event->allocation.value];
      const bool throwing = allocation.exceptional != ExceptionalCompletion::kImpossible;
      if (throwing && !std::holds_alternative<ValueArrayAllocation>(allocation.operation) &&
          !(uniform && event->role == LiteralEventRole::kGuard)) continue;
      if (!StagedCopyCount(*plan.exceptions, *plan.phis, b)) continue;
      if (needed.empty()) needed.resize(graph.ops.size());
      auto& save = needed[event->allocation.value];
      staged += save == Save::kNone;
      save = throwing ? Save::kShared : Save::kInitializer;
      shared |= throwing;
    }
    if (shared) snapshots = IndexExceptionSnapshots(graph, plan);
    if (shared || plan.for_of) {
      for (const auto& event : literals.events) {
        if (!event || !event->exception_exit) continue;
        const auto& allocation = *literals.events[event->allocation.value];
        const bool same_handler = allocation.exception_exit &&
            graph.exceptional_exits[*allocation.exception_exit].handler ==
                graph.exceptional_exits[*event->exception_exit].handler;
        // Raw catch copies can include iterator-private slots. Publish only
        // the existing expression ownership; the close consumer compares
        // its projected public rows and preserves every original Before.
        if (plan.for_of && event->operation != allocation.operation && same_handler) {
          if (close_owners.size() == close_owners.capacity()) {
            const auto old = close_owners.capacity();
            Reserve(close_owners, std::max(std::size_t{1}, old * 2));
          }
          close_owners.push_back({event->operation, allocation.operation});
        }
        if (shared && needed[allocation.operation.value] == Save::kShared &&
            (!same_handler || snapshots[allocation.operation.value] != snapshots[event->operation.value])) {
          needed[allocation.operation.value] = Save::kNone;
          --staged;
        }
      }
    }
    if (staged) {
      owners.resize(graph.ops.size());
      for (const auto& event : literals.events) {
        if (event && event->operation != event->allocation && needed[event->allocation.value] != Save::kNone)
          owners[event->operation.value] = event->allocation;
      }
    }
  }
  return owners;
} catch (LiteralEventError) {
  throw EvaluationError::kOwnership;
}
// O(ops + definitions + arguments log arguments + owned events log stages).
// The literal and selection plans own evaluation order. Partition the already
// placed Reference at those exact saves, keeping earlier throwing operands at
// the callee prefix and later ones under the last normally committed save.
void PartitionLiteralCallStages(const ValueProgram& graph, const EvaluationPlan& plan,
    const EffectOrder& order, std::span<const std::optional<OpId>> field_tails, std::span<OpId> parents) {
  if (field_tails.empty()) return;
  struct Argument { OpId call; UseId input; const ObjectInit* object; };
  std::vector<Argument> arguments;
  const auto fields = [&](const ObjectInit& object) {
    return std::span(plan.literals->definitions).subspan(object.first, object.count);
  };
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    if (!plan.logical_objects[allocation.value] || !plan.operations[allocation.value].consumer) continue;
    const auto input = *plan.operations[allocation.value].consumer;
    const auto& use = graph.uses[input.value];
    const auto* call = std::get_if<OpId>(&use.owner);
    if (!call || use.role != OperandRole::kArgument ||
        !std::binary_search(plan.phase_compositions.begin(), plan.phase_compositions.end(), *call) ||
        std::ranges::none_of(fields(object), [&](OpId field) { return field_tails[field.value].has_value(); })) continue;
    arguments.push_back({*call, input, &object});
  }
  if (arguments.empty()) return;
  std::ranges::sort(arguments, {}, [](const Argument& a) { return std::pair{a.call, a.input}; });
  struct Stages { OpId prefix; std::size_t first, count; };
  std::vector<Stages> calls;
  std::vector<std::uint32_t> call_slots;
  std::vector<OpId> tails;
  const auto before = [&](OpId earlier, OpId later) {
    const auto& event = graph.ops[later.value];
    return order.Before(graph, earlier, event.block, event.order);
  };
  for (std::size_t first = 0; first < arguments.size();) {
    const auto call = arguments[first].call;
    auto end = first + 1;
    while (end < arguments.size() && arguments[end].call == call) ++end;
    const auto group = std::span(arguments).subspan(first, end - first);
    first = end;
    const auto callee = MemberProperty(graph, plan, call);
    if (!callee || !MemberReferenceInline(graph, plan, call, *callee) ||
        parents[callee->value] != call || parents[call.value] != call) continue;
    const auto start = tails.size();
    auto active = *callee;
    for (const auto& argument : group) {
      Require(before(active, argument.object->allocation));
      parents[argument.object->allocation.value] = active;
      for (const auto field : fields(*argument.object)) {
        if (const auto tail = field_tails[field.value]) {
          Require(before(active, *tail) && before(*tail, field) && parents[tail->value] == *tail);
          active = *tail;
          tails.push_back(*tail);
        }
        // An independently staged field retains its own earlier save.
        if (parents[field.value] == field) parents[field.value] = active;
      }
    }
    Require(before(active, call));
    parents[callee->value] = *callee;
    parents[call.value] = active;
    if (call_slots.empty()) call_slots.resize(graph.ops.size());
    calls.push_back({*callee, start, tails.size() - start});
    call_slots[call.value] = static_cast<std::uint32_t>(calls.size());
  }
  if (calls.empty()) return;
  for (std::size_t i = 0; i < parents.size(); ++i) {
    const auto slot = call_slots[parents[i].value];
    if (!slot) continue;
    const auto& stages = calls[slot - 1];
    const auto interval = std::span(tails).subspan(stages.first, stages.count);
    const auto id = OpId{static_cast<std::uint32_t>(i)};
    const auto tail = std::ranges::partition_point(interval, [&](OpId at) { return before(at, id); });
    parents[i] = tail == interval.begin() ? stages.prefix : *std::prev(tail);
  }
}
// Inline ownership alone excludes selected arms/prefixes. Add their verified
// source enclosures, then resolve this functional forest once (no CFG walks
// per variable or expression). Selection/control verifiers still own execution.
std::vector<OpId> Owners(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const std::optional<OpId>> literal_owners,
    std::vector<std::optional<std::uint32_t>>& snapshots, const EffectOrder& order, std::vector<OpId>& tails) {
  auto roots = IndexPhaseInlineRoots(graph, plan);
  std::vector<OpId> parents;
  parents.resize(graph.ops.size());
  for (std::size_t i = 0; i < parents.size(); ++i) parents[i] = roots[i];
  // The pre-fusion forest deliberately restores retained References. Their
  // independently certified current use still owns them after composition;
  // otherwise callee/earlier-operand snapshots compete inside one expression.
  // Snapshot equality, availability and dominance remain checked below.
  Require(plan.phase_references.empty() || plan.phase_references.size() == graph.ops.size());
  for (std::size_t i = 0; i < plan.phase_references.size(); ++i) {
    if (!plan.phase_references[i]) continue;
    const auto use = *plan.phase_references[i]; Require(use.value < graph.uses.size());
    const auto* owner = std::get_if<OpId>(&graph.uses[use.value].owner); Require(owner != nullptr);
    Require(owner->value < roots.size());
    const auto child = roots[i], parent = roots[owner->value];
    if (child != parent) parents[child.value] = parent;
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (plan.operations[i].kind != EvaluationKind::kCellGuard) continue;
    Require(bool(plan.cells));
    const auto input = InitializedCellGuardInput(graph, *plan.cells, OpId{static_cast<std::uint32_t>(i)});
    Require(input.has_value());
    const auto* load = std::get_if<OpResult>(&graph.values[input->value].origin); Require(load != nullptr);
    parents[i] = roots[load->op.value];
  }
  const auto regions = FindPhasedPhiSelections(graph, plan);
  std::vector<std::optional<std::size_t>> index;
  index.resize(graph.ops.size());
  for (std::size_t i = 0; i < regions.size(); ++i) {
    index[regions[i].branch.value] = i;
  }
  for (const auto& selected : plan.phase_selections) {
    Require(index[selected.branch.value].has_value());
    const auto& region = regions[*index[selected.branch.value]];
    const auto* reference = selected.StagedCall();
    const auto enclosure = reference ? reference->callee : selected.prefix_dispatch.value_or(selected.execution);
    Require(enclosure.value < graph.ops.size());
    const auto enclose = [&](OpId id) {
      const auto root = roots[id.value];
      if (root != selected.execution) parents[root.value] = enclosure;
    };
    enclose(selected.branch);
    for (const auto prefix : selected.prefix) { enclose(prefix); }
    for (const auto& prefix : selected.condition_prefixes) { enclose(prefix.operation); }
    for (const auto& test : region.conditions) { enclose(test.branch); }
    if (reference) {
      const bool staged_arm = plan.retained_copy_arms && !region.arm_effects.empty();
      std::optional<std::uint32_t> prefix;
      if (staged_arm) {
        if (snapshots.empty()) snapshots = IndexExceptionSnapshots(graph, plan);
        prefix = snapshots[EvaluationThrowSite(plan, enclosure).value];
      }
      for (const auto effect : region.arm_effects) {
        // Keep a distinct arm snapshot at its original expression root.
        // The emission and tree verifiers still check its Before writes.
        if (staged_arm) {
          const auto snapshot = snapshots[EvaluationThrowSite(plan, effect).value];
          if (snapshot && snapshot != prefix) continue;
        }
        enclose(effect);
      }
      for (const auto& operand : selected.operands) { enclose(operand.producer); }
    }
    for (const auto* arm : {&region.right, region.consequent ? &*region.consequent : nullptr}) {
      if (!arm) continue;
      if (const auto producer = SelectionArmProducer(graph, plan, *arm)) enclose(*producer);
    }
  }
  for (std::size_t i = 0; i < literal_owners.size(); ++i) {
    if (literal_owners[i]) parents[i] = *literal_owners[i];
  }
  std::vector<std::optional<OpId>> field_tails;
  const bool composed_literals = plan.literals && !plan.logical_objects.empty() && !plan.phase_compositions.empty();
  for (const auto& selection : plan.phase_selections) {
    const auto* reference = selection.StagedCall();
    if (selection.stages_literal_operand) {
      const auto tail = selection.Consumer();
      Require(!reference && selection.prefix_dispatch && tail != selection.execution);
      // The field and the eager tail share the new snapshot. The selection's
      // earlier prefix has a separate original Before owner above.
      parents[selection.execution.value] = tail;
      parents[tail.value] = tail;
      if (composed_literals) {
        if (field_tails.empty()) field_tails.resize(graph.ops.size());
        field_tails[selection.execution.value] = tail;
      }
      if (tails.empty()) Reserve(tails, plan.phase_selections.size());
      tails.push_back(tail);
    }
    if (!reference) continue;
    const auto tail = selection.Consumer();
    // Before the argument's normal copies, effects share the member's
    // snapshot. The eager consumer and invocation share the later snapshot.
    parents[reference->callee.value] = reference->callee;
    parents[reference->call.value] = tail;
    parents[tail.value] = tail;
    // Ancestors were proved from the inner call outward. Their lookups and
    // earlier operands share the outermost prefix. The chosen argument of
    // the inner call still installs the tail snapshot for all invocations.
    auto prefix = reference->callee;
    const auto offset = std::holds_alternative<PhaseCallReference>(selection.owner) ? 0U : 1U;
    Require(offset <= selection.ancestors.size() && selection.staged_ancestors <= selection.ancestors.size() - offset);
    for (const auto& ancestor : std::span(selection.ancestors).subspan(offset, selection.staged_ancestors)) {
      parents[prefix.value] = ancestor.callee;
      prefix = ancestor.callee;
      parents[prefix.value] = prefix;
      parents[ancestor.call.value] = tail;
    }
    if (tail == reference->call && prefix == reference->callee) continue;
    if (tails.empty()) Reserve(tails, plan.phase_selections.size());
    tails.push_back(tail);
  }
  PartitionLiteralCallStages(graph, plan, order, field_tails, parents);
  std::sort(tails.begin(), tails.end(), [&](OpId a, OpId b) { return a < b; });
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  std::vector<Visit> state;
  std::vector<OpId> stack;
  state.resize(graph.ops.size()); stack.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (state[i] == Visit::kDone) continue;
    auto at = OpId{static_cast<std::uint32_t>(i)}; std::size_t depth = 0;
    while (state[at.value] == Visit::kUnseen) {
      state[at.value] = Visit::kActive; stack[depth++] = at;
      Require(parents[at.value].value < graph.ops.size());
      if (parents[at.value] == at) break;
      at = parents[at.value];
    }
    Require(state[at.value] == Visit::kDone || parents[at.value] == at);
    const auto root = state[at.value] == Visit::kDone ? roots[at.value] : at;
    while (depth) { at = stack[--depth]; roots[at.value] = root; state[at.value] = Visit::kDone; }
  }
  return roots;
}
}  // namespace

std::size_t ExceptionCopyEmission::AllocatedBytes() const {
  return groups.capacity() * sizeof(StageGroup) + assignments.capacity() * sizeof(StageAssignment) +
      coverage.capacity() * sizeof(StageCoverage) + literal_close_owners.capacity() * sizeof(LiteralCloseOwner) +
      (bundles.capacity() + entries.capacity()) * sizeof(std::optional<std::uint32_t>);
}
namespace {
template<bool Contents>
auto SnapshotIndex(const ValueProgram& graph, const EvaluationPlan& plan, std::span<const ExceptionResultStageStatus> normal = {},
    std::span<const std::optional<ValueId>> equivalents = {}) {
  using Id = std::conditional_t<Contents, ExceptionSnapshotId, std::uint32_t>;
  using Result = std::conditional_t<Contents, ExceptionSnapshotIndex, std::vector<std::optional<Id>>>;
  Result result;
  auto& operations = [&]() -> auto& {
    if constexpr (Contents) return result.operations;
    else return result;
  }();
  operations.resize(graph.ops.size());
  for (const auto& exit : graph.exceptional_exits) {
    operations[exit.op.value] = Id{kEmptySnapshot};
  }
  if (!plan.exceptions) {
    if constexpr (Contents) {
      Reserve(result.snapshots, 1);
      result.snapshots.push_back({0, 0});
    }
    return result;
  }
  struct Row { std::uint32_t bundle, first, count; };
  std::vector<Row> rows;
  std::vector<StageAssignment> cells;
  Reserve(rows, plan.phis->bundles.size());
  Reserve(cells, plan.phis->copies.size());
  for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
    if (!std::holds_alternative<ThrowCopies>(plan.exceptions->placements[b])) continue;
    const auto& bundle = plan.phis->bundles[b];
    const auto first = static_cast<std::uint32_t>(cells.size());
    for (std::uint32_t j = 0; j < bundle.count; ++j) {
      const auto copy = bundle.first + j;
      if (Ordinary(plan, copy) && (normal.empty() ||
          normal[plan.exceptions->staging[copy]->value] != ExceptionResultStageStatus::kProven)) cells.push_back({*plan.exceptions->staging[copy],
          SnapshotOperand(plan, copy, equivalents)});
    }
    std::sort(cells.begin() + first, cells.end(), [&](const auto& a, const auto& b) {
      return a.slot < b.slot;
    });
    rows.push_back({static_cast<std::uint32_t>(b), first, static_cast<std::uint32_t>(cells.size()) - first});
  }
  const auto less = [&](const Row& a, const Row& b) {
    if (a.count != b.count) return a.count < b.count;
    for (std::uint32_t i = 0; i < a.count; ++i) {
      const auto& x = cells[a.first + i]; const auto& y = cells[b.first + i];
      if (x.slot != y.slot) return x.slot < y.slot;
      if (!SameStageOperand(x.source, y.source)) {
        const auto key = [](const ValueOperand& operand) {
          const auto bits = std::visit([](const auto& value) -> std::uint64_t {
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, SpecialValue>)
              return static_cast<std::uint64_t>(value);
            else return static_cast<std::uint64_t>(value.value);
          }, operand);
          return std::pair{operand.index(), bits};
        };
        return key(x.source) < key(y.source);
      }
    }
    return false;
  };
  std::sort(rows.begin(), rows.end(), less);
  if constexpr (Contents) {
    // Count distinct storage before reserving: repeated snapshots must not
    // retain a copy of every throw's cells in the published index.
    std::size_t snapshot_count = 1, cell_count = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].count && (!i || !rows[i - 1].count || less(rows[i - 1], rows[i]))) {
        ++snapshot_count; cell_count += rows[i].count;
      }
    }
    Reserve(result.snapshots, snapshot_count);
    result.snapshots.push_back({0, 0});
    Reserve(result.cells, cell_count);
  }
  std::uint32_t signature = kEmptySnapshot;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (rows[i].count && (!i || !rows[i - 1].count || less(rows[i - 1], rows[i]))) {
      ++signature;
      if constexpr (Contents) {
        const auto& row = rows[i];
        result.snapshots.push_back({static_cast<std::uint32_t>(result.cells.size()), row.count});
        for (std::uint32_t j = 0; j < row.count; ++j) {
          result.cells.push_back(cells[row.first + j]);
        }
      }
    }
    operations[std::get<ThrowCopies>(plan.exceptions->placements[rows[i].bundle]).operation.value] = Id{signature};
  }
  return result;
}
}  // namespace
ExceptionSnapshotIndex BuildExceptionSnapshotIndex(
    const ValueProgram& graph, const EvaluationPlan& plan) {
  return SnapshotIndex<true>(graph, plan);
}
ExceptionPrefixSnapshots BuildExceptionPrefixSnapshots(const ValueProgram& graph,
    const EvaluationPlan& plan, WorkBlockId entry, const ExceptionResultStages& normal) {
  VerifyExceptionResultStages(graph, plan, entry, normal);
  return {SnapshotIndex<true>(graph, plan, normal.slots)};
}
std::vector<std::optional<std::uint32_t>> IndexExceptionSnapshots(
    const ValueProgram& graph, const EvaluationPlan& plan) {
  // Equality-only callers retain their original allocation/work profile.
  return SnapshotIndex<false>(graph, plan);
}
ExceptionCopyEmission BuildExceptionCopyEmission(const ValueProgram& graph,
    const EvaluationPlan& plan) {
  ExceptionCopyEmission result;
  if (!plan.exceptions) return result;
  const bool uniform = plan.exception_stage_domain == ExceptionStageDomain::kUniform;
  const bool native = HasNativeSnapshot(plan);
  std::vector<std::optional<std::uint32_t>> snapshots;
  const auto literal_owners = LiteralStageOwners(graph, plan, snapshots, result.literal_close_owners);
  if (!uniform && !native && literal_owners.empty()) return result;
  Require(plan.flow == EvaluationFlow::kPhased);
  auto built = BuildEffectOrder(graph);
  if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
    if (*error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
    if (*error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
    throw EvaluationError::kUnavailableValue;
  }
  const auto& order = std::get<EffectOrder>(built);
  std::vector<OpId> owners, tails;
  if (uniform || !literal_owners.empty()) {
    owners = Owners(graph, plan, literal_owners, snapshots, order, tails);
    if (!uniform) {
      // Preserve independent saves in the original staging domain. A literal
      // still follows its actual final expression owner when it is composed.
      std::vector<std::uint8_t> affected;
      affected.resize(graph.ops.size());
      for (const auto allocation : literal_owners) {
        if (allocation) affected[owners[allocation->value].value] = 1;
      }
      for (std::uint32_t i = 0; i < owners.size(); ++i) {
        if (!affected[owners[i].value]) owners[i] = OpId{i};
      }
    }
  }
  else {
    owners.resize(graph.ops.size());
    for (std::uint32_t i = 0; i < owners.size(); ++i) { owners[i] = OpId{i}; }
  }
  if (snapshots.empty()) snapshots = IndexExceptionSnapshots(graph, plan);
  if (uniform) for (const auto& module : plan.modules) {
    if (!module.pair.guard) continue;
    const auto read = module.pair.read, guard = *module.pair.guard;
    // A standalone pair can keep its original saves when raw spill names
    // differ. VerifyModuleCatchCopies checks the state at both raw ports.
    // A pair absorbed into another expression must share its new save point.
    if (owners[read.value] == read && owners[guard.value] == read &&
        snapshots[read.value] != snapshots[guard.value]) owners[guard.value] = guard;
  }
  CatchSnapshotAliases equivalents;
  std::vector<std::optional<std::uint32_t>> equivalent_snapshots;
  std::vector<std::uint8_t> equivalent_roots;
  if (native) {
    const auto& iteration = *plan.for_of;
    const auto& loops = iteration.identity.loops;
    const auto original = MatchNativeSnapshots(iteration, snapshots);
    bool needs_equivalents = false;
    for (const auto& event : iteration.events.events) {
      const auto protocol = event.protocol.value;
      const auto acquire = loops[protocol].acquisition;
      const auto snapshot = snapshots[event.operation.value];
      if (Covers(original[protocol], event.kind)) owners[event.operation.value] = acquire;
      else needs_equivalents |= event.operation != acquire && snapshot && *snapshot != kEmptySnapshot;
    }
    if (needs_equivalents) {
      auto aliases = BuildCatchSnapshotAliases(graph, plan, &order->Dominators());
      if (const auto* failure = std::get_if<EvaluationFailure>(&aliases)) throw failure->kind;
      equivalents = std::move(std::get<CatchSnapshotAliases>(aliases));
      if (!equivalents.values.empty()) {
        equivalent_snapshots = SnapshotIndex<false>(graph, plan, {}, equivalents.values);
        const auto equivalent = MatchNativeSnapshots(iteration, equivalent_snapshots);
        equivalent_roots.resize(graph.ops.size());
        // Acquisition has the source save point for these implicit events.
        // Keep raw slot coverage and check reaching definitions at every
        // step, including a new iteration reached through a backedge.
        for (const auto& event : iteration.events.events) {
          const auto protocol = event.protocol.value;
          if (equivalent[protocol] <= original[protocol] || !Covers(equivalent[protocol], event.kind)) continue;
          const auto acquire = loops[protocol].acquisition;
          equivalent_roots[acquire.value] = 1;
          owners[event.operation.value] = acquire;
        }
      }
    }
  }
  const auto uses_equivalents = [&](OpId root) {
    return !equivalent_roots.empty() && equivalent_roots[root.value];
  };
  const auto signature = [&](OpId root, OpId operation) {
    return (uses_equivalents(root) ? equivalent_snapshots : snapshots)[operation.value];
  };
  std::vector<std::optional<std::uint32_t>> group_of;
  std::vector<std::optional<OpId>> entries;
  std::vector<std::uint8_t> needed;
  group_of.resize(graph.ops.size()); entries.resize(graph.ops.size());
  needed.resize(graph.ops.size());
  // Choose the shallowest actual member Before port. Dominance below checks
  // every member; physical operation/PC order supplies no movement permission.
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (graph.ops[i].life != ValueLife::kLive) continue;
    const OpId id{static_cast<std::uint32_t>(i)};
    if (!StagingBoundary(graph, plan, id)) continue;
    const auto root = owners[i];
    auto& entry = entries[root.value]; const auto& op = graph.ops[i];
    if (!entry || order->Dominators().nodes[op.block.value].begin <
        order->Dominators().nodes[graph.ops[entry->value].block.value].begin ||
        (op.block == graph.ops[entry->value].block && op.order < graph.ops[entry->value].order)) entry = id;
  }
  for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
    const auto* stage = std::get_if<ThrowCopies>(&plan.exceptions->placements[b]);
    if (stage && plan.phis->bundles[b].count && owners[stage->operation.value] != stage->operation)
      needed[owners[stage->operation.value].value] = 1;
  }
  Reserve(result.groups, graph.ops.size());
  Reserve(result.assignments, plan.phis->copies.size());
  Reserve(result.coverage, plan.phis->copies.size());
  result.bundles.resize(plan.phis->bundles.size()); result.entries.resize(graph.ops.size());
  std::optional<std::vector<std::optional<ValueId>>> save_phi_inputs;
  for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
    const auto* stage = std::get_if<ThrowCopies>(&plan.exceptions->placements[b]);
    if (!stage || !needed[owners[stage->operation.value].value]) continue;
    const auto root = owners[stage->operation.value];
    const auto& bundle = plan.phis->bundles[b];
    auto& group = group_of[root.value];
    if (!group) {
      group = static_cast<std::uint32_t>(result.groups.size());
      const auto entry = *entries[root.value]; const auto& start = graph.ops[entry.value];
      const auto first = static_cast<std::uint32_t>(result.assignments.size());
      for (std::uint32_t j = 0; j < bundle.count; ++j) {
        const auto copy = bundle.first + j;
        if (!Ordinary(plan, copy)) continue;
        auto source = SnapshotOperand(plan, copy, uses_equivalents(root)
            ? std::span<const std::optional<ValueId>>{equivalents.values} : std::span<const std::optional<ValueId>>{});
        if (const auto* value = std::get_if<ValueId>(&source); value &&
            (!HasRetainedCatchSnapshotValue(graph, plan, *value) ||
             !ValueAvailableAt(graph, order->Dominators(), *value, start.block, start.order))) {
          // Keep the original copies for snapshot equality and exit coverage.
          // Only this physical save may read an earlier equivalent value.
          auto input = CatchSnapshotInputAt(graph, plan, *value, start.block, start.order, order->Dominators());
          if (!input && std::holds_alternative<PhiDefinition>(graph.values[value->value].origin)) {
            if (!save_phi_inputs) {
              auto indexed = IndexCatchPhiBindings(graph, plan, order->Dominators(), CatchPhiBindings::kEquivalent);
              if (const auto* failure = std::get_if<EvaluationFailure>(&indexed)) throw failure->kind;
              save_phi_inputs.emplace(std::get<std::vector<std::optional<ValueId>>>(std::move(indexed)));
            }
            input = CatchSnapshotInputAt(graph, plan, *value, start.block, start.order,
                order->Dominators(), SnapshotRead::kBeforeCopy, *save_phi_inputs);
          }
          Require(input.has_value());
          source = *input;
        }
        result.assignments.push_back({*plan.exceptions->staging[copy], source});
      }
      const bool after_operands = std::binary_search(tails.begin(), tails.end(), root);
      Require(!after_operands || root == entry);
      result.groups.push_back({root, entry, stage->handler, static_cast<std::uint32_t>(b), first,
          static_cast<std::uint32_t>(result.assignments.size()) - first,
          after_operands ? StagePosition::kAfterOperands : StagePosition::kPrefix});
      Require(!result.entries[entry.value]); result.entries[entry.value] = group;
    }
    const auto& shared = result.groups[*group];
    const auto& representative = std::get<ThrowCopies>(plan.exceptions->placements[shared.bundle]);
    Require(shared.handler == stage->handler &&
        signature(root, representative.operation) == signature(root, stage->operation));
    result.bundles[b] = group;
    // Find each slot in the representative's sorted index, with exact source
    // equality independently guaranteed by the interned snapshot signature.
    for (std::uint32_t j = 0; j < bundle.count; ++j) {
      const auto copy = bundle.first + j;
      if (!Ordinary(plan, copy)) continue;
      // Original catch-phi order is not slot order; coverage is explicitly indexed.
      result.coverage.push_back({static_cast<std::uint32_t>(b), copy, 0, *group, stage->operation, stage->edge});
    }
  }
  // Index slots once per group, not a scan of its snapshot for every throw.
  std::vector<std::pair<std::pair<std::uint32_t, CatchSlotId>, std::uint32_t>> slots;
  Reserve(slots, result.assignments.size());
  for (std::uint32_t g = 0; g < result.groups.size(); ++g) {
    const auto& group = result.groups[g];
    for (std::uint32_t j = 0; j < group.count; ++j) {
      const auto a = group.first + j;
      slots.push_back({{g, result.assignments[a].slot}, a});
    }
  }
  std::sort(slots.begin(), slots.end(), [&](const auto& a, const auto& b) { return a.first < b.first; });
  for (auto& cover : result.coverage) {
    const auto key = std::pair{cover.group, *plan.exceptions->staging[cover.copy]};
    const auto at = std::lower_bound(slots.begin(), slots.end(), key, [&](const auto& a, auto b) { return a.first < b; });
    Require(at != slots.end() && at->first == key); cover.assignment = at->second;
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto group = group_of[owners[i].value]; if (!group) continue;
    const auto& shared = result.groups[*group]; const auto& start = graph.ops[shared.entry.value];
    const auto& op = graph.ops[i];
    if (!StagingBoundary(graph, plan, OpId{static_cast<std::uint32_t>(i)})) continue;
    Require(order->Dominators().Dominates({start.block.value}, {op.block.value}) &&
        (start.block != op.block || start.order <= op.order));
    const auto shape = DescribeEvaluation(op.operation);
    if (shape && shape->source == SourceEvaluation::kSuspending &&
        shared.root != OpId{static_cast<std::uint32_t>(i)}) {
      // The phased importer defines the await result on its successful
      // resumption. A literal opens at allocation, then evaluates its
      // fields. For a certified literal operand, check its exact use in
      // the same group instead of requiring it at the original allocation.
      // Source flow still checks every throw against the shared snapshot.
      Require(std::holds_alternative<ValueAwait>(op.operation) && op.result);
      auto continuation = shared.root;
      if (plan.for_of && plan.operations[i].kind == EvaluationKind::kForOfEvent) {
        const auto member = plan.for_of->identity.operations[i];
        if (member && member->role == ForOfRole::kAdvanceAwait) {
          const auto& loop = plan.for_of->identity.loops[member->protocol.value];
          if (shared.root == loop.acquisition) {
            // The save belongs to the loop's acquisition, but the resumed
            // result belongs to its implicit step and is checked there.
            Require(loop.await == OpId{static_cast<std::uint32_t>(i)} && loop.result == *op.result);
            continuation = loop.check;
          }
        }
      }
      if (!literal_owners.empty() && literal_owners[i]) {
        if (const auto use = NestedLiteralUse(plan, OpId{static_cast<std::uint32_t>(i)})) {
          Require(use->value < graph.uses.size());
          const auto& occurrence = graph.uses[use->value];
          const auto* consumer = std::get_if<OpId>(&occurrence.owner);
          Require(consumer && consumer->value < owners.size() &&
              owners[consumer->value] == shared.root && occurrence.life == ValueLife::kLive &&
              SameStageOperand(ResolveEvaluationOperand(plan, occurrence.operand),
                  ResolveEvaluationOperand(plan, *op.result)));
          continuation = *consumer;
        }
      }
      const auto& resumed = graph.ops[continuation.value];
      Require(ValueAvailableAt(graph, order->Dominators(), *op.result, resumed.block, resumed.order));
    }
    if (op.exceptional == ExceptionalCompletion::kImpossible) continue;
    const auto& representative = std::get<ThrowCopies>(plan.exceptions->placements[shared.bundle]);
    const auto snapshot = signature(shared.root, OpId{static_cast<std::uint32_t>(i)});
    Require(snapshot && snapshot == signature(shared.root, representative.operation));
  }
  return result;
}
void VerifyExceptionCopyEmission(const ValueProgram& graph, const EvaluationPlan& plan) {
  const auto expected = BuildExceptionCopyEmission(graph, plan);
  Require(plan.exception_emission == expected);
}
}  // namespace abcd::source
