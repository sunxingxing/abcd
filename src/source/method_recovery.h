// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_RECOVERY_H_
#define ABCD_SOURCE_METHOD_RECOVERY_H_

#include <memory>
#include <memory_resource>
#include <optional>
#include <variant>
#include "recovery_projection.h"
#include "flow_kinds.h"
#include "grounded_joins.h"
#include "intrinsic_effects.h"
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
// The index object and its variable-size columns have the same method
// lifetime. Run destructors even when the resource is a phase arena.
template<class T>
struct ReleaseRecoveryIndex {
  explicit ReleaseRecoveryIndex(std::pmr::memory_resource* memory = nullptr) noexcept : resource(memory) {}
  std::pmr::memory_resource* resource;
  void operator()(T* index) const noexcept {
    std::pmr::polymorphic_allocator<>(resource).delete_object(index);
  }
};
template<class T>
using RecoveryIndex = std::unique_ptr<T, ReleaseRecoveryIndex<T>>;
template<class T>
inline RecoveryIndex<T> MakeRecoveryIndex(std::pmr::memory_resource* memory) {
  std::pmr::polymorphic_allocator<> allocator(memory);
  return RecoveryIndex<T>(allocator.new_object<T>(memory), ReleaseRecoveryIndex<T>{memory});
}

// The planner owns this method stage. The tree, instruction equations,
// primitive pool and canonical postorder stay immutable for its lifetime.
// Candidate plans, including rejected trials, never mutate the base.
class MethodAnalysisContext::Recovery final {
 public:
  using Input = source::RecoveryExpressionInput;
  using Expr = source::ExprId;
  using Symbol = source::SymbolId;
  using Literal = source::PrimitiveId;
  struct BindingInputs {
    source::FlowOptionalId<Literal> literal;
    source::FlowOptionalId<Symbol> binding, override_source;
    bool operator==(const BindingInputs&) const = default;
  };
  // A replacement or primitive transport masks all native binding inputs.
  // Distinct alternatives keep equal numeric IDs in separate namespaces.
  using Node = std::variant<BindingInputs, Expr, Literal>;
  // OriginalFlow already owns the method CFG. Keep exact OpId -> result,
  // phase and control projections once, before any trial changes a port.
  struct OriginalGraph {
    struct Result { OpId operation; source::OriginalResult value; };
    struct Entry { std::uint32_t parameter; ValueKinds domain; };
    std::pmr::vector<OpId> controls, invocations, effects;
    std::pmr::vector<Result> results;
    std::pmr::vector<Entry> entries;
    explicit OriginalGraph(const source::OriginalFlow*,
                           std::pmr::memory_resource* memory = std::pmr::get_default_resource());
    // Empty output means no applicable domain. Port subscriptions are
    // still collected even when no expression can use a raw cap.
    static void CollectDomains(const source::RecoveryFlow&, std::size_t expressions,
                               std::pmr::vector<ValueKinds>& domains, const OriginalGraph*,
                               bool indexed, source::FlowTraversal*);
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
    // Only syntax children that cannot use their inline reverse slot
    // need storage here. Keep occurrence order, including repeated IDs.
    // A candidate borrows this list only for the original equation.
    struct SharedChildren {
      struct Range { std::size_t begin, end; };
      source::FlowTraversal::SparseHeads starts;
      std::pmr::vector<Range> ranges;
      std::pmr::vector<Expr> entries;
      explicit SharedChildren(std::pmr::memory_resource* memory)
          : starts(memory), ranges(memory), entries(memory) {}

      template<class Visit>
      void Replay(Expr parent, Visit visit) const {
        const auto first = starts.First(parent.value);
        source::RequireTree(first.has_value(), source::TreeStructureError::kOwnership);
        const auto [begin, end] = ranges[*first];
        for (auto i = begin; i < end; ++i) visit(entries[i]);
      }
    };
    RecoveryIndex<SharedChildren> shared_children;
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
      source::FlowOptionalId<Symbol> binding;
      source::FlowOptionalId<Literal> literal;
      Expr root;
      source::LexicalDependency lexical;
      source::ExpressionEvaluation evaluation;
      ValueKinds kinds;
      // Inline an ExprId until a second distinct parent requires a chain.
      // These effective inputs do not establish proof dependencies.
      bool multiple = false;
      source::FlowLink parent;
    };
    struct Parent { Expr id; source::FlowLink next; };
    explicit Base(std::pmr::memory_resource* memory) : rows(memory), parents(memory) {}
    std::pmr::vector<Row> rows;
    std::pmr::vector<Parent> parents;
    std::size_t property_sites = 0;

