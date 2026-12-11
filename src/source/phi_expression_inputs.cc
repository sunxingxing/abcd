// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_plan.h"
#include "abcd/analysis/exception_regions.h"
#include "assignment_values.h"
#include "evaluation_liveness.h"
#include "logical_evaluation.h"
#include "phi_copies.h"
#include "tree_checks.h"
#include "../analysis/value_edits.h"

#include <algorithm>

namespace abcd::source {
namespace {
using namespace analysis;
struct PhiObservation {
  std::optional<UseId> first;
  bool multiple = false;
};
bool Inert(const ValueOp& op) {
  if (op.life != ValueLife::kLive) return true;
  if (op.normal != LanguageEffect::kNone ||
      op.before_throw != LanguageEffect::kNone ||
      op.exceptional != ExceptionalCompletion::kImpossible ||
      IsEnvironmentState(op.operation))
    return false;
  const auto shape = DescribeEvaluation(op.operation);
  return !OrderedEvaluation(op) ||
         (shape && shape->control == ControlEvaluation::kNormal);
}
class PhiTails {
 public:
  PhiTails(const ValueProgram& graph, const PhiCopies& copies,
           TreeCheckBudget& budget, std::span<const std::uint8_t> guards,
           const ExceptionRegions* exception_regions)
      : graph_(graph), budget_(budget), exception_regions_(exception_regions) {
    budget.Array(copied_, graph.edges.size());
    budget.Array(last_, graph.blocks.size());
    budget.Array(endpoints_, graph.blocks.size());
    std::vector<std::uint8_t> inert, failed, queued;
    std::vector<std::uint32_t> pending;
    std::vector<std::optional<EdgeId>> heads, next;
    std::vector<WorkBlockId> queue;
    budget.Array(inert, graph.blocks.size());
    budget.Array(failed, graph.blocks.size());
    budget.Array(queued, graph.blocks.size());
    budget.Array(pending, graph.blocks.size());
    budget.Array(heads, graph.blocks.size());
    budget.Array(next, graph.edges.size());
    budget.Array(queue, graph.blocks.size());
    for (const auto& bundle : copies.bundles) {
      budget.Step();
      if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming))
        copied_[edge->value] = !bundle.schedule.steps.empty();
    }
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      budget.Step();
      const auto& block = graph.blocks[b];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        budget.Step();
        const OpId id{block.first_op.value + i};
        if ((guards.empty() || !guards[id.value]) &&
            !Inert(graph.ops[id.value])) last_[b] = id;
      }
      inert[b] = !last_[b] && (graph.phases.empty() ||
                               graph.phases[b].phase != ExceptionPhase::kCatch);
    }
    std::size_t size = 0;
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      budget.Step();
      if (!inert[b]) continue;
      const auto& block = graph.blocks[b];
      bool normal = false;
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        budget.Step();
        const EdgeId edge{block.first_edge.value + i};
        const auto& flow = graph.edges[edge.value];
        if (flow.kind == FlowEdgeKind::kException) continue;
        normal = true;
        if (copied_[edge.value]) {
          if (endpoints_[b] && endpoints_[b] != edge) failed[b] = 1;
          endpoints_[b] = edge;
        } else if (!inert[flow.target.value])
          failed[b] = 1;
        else {
          ++pending[b];
          next[edge.value] = heads[flow.target.value];
          heads[flow.target.value] = edge;
        }
      }
      failed[b] |= !normal;
      if (!pending[b] || failed[b]) {
        queue[size++] = WorkBlockId{static_cast<std::uint32_t>(b)};
        queued[b] = 1;
      }
    }
    // A backwards must-reach analysis: every normal successor must end at the
    // same original copy edge. Cycles/divergence cannot move an earlier getter
    // to an edge it might never reach. No opcode tail or single-entry pattern.
    for (std::size_t first = 0; first < size; ++first) {
      budget.Step();
      const auto block = queue[first];
      if (failed[block.value]) endpoints_[block.value].reset();
      for (auto edge = heads[block.value]; edge; edge = next[edge->value]) {
        budget.Step();
        const auto parent = graph.edges[edge->value].source;
        if (queued[parent.value]) continue;
        if (!endpoints_[block.value] ||
            (endpoints_[parent.value] &&
             endpoints_[parent.value] != endpoints_[block.value]))
          failed[parent.value] = 1;
        else
          endpoints_[parent.value] = endpoints_[block.value];
        --pending[parent.value];
        if (!pending[parent.value] || failed[parent.value]) {
          queue[size++] = parent;
          queued[parent.value] = 1;
        }
      }
    }
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      budget.Step();
      if (!queued[b]) endpoints_[b].reset();
    }
  }
  bool Reaches(OpId last, EdgeId target) {
    budget_.Step();
    const auto& op = graph_.ops[last.value];
    if (!graph_.phases.empty()) {
      const auto* origin =
          op.result
              ? std::get_if<OpResult>(&graph_.values[op.result->value].origin)
              : nullptr;
      // A protocol guard may have no result; its phase still names the original
      // Commit. Source evaluation retains all original pre-throw staging.
      if (origin && origin->commit)
        return endpoints_[origin->commit->value] == target;
      const auto& block = graph_.blocks[op.block.value];
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        budget_.Step();
        const auto& edge = graph_.edges[block.first_edge.value + i];
        if (edge.kind != FlowEdgeKind::kException &&
            graph_.phases[edge.target.value].phase == ExceptionPhase::kCommit &&
            graph_.phases[edge.target.value].operation == last)
          return endpoints_[edge.target.value] == target;
      }
      return false;
    }
    // For normal blocks the producer's owned literal/guard interval may have
    // effects; everything after its end must be inert. Inter-block tails use
    // the same all-path endpoint index as the phased Commit query.
    if (last_[op.block.value] && *last_[op.block.value] > last) return false;
    const auto& block = graph_.blocks[op.block.value];
    bool found = false;
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      budget_.Step();
      const EdgeId id{block.first_edge.value + i};
      const auto& edge = graph_.edges[id.value];
      if (edge.kind == FlowEdgeKind::kException) continue;
      found = true;
      if ((copied_[id.value] ? std::optional{id}
                             : endpoints_[edge.target.value]) != target)
        return false;
    }
    return found;
  }

  bool PreservesScope(OpId first, OpId last, EdgeId target) const {
    if (!exception_regions_ || graph_.phases.empty()) return true;
    // Pure transports can complete on either side. Check the original
    // scope at both ends of an ordered producer's guard/literal interval.
    if (!OrderedEvaluation(graph_.ops[first.value]) && !OrderedEvaluation(graph_.ops[last.value])) return true;
    const auto scopes = std::span{exception_regions_->scopes};
    const auto site = [&](WorkBlockId block) { return graph_.phases[block.value].instruction.value; };
    const auto destination = site(graph_.edges[target.value].source);
    const auto begin = site(graph_.ops[first.value].block);
    const auto end = site(graph_.ops[last.value].block);
    if (begin >= scopes.size() || end >= scopes.size() || destination >= scopes.size()) return false;
    const auto& scope = scopes[destination];
    const auto same = [&](const auto& other) {
      return other.has_value() == scope.has_value() &&
          (!other || (other->region == scope->region && other->part == scope->part));
    };
    // The copy is emitted at the original incoming edge. A successful inert
    // tail can still leave a try or catch before reaching that copy. Keep the
    // producer at its original site across a dispatch boundary.
    return same(scopes[begin]) && same(scopes[end]);
  }

 private:
  const ValueProgram& graph_;
  TreeCheckBudget& budget_;
  const ExceptionRegions* exception_regions_;
  std::vector<std::uint8_t> copied_;
  std::vector<std::optional<OpId>> last_;
  std::vector<std::optional<EdgeId>> endpoints_;
};

