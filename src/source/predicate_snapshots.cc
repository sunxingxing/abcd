// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/value_operation.h"
#include "phase_composition.h"
#include "logical_evaluation.h"
#include "evaluation_failure.h"
#include "cell_evaluation.h"
#include "derived_native_protocol.h"
#include "class_key_operands.h"
#include "assignment_values.h"
#include "call_plan.h"
#include "object_rest_plan.h"
#include "logical_regions.h"
#include "evaluation_operands.h"
#include "module_evaluation.h"
#include "numeric_update.h"
#include "phase_corridor.h"

#include <algorithm>
#include <utility>

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool value) { if (!value) throw EvaluationError::kOwnership; }
bool DischargedInitializationGuard(const ValueProgram& graph, const EvaluationPlan& plan, OpId owner) {
  // A proven initialization check consumes the VM value without reading its
  // source snapshot. A receiver read that can still throw keeps its placement.
  return (plan.cells && IsInitializedCellGuard(graph, *plan.cells, owner)) ||
      (plan.operations[owner.value].kind == EvaluationKind::kReceiverGuard &&
       InitializedReceiverCheckInput(graph, owner).has_value());
}
enum class TestOwner : std::uint8_t { kUnseen, kPending, kOther, kCondition };
struct Interval {
  std::size_t count = 0, end = 0;
  bool has_snapshot = false;
  bool expands_snapshot = false;
  bool included = false;
  bool restore = false;
  TestOwner test = TestOwner::kUnseen;
};
// The ordinary expression forest executes these roots at an exact argument
// occurrence. Logical Reference prefixes have a separate interval proof.
std::span<const OpId> LocalArgumentPrefixes(const EvaluationPlan& plan, UseId use) {
  if (plan.flow != EvaluationFlow::kNormal || plan.argument_prefixes.InLogicalReference(use)) return {};
  return plan.argument_prefixes.For(use);
}
std::optional<UseId> LocalArgumentOwner(const EvaluationPlan& plan, OpId op) {
  if (plan.flow != EvaluationFlow::kNormal || !plan.argument_prefixes.Owns(op)) return {};
  const auto owner = plan.argument_prefixes.owners[op.value];
  return plan.argument_prefixes.InLogicalReference(*owner) ? std::nullopt : owner;
}
// The event counters below are block-relative. A prefix already scheduled in
// another block contributes there, while the eager read walk visits all roots.
template<class Visit>
void ReverseLocalOperands(const ValueProgram& graph, const EvaluationPlan& plan,
    const ValueOp& op, Visit visit) {
  for (auto n = op.use_count; n != 0; --n) {
    const UseId use{op.first_use.value + n - 1};
    const auto source = EvaluationProducer(graph, plan, use);
    if (source && graph.ops[source->value].block == op.block && !visit(use, *source, false)) return;
    const auto prefixes = LocalArgumentPrefixes(plan, use);
    for (auto prefix = prefixes.rbegin(); prefix != prefixes.rend(); ++prefix) {
      Require(prefix->value < graph.ops.size() && LocalArgumentOwner(plan, *prefix) == use);
      if (graph.ops[prefix->value].block == op.block && !visit(use, *prefix, true)) return;
    }
  }
}
// Selections and native literals execute their owned operations at the
// enclosing expression. Consume the existing certificates so their reads
// appear at that position, including literals nested inside a selected arm.
class ProjectedChildren {
 public:
  ProjectedChildren(const ValueProgram& graph, const EvaluationPlan& plan,
      std::span<const SelectionRegion> regions, std::span<const SelectionRegion> completed) {
    if (regions.empty() && completed.empty()) return;
    std::vector<const SelectionRegion*> by_branch;
    std::vector<OpId> pending;
    by_branch.resize(graph.ops.size());
    attached_.resize(graph.ops.size());
    ranges_.resize(graph.ops.size());
    children_.resize(graph.ops.size());
    pending.resize(std::min(graph.ops.size(), regions.size() + completed.size()));
    std::size_t queued = 0, count = 0;
    const auto attach = [&](OpId parent, OpId child) {
      Require(child.value < graph.ops.size() && child != parent && !attached_[child.value] && count < children_.size());
      attached_[child.value] = 1;
      children_[count++] = child;
    };
    const auto published = [&](const SelectionRegion& region) {
      return plan.logical_values[region.merged.value] == region.branch;
    };
    // The completion pass includes decisions outside the first discovery.
    // Prefer its matching rows without dropping earlier independent owners.
    for (const auto rows : {regions, completed}) for (const auto& region : rows) {
      auto& row = by_branch[region.branch.value];
      const bool already_published = row && published(*row);
      const bool new_published = published(region);
      if (new_published && !already_published) pending[queued++] = region.branch;
      if (new_published || !already_published) row = &region;
    }
    for (std::size_t i = 0; i < queued; ++i) {
      const auto id = pending[i];
      const auto& region = *by_branch[id.value];
      const auto first = count;
      for (const auto& condition : region.conditions) {
        if (condition.branch != id) attach(id, condition.branch);
      }
      const auto arm = [&](const SelectionOperand& operand, std::optional<EdgeId> edge) {
        if (const auto* selection = std::get_if<SelectionChild>(&operand)) {
          const auto* child = by_branch[selection->branch.value];
          Require(child && child->parent == id);
          attach(id, selection->branch);
          if (plan.logical_values[child->merged.value] != child->branch) {
            Require(queued < pending.size());
            pending[queued++] = child->branch;
          }
          return;
        }
        std::optional<OpId> producer;
        if (const auto* assignment = std::get_if<SelectionAssignment>(&operand)) {
          producer = AssignmentProducer(plan, assignment->input);
        } else if (const auto* value = std::get_if<ValueId>(&operand)) {
          const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
          if (result) producer = result->op;
        }
        if (!producer) return;
        const auto& placement = plan.operations[producer->value];
        if (placement.kind != EvaluationKind::kPhiInput || !placement.consumer) return;
        Require(placement.consumer->value < graph.uses.size());
        const auto& use = graph.uses[placement.consumer->value];
        const auto* incoming = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
        if (incoming && edge == *incoming && use.owner == decltype(use.owner){region.merged}) attach(id, *producer);
      };
      if (region.consequent) arm(*region.consequent, region.keep_input);
      arm(region.right, region.evaluate_input);
      ranges_[id.value] = {first, count - first};
    }
    if (!plan.literals) return;
    for (const auto& object : plan.literals->objects) {
      if (object.form != LiteralForm::kExpression) continue;
      const auto first = count;
      for (std::uint32_t i = 0; i < object.count; ++i)
        attach(object.allocation, plan.literals->definitions[object.first + i]);
      ranges_[object.allocation.value] = {first, count - first};
    }
    if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
      const auto first = count;
      for (std::uint32_t i = 0; i < array.count; ++i) {
        const auto& step = arrays->steps[array.first + i];
        if (step.value) attach(array.allocation, step.operation);
      }
      ranges_[array.allocation.value] = {first, count - first};
    }
  }
  bool Attached(OpId id) const { return !attached_.empty() && attached_[id.value]; }
  std::span<const OpId> Children(OpId id) const {
    if (ranges_.empty()) return {};
    const auto range = ranges_[id.value];
    return std::span{children_}.subspan(range.first, range.count);
  }
 private:
  struct Range { std::size_t first = 0, count = 0; };
  std::vector<std::uint8_t> attached_;
  std::vector<Range> ranges_;
  std::vector<OpId> children_;
};
// Enumerate original eager occurrences in the actual inline expression forest.
// Instruction order alone is insufficient: a later call argument can contain
// an earlier instruction, while an earlier argument reads its retained input.
// Each operation/use is visited once. The same index is rebuilt by verification.
std::vector<UseId> OrderedUses(const ValueProgram& graph, const EvaluationPlan& plan,
    const ClassKeyOperands* class_keys, bool projected = false,
    std::span<const SelectionRegion> regions = {}, std::span<const SelectionRegion> completed = {}) {
  const bool have_regions = !regions.empty() || !completed.empty();
  struct UseCheck {
    std::optional<OpId> operation;
    EvaluationObligation obligation = EvaluationObligation::kUse;
    std::optional<UseId> use;
    std::optional<OpId> expected_owner;
  } check;
  const auto Require = [&](bool ok) {
    if (ok) return;
    // Render the same failure witness without building source locations for
    // each successfully visited operand.
    auto witness = check.operation ? EvaluationAt(graph, plan, *check.operation, check.obligation)
                                   : EvaluationEvidence{};
    witness.use = check.use;
    if (check.expected_owner) {
      witness.expected_consumer = check.use;
      witness.expected_owner = OperationLocation(graph, *check.expected_owner);
    }
    throw EvaluationFailure{EvaluationError::kOwnership, witness};
  };
  struct Frame { OpId operation; std::uint32_t prefix = 0; std::size_t next = 0; };
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  std::vector<Frame> stack; std::vector<Visit> visits; std::vector<UseId> ordered;
  stack.reserve(graph.ops.size()); visits.resize(graph.ops.size());
  ordered.reserve(graph.uses.size());
  const ProjectedChildren children(graph, plan, regions, completed);
  const auto placement_at = [&](std::size_t i) {
    return projected ? plan.operations[i] : BeforeLogicalFusion(graph, plan, i);
  };
  const auto selection_at = [&](UseId use) -> std::optional<OpId> {
    if (!have_regions || AssignmentProducer(plan, use)) return {};
    const auto operand = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value || value->value >= plan.logical_values.size()) return {};
    const auto branch = plan.logical_values[value->value];
    if (!branch || branch->value >= plan.operations.size()) return {};
    const auto& placement = plan.operations[branch->value];
    return placement.kind == EvaluationKind::kLogicalValue && placement.consumer == use ? branch : std::nullopt;
  };
  const auto owned = [&](OpId op) {
    const auto placement = placement_at(op.value);
    if (placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kPredicateSnapshot) return true;
    if (have_regions && placement.kind == EvaluationKind::kNestedLiteral) return true;
    return placement.kind == EvaluationKind::kLogicalValue && placement.consumer &&
        placement.consumer->value < graph.uses.size() &&
        std::holds_alternative<OpId>(graph.uses[placement.consumer->value].owner) &&
        selection_at(*placement.consumer) == op;
  };
  const auto enter = [&](OpId child) {
    Require(visits[child.value] == Visit::kUnseen && stack.size() < graph.ops.size());
    visits[child.value] = Visit::kActive;
    stack.push_back({child});
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const OpId root{static_cast<std::uint32_t>(i)};
    // A verified module guard is part of its paired read. Its raw SSA
    // operand consumes VM state, not the source binding saved at a later use.
    if (plan.operations[i].kind == EvaluationKind::kModuleGuard) continue;
    if (graph.ops[i].life != ValueLife::kLive || owned(root) || children.Attached(root) ||
        LocalArgumentOwner(plan, root)) continue;
    check = {root, EvaluationObligation::kDuplicateVisit, {}, {}};
    enter(root);
    while (!stack.empty()) {
      auto& frame = stack.back(); const auto& op = graph.ops[frame.operation.value];
      const EvaluationOperands operands{op, MemberUpdateAt(plan, frame.operation)};
      if (frame.next >= operands.Size()) {
        const auto keys = class_keys ? class_keys->ForClass(frame.operation) : std::span<const ClassKeyEvaluation>{};
        const auto ordinal = frame.next++ - operands.Size();
        if (ordinal < keys.size()) {
          const auto& key = keys[ordinal];
          check = {key.conversion, EvaluationObligation::kOperandOwnership, {}, {}};
          const auto placement = placement_at(key.conversion.value);
          Require(placement.kind == EvaluationKind::kInline && placement.consumer == key.key);
          enter(key.conversion);
        } else {
          const auto owned_children = children.Children(frame.operation);
          const auto child = ordinal - keys.size();
          if (child < owned_children.size()) enter(owned_children[child]);
          else { visits[frame.operation.value] = Visit::kDone; stack.pop_back(); }
        }
        continue;
      }
      const UseId use = operands[static_cast<std::uint32_t>(frame.next)];
      check = {frame.operation, EvaluationObligation::kUse, use, {}};
      Require(use.value < graph.uses.size());
      const auto prefixes = LocalArgumentPrefixes(plan, use);
      if (frame.prefix < prefixes.size()) {
        const auto prefix = prefixes[frame.prefix++];
        Require(prefix.value < graph.ops.size() && LocalArgumentOwner(plan, prefix) == use);
        enter(prefix);
        continue;
      }
      // A certified native initializer owns its base. This wire does not
      // observe the completed literal or read its later snapshot binding.
      if (graph.uses[use.value].role == OperandRole::kBase && IsLiteralDefinition(op.operation) &&
          placement_at(frame.operation.value).kind == EvaluationKind::kInitializer) {
        ++frame.next; frame.prefix = 0;
        continue;
      }
      // Operand ownership can include a store whose result is the operand's
      // existing SSA value. Follow the same evaluation edge as the forest.
      auto source = EvaluationProducer(graph, plan, use);
      if (!source) source = selection_at(use);
      if (source && (!class_keys || !class_keys->Conversion(*source))) {
        const auto placement = placement_at(source->value);
        if (placement.consumer == use && owned(*source) && visits[source->value] != Visit::kDone) {
          check = {*source, EvaluationObligation::kDuplicateVisit, use, frame.operation};
          enter(*source);
          continue;
        }
      }
      Require(ordered.size() < graph.uses.size()); ordered.push_back(use); ++frame.next; frame.prefix = 0;
    }
  }
  const bool have_prefixes = plan.flow == EvaluationFlow::kNormal && !plan.argument_prefixes.roots.empty();
  if (have_regions || have_prefixes) for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const OpId id{static_cast<std::uint32_t>(i)};
    const auto placement = plan.operations[i].kind;
    const bool projected_child = have_regions && (children.Attached(id) || placement == EvaluationKind::kLogicalValue ||
        placement == EvaluationKind::kNestedLiteral);
    if (!projected_child && !LocalArgumentOwner(plan, id)) continue;
    check = {id, EvaluationObligation::kLiveCoverage, {}, {}};
    Require(visits[i] == Visit::kDone);
  }
  return ordered;
}
// Maintain the eager reads outside each proposed expression component. A
// nested save may move with its owner only while all those reads remain after
// the new save site. Internal reads move with the component and impose no
// additional bound. This is value availability, not a producer-shape rule.
// Union by size/path compression plus a leftist meld heap (Knuth, TAOCP 3,
// section 5.2.3) gives O((operations + uses) log(uses + 1)) work and linear
// storage. Heap right spines are logarithmic; no per-value ancestor walks.
class SnapshotReads {
 public:
  SnapshotReads(const ValueProgram& graph, const EvaluationPlan& plan, const ClassKeyOperands* class_keys,
      std::vector<UseId> ordered)
      : graph_(graph) {
    parents_.resize(graph.ops.size()); sizes_.resize(graph.ops.size());
    heaps_.resize(graph.ops.size()); first_.resize(graph.ops.size());
    next_.resize(graph.uses.size()); nodes_.resize(graph.uses.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      parents_[i] = OpId{static_cast<std::uint32_t>(i)}; sizes_[i] = 1;
    }
    for (std::size_t i = 0; i < ordered.size(); ++i) {
      const auto use = ordered[i]; const auto& occurrence = graph.uses[use.value];
      const auto* owner = std::get_if<OpId>(&occurrence.owner);
      if (occurrence.life != ValueLife::kLive || !owner ||
          plan.operations[owner->value].kind == EvaluationKind::kAlias ||
          DischargedInitializationGuard(graph, plan, *owner)) continue;
      nodes_[use.value].position = i + 1;
      const auto* value = std::get_if<ValueId>(&occurrence.operand);
      const auto* source = value ? std::get_if<OpResult>(&graph.values[ResolveEvaluationValue(plan, *value).value].origin) : nullptr;
      if (!source) continue;
      next_[use.value] = first_[source->op.value]; first_[source->op.value] = use;
    }
    // Existing inline ownership is already reflected in OrderedUses. Only new
    // snapshot/re-owned edges below can change that eager schedule.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto placement = BeforeLogicalFusion(graph, plan, i);
      const OpId id{static_cast<std::uint32_t>(i)};
      if (placement.kind == EvaluationKind::kInline && placement.consumer) {
        const auto* key = class_keys ? class_keys->Conversion(id) : nullptr;
        Join(id, key ? key->creation : std::get<OpId>(graph.uses[placement.consumer->value].owner));
      } else if (const auto argument = LocalArgumentOwner(plan, id)) {
        Join(id, std::get<OpId>(graph.uses[argument->value].owner));
      }
    }
  }
  bool Available(OpId source, UseId use) {
    const auto component = Find(source); auto& heap = heaps_[component.value];
    while (heap) {
      const auto& node = nodes_[heap->value];
      const auto owner = std::get<OpId>(graph_.uses[heap->value].owner);
      if (Find(owner) != component) break;
      heap = Meld(node.left, node.right);
    }
    Require(nodes_[use.value].position != 0);
    return !heap || nodes_[heap->value].position > nodes_[use.value].position;
  }
  void Save(OpId source, UseId use) {
    auto component = Find(source);
    for (auto at = first_[source.value]; at; at = next_[at->value]) {
      if (*at != use) heaps_[component.value] = Meld(heaps_[component.value], at);
    }
    Join(source, std::get<OpId>(graph_.uses[use.value].owner));
  }
  void Own(OpId source, UseId use) {
    Join(source, std::get<OpId>(graph_.uses[use.value].owner));
  }
 private:
  struct Node { std::optional<UseId> left, right; std::size_t height = 1, position = 0; };
  OpId Find(OpId id) {
    auto root = id;
    while (parents_[root.value] != root) { root = parents_[root.value]; }
    while (parents_[id.value] != id) {
      const auto next = parents_[id.value]; parents_[id.value] = root; id = next;
    }
    return root;
  }
  std::optional<UseId> Meld(std::optional<UseId> left, std::optional<UseId> right) {
    if (!left) return right; if (!right) return left;
    if (nodes_[left->value].position > nodes_[right->value].position) std::swap(left, right);
    auto& node = nodes_[left->value]; node.right = Meld(node.right, right);
    const auto height = [&](std::optional<UseId> id) { return id ? nodes_[id->value].height : 0; };
    if (height(node.left) < height(node.right)) std::swap(node.left, node.right);
    node.height = height(node.right) + 1; return left;
  }
  void Join(OpId left, OpId right) {
    left = Find(left); right = Find(right); if (left == right) return;
    if (sizes_[left.value] < sizes_[right.value]) std::swap(left, right);
    parents_[right.value] = left; sizes_[left.value] += sizes_[right.value];
    heaps_[left.value] = Meld(heaps_[left.value], heaps_[right.value]); heaps_[right.value].reset();
  }
  const ValueProgram& graph_;
  std::vector<OpId> parents_; std::vector<std::size_t> sizes_;
  std::vector<std::optional<UseId>> heaps_, first_, next_;
  std::vector<Node> nodes_;
};
struct Candidate {
  std::optional<UseId> consumer;
  SnapshotCandidateEvidence evidence;
  // Phased only: the producer's block reaches the consumer's through pure
  // single-edge phase blocks (an instruction split, not control flow).
  bool corridor = false;
};
bool PureOp(const ValueOp& op) {
  return op.life != ValueLife::kLive || (op.normal == LanguageEffect::kNone &&
      op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible);
}
// `o.cb?.(v)` in a phased graph: the member read's live uses are pure
// null/undefined tests and the callee of exactly one call.
bool GuardedCallee(const ValueProgram& graph, const EvaluationPlan& plan, OpId producer) {
  const auto& read = graph.ops[producer.value];
  if ((!analysis::IsValueOperation<ValueNamedRead>(read.operation) && !analysis::IsValueOperation<ValuePropertyRead>(read.operation)) ||
      !read.result) return false;
  std::size_t callees = 0, tests = 0;
  // Register moves of the read are aliases of it; follow them (bounded by ops).
  std::vector<ValueId> values{*read.result};
  for (std::size_t v = 0; v < values.size() && values.size() <= graph.ops.size(); ++v)
  for (auto at = graph.values[values[v].value].first_use; at; at = graph.uses[at->value].next) {
    const auto& use = graph.uses[at->value];
    if (use.life != ValueLife::kLive) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) {
      // The handler's register state: an exception edge into a catch phi.
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (!edge || graph.edges[edge->value].kind != FlowEdgeKind::kException) return false;
      continue;
    }
    const auto& op = graph.ops[owner->value];
    // Pure discarded transports still have an IR occurrence for provenance.
    // They do not observe or invoke the saved callable in source.
    if (plan.operations[owner->value].kind == EvaluationKind::kElidedPure) continue;
    if (plan.operations[owner->value].kind == EvaluationKind::kAlias) {
      if (op.result) values.push_back(*op.result);
      continue;
    }
    if (const auto* invoke = std::get_if<ValueInvoke>(&op.operation)) {
      if (invoke->receiver != InvokeReceiver::kExplicit || *at != op.first_use) return false;
      ++callees; continue;
    }
    const auto* binary = std::get_if<ValueBinary>(&op.operation);
    if (!binary || !PureOp(op) || op.use_count != 2 ||
        (binary->op != BinaryOperator::kStrictEqual && binary->op != BinaryOperator::kStrictNotEqual)) return false;
    const auto other = graph.uses[op.first_use.value + (*at == op.first_use ? 1 : 0)].operand;
    auto constant = ResolveEvaluationOperand(plan, other);
    if (const auto* value = std::get_if<ValueId>(&constant))
      if (const auto* load = std::get_if<OpResult>(&graph.values[value->value].origin); load && IsSelectionConstant(graph, load->op))
        constant = graph.uses[graph.ops[load->op.value].first_use.value].operand;
    const auto* special = std::get_if<SpecialValue>(&constant);
    if (!special || (*special != SpecialValue::kNull && *special != SpecialValue::kUndefined)) return false;
    ++tests;
  }
  return callees == 1 && tests;
}
bool Corridor(const ValueProgram& graph, std::span<const std::uint32_t> incoming, OpId producer, OpId consumer) {
  auto block = graph.ops[producer.value].block;
  const auto end = graph.ops[consumer.value].block;
  for (auto id = producer.value + 1; id < graph.blocks[block.value].first_op.value + graph.blocks[block.value].op_count; ++id) {
    if (!PureOp(graph.ops[id])) return false;
  }
  for (std::size_t steps = 0; steps < graph.blocks.size(); ++steps) {
    const auto& at = graph.blocks[block.value];
    std::optional<WorkBlockId> next;
    for (std::uint32_t e = 0; e < at.edge_count; ++e) {
      const auto& edge = graph.edges[at.first_edge.value + e];
      if (edge.kind == FlowEdgeKind::kException) continue;
      if (next) return false;
      next = edge.target;
    }
    if (!next || incoming[next->value] != 1) return false;
    block = *next; const auto& target = graph.blocks[block.value];
    for (std::uint32_t i = 0; i < target.op_count; ++i) {
      const OpId id{target.first_op.value + i};
      if (id == consumer) return block == end;
      if (!PureOp(graph.ops[id.value])) return false;
    }
  }
  return false;
}
std::vector<Candidate> Candidates(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const UseId> ordered) {
  std::vector<Candidate> first;
  first.resize(graph.ops.size());
  std::vector<std::uint32_t> incoming;
  std::vector<std::uint8_t> retained;
  const bool indexed = plan.literals && !plan.literals->indexed_commits.empty();
  if (plan.object_rest || indexed) retained.resize(graph.ops.size());
  if (plan.object_rest) PinObjectRests(plan, retained);
  if (indexed) for (const auto& object : plan.literals->objects) {
    // These own definitions are part of an unfinished native array. Its
    // allocation cannot become a language snapshot on an internal base read.
    if (object.indexed_first) retained[object.allocation.value] = 1;
  }
  // The first actual eager occurrence acquires initialization; later reads
  // retain its binding. Cross-block ownership remains the documented legacy
  // fast-path gap; this change does not expand that admission condition.
  for (const auto occurrence : ordered) {
    const auto& use = graph.uses[occurrence.value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    const auto* value = std::get_if<ValueId>(&use.operand);
    const auto* source = value ? std::get_if<OpResult>(&graph.values[ResolveEvaluationValue(plan, *value).value].origin) : nullptr;
    // Non-result operands have no producer that could own a snapshot.
    if (!source) continue;
    auto& candidate = first[source->op.value];
    if (candidate.consumer) continue;
    auto& evidence = candidate.evidence; evidence.occurrence = occurrence;
    evidence.producer = BeforeLogicalFusion(graph, plan, source->op.value).kind;
    if (owner) evidence.consumer = BeforeLogicalFusion(graph, plan, owner->value).kind;
    else evidence.consumer.reset();
    using Reason = SnapshotCandidateReason;
    if (use.life != ValueLife::kLive) { evidence.reason = Reason::kDeadUse; continue; }
    if (!owner) { evidence.reason = Reason::kPhiOwner; continue; }
    if (graph.ops[source->op.value].block != graph.ops[owner->value].block) {
      if (plan.flow == EvaluationFlow::kPhased && GuardedCallee(graph, plan, source->op)) {
        if (incoming.empty()) {
          incoming.resize(graph.blocks.size());
          for (const auto& edge : graph.edges) { if (edge.kind != FlowEdgeKind::kException) ++incoming[edge.target.value]; }
        }
        candidate.corridor = Corridor(graph, incoming, source->op, *owner);
      }
      if (!candidate.corridor) { evidence.reason = Reason::kCrossBlock; continue; }
    } else if (plan.flow == EvaluationFlow::kPhased) { evidence.reason = Reason::kCrossBlock; continue; }
    if (plan.operations[owner->value].kind == EvaluationKind::kAlias) { evidence.reason = Reason::kAliasOwner; continue; }
    if (DischargedInitializationGuard(graph, plan, *owner)) { evidence.reason = Reason::kInitializedGuard; continue; }
    const auto placement = BeforeLogicalFusion(graph, plan, source->op.value);
    // An argument prefix already specifies where its snapshot is saved.
    // The first scalar read can use that binding without taking ownership.
    if (plan.argument_prefixes.Owns(source->op) ||
        (!retained.empty() && retained[source->op.value]) ||
        placement.kind != EvaluationKind::kRoot || placement.temporary != TemporaryReason::kMultipleUses) {
      evidence.reason = Reason::kProducerPlacement; continue;
    }
    candidate.consumer = occurrence; evidence.reason = Reason::kEligible;
  }
  for (std::size_t i = 0; i < first.size(); ++i) {
    auto& candidate = first[i]; if (!candidate.consumer) continue;
    auto& evidence = candidate.evidence;
    const auto shape = DescribeEvaluation(graph.ops[i].operation);
    const auto owner = std::get<OpId>(graph.uses[candidate.consumer->value].owner);
    const auto& consumer = graph.ops[owner.value];
    const auto consumer_shape = DescribeEvaluation(consumer.operation);
    const auto placement = BeforeLogicalFusion(graph, plan, owner.value);
    using Reason = SnapshotCandidateReason;
    if (!shape) evidence.reason = Reason::kProducerShape;
    else if (!shape->expression) evidence.reason = Reason::kProducerExpression;
    else if (shape->inputs != InputEvaluation::kEager) evidence.reason = Reason::kProducerInputs;
    else if (!consumer_shape) evidence.reason = Reason::kConsumerShape;
    else if (consumer_shape->inputs != InputEvaluation::kEager) evidence.reason = Reason::kConsumerInputs;
    else if (const auto role = graph.uses[candidate.consumer->value].role;
        !consumer_shape->CanEmbedOperandEvaluation(role) ||
        consumer_shape->NeedsSnapshot(plan, owner, role)) evidence.reason = Reason::kSnapshotRole;
    else if (PredicateSnapshot(graph, consumer, graph.uses[candidate.consumer->value].operand)) evidence.reason = Reason::kPredicateInput;
    // Logical-left placement still evaluates the same eager operand at the
    // first test. The snapshot's exact use and order remain independently checked.
    else if (placement.kind != EvaluationKind::kRoot && placement.kind != EvaluationKind::kInline &&
        placement.kind != EvaluationKind::kLogicalLeft) evidence.reason = Reason::kConsumerPlacement;
    if (evidence.reason != Reason::kEligible) candidate.consumer.reset();
  }
  return first;
}
// A same-block root kept only as an effect snapshot (one visible use, here),
// whose role at the consumer admits an inline operand.
bool Reowned(const EvaluationPlan& plan, OpId id) {
  return id.value < plan.snapshot_operands.size() && plan.snapshot_operands[id.value];
}
bool Reownable(const ValueProgram& graph, const EvaluationPlan& plan, OpId producer, UseId use,
               std::span<const std::uint8_t> retained, std::span<const EvaluationUses> visible) {
  // Judged on the pre-fusion view, where a re-owned operand is still its
  // original root; anything else re-owned or retained there is refused.
  const auto placement = BeforeLogicalFusion(graph, plan, producer.value);
  const auto actual = plan.operations[producer.value].kind;
  if (plan.argument_prefixes.Owns(producer) ||
      placement.kind != EvaluationKind::kRoot || placement.temporary != TemporaryReason::kEffectSnapshot ||
      (actual != EvaluationKind::kRoot && !Reowned(plan, producer)) ||
      (!retained.empty() && retained[producer.value]))
    return false;
  const auto& op = graph.ops[producer.value];
  const auto shape = DescribeEvaluation(op.operation);
  const auto* owner = std::get_if<OpId>(&graph.uses[use.value].owner);
  if (!shape || !shape->expression || shape->inputs != InputEvaluation::kEager || !owner || !op.result ||
      graph.ops[owner->value].block != op.block)
    return false;
  const auto consumer = DescribeEvaluation(graph.ops[owner->value].operation);
  const auto role = graph.uses[use.value].role;
  if (!consumer || !consumer->CanEmbedOperandEvaluation(role) ||
      consumer->NeedsSnapshot(plan, *owner, role)) return false;
  // The original planner already indexes language observations through
  // copies and omits only guards discharged by their owning proofs.
  return producer.value < visible.size() && visible[producer.value].first == use &&
      !visible[producer.value].multiple;
}
std::vector<OpId> UninitializedSnapshots(const ValueProgram& graph,
    const EvaluationPlan& plan, const ClassKeyOperands* class_keys,
    std::span<const SelectionRegion> regions = {}, std::span<const SelectionRegion> completed = {},
    std::span<const Interval> intervals = {}, std::vector<std::optional<UseId>>* source_reads = nullptr) {
  std::vector<std::optional<UseId>> first; first.resize(graph.ops.size());
  const auto ordered = OrderedUses(graph, plan, class_keys, true, regions, completed);
  for (const auto use : ordered) {
    const auto& occurrence = graph.uses[use.value];
    const auto* owner = std::get_if<OpId>(&occurrence.owner);
    if (occurrence.life != ValueLife::kLive || !owner ||
        plan.operations[owner->value].kind == EvaluationKind::kAlias ||
        DischargedInitializationGuard(graph, plan, *owner)) continue;
    const auto* value = std::get_if<ValueId>(&occurrence.operand);
    const auto* source = value ? std::get_if<OpResult>(&graph.values[ResolveEvaluationValue(plan, *value).value].origin) : nullptr;
    if (source && plan.operations[source->op.value].kind == EvaluationKind::kPredicateSnapshot &&
        (!plan.result_saved || BeforeResultComposition(plan, source->op.value).kind == EvaluationKind::kPredicateSnapshot) && !first[source->op.value])
      first[source->op.value] = use;
  }
  std::vector<OpId> rejected; rejected.resize(graph.ops.size()); std::size_t count = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto placement = plan.operations[i];
    if (placement.kind == EvaluationKind::kPredicateSnapshot &&
        (!plan.result_saved || BeforeResultComposition(plan, i).kind == EvaluationKind::kPredicateSnapshot) &&
        (first[i] != placement.consumer || (!intervals.empty() && intervals[i].restore)))
      rejected[count++] = OpId{static_cast<std::uint32_t>(i)};
  }
  rejected.resize(count);
  if (source_reads && count) *source_reads = std::move(first);
  return rejected;
}