    // One parent visits all its children before the next parent starts.
    // Repeated occurrences therefore only need a head comparison.
    void Connect(std::size_t rank, Expr parent) {
      auto& row = rows[rank];
      if (!row.parent) {
        row.parent = source::FlowLink{parent.value};
        return;
      }
      if (!row.multiple) {
        if (*row.parent == parent.value) return;
        const source::FlowLink first{parents.size()};
        parents.push_back({Expr{*row.parent}, {}});
        row.parent = first;
        row.multiple = true;
      } else if (parents[*row.parent].id == parent) return;
      const source::FlowLink head{parents.size()};
      parents.push_back({parent, row.parent});
      row.parent = head;
    }
    template<class Visit>
    void VisitParents(const Row& row, Visit visit) const {
      if (!row.multiple) {
        if (row.parent) visit(Expr{*row.parent});
        return;
      }
      for (auto link = row.parent; link; link = parents[*link].next)
        visit(parents[*link].id);
    }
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
  // Inputs here are current contributions after guard filtering. General
  // transfers retain operand order. Only a lattice union is commutative.
  struct SettledTransfer {
    ValueKinds left, right;
    source::TruthDomains truth;
    source::NormalValueDomain output;
    bool Matches(ValueKinds a, ValueKinds b, source::TruthDomains t) const {
      return left == a && right == b && truth == t;
    }
    source::NormalValueDomain Merge(source::NormalValueDomain a, source::NormalValueDomain b) {
      if (a.kinds.IsEmpty()) return b;
      if (b.kinds.IsEmpty()) return a;
      const auto mask = a.truth | b.truth;
      if (truth == mask && ((left == a.kinds && right == b.kinds) ||
                            (left == b.kinds && right == a.kinds))) return output;
      left = a.kinds;
      right = b.kinds;
      truth = mask;
      output = {left.Join(right), mask};
      return output;
    }
  };
  // A binding join has no unconditional syntax fixed point. Keep that
  // additional result only on expression rows that can certify one.
  struct SettledAnalysis : SettledTransfer {
    source::NormalValueDomain fixed;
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
    bool extra_proof_children : 1 = false;
    // Every operand of this canonical fixed point has a permanent reverse
    // edge. An input leaving its fixed point marks this row before use.
    bool closed_index : 1 = false;
  };
  std::pmr::vector<Transfer> transfers;
  // A non-base equation binds its users without storing syntax edges.
  struct ProofChildWriter {
    Recovery* owner = nullptr;
    void operator()(Expr child) const {
      if (!owner) return;
      auto& table = owner->proofs.shared_children;
      if (!table) table = MakeRecoveryIndex<ProofIndex::SharedChildren>(owner->Resource());
      table->entries.push_back(child);
    }
  };
  // Publish the sparse start only after the full child list is validated.
  // Reentry after an interrupted scan cannot append to an incomplete row.
  template<class Scan>
  void IndexProofChildren(Expr parent, Scan scan) {
    auto& table = proofs.shared_children;
    const auto begin = table ? table->entries.size() : 0;
    bool extra = false;
    try {
      scan(ProofChildWriter{this});
      extra = table && table->entries.size() != begin;
      if (extra) {
        auto& slot = table->starts.Head(parent.value, transfers.size());
        const source::FlowLink id{table->ranges.size()};
        table->ranges.push_back({begin, table->entries.size()});
        slot = id;
      }
    } catch (...) {
      if (table) table->entries.resize(begin);
      throw;
    }
    auto& row = transfers[parent.value];
    row.extra_proof_children = extra;
    row.proof_children_indexed = true;
  }
  struct Grounded {
    using Initialization = source::GroundedInitialization;
    // Transport only the identity of an external producer. Zero means
    // unsupported, and conflicting producers require a real join.
    struct Origin {
      std::uint32_t id{};
      bool operator==(const Origin&) const = default;
      bool Saturated() const { return id == UINT32_MAX; }
      Origin Join(Origin other) const {
        if (!id || id == other.id) return other;
        if (!other.id) return *this;
        return {UINT32_MAX};
      }
    };
    // Pure transitions on already executable contributions. A trial may
    // populate these rows, never an executable bit or a proof certificate.
    std::pmr::vector<SettledTransfer> mixed;
    source::GroundedJoins<Origin> bindings;
    void ClassifyBindings(source::FlowKindScratch&, std::size_t expressions);
    class InitializationPlan {
     public:
      explicit InitializationPlan(std::pmr::memory_resource* memory = std::pmr::get_default_resource())
          : possible_(memory), slots_(memory), order_(memory) {}
      void Compact(source::FlowInitializationProgram&, std::span<const source::FlowReference>);
     private:
      source::GroundedJoins<Initialization> possible_;
      std::pmr::vector<source::FlowLink> slots_;
      // Breadth-first discovery order. The frontier includes all producers
      // discovered through this row, even if they have not yet been visited.
      struct DemandRow { std::uint32_t id, frontier; };
      std::pmr::vector<DemandRow> order_;
      std::size_t roots_ = 0;
      bool ready_ = false, guarded_ = false;
    } initialization;
    // The possible-input program above ignores guards. Keep its solution
    // separate from the least closure of actually admitted identity links.
    // Neither a guard bit nor a reference ID survives into this program.
    using ActiveJoins = source::GroundedJoins<Initialization>;
    RecoveryIndex<ActiveJoins> active;
    struct BindingDomain {
      source::NormalValueDomain value;
      bool operator==(const BindingDomain&) const = default;
      BindingDomain Join(BindingDomain other) const { return {value.Join(other.value)}; }
      bool Saturated() const {
        return value.kinds == ValueKinds::Unknown() && value.truth == source::TruthDomains::All();
      }
    };
    using ActiveBindings = source::GroundedJoins<BindingDomain>;
    RecoveryIndex<ActiveBindings> active_bindings;
    const ActiveBindings& CloseBindings(const source::FlowKindScratch&, std::size_t expressions,
                                        std::span<const source::TruthDomains>);
    const ActiveJoins& CloseActive(const source::FlowKindScratch&,
                                   const source::FlowInitializationProgram&);
    explicit Grounded(std::pmr::memory_resource* memory)
        : mixed(memory), bindings(memory), initialization(memory) {}
  };
  RecoveryIndex<Grounded> grounded;
  Grounded& EnsureGrounded() {
    if (!grounded) grounded = MakeRecoveryIndex<Grounded>(Resource());
    return *grounded;
  }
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
      // Pending until the parent is visited. Publishing its new row
      // consumes the mark even if its own key was already dirty.
      bool child_changed : 1 = false;
      bool native : 1 = false;
      // A completed, ordinary GetValue has only a normal continuation.
      // No physical event number or raw proof survives a proposal.
      bool read : 1 = false;
      source::TruthDomains truth;
    };
    explicit Refinement(std::pmr::memory_resource* memory) : rows(memory) {}
    std::pmr::vector<Row> rows;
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
    explicit Candidate(std::pmr::memory_resource* memory)
        : affected(memory), changed_nodes(memory), changed_edges(memory), changed_bindings(memory) {}
    // Stable route rows and candidate patches are private to this method.
    // No physical event pointers or completion proofs are retained.
    source::FlowTraversal traversal;
    std::pmr::vector<bool> affected;
    std::pmr::vector<Expr> changed_nodes, changed_edges, changed_bindings;

    void Begin(std::size_t size) {
      if (size != affected.size()) affected.assign(size, false);
      else for (const auto node : changed_nodes) affected[node.value] = false;
      changed_nodes.clear();
      changed_edges.clear();
      changed_bindings.clear();
    }
    void Mark(Expr node) {
      if (affected[node.value]) return;
      changed_nodes.push_back(node);
      affected[node.value] = true;
    }
  };
  Recovery(const source::FunctionTree& tree, const source::OriginalFlow* original,
           std::span<const Expr> postorder, std::span<const source::FlowValueEquation> equations,
           std::span<const source::TreeLiteral> primitives,
           std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : transfers(memory), refinement(memory), inputs(source::RecoveryFlowInputs::Verify(tree, original)),
        order(source::CanonicalRecoveryOrder::Verify(tree, postorder)),
        original_graph(original, memory), canonical(postorder), intrinsics(tree, memory), candidate(memory),
        equations_(equations), primitives_(primitives) {}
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
  source::IntrinsicEffectsIndex intrinsics;
  source::SharedLoopIndex loop_index;
  // Only resolved scalar identities and source coordinates cross candidates.
  // Runtime allocation points, references and definitions stay in the flow.
  struct NativeLoopPlan {
    struct Input {
      Symbol binding;
      source::StmtId loop, entry;
      bool operator==(const Input&) const = default;
    };
    std::pmr::vector<Input> inputs;
    std::pmr::vector<std::uint32_t> members, entries;
    NativeLoopPlan(std::span<const Input>, std::pmr::memory_resource*);
    [[nodiscard]] std::optional<source::StmtId> Entry(source::StmtId) const;
    [[nodiscard]] std::span<const std::uint32_t> Members(source::StmtId) const;
  };
  std::optional<const NativeLoopPlan> native_plan;
  [[nodiscard]] std::pmr::memory_resource* Resource() const {
    return original_graph.results.get_allocator().resource();
  }
  // Most candidates change graph dimensions. Avoid copying the graph and
  // dominance tree until a shape recurs. This gates storage only. A hit
  // still requires exact edge, entry and adjacency equality in Matches.
  source::RecoveryTopology* TopologyFor(const source::RecoveryFlow& flow) {
    if (flow.references.empty()) return nullptr;
    if (topology.Index()) return &topology;
    const auto shape = std::pair{flow.events.size(), flow.edges.size()};
    const bool recurring = previous_shape == shape;
    previous_shape = shape;
    return recurring ? &topology : nullptr;
  }
  static source::FlowInitializationProgram BuildCandidate(
      const source::FunctionTree&, source::LegacyFlowProjection, Recovery*, source::RecoveryFlow&,
      std::optional<source::FlowInitializationOrder>&, source::FlowKindScratch*,
      source::FlowTraversal::Replay&);
  // Published once by move after the bootstrap completes. Both vectors
  // keep the method resource, never the temporary candidate workspace.
  std::optional<const Base> base;
  Candidate candidate;
 private:
  std::pair<std::size_t, std::size_t> previous_shape{};
  source::RecoveryTopology topology;
  const std::span<const source::FlowValueEquation> equations_;
  const std::span<const source::TreeLiteral> primitives_;
};
}  // namespace abcd::analysis
#endif