std::vector<std::optional<analysis::UseId>> IndexPhiInputs(
    const analysis::ValueProgram& graph, const PhiCopies& copies,
    std::span<const std::optional<analysis::OpId>> module_guards,
    std::span<const std::optional<analysis::OpId>> literal_ends,
    TreeCheckBudget& budget, std::span<const analysis::ValueId> aliases,
    std::span<const std::uint8_t> guards, const EvaluationPlan* source,
    const ExceptionRegions* exception_regions) {
  using namespace analysis;
  PhiTails tails(graph, copies, budget, guards, exception_regions);
  std::vector<std::uint8_t> identity_inputs;
  budget.Array(identity_inputs,graph.uses.size());
  for (std::size_t i=0;i<copies.inputs.size();++i) {
    budget.Step(); if(copies.projection[i] != PhiCopyUse::kRetained) identity_inputs[copies.inputs[i].value] = 1;
  }
  std::vector<PhiObservation> observations;
  budget.Array(observations, graph.ops.size());
  std::vector<std::optional<UseId>> inputs;
  budget.Array(inputs, graph.ops.size());
  const auto canonical = [&](const ValueOperand& operand) -> std::optional<ValueId> {
    const auto* value = std::get_if<ValueId>(&operand);
    return value ? std::optional{aliases.empty() ? *value : aliases[value->value]} : std::nullopt;
  };
  const auto member_owners = source ? EvaluationMemberOwners(*source) :
      std::span<const std::optional<OpId>>{};
  const auto paired_guard = [&](OpId id) -> std::optional<OpId> {
    if (source && source->phase_prefix_domain == PhasePrefixDomain::kSelection && GuardedInput(*source, id))
      return GuardedPeer(*source, id);
    if (!module_guards.empty() && std::holds_alternative<ValueModuleRead>(graph.ops[id.value].operation))
      return module_guards[id.value];
    return {};
  };
  // The exact paired guards and native literal definitions belong to their
  // source expressions. Other uses are independent observations.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    budget.Step();
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || identity_inputs[i]) continue;
    if (const auto* owner = std::get_if<OpId>(&use.owner); owner) {
      if (!guards.empty() && guards[owner->value]) continue;
      // A scalar transport with no source observation must not prevent its
      // producer from owning an incoming copy. Live reads still count,
      // including shared producers and exception snapshots.
      if (source && source->operations[owner->value].kind == EvaluationKind::kElidedPure) continue;
    }
    // Checked flat SSA identities are transport, not another execution or
    // observation. Keep the original phi UseId while indexing its producer.
    if (!aliases.empty()) {
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        const auto& op = graph.ops[owner->value];
        if (std::holds_alternative<ValueCopy>(op.operation) && op.result &&
            aliases[op.result->value] != *op.result) continue;
      }
    }
    const auto value = canonical(use.operand);
    const auto* producer = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    const auto assignment = source ? AssignmentProducer(*source, UseId{static_cast<std::uint32_t>(i)}) : std::nullopt;
    if (!producer && !assignment) continue;
    const auto id = assignment.value_or(producer ? producer->op : OpId{});
    const auto guard = paired_guard(id);
    if (guard && i == graph.ops[guard->value].first_use.value)
      continue;
    const auto literal =
        literal_ends.empty() ? std::nullopt : literal_ends[id.value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (literal && owner && IsPrivateMemberReceiverUse(member_owners, *owner, id, use.role)) continue;
    const auto* arrays = source ? ArrayInitializations(*source) : nullptr;
    if (arrays && owner && arrays->owners[owner->value] == id &&
        i == graph.ops[owner->value].first_use.value &&
        (use.role == OperandRole::kBase || use.role == OperandRole::kDestination))
      continue;
    if (literal && owner && id < *owner && *owner <= *literal &&
        use.role == OperandRole::kBase &&
        i == graph.ops[owner->value].first_use.value &&
        (std::holds_alternative<ValueOwnWrite>(
             graph.ops[owner->value].operation) ||
         std::holds_alternative<ValueIndexedWrite>(
             graph.ops[owner->value].operation)))
      continue;
    auto& occurrence = observations[id.value];
    if (occurrence.first)
      occurrence.multiple = true;
    else
      occurrence.first = UseId{static_cast<std::uint32_t>(i)};
  }
  const auto index_input = [&](UseId input, EdgeId edge,
                               std::optional<WorkBlockId> parallel_join) {
    budget.Step();
    const auto value = canonical(graph.uses[input.value].operand);
    const auto* producer = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    const auto assignment = source ? AssignmentProducer(*source, input) : std::nullopt;
    if (!producer && !assignment) return;
    const auto id = assignment.value_or(producer ? producer->op : OpId{});
    const auto& op = graph.ops[id.value];
    const auto shape = DescribeEvaluation(op.operation);
    if (op.life != ValueLife::kLive || !shape || (!shape->expression && !assignment) ||
        observations[id.value].multiple ||
        observations[id.value].first != input)
      return;
    if (parallel_join) {
      // Multiple copies still share one original edge. A non-observable
      // expression can use the checked schedule's existing destination step
      // when all its reads already have storage, outside the locations that
      // this bundle can overwrite. Do not pull a deferred subtree or a
      // catch/receiver/context read into the middle of the schedule.
      if (assignment || shape->source != SourceEvaluation::kPure ||
          shape->inputs != InputEvaluation::kEager ||
          op.normal != LanguageEffect::kNone || op.before_throw != LanguageEffect::kNone ||
          op.exceptional != ExceptionalCompletion::kImpossible ||
          paired_guard(id) ||
          (!literal_ends.empty() && literal_ends[id.value])) return;
      for (std::uint32_t i = 0; i < op.use_count; ++i) {
        budget.Step();
        const UseId read_id{op.first_use.value + i};
        const auto& read = graph.uses[read_id.value];
        const auto operand = ResolveEvaluationOperand(*source, read.operand);
        const auto* value = std::get_if<ValueId>(&operand);
        if (!value) continue;
        const auto& origin = graph.values[value->value].origin;
        const auto* phi = std::get_if<PhiDefinition>(&origin);
        if (!HasRetainedEvaluationValue(graph, *source, *value)) return;
        if (!phi) continue;
        if (phi->block == *parallel_join) return;
        const auto branch = source->logical_values.empty() ? std::nullopt : source->logical_values[value->value];
        // A saved selection has storage after its exact saving occurrence.
        // The selection replay proves that this edge read follows the save.
        // Its assignment itself cannot run inside a parallel schedule.
        if (branch && (branch->value >= source->operations.size() ||
            !SavedSelection(*source, *value) || source->operations[branch->value].consumer == read_id)) return;
      }
    }
    auto last = paired_guard(id).value_or(id);
    if (!literal_ends.empty() && literal_ends[id.value])
      last = *literal_ends[id.value];
    if (tails.PreservesScope(id, last, edge) && tails.Reaches(last, edge)) {
      inputs[id.value] = input;
      return;
    }
    if (!source || source->phase_prefix_domain != PhasePrefixDomain::kSelection ||
        graph.phases.empty() || graph.edges[edge.value].kind == FlowEdgeKind::kException ||
        assignment || last != id || !std::holds_alternative<ValueCopy>(op.operation) ||
        !CanErasePureOp(op) || op.use_count != 1) return;
    const auto& read = graph.uses[op.first_use.value];
    if (read.life != ValueLife::kLive || read.role != OperandRole::kInput || read.purpose != ReadPurpose::kOperand)
      return;
    const auto copied = ResolveEvaluationOperand(*source, read.operand);
    const auto* value_id = std::get_if<ValueId>(&copied);
    if (!value_id) return;
    const auto& definition = graph.values[value_id->value];
    const auto* phi = std::get_if<PhiDefinition>(&definition.origin);
    if (!phi || !definition.domain.IsLanguage() ||
        definition.domain.Join(graph.values[value->value].domain) != graph.values[value->value].domain ||
        phi->block == graph.edges[edge.value].target) return;
    // A pure snapshot has no observable action on a bypass path. Its
    // original SSA definition dominates this sole incoming use, and the
    // input phi dominates that definition, so a new activation cannot
    // reach the edge without passing both again.
    inputs[id.value] = input;
  };
  for (const auto& bundle : copies.bundles) {
    budget.Step();
    const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!edge) continue;
    if (bundle.expression_input && bundle.schedule.steps.size() == 1 &&
        !bundle.schedule.temporaries) {
      index_input(*bundle.expression_input, *edge, {});
      continue;
    }
    if (!source || graph.phases.empty() ||
        source->phase_prefix_domain != PhasePrefixDomain::kSelection ||
        graph.edges[edge->value].kind == FlowEdgeKind::kException ||
        bundle.schedule.steps.size() < 2) continue;
    const auto join = graph.edges[edge->value].target;
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      budget.Step();
      if (copies.projection[i] == PhiCopyUse::kRetained)
        index_input(copies.inputs[i], *edge, join);
    }
  }
  return inputs;
}
}  // namespace