bool CanProjectSnapshot(const ValueProgram& graph, const EvaluationPlan& plan, OpId source, UseId input) {
  if (input.value >= graph.uses.size()) return false;
  const auto& use = graph.uses[input.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  const auto& operation = graph.ops[source.value];
  if (!owner || (use.role != OperandRole::kBase && use.role != OperandRole::kKey) ||
      use.life != ValueLife::kLive || !operation.result ||
      plan.flow != EvaluationFlow::kNormal || plan.logical_values.empty() ||
      ResolveEvaluationOperand(plan, use.operand) != ValueOperand{*operation.result}) return false;
  // An embedded assignment evaluates its target before the RHS that used to
  // own the save. An independent statement retains the original save site.
  const auto& placed = plan.operations[owner->value];
  if (placed.kind != EvaluationKind::kInline || !placed.consumer ||
      AssignmentProducer(plan, *placed.consumer) != *owner) return false;
  const auto& consumer = graph.ops[owner->value];
  const auto shape = DescribeEvaluation(consumer.operation);
  return shape && shape->inputs == InputEvaluation::kEager &&
      shape->CanEmbedOperandEvaluation(use.role) && !shape->NeedsSnapshot(plan, *owner, use.role) &&
      !PredicateSnapshot(graph, consumer, use.operand);
}
}  // namespace

