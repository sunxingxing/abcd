// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DERIVED_RESULT_DOMAINS_H_
#define ABCD_SOURCE_DERIVED_RESULT_DOMAINS_H_

#include "../analysis/defined_return.h"
#include "../analysis/method_analysis_context.h"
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
  // Only the Phi formed at this return is fresh by construction. A
  // predecessor edge observes the value after its source operation.
  static bool JoinedAtReturn(const analysis::RegisterValue& value, analysis::ExceptionNodeId point,
                             std::optional<std::uint8_t> edge) {
    const auto* phi = std::get_if<analysis::PhiValue>(&value.origin);
    return !edge && phi && phi->block.value == point.value;
  }

  template <class Root>
  DerivedResultDomains(const analysis::ValueProgram& graph,
      const analysis::PhasedValueInput& input, std::span<const analysis::ValueId> canonical,
      std::span<const std::optional<analysis::ExceptionNodeId>> before,
      std::span<const std::optional<analysis::ExceptionNodeId>> commits,
      std::span<const DerivedValueState> states, Root root)
      : dom_(analysis::PhasedAvailabilityScope::Dominators(graph)) {
    using namespace analysis;
    if (!dom_) return;

    EdgeDominance standalone;
    auto indexed = MethodAnalysisContext::ExecutionIngress(graph, *dom_, standalone);
    if (const auto* error = std::get_if<DominatorError>(&indexed)) {
      if (*error == DominatorError::kWorkLimit) throw DerivedProjectionError::kWorkLimit;
      if (*error == DominatorError::kResourceLimit) throw DerivedProjectionError::kResourceLimit;
      throw DerivedProjectionError::kOrigin;
    }
    const auto& ingress = *std::get<const EdgeDominance*>(indexed);
    const auto reads = [&](std::size_t site) {
      return input.ssa.Reads(*before[site]);
    };
    std::size_t branches = 0;
    for (const auto& ins : input.flow.instructions) {
      branches += std::holds_alternative<BranchOperation>(ins.operation);
    }
    guards_.reserve(branches);
    arms_.reserve(branches);
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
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
      if (!ValueAvailableAt(graph, *dom_, boolean, {before[i]->value}, 0)) continue;
      const auto defined_taken = DefinedBranchTaken(binary->op, branch->predicate.op);
      if (!defined_taken) continue;
      const auto& node = input.flow.nodes[source];
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        const auto& edge = node.successors[e];
        if (edge.kind != (*defined_taken ? ExceptionArcKind::kTaken : ExceptionArcKind::kFallthrough)) continue;
        // CheckPhases validates source, ordinal, target and kind against
        // every live original edge, including parallel and exception edges.
        // A critical edge can qualify its own Phi operand even if it does
        // not dominate the target. Block descendants require sole ingress.
        const DominatorEdge original{{source}, e};
        // A Phi stops the copy walk. A prior loop iteration's Phi has
        // its own identity, even when its value also happens to be undefined.
        VisitDefinedOperands(operands[0].value, operands[1].value,
            [&](auto id) { return states[id.value] == DerivedValueState::kUndefined; },
            [&](auto id) {
              const auto tested = root(id);
              if (!ValueAvailableAt(graph, *dom_, graph.input.values[tested.value], compare.block, compare.order)) return;
              arms_.push_back({original, tested});
              if (ingress.entry_edges[edge.target.value] != original) return;
              const auto& scope = dom_->nodes[edge.target.value];
              guards_.push_back({tested, scope.begin, scope.end});
            });
      }
    }
    std::sort(arms_.begin(), arms_.end(), [&](const Arm& a, const Arm& b) {
      return a.edge < b.edge;
    });
    IndexDefinedReturns(guards_);
    // The edge index is temporary. The two sparse lists borrow the same full
    // phase dominance already paid for by this family member's evaluation.
  }

  bool Defined(analysis::SsaValueId id, analysis::ExceptionNodeId point,
      std::optional<std::uint8_t> successor) const {
    if (!dom_) return false;
    if (successor) {
      const analysis::DominatorEdge edge{{point.value}, *successor};
      auto arm = std::lower_bound(arms_.begin(), arms_.end(), edge, [&](const Arm& a, auto key) {
        return a.edge < key;
      });
      for (; arm != arms_.end() && arm->edge == edge; ++arm)
        if (arm->value == id) return true;
    }
    return analysis::DefinedReturnAt(guards_, id, dom_->nodes[point.value].begin);
  }

 private:
  struct Arm { analysis::DominatorEdge edge; analysis::SsaValueId value; };
  const analysis::DominatorTree* dom_;
  std::vector<Arm> arms_;
  std::vector<analysis::DefinedReturnRange> guards_;
};
}  // namespace abcd::source
#endif
