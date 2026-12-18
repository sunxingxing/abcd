// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_RECOVERY_H_
#define ABCD_SOURCE_METHOD_RECOVERY_H_

#include "recovery_projection.h"

namespace abcd::analysis {
// The planner owns this method stage. The tree, instruction equations,
// primitive pool and canonical postorder stay immutable for its lifetime.
// Candidate plans, including rejected trials, never mutate the base.
class MethodAnalysisContext::Recovery final {
 public:
  using Input = source::RecoveryExpressionInput;
  using Expr = source::ExprId;
  using Symbol = source::SymbolId;
  using Literal = source::PrimitiveId;
  struct Node {
    source::FlowOptionalId<Expr> replacement;
    source::FlowOptionalId<Literal> transport, literal;
    source::FlowOptionalId<Symbol> binding, override_source;
    bool operator==(const Node&) const = default;
  };
  // OriginalFlow already owns the method CFG. Keep exact OpId -> result,
  // phase and control projections once, before any trial changes a port.
  struct OriginalGraph {
    struct Result { OpId operation; source::OriginalResult value; };
    struct Entry { std::uint32_t parameter; ValueKinds domain; };
    std::vector<OpId> controls, invocations, effects;
    std::vector<Result> results;
    std::vector<Entry> entries;
    explicit OriginalGraph(const source::OriginalFlow*);
  };
  struct Base {
    std::vector<Node> nodes;
    source::RecoveryExpressions facts;
  };
  struct Candidate {
    // Indexed by canonical ExprId. A replaced edge points to its new
    // producer. Only nodes in the affected closure need reevaluation.
    std::vector<std::uint8_t> affected;
    std::vector<Expr> changed_edges, changed_bindings;
  };
  Recovery(const source::FunctionTree& tree, const source::OriginalFlow* original,
           std::span<const Expr> postorder, std::span<const source::FlowValueEquation> equations,
           std::span<const source::TreeLiteral> primitives)
      : inputs(source::RecoveryFlowInputs::Verify(tree, original)),
        order(source::CanonicalRecoveryOrder::Verify(tree, postorder)),
        original_graph(original), equations_(equations), primitives_(primitives) {}
  Recovery(const Recovery&) = delete;
  Recovery& operator=(const Recovery&) = delete;
  const source::CanonicalRecoveryOrder* Order() const { return order ? &*order : nullptr; }
  bool Matches(const source::FunctionTree& tree, const Input& input) const {
    return inputs.Matches(tree, input.original) && input.canonical_order == Order() &&
           equations_.data() == input.equations.data() && equations_.size() == input.equations.size() &&
           primitives_.data() == input.bindings.primitives.data() &&
           primitives_.size() == input.bindings.primitives.size();
  }
  const source::RecoveryFlowInputs inputs;
  const std::optional<source::CanonicalRecoveryOrder> order;
  const OriginalGraph original_graph;
  source::RecoveryTopology topology;
  std::variant<source::RecoveryFlow, source::TreeStructureError> BuildCandidate(
      const source::FunctionTree&, source::LegacyFlowProjection, source::RecoveryFlow) const;
  std::unique_ptr<const Base> base;
  Candidate candidate;
 private:
  const std::span<const source::FlowValueEquation> equations_;
  const std::span<const source::TreeLiteral> primitives_;
};
}  // namespace abcd::analysis
#endif
