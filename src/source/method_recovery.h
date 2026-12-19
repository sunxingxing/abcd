// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_RECOVERY_H_
#define ABCD_SOURCE_METHOD_RECOVERY_H_

#include "recovery_projection.h"
#include "flow_kinds.h"
#include "grounded_joins.h"
#include "tree_checks.h"

namespace abcd::source {
inline bool InitializedStore(const FunctionTree& tree, const TreeExpression& node, bool initialized) {
  const auto* assignment = std::get_if<AssignmentExpr>(&node);
  const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
  return initialized && target && WritableRecoveryBinding(tree, target->symbol);
}

// A cached intrinsic never carries the previous occurrence's certificate.
inline FlowEventEffects ApplyRecoveryEffectProof(const RecoveryFlow& flow, ExprId id, FlowEventProof proof,
                                                 ExpressionEvaluation retention, SourceEffects effects) {
  if (proof.original_effect_valid && !flow.original_effects.empty()) {
    RequireTree(id.value < flow.original_effects.size(), TreeStructureError::kOwnership);
    if (const auto& raw = flow.original_effects[id.value]) {
      effects = IntersectSourceEffects(effects, *raw);
      retention = effects.Evaluation();
    }
  }
  return {retention, effects};
}
}  // namespace abcd::source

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
    static bool CollectDomains(const source::RecoveryFlow&, std::span<ValueKinds>,
                               const OriginalGraph*, bool indexed);
  };
  // Indexed by immutable definition ordinal, never by candidate FlowPoint.
  // A row borrows only the frozen method input and OriginalGraph.
  struct ProofIndex {
    struct Row {
      const IncomingKey* incoming = nullptr;
      const OriginalGraph::Result* result = nullptr;
      std::optional<ValueId> opaque;
      std::optional<WorkBlockId> handler;
      std::optional<OpId> control;
      std::optional<ValueKinds> domain;
      // The incoming edge and test belong to this immutable definition.
      // A different control occurrence or phase must fail before this lookup.
      source::TruthDomains evaluated;
      source::FlowOriginalProofState decision = source::FlowOriginalProofState::kPending;
      bool indexed = false;
      // Only the pure, active contribution survives. The row's raw domain
      // is immutable once resolved. A new guard must still prove availability
      // and install its own withdrawal before consuming this value.
      source::NormalValueDomain operand, contribution;
      source::NormalValueDomain Restrict(source::NormalValueDomain current) {
        if (current.kinds.IsEmpty()) return {};
        if (operand != current) {
          operand = current;
          contribution = current.Meet(*domain);
        }
        return contribution;
      }
    };
    std::vector<Row> writes, declarations;
    Row* Resolve(const source::RecoveryFlow&, const source::FlowDefinition&, const OriginalGraph&);
    static source::FlowOriginalDefinitionProof Evaluate(
        const source::RecoveryFlow&, const source::FlowDefinition&, Row*, std::span<const source::TruthDomains>);
  };
  ProofIndex proofs;
  // Lexical GetValue depends on loading mode, retention and initialization.
  // These are semantic ports, not block numbers. A moved read must rebind
  // its current observation before it can use this transition. Never intern
  // a write, a captured conversion, or a raw-effect intersection here.
  struct ReadTransitions {
    std::optional<source::FlowEventEffects> rows[2][2][2];
    source::FlowEventEffects Resolve(const source::RecoveryFlow& flow,
        const source::FunctionTree& tree, const source::FlowEvent& event,
        const source::FlowEffectInput& input, source::FlowEventProof proof) {
      const auto id = event.expression->value;
      const auto* symbol = std::get_if<source::SymbolExpr>(&tree.expressions[id].expression);
      if (!symbol || event.carried_intrinsic || event.initialized_receiver_read || event.definition)
        return source::EvaluateFlowEventEffects(flow, tree, event, input, proof);
      auto& row = rows[symbol->loading == ModuleLoading::kLazy]
                      [input.evaluations[id] == source::ExpressionEvaluation::kInert]
                      [proof.read_completion == source::FlowReadCompletion::kInitialized];
      if (!row) row = source::EvaluateFlowEventEffects(flow, tree, event, input, proof);
      return *row;
    }
  } reads;
  source::EquationOverlay overlay;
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
  // One row per original ExprId. Only unguarded uses of this equation
  // belong here. A second user or a changed producer uses the candidate list.
  struct DependencyIndex {
    source::FlowOptionalId<Expr> first, second, proof_parent;
    bool Connect(Expr parent) {
      if (!proof_parent) proof_parent = parent;
      return *proof_parent == parent;
    }
  };
  // Retain a pure equation solution, not an executable edge or proof bit.
  // For a join, effective operands already exclude the inactive arms. The
  // joined truth set and ordered kinds completely determine its result.
  struct SettledAnalysis {
    ValueKinds left, right;
    source::TruthDomains truth;
    source::NormalValueDomain output, fixed;
    bool Matches(ValueKinds a, ValueKinds b, source::TruthDomains t) const {
      return left == a && right == b && truth == t;
    }
    source::NormalValueDomain Merge(source::NormalValueDomain a, source::NormalValueDomain b) {
      if (a.kinds.IsEmpty()) return b;
      if (b.kinds.IsEmpty()) return a;
      const auto mask = a.truth | b.truth;
      if (!Matches(a.kinds, b.kinds, mask)) {
        left = a.kinds;
        right = b.kinds;
        truth = mask;
        output = a.Join(b);
      }
      return output;
    }
  };
  // Co-locate keys and results. Candidate activation and invalidation bits
  // are reset separately, including on rejected or interrupted proposals.
  struct Transfer {
    DependencyIndex dependencies;
    SettledAnalysis settled;
    bool indexed : 1 = false;
    bool valid : 1 = false;
    bool negates : 1 = false;
    // Strict transfers stay at bottom until every value operand arrives.
    // Keep the last non-bottom solution across this activation barrier.
    bool strict : 1 = false;
    // Inline one immutable reverse edge. Value operands also propagate
    // proof loss, while other syntax operands only propagate proof loss.
    bool proof_children_indexed : 1 = false;
    // Every operand of this canonical fixed point has a permanent reverse
    // edge. An input leaving its fixed point marks this row before use.
    bool closed_index : 1 = false;
    // Only these invariant intrinsic effects are compiled. A different
    // physical phase, capture or definition always uses its own adapter.
    enum class Gate : std::uint8_t { kUnseen, kDynamic, kInert, kCallback };
    Gate gate : 2 = Gate::kUnseen;
    Gate Completion(const source::TreeExpression& node) {
      if (gate != Gate::kUnseen) return gate;
      gate = Gate::kDynamic;
      if (std::holds_alternative<source::BinaryExpr>(node) ||
          std::holds_alternative<source::UnaryExpr>(node) ||
          std::holds_alternative<source::AssignmentExpr>(node) ||
          std::holds_alternative<source::UpdateExpr>(node)) return gate;
      const auto effect = source::NormalValueEffects(node, {}, source::kSourceResourceFailures);
      if (effect == source::SourceEffects{}) gate = Gate::kInert;
      else if (effect == source::CallbackEffects()) gate = Gate::kCallback;
      return gate;
    }
  };
  std::vector<Transfer> transfers;
  struct Grounded {
    struct Initialization {
      std::uint8_t bits{};
      bool operator==(const Initialization&) const = default;
      Initialization Join(Initialization other) const {
        return {static_cast<std::uint8_t>(bits | other.bits)};
      }
    };
    // Transport only the identity of an external producer. Zero means
    // unsupported, and conflicting producers require a real join.
    struct Origin {
      std::uint32_t id{};
      bool operator==(const Origin&) const = default;
      Origin Join(Origin other) const {
        if (!id || id == other.id) return other;
        if (!other.id) return *this;
        return {UINT32_MAX};
      }
    };
    // Pure transitions on already executable contributions. A trial may
    // populate these rows, never an executable bit or a proof certificate.
    std::vector<SettledAnalysis> mixed;
    source::GroundedJoins<Origin> bindings;
    source::GroundedJoins<Initialization> initialization;
  };
  std::unique_ptr<Grounded> grounded;
  // Only pure expression facts are carried between projections. Execution
  // and raw proofs enter through current solved kinds, initialization and
  // retention. Never publish a partially refreshed postorder.
  struct Refinement {
    struct Row {
      ValueKinds kinds;
      bool canonical : 1 = false;
      bool initialized : 1 = false;
      bool retained : 1 = false;
      bool normal_store : 1 = false;
      bool required : 1 = false;
      bool changed : 1 = false;
      bool native : 1 = false;
      // A completed, ordinary GetValue has only a normal continuation.
      // No physical event number or raw proof survives a proposal.
      bool read : 1 = false;
      source::TruthDomains truth;
    };
    std::vector<Row> rows;
    bool ready = false;
    // The assignment target and binding mutability belong to the tree.
    // The TDZ observation belongs to this activation. Only a previously
    // initialized, unmodified syntax node supplies the writable result.
    bool NormalStore(const source::FunctionTree& tree, Expr id, bool initialized) const {
      if (!initialized) return false;
      if (ready && rows[id.value].native && rows[id.value].initialized)
        return rows[id.value].normal_store;
      return source::InitializedStore(tree, tree.expressions[id.value].expression, true);
    }
  } refinement;
  // Overrides can introduce an alias even where the original equation
  // was an alias already. Compare its producer, not just its variant tag.
  bool UsesBaseEquation(std::size_t i, const source::FlowValueEquation& current) const {
    const auto& original = equations_[i];
    if (original.index() != current.index()) return false;
    if (const auto* alias = std::get_if<source::FlowExpressionValue>(&current))
      return std::get<source::FlowExpressionValue>(original).expression == alias->expression;
    // Choice, logical and syntax equations have no same-kind overrides.
    return std::holds_alternative<source::UnknownFlowValue>(current) ||
        std::holds_alternative<source::FlowChoiceValue>(current) ||
        std::holds_alternative<source::FlowLogicalValue>(current);
  }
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