void RestoreSnapshotEvaluations(const analysis::ValueProgram& graph, EvaluationPlan& plan,
    std::span<const analysis::OpId> rejected, const ClassKeyOperands* class_keys) {
  using namespace analysis;
  // Restoring a definition can execute its inputs earlier. Retain every
  // affected assignment dependency at its original point as well, using one
  // bounded reverse ownership walk rather than repeated whole-forest retries.
  enum class RestoreVisit : std::uint8_t { kNone, kAffectedBlock, kQueued };
  std::vector<OpId> queue;
  std::vector<RestoreVisit> visits;
  queue.resize(graph.ops.size()); visits.resize(graph.ops.size()); std::size_t size = 0;
  const auto enqueue = [&](OpId id) {
    if (visits[id.value] == RestoreVisit::kQueued) return;
    Require(size < queue.size()); visits[id.value] = RestoreVisit::kQueued; queue[size++] = id;
  };
  // A snapshot can free an earlier operand at any enclosing expression.
  // Visit each affected owner at most once, before changing its placement.
  std::vector<std::uint8_t> lost;
  if (!plan.snapshot_operands.empty()) lost.resize(graph.ops.size());
  const auto eager_owner = [&](OpId child) -> std::optional<OpId> {
    const auto placement = plan.operations[child.value];
    const auto use = placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kPredicateSnapshot
        ? placement.consumer : LocalArgumentOwner(plan, child);
    if (!use) return {};
    const auto* owner = std::get_if<OpId>(&graph.uses[use->value].owner);
    if (!owner || graph.ops[owner->value].block != graph.ops[child.value].block) return {};
    return *owner;
  };
  const auto mark_lost = [&](OpId child) {
    if (lost.empty()) return;
    for (;;) {
      const auto owner = eager_owner(child);
      if (!owner || lost[owner->value]) return;
      lost[owner->value] = 1;
      child = *owner;
    }
  };
  const auto restore = [&](OpId id) {
    mark_lost(id);
    plan.operations[id.value] = {EvaluationKind::kRoot, {}, TemporaryReason::kMultipleUses};
    enqueue(id);
  };
  // Restoring a later operand creates a standalone root at its original
  // position. An earlier snapshot under the same eager expression must run
  // before that root. Raise the last restored position to each original
  // owner, then apply that cutoff down its exact input ownership edges. The
  // block's definition order is already topological for these local edges.
  // Later siblings whose original definition follows the cutoff can stay.
  {
    std::vector<std::optional<OpId>> prefixes;
    for (const auto id : rejected) {
      if (!eager_owner(id)) continue;
      if (prefixes.empty()) prefixes.resize(graph.ops.size());
      prefixes[id.value] = id;
      const auto first = graph.blocks[graph.ops[id.value].block.value].first_op;
      visits[first.value] = RestoreVisit::kAffectedBlock;
    }
    const auto extend = [](std::optional<OpId>& to, OpId cutoff) {
      if (!to || *to < cutoff) to = cutoff;
    };
    if (!prefixes.empty()) for (const auto& block : graph.blocks) {
      if (!block.op_count || visits[block.first_op.value] != RestoreVisit::kAffectedBlock) continue;
      visits[block.first_op.value] = RestoreVisit::kNone;
      const auto end = block.first_op.value + block.op_count;
      for (auto i = block.first_op.value; i < end; ++i) {
        if (!prefixes[i]) continue;
        if (const auto owner = eager_owner({i})) extend(prefixes[owner->value], *prefixes[i]);
      }
      for (auto i = end; i-- > block.first_op.value;) {
        const OpId id{i};
        if (const auto owner = eager_owner(id); owner && prefixes[owner->value])
          extend(prefixes[i], *prefixes[owner->value]);
        if (prefixes[i] && id <= *prefixes[i] && plan.operations[i].kind == EvaluationKind::kPredicateSnapshot)
          restore(id);
      }
    }
  }
  for (const auto id : rejected) {
    if (visits[id.value] != RestoreVisit::kQueued) restore(id);
  }

  for (std::size_t head = 0; head < size; ++head) {
    const auto& op = graph.ops[queue[head].value];
    if (class_keys) for (const auto& key : class_keys->ForClass(queue[head])) {
      enqueue(key.conversion);
    }
    for (std::uint32_t i = 0; i < op.use_count; ++i) {
      const UseId use{op.first_use.value + i};
      for (const auto prefix : LocalArgumentPrefixes(plan, use)) {
        enqueue(prefix);
      }
      const auto source = EvaluationProducer(graph, plan, use);
      if (!source) continue;
      auto& placement = plan.operations[source->value];
      if (placement.kind == EvaluationKind::kPredicateSnapshot) {
        mark_lost(*source);
        placement = {EvaluationKind::kRoot, {}, TemporaryReason::kMultipleUses}; enqueue(*source);
      } else if (placement.kind == EvaluationKind::kInline && placement.consumer == use) enqueue(*source);
    }
  }
  for (std::size_t i = 0; i < plan.snapshot_operands.size(); ++i) {
    if (!plan.snapshot_operands[i]) continue;
    const auto consumer = plan.operations[i].consumer;
    if (!consumer || !lost[std::get<OpId>(graph.uses[consumer->value].owner).value]) continue;
    plan.operations[i] = {EvaluationKind::kRoot, {}, TemporaryReason::kEffectSnapshot};
    plan.snapshot_operands[i] = 0;
  }
}
namespace {
std::size_t Events(const ValueOp& op, OpEvaluation placement) {
  // Domain proofs discharge guards and fold literal/class operations before
  // forest planning. Count the same projected events as the main planner;
  // independently verified native definitions are not standalone writes here.
  if (placement.kind == EvaluationKind::kModuleGuard || placement.kind == EvaluationKind::kInitializer ||
      placement.kind == EvaluationKind::kNestedLiteral || placement.kind == EvaluationKind::kMemberProjection ||
      // ArrayInitialization independently proves private length/cursor bookkeeping.
      // It is not an additional observable event between the array and its call.
      placement.kind == EvaluationKind::kArrayCursor ||
      // A postfix update (or a captured binding's absorbed load/update/store)
      // happens inside its conversion's own expression, counted there.
      PostfixConstituent(placement.kind) || !PhaseCorridors::Event(op, placement)) return 0;
  return analysis::IsValueOperation<ValueModuleRead>(op.operation) ? 2 : 1;
}
}  // namespace
bool PhasedGuardedCallee(const ValueProgram& graph, const EvaluationPlan& plan, OpId property, OpId call) {
  if (plan.flow != EvaluationFlow::kPhased || plan.operations[property.value].kind != EvaluationKind::kPredicateSnapshot ||
      !GuardedCallee(graph, plan, property)) return false;
  const auto callee = ResolveEvaluationOperand(plan, graph.uses[graph.ops[call.value].first_use.value].operand);
  const auto* value = std::get_if<ValueId>(&callee);
  return value && *value == ResolveEvaluationValue(plan, *graph.ops[property.value].result);
}
void BuildPredicateSnapshots(const ValueProgram& graph, EvaluationPlan& plan, std::span<const EvaluationUses> visible, const ClassKeyOperands* class_keys) {
  if (plan.flow == EvaluationFlow::kPhased) {
    // Allocation-free scan: only a guarded member call needs the pass.
    bool guarded = false;
    for (std::size_t i = 0; i < graph.ops.size() && !guarded; ++i) {
      guarded = GuardedCallee(graph, plan, OpId{static_cast<std::uint32_t>(i)});
    }
    if (!guarded) return;
  }
  EvaluationEvidence witness;
  const auto Require = [&](bool ok) { if (!ok) throw EvaluationFailure{EvaluationError::kOwnership, witness}; };
  // Candidate discovery and read indexing observe the same placements.
  // Transfer the order to the index constructor so it expires before edits.
  auto ordered = OrderedUses(graph, plan, class_keys);
  const auto candidates = Candidates(graph, plan, ordered);
  bool any = false; for (const auto& candidate : candidates) { any |= candidate.consumer.has_value(); }
  if (!any) return;
  std::vector<std::uint8_t> retained;
  if (plan.object_rest) { retained.resize(graph.ops.size()); PinObjectRests(plan, retained); }
  SnapshotReads reads(graph, plan, class_keys, std::move(ordered));
  std::vector<Interval> intervals; intervals.resize(graph.ops.size());
  bool blocked_snapshot = false;
  for (const auto& block : graph.blocks) {
    // Existing local snapshots already serve completed expressions. Expand
    // their intervals only where a retained Reference needs recovery.
    bool recover_reference = false;
    for (std::uint32_t j = 0; j < block.op_count && !recover_reference; ++j) {
      const OpId call{block.first_op.value + j};
      if (!NeedsMemberReference(graph, plan, call)) continue;
      const auto property = MemberProperty(graph, plan, call);
      recover_reference = property &&
          plan.operations[property->value].temporary == TemporaryReason::kEffectSnapshot;
    }
    std::size_t serial = 0;
    for (std::uint32_t j = 0; j < block.op_count; ++j) {
      const OpId id{block.first_op.value + j}; const auto& op = graph.ops[id.value];
      witness = EvaluationAt(graph, plan, id, EvaluationObligation::kOperandOwnership);
      if (op.life != ValueLife::kLive) continue;
      const auto count = Events(op, plan.operations[id.value]); intervals[id.value] = {count, serial + count};
      auto expected = serial;
      auto& group = intervals[id.value];
      ReverseLocalOperands(graph, plan, op, [&](UseId use, OpId source, bool prefix) {
        const auto placement = plan.operations[source.value];
        const bool owned = prefix || (placement.kind == EvaluationKind::kInline && placement.consumer == use);
        const bool candidate = !prefix && candidates[source.value].consumer == use && reads.Available(source, use);
        // An earlier operand left as an effect snapshot only because a later
        // operand's event intervened. When the later operand owns that
        // snapshot anywhere in its interval, the earlier operand can rejoin
        // the same expression if their event intervals meet.
        const bool operand = group.has_snapshot && !candidate && !owned &&
            Reownable(graph, plan, source, use, retained, visible);
        if (!owned && !candidate && !operand) return true;
        auto& interval = intervals[source.value];
        if (interval.count && interval.end != expected) {
          if (owned) {
            // A new assignment snapshot can extend a previously inline
            // expression across a separate original effect. Keep the saved
            // value at its definition when that full interval no longer fits.
            if (plan.flow == EvaluationFlow::kNormal && interval.expands_snapshot) {
              interval.restore = true;
              blocked_snapshot = true;
            }
            return false;
          }
          return true;
        }
        Require(interval.count <= expected); expected -= interval.count; group.count += interval.count;
        group.has_snapshot |= candidate || (recover_reference && interval.has_snapshot);
        interval.expands_snapshot |= candidate;
        interval.included = true;
        group.expands_snapshot |= interval.expands_snapshot;
        if (candidate) {
          reads.Save(source, use);
          plan.operations[source.value] = {EvaluationKind::kPredicateSnapshot, use, TemporaryReason::kMultipleUses};
        }
        if (operand) {
          reads.Own(source, use);
          if (plan.snapshot_operands.empty()) plan.snapshot_operands.resize(graph.ops.size());
          plan.operations[source.value] = {EvaluationKind::kInline, use, {}};
          plan.snapshot_operands[source.value] = 1;
        }
        return true;
      });
      serial += count;
    }
  }
  // A corridor holds no event between the read and its first test.
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (candidates[i].corridor && candidates[i].consumer)
      plan.operations[i] = {EvaluationKind::kPredicateSnapshot, candidates[i].consumer, TemporaryReason::kMultipleUses};
  }
  if (blocked_snapshot) {
    // A control test can later move into a selected argument. Its original
    // inline forest must still be ordered after introducing assignment
    // snapshots. Other expression owners keep their established scheduling.
    // Resolve the forest's semantic owner once, including previously checked
    // inline edges that cross a normal corridor. No new CFG queries are needed.
    const auto inline_use = [&](OpId id) {
      const auto& placement = plan.operations[id.value];
      return placement.kind == EvaluationKind::kInline ? placement.consumer : LocalArgumentOwner(plan, id);
    };
    const auto feeds_test = [&](OpId first) {
      bool condition = false;
      auto cursor = first;
      for (;;) {
        auto& state = intervals[cursor.value].test;
        if (state != TestOwner::kUnseen) {
          condition = state == TestOwner::kCondition;
          break;
        }
        const auto consumer = inline_use(cursor);
        if (!consumer) {
          state = TestOwner::kOther;
          break;
        }
        const auto& use = graph.uses[consumer->value];
        const auto* owner = std::get_if<OpId>(&use.owner);
        if (!owner) { state = TestOwner::kOther; break; }
        if (use.role == OperandRole::kCondition &&
            analysis::IsValueOperation<ValueBranch>(graph.ops[owner->value].operation)) {
          state = TestOwner::kCondition;
          condition = true;
          break;
        }
        state = TestOwner::kPending;
        cursor = *owner;
      }
      for (cursor = first; intervals[cursor.value].test == TestOwner::kPending;) {
        intervals[cursor.value].test = condition ? TestOwner::kCondition : TestOwner::kOther;
        cursor = std::get<OpId>(graph.uses[inline_use(cursor)->value].owner);
      }
      return condition;
    };
    // Only successful local inclusions add a snapshot to a blocked interval.
    // In each block the local scheduler has processed the earlier definition
    // before the owner, so reverse operation order restores all its sources.
    for (std::size_t i = intervals.size(); i-- > 0;) {
      auto& interval = intervals[i];
      if (interval.restore) interval.restore = feeds_test({static_cast<std::uint32_t>(i)});
      if (interval.restore || !interval.included || !interval.expands_snapshot) continue;
      const auto& placement = plan.operations[i];
      const auto consumer = placement.consumer ? placement.consumer : LocalArgumentOwner(plan, {static_cast<std::uint32_t>(i)});
      if (!consumer) continue;
      const auto& use = graph.uses[consumer->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      interval.restore = owner && owner->value > i &&
          graph.ops[owner->value].block == graph.ops[i].block && intervals[owner->value].restore;
    }
  }
  const auto rejected = UninitializedSnapshots(graph, plan, class_keys, {}, {},
      blocked_snapshot ? std::span<const Interval>(intervals) : std::span<const Interval>{});
  if (!rejected.empty()) RestoreSnapshotEvaluations(graph, plan, rejected, class_keys);
}
void CommitPredicateSnapshots(const ValueProgram& graph, EvaluationPlan& plan, const ClassKeyOperands* class_keys) {
  // Logical-left discovery changes consumer ownership after tentative snapshot
  // selection. Commit against that settled view, before logical routes consume
  // the forest. Ineligible assignments retain their original definitions; this
  // is a construction decision, never a retry after verification failure.
  bool any = false;
  for (const auto& placement : plan.operations) { any |= placement.kind == EvaluationKind::kPredicateSnapshot; }
  if (!any) return;
  const auto candidates = Candidates(graph, plan, OrderedUses(graph, plan, class_keys));
  std::vector<OpId> rejected; rejected.resize(graph.ops.size()); std::size_t count = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& actual = plan.operations[i];
    if (actual.kind == EvaluationKind::kPredicateSnapshot && candidates[i].consumer != actual.consumer)
      rejected[count++] = OpId{static_cast<std::uint32_t>(i)};
  }
  rejected.resize(count);
  if (!rejected.empty()) RestoreSnapshotEvaluations(graph, plan, rejected, class_keys);
}
void RetainProjectedSnapshotInputs(const ValueProgram& graph, EvaluationPlan& plan, const ClassKeyOperands& class_keys, std::span<const SelectionRegion> regions,
    std::span<const SelectionRegion> completed) {
  if (plan.logical_values.empty()) return;
  for (const auto& placement : plan.operations) {
    if (placement.kind != EvaluationKind::kPredicateSnapshot) continue;
    // Source operand order may put another read before an existing save.
    // Keep the save in the expression only if its exact new occurrence can
    // be checked by the same original-event interval as the selection.
    std::vector<std::optional<UseId>> first;
    auto rejected = UninitializedSnapshots(graph, plan, &class_keys, regions, completed, {}, &first);
    std::size_t restore = 0;
    for (const auto id : rejected) {
      const auto use = first[id.value];
      if (!use || !CanProjectSnapshot(graph, plan, id, *use)) {
        rejected[restore++] = id;
        continue;
      }
      auto& snapshot = plan.operations[id.value];
      snapshot.consumer = use;
      snapshot.projected_snapshot = true;
    }
    rejected.resize(restore);
    if (!rejected.empty()) RestoreSnapshotEvaluations(graph, plan, rejected, &class_keys);
    return;
  }
}
void VerifyPredicateSnapshots(const ValueProgram& graph, const EvaluationPlan& plan, std::span<const EvaluationUses> visible, const ClassKeyOperands* class_keys,
    std::span<const SelectionRegion> regions) {
  EvaluationEvidence witness; witness.obligation = EvaluationObligation::kProjection;
  const auto Require = [&](bool ok) { if (!ok) throw EvaluationFailure{EvaluationError::kOwnership, witness}; };
  const auto original_snapshot = [&](std::size_t i) {
    return plan.operations[i].kind == EvaluationKind::kPredicateSnapshot &&
        (!plan.result_saved || BeforeResultComposition(plan, i).kind == EvaluationKind::kPredicateSnapshot);
  };
  bool any = false;
  for (std::size_t i = 0; i < plan.operations.size(); ++i) { any |= original_snapshot(i); }
  if (!any) {
    for (const auto flag : plan.snapshot_operands) { Require(!flag); }
    return;
  }
  std::vector<std::uint8_t> retained;
  if (plan.object_rest) { retained.resize(graph.ops.size()); PinObjectRests(plan, retained); }
  const auto uninitialized = UninitializedSnapshots(graph, plan, class_keys, regions);
  if (!uninitialized.empty()) witness = EvaluationAt(graph, plan, uninitialized.front(), EvaluationObligation::kRootTemporary);
  Require(uninitialized.empty());
  std::vector<std::uint8_t> blocks; blocks.resize(graph.blocks.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (original_snapshot(i)) blocks[graph.ops[i].block.value] = 1;
  }
  const auto candidates = Candidates(graph, plan, OrderedUses(graph, plan, class_keys));
  std::vector<Interval> intervals; std::vector<std::uint8_t> consumed, needed;
  intervals.resize(graph.ops.size()); consumed.resize(graph.ops.size());
  needed.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto actual = plan.operations[i];
    if (Reowned(plan, {static_cast<std::uint32_t>(i)})) {
      Require(actual.kind == EvaluationKind::kInline && actual.consumer &&
          actual.consumer->value < graph.uses.size());
      const auto* owner = std::get_if<OpId>(&graph.uses[actual.consumer->value].owner);
      Require(owner && owner->value < graph.ops.size());
      needed[owner->value] = 1;
    }
    if (!original_snapshot(i)) continue;
    witness = EvaluationAt(graph, plan, {static_cast<std::uint32_t>(i)}, EvaluationObligation::kSnapshotCandidate);
    witness.expected_consumer = candidates[i].consumer;
    witness.snapshot_candidate = candidates[i].evidence;
    if (actual.projected_snapshot) {
      // The first-read check above and the logical interval replay check
      // the new use. The unprojected eager forest still needs a valid save.
      Require(!regions.empty() && actual.consumer && candidates[i].consumer &&
          actual.consumer != candidates[i].consumer && actual.temporary == TemporaryReason::kMultipleUses &&
          CanProjectSnapshot(graph, plan, {static_cast<std::uint32_t>(i)}, *actual.consumer));
      consumed[i] = 1;
      continue;
    }
    Require(actual.consumer && candidates[i].consumer == actual.consumer && actual.temporary == TemporaryReason::kMultipleUses);
    Require(plan.flow == EvaluationFlow::kNormal || candidates[i].corridor);
    if (candidates[i].corridor) { consumed[i] = 1; continue; }
    needed[std::get<OpId>(graph.uses[actual.consumer->value].owner).value] = 1;
  }
  // This proof owns the selected consumers and their original inline operand
  // trees. Other expressions (e.g. a prior folded literal call) retain their
  // separate local proof. Still count every event in the block, so an unrelated
  // intervening effect cannot disappear from a selected snapshot's interval.
  for (const auto& block : graph.blocks) {
    if (!blocks[&block - graph.blocks.data()]) continue;
    for (auto j = block.op_count; j != 0; --j) {
      const auto id = block.first_op.value + j - 1;
      if (!needed[id]) continue;
      const auto& op = graph.ops[id];
      ReverseLocalOperands(graph, plan, op, [&](UseId use, OpId source, bool prefix) {
        const auto before = BeforeLogicalFusion(graph, plan, source.value);
        const auto actual = plan.operations[source.value];
        if (prefix || (before.kind == EvaluationKind::kInline && before.consumer == use) ||
            (actual.kind == EvaluationKind::kPredicateSnapshot && actual.consumer == use) ||
            (Reowned(plan, source) && actual.consumer == use)) {
          Require(graph.ops[source.value].order < op.order);
          needed[source.value] = 1;
        }
        return true;
      });
    }
  }
  for (const auto& block : graph.blocks) {
    if (!blocks[&block - graph.blocks.data()]) continue;
    std::size_t serial = 0;
    for (std::uint32_t j = 0; j < block.op_count; ++j) {
      const OpId id{block.first_op.value + j}; const auto& op = graph.ops[id.value];
      witness = EvaluationAt(graph, plan, id, EvaluationObligation::kOperandOwnership);
      if (op.life != ValueLife::kLive) continue;
      const auto count = Events(op, BeforeLogicalFusion(graph, plan, id.value));
      intervals[id.value] = {count, serial + count};
      if (!needed[id.value]) { serial += count; continue; }
      std::optional<Interval> children;
      auto& group = intervals[id.value];
      ReverseLocalOperands(graph, plan, op, [&](UseId use, OpId source, bool prefix) {
        const auto placement = BeforeLogicalFusion(graph, plan, source.value);
        const auto actual = plan.operations[source.value];
        const bool selected = actual.kind == EvaluationKind::kPredicateSnapshot && actual.consumer == use;
        const bool operand = Reowned(plan, source) && actual.kind == EvaluationKind::kInline && actual.consumer == use;
        if (!prefix && !(placement.kind == EvaluationKind::kInline && placement.consumer == use) && !selected && !operand) return true;
        if (selected) {
          Require(candidates[source.value].consumer == use && actual.temporary == TemporaryReason::kMultipleUses && !consumed[source.value]);
          consumed[source.value] = 1;
        }
        if (operand) {
          // Re-derived independently: an effect-snapshot root with this sole
          // live use, before a verified operand that owns a snapshot.
          Require(group.has_snapshot && Reownable(graph, plan, source, use, retained, visible) && !consumed[source.value]);
          consumed[source.value] = 1;
        }
        const auto interval = intervals[source.value]; Require(interval.count <= interval.end);
        group.has_snapshot |= selected || interval.has_snapshot;
        if (!interval.count) return true;
        // Reverse operand order: each child's interval ends where the
        // previously visited (later) one begins.
        if (children) { Require(interval.end == children->end - children->count); children->count += interval.count; }
        else { Require(interval.end == serial); children = interval; }
        return true;
      });
      if (children) group.count += children->count;
      serial += count;
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    witness = EvaluationAt(graph, plan, {static_cast<std::uint32_t>(i)}, EvaluationObligation::kLiveCoverage);
    Require((original_snapshot(i) || Reowned(plan, {static_cast<std::uint32_t>(i)})) == (consumed[i] != 0));
  }
}
}  // namespace abcd::source