std::vector<std::optional<analysis::UseId>> IndexPhiExpressionInputs(
    const analysis::ValueProgram& graph, const PhiCopies& copies,
    std::span<const std::optional<analysis::OpId>> module_guards,
    std::span<const std::optional<analysis::OpId>> literal_ends,
    TreeCheckBudget& budget, std::span<const analysis::ValueId> aliases,
    const EvaluationPlan* source, const analysis::ExceptionRegions* exception_regions) {
  std::vector<std::uint8_t> guards;
  if (source && source->cells) {
    // The initialization proof discharges the guard, never the lexical read.
    // Incoming witnesses still require their enclosing activation proof.
    // Both routes check observation identity and the original all-path tail
    // with the same census. A lexical read, callback or environment change
    // still prevents moving an expression past its original effect.
    const auto anchor = [&](analysis::OpId id) {
      budget.Step();
      if (BeforeLogicalFusion(graph, *source, id.value).kind != EvaluationKind::kCellGuard ||
          !IsInitializedCellGuard(graph, *source->cells, id)) return;
      if (guards.empty()) budget.Array(guards, graph.ops.size());
      guards[id.value] = 1;
    };
    if (graph.phases.empty()) {
      // The normal representation has one caller exit per throwing
      // operation. The phased one checks dispatch in PreservesScope.
      for (const auto& exit : graph.exceptional_exits) {
        budget.Step();
        if (exit.op.value >= graph.ops.size()) throw EvaluationError::kInvalidGraph;
        const auto& op = graph.ops[exit.op.value];
        if (exit.handler || exit.origin != op.origin || exit.before_throw != op.before_throw ||
            op.exceptional != analysis::ExceptionalCompletion::kMayThrow ||
            op.normal != analysis::LanguageEffect::kGuard ||
            op.before_throw != analysis::LanguageEffect::kGuard) continue;
        anchor(exit.op);
      }
    } else {
      for (std::uint32_t i = 0; i < graph.ops.size(); ++i) anchor({i});
    }
  }
  return IndexPhiInputs(graph, copies, module_guards, literal_ends,
                        budget, aliases, guards, source, exception_regions);
}

}  // namespace abcd::source
