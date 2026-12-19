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
    static bool CollectDomains(const source::RecoveryFlow&, std::span<ValueKinds>, const OriginalGraph*);
  };
  struct Base {
    // The bootstrap has no initialized stores. Keep only the pure
    // expression fields, next to the key checked on every later trial.
    struct Row {
      Node key;
      std::optional<Symbol> binding;
      std::optional<Literal> literal;
      Expr root;
      source::LexicalDependency lexical;
      source::ExpressionEvaluation evaluation;
      ValueKinds kinds;
    };
    std::vector<Row> rows;
    std::size_t property_sites = 0;
  };
  // Only the pure transfer belongs to the syntax node. Original result
  // caps, reads, guards and numeric updates belong to the current solve.
  struct Transfer {
    source::FlowOptionalId<Expr> first, second;
    ValueKinds left, right;
    source::TruthDomains truth;
    source::NormalValueDomain output;
    // Fixed point of the canonical equation and its closed value cone.
    // Only the current solve can certify that this cone is still closed.
    source::NormalValueDomain fixed;
    bool indexed : 1 = false;
    bool valid : 1 = false;
    bool negates : 1 = false;
    // Reverse syntax edge for a child whose proof can outlive a value wakeup.
    // The solver admits it only while the parent uses its syntax equation.
    bool proof_children_indexed : 1 = false;
    source::FlowOptionalId<Expr> proof_parent;
  };
  std::vector<Transfer> transfers;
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
        original_graph(original), canonical(postorder), equations_(equations), primitives_(primitives) {}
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
  const std::span<const Expr> canonical;
  // Most candidates change graph dimensions. Avoid copying the graph and
  // dominance tree until a shape recurs. This gates storage only. A hit
  // still requires exact edge, entry and adjacency equality in Matches.
  source::RecoveryTopology* TopologyFor(const source::RecoveryFlow& flow) {
    if (flow.references.empty()) return nullptr;
    if (!topology.Incoming().empty()) return &topology;
    const auto shape = std::pair{flow.events.size(), flow.edges.size()};
    const bool recurring = previous_shape == shape;
    previous_shape = shape;
    return recurring ? &topology : nullptr;
  }
  static source::FlowInitializationProgram BuildCandidate(
      const source::FunctionTree&, source::LegacyFlowProjection, Recovery*, source::RecoveryFlow&,
      std::optional<source::FlowInitializationOrder>&);
  std::unique_ptr<const Base> base;
  Candidate candidate;
 private:
  std::pair<std::size_t, std::size_t> previous_shape{};
  source::RecoveryTopology topology;
  const std::span<const source::FlowValueEquation> equations_;
  const std::span<const source::TreeLiteral> primitives_;
};
}  // namespace abcd::analysis
#endif
