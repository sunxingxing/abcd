// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DERIVED_RESULT_DOMAINS_H_
#define ABCD_SOURCE_DERIVED_RESULT_DOMAINS_H_

#include "../analysis/defined_return.h"
#include "../analysis/phased_availability_scope.h"
#include "../analysis/phased_value_import.h"
#include "derived_value_states.h"
#include "tree_checks.h"

#include <algorithm>
#include <bit>

namespace abcd::source {
// A derived JS constructor handles a non-undefined explicit result at its
// native construction boundary. Ark's slow entry can return raw undefined,
// so the other arm must still return the original initialized receiver.
class DerivedResultDomains {
 public:
  template <class Root>
  DerivedResultDomains(const analysis::ValueProgram& graph,
      const analysis::PhasedValueInput& input, std::span<const analysis::ValueId> canonical,
      std::span<const std::optional<analysis::ExceptionNodeId>> before,
      std::span<const std::optional<analysis::ExceptionNodeId>> commits,
      std::span<const DerivedValueState> states, Root root, TreeCheckBudget& budget)
      : budget_(budget), dom_(analysis::PhasedAvailabilityScope::Dominators(graph)) {
    using namespace analysis;
    if (!dom_) return;
    const auto left = budget.Remaining();
    auto indexed = BuildValueEdgeDominance(graph, *dom_, {}, {left.bytes, left.work});
    if (const auto* error = std::get_if<DominatorError>(&indexed)) {
      if (*error == DominatorError::kWorkLimit) throw DerivedProjectionError::kWorkLimit;
      if (*error == DominatorError::kResourceLimit) throw DerivedProjectionError::kResourceLimit;
      throw DerivedProjectionError::kOrigin;
    }
    const auto& ingress = std::get<EdgeDominance>(indexed);
    budget.Admit(ingress.allocated_bytes, 1);
    budget.Step(ingress.work);
    const auto reads = [&](std::size_t site) {
      budget.Step(1 + std::bit_width(input.ssa.AllReads().size()));
      return input.ssa.Reads(*before[site]);
    };
    std::size_t branches = 0;
    for (const auto& ins : input.flow.instructions) {
      budget.Step();
      branches += std::holds_alternative<BranchOperation>(ins.operation);
    }
    budget.Admit(branches, sizeof(DefinedReturnRange));
    guards_.reserve(branches);
    budget.Admit(guards_.capacity() - branches, sizeof(DefinedReturnRange));
    budget.Admit(branches, sizeof(Arm));
    arms_.reserve(branches);
    budget.Admit(arms_.capacity() - branches, sizeof(Arm));
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
      budget.Step();
      const auto* branch = std::get_if<BranchOperation>(&input.flow.instructions[i].operation);
      if (!branch || !before[i] || !commits[i]) continue;
      const auto source = commits[i]->value;
      if (!dom_->nodes[source].begin) continue;
      const auto test = reads(i);
      if (test.size() != 1) continue;
      const auto test_root = root(test.front().value);
      const auto* original = std::get_if<InstructionValue>(&input.ssa.Values()[test_root.value].origin);
      if (!original) continue;
      const auto boolean = canonical[graph.input.values[test_root.value].value];
      const auto* produced = std::get_if<OpResult>(&graph.values[boolean.value].origin);
      if (!produced) continue;
      const auto& compare = graph.ops[produced->op.value];
      const auto* binary = std::get_if<ValueBinary>(&compare.operation);
      if (!binary || (binary->op != BinaryOperator::kStrictEqual && binary->op != BinaryOperator::kStrictNotEqual))
        continue;
      const auto site = graph.origins[compare.origin.value].site.value;
      if (!before[site] || !commits[site] || commits[site]->value != original->instruction.value ||
          graph.input.sites[site] != produced->op) continue;
      const auto operands = reads(site);
      if (operands.size() != 2) continue;
      const auto undef = [&](const SsaRead& read) {
        return states[read.value.value] == DerivedValueState::kUndefined;
      };
      if (undef(operands[0]) == undef(operands[1])) continue;
      // Both original reads must lead through pure register copies to the
      // SAME definition; a Phi stops the walk. If that definition executes
      // again, reaching a point dominated by this arm requires passing the
      // comparison again. A prior iteration's Phi has its own identity.
      const auto tested = root(operands[undef(operands[0]) ? 1 : 0].value);
      if (!ValueAvailableAt(graph, *dom_, graph.input.values[tested.value], compare.block, compare.order) ||
          !ValueAvailableAt(graph, *dom_, boolean, {before[i]->value}, 0)) continue;
      const auto defined_taken = DefinedBranchTaken(binary->op, branch->predicate.op);
      if (!defined_taken) continue;
      const auto& node = input.flow.nodes[source];
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        budget.Step();
        const auto& edge = node.successors[e];
        if (edge.kind != (*defined_taken ? ExceptionArcKind::kTaken : ExceptionArcKind::kFallthrough)) continue;
        // CheckPhases validates source, ordinal, target and kind against
        // every live original edge, including parallel and exception edges.
        // A critical edge can qualify its own Phi operand even if it does
        // not dominate the target. Block descendants require sole ingress.
        const DominatorEdge original{{source}, e};
        arms_.push_back({original, tested});
        if (ingress.entry_edges[edge.target.value] != original) continue;
        const auto& scope = dom_->nodes[edge.target.value];
        guards_.push_back({tested, scope.begin, scope.end});
      }
    }
    std::sort(arms_.begin(), arms_.end(), [&](const Arm& a, const Arm& b) {
      budget.Step(); return a.edge < b.edge;
    });
    IndexDefinedReturns(guards_, budget_);
    // The edge index is temporary. The two sparse lists borrow the same full
    // phase dominance already paid for by this family member's evaluation.
    budget.Release(ingress.allocated_bytes);
  }

  bool Defined(analysis::SsaValueId id, analysis::ExceptionNodeId point,
      std::optional<std::uint8_t> successor) const {
    if (!dom_) return false;
    if (successor) {
      const analysis::DominatorEdge edge{{point.value}, *successor};
      const auto arm = std::lower_bound(arms_.begin(), arms_.end(), edge, [&](const Arm& a, auto key) {
        budget_.Step(); return a.edge < key;
      });
      if (arm != arms_.end() && arm->edge == edge && arm->value == id) return true;
    }
    return analysis::DefinedReturnAt(guards_, id, dom_->nodes[point.value].begin, budget_);
  }

 private:
  struct Arm { analysis::DominatorEdge edge; analysis::SsaValueId value; };
  TreeCheckBudget& budget_;
  const analysis::DominatorTree* dom_;
  std::vector<Arm> arms_;
  std::vector<analysis::DefinedReturnRange> guards_;
};
}  // namespace abcd::source
#endif
