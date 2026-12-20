// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_DOMINANCE_H_
#define ABCD_SOURCE_FLOW_DOMINANCE_H_
#include "recovery_flow.h"
#include "flow_liveness.h"
#include "abcd/analysis/dominators.h"
#include <algorithm>
#include <limits>
#include <memory>
#include <variant>
namespace abcd::source {
// A one-time handoff between analyses of the same conservative graph.
// Parallel physical edges count separately. The graph has fewer edges than
// UINT32_MAX, leaving two sentinels in each adjacency slot.
class SoleFlowEdge {
 public:
  void Add(std::uint32_t edge) { index_ = index_ == kNone ? edge : kMultiple; }
  [[nodiscard]] FlowLink Only() const { return index_ < kMultiple ? FlowLink(index_) : FlowLink{}; }

 private:
  static constexpr auto kNone = std::numeric_limits<std::uint32_t>::max();
  static constexpr auto kMultiple = kNone - 1;
  std::uint32_t index_ = kNone;
};

// Only structural facts cross owner boundaries. A standalone analysis owns
// its tree inline until the method publishes a matching topology.
struct FlowTopologyIndex {
  analysis::DominatorTree tree;
  std::vector<SoleFlowEdge> incoming;
  std::vector<std::uint8_t> reachable;
};
using SharedFlowTopologyIndex = std::shared_ptr<const FlowTopologyIndex>;
struct FlowDominance {
  // A placement proof can survive deletion of redundant exits. It must
  // never expose the old graph's incoming or reachability columns.
  using SharedTree = std::shared_ptr<const analysis::DominatorTree>;
  std::variant<analysis::DominatorTree, SharedTree> storage;
  const RecoveryFlow* owner = nullptr;
  FlowTopologyStamp topology{};
  FlowPoint entry{};
  // True only after checking the active physical edges against both
  // adjacency lists, including unreachable components.
  bool verified_links = false;
  [[nodiscard]] const analysis::DominatorTree* Get() const {
    if (const auto* owned = std::get_if<analysis::DominatorTree>(&storage)) return owned;
    return std::get<SharedTree>(storage).get();
  }
  [[nodiscard]] const analysis::DominatorTree& Tree() const {
    const auto* tree = Get();
    if (!tree) throw TreeStructureError::kOwnership;
    return *tree;
  }
  [[nodiscard]] bool Matches(const RecoveryFlow& flow) const {
    const auto* tree = Get();
    return owner == &flow && entry == flow.entry && topology == flow.TopologyStamp() &&
           tree && tree->nodes.size() == flow.events.size() && entry.value < tree->nodes.size();
  }
  // An exact linked graph with no disconnected events needs no filtered
  // predecessor column. Parallel incoming edges still form a join.
  [[nodiscard]] bool AllIncomingReachable(const RecoveryFlow& flow) const {
    if (!verified_links || !Matches(flow)) return false;
    const auto& root = Tree().nodes[entry.value];
    return root.end - root.begin == flow.events.size();
  }
  [[nodiscard]] bool Dominates(FlowPoint before,FlowPoint after) const {
    return Tree().Dominates({before.value},{after.value});
  }
};
// Include EVERY completion edge, including exceptions and conservative cleanup.
// CSR adjacency feeds the existing LT implementation directly. Arbitrary
// fanout needs no synthetic events and never becomes a recovery admission.
[[nodiscard]] std::variant<FlowDominance,TreeStructureError> AnalyzeFlowDominance(
    const RecoveryFlow&);
class RecoveryTopology;
// One proof for the verifiers of the same flow. The optional immutable
// method topology outlives this candidate-local cache.
class FlowDominanceCache {
 public:
  FlowDominanceCache(const RecoveryFlow& flow, const RecoveryTopology* method = nullptr)
      : flow_(flow), method_(method) {}
  ~FlowDominanceCache();
  // Consume only an existing proof for this exact entry and revision.
  [[nodiscard]] std::optional<FlowDominance> Take(const RecoveryFlow&);
  FlowDominanceCache(const FlowDominanceCache&) = delete;
  FlowDominanceCache& operator=(const FlowDominanceCache&) = delete;
  [[nodiscard]] const FlowDominance& For(const RecoveryFlow&);
  // Nullopt means no comparison survives for this owner and revision.
  [[nodiscard]] std::optional<bool> PriorMatch(const RecoveryFlow&, const RecoveryTopology&) const;

 private:
  void Reset();
  const RecoveryFlow& flow_;
  const RecoveryTopology* method_;
  std::optional<FlowDominance> order_;
};
// For one completion proof, reachability with the commit removed is
// equivalent to a reachable reference that the commit fails to dominate.
[[nodiscard]] bool HasReferenceBypassing(const RecoveryFlow&, SymbolId,
    FlowPoint commit);
class FlowReachability {
 public:
  using Parents = std::vector<SoleFlowEdge>;
  // This view is local to the graph checked by the dominance builder.
  // The reachability handoff also checks entry and revision before use.
  class PhysicalHeads {
   public:
    [[nodiscard]] static std::optional<PhysicalHeads> Check(
        const RecoveryFlow& flow, const FlowDominance& dominance) {
      if (!dominance.AllIncomingReachable(flow)) return {};
      return PhysicalHeads(flow);
    }
    [[nodiscard]] bool Matches(const RecoveryFlow& flow) const {
      return owner_ == &flow && entry_ == flow.entry && revision_ == flow.edge_activity_revision;
    }
    [[nodiscard]] FlowLink Only(std::size_t i) const {
      const auto head = owner_->events[i].incoming;
      return head && !owner_->edges[*head].incoming ? head : FlowLink{};
    }
   private:
    explicit PhysicalHeads(const RecoveryFlow& flow)
        : owner_(&flow), revision_(flow.edge_activity_revision), entry_(flow.entry) {}
    const RecoveryFlow* owner_;
    std::uint64_t revision_;
    FlowPoint entry_;
  };
  using IncomingColumn = std::variant<Parents, SharedFlowTopologyIndex, PhysicalHeads>;
  struct Adjacency {
    std::vector<std::uint8_t> owned_points;
    IncomingColumn incoming;
    [[nodiscard]] std::span<const std::uint8_t> Points() const {
      const auto* shared = std::get_if<SharedFlowTopologyIndex>(&incoming);
      return shared && *shared ? std::span<const std::uint8_t>((*shared)->reachable)
                               : std::span<const std::uint8_t>(owned_points);
    }
    [[nodiscard]] std::span<const SoleFlowEdge> Incoming() const {
      if (const auto* owned = std::get_if<Parents>(&incoming)) return *owned;
      const auto* shared = std::get_if<SharedFlowTopologyIndex>(&incoming);
      return shared && *shared ? std::span<const SoleFlowEdge>((*shared)->incoming) : std::span<const SoleFlowEdge>{};
    }
  };
  FlowReachability() = default;
  FlowReachability(FlowReachability&&) noexcept = default;
  FlowReachability& operator=(FlowReachability&&) noexcept = default;
  [[nodiscard]] static FlowReachability FromDominance(
      const RecoveryFlow&, const FlowDominance&, IncomingColumn,
      std::vector<std::uint8_t>* spare_points = nullptr);
  [[nodiscard]] bool Available() const { return owner_ && !adjacency_.Points().empty(); }
  [[nodiscard]] Adjacency Take(const RecoveryFlow&);
 private:
  const RecoveryFlow* owner_ = nullptr;
  FlowTopologyStamp topology_{};
  FlowPoint entry_;
  friend class RecoveryTopology;
  Adjacency adjacency_;
};
struct FlowInitializationId {std::uint32_t value;auto operator<=>(const FlowInitializationId&)const=default;};
enum class FlowInitializationValue : std::uint8_t {kUninitialized,kInitialized};
// Only an activated clause in a consumed program can replace its source
// with a cursor. Never a valid observation or an input to a new solve.
struct FlowInitializationFrontier {
  FlowLink first;
  bool operator==(const FlowInitializationFrontier&) const = default;
};
using FlowInitializationInput =
    std::variant<FlowInitializationValue, FlowInitializationId, FlowInitializationFrontier>;
struct FlowInitializationClause {
  FlowInitializationId target;
  FlowInitializationInput input;
  // Preserve the physical edge identity, including parallel completions.
  // The same checked link already indexes the event's incoming chain.
  FlowLink completion;
};
// Shared reset-aware equations. Completion indices refer to this unchanged
// conservative graph; consumers may activate them, never infer lexical facts
// again from statement shapes. Observations follow the owner's reference order.
enum class FlowObservationLayout { kExplicit, kInitializedPrefix };
struct FlowInitializationProgram {
  const RecoveryFlow* owner=nullptr;
  FlowTopologyStamp topology{};
  std::size_t events=0,completions=0,states=0;
  std::vector<FlowInitializationClause> clauses;
  std::vector<FlowInitializationInput> observations;
  FlowReachability reachability;
  // Only a certified run of initialized literals can be omitted. The first
  // explicit row and every later row retain their original reference order.
  std::size_t initialized_prefix = 0;
  bool Covers(std::size_t count) const {
    return initialized_prefix <= count && observations.size() == count - initialized_prefix;
  }
};
// Capacity only. These arrays pass through the certificate census, the
// conservative adjacency walk and the joint solver in that order. Each
// consumer gives up ownership before another candidate may fill the rows.
struct FlowInitializationBuffers {
  std::vector<FlowInitializationClause> clauses;
  std::vector<FlowInitializationInput> observations;
  std::vector<SoleFlowEdge> incoming;
  std::vector<std::uint8_t> points, clear_flags;
};
// Placement queries only need declaration anchors and conservative dominance.
struct FlowInitializationOrder {
  FlowDominance order;
  std::vector<std::optional<FlowPoint>> declarations;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return order.Tree().nodes.capacity()*sizeof(analysis::DominatorNode)+
        declarations.capacity()*sizeof(std::optional<FlowPoint>);
  }
};
struct FlowInitializations : FlowInitializationOrder {
  // Sparse demanded states, after successful events. Implicit reads precede
  // allocation/initialization; ordinary read events do not change this state.
  std::vector<LiveBinding> completed;
  // Source references/definitions/inputs are included automatically; callers
  // request additional candidate states explicitly. Missing query precision is
  // conservative, never a single old declaration's dominance certificate.
  // Unreachable retained syntax has no execution-order demand; lexical name
  // resolution is still checked independently for that occurrence.
  [[nodiscard]] bool Completed(SymbolId binding,FlowPoint occurrence) const {
    if(!order.Tree().nodes[occurrence.value].begin)return true;
    return std::binary_search(completed.begin(),completed.end(),LiveBinding{occurrence,binding});
  }
};
[[nodiscard]] std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow&);
[[nodiscard]] std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow&,std::span<const LiveBinding> queries);
[[nodiscard]] std::variant<FlowInitializationOrder,TreeStructureError> AnalyzeFlowInitializationOrder(
    const RecoveryFlow&);
[[nodiscard]] std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow&,std::span<const LiveBinding> queries,FlowInitializationOrder&&);
// Exact requests on the unchanged flow used for placement. Reuse the order
// and resolve queries at certified initialization cuts before requesting
// block-entry equations. Only the supplied occurrences are published.
[[nodiscard]] std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializationQueries(
    const RecoveryFlow&,std::span<const LiveBinding>,FlowInitializationOrder&&);
[[nodiscard]] std::variant<FlowInitializationProgram,TreeStructureError> BuildFlowInitializationProgram(
    const RecoveryFlow&, std::optional<FlowInitializationOrder>* retain = nullptr,
    RecoveryTopology* topology = nullptr, FlowDominanceCache* local = nullptr,
    FlowInitializationBuffers* buffers = nullptr,
    FlowObservationLayout layout = FlowObservationLayout::kExplicit);
// An immutable conservative topology. Reuse is structural only: no
// initialization, binding or exception proof is stored with the adjacency.
class RecoveryTopology {
 public:
  struct Location {
    FlowOptionalId<FlowPoint> block;
    std::uint32_t offset = 0;
  };
  [[nodiscard]] std::span<const Location> Blocks() const { return blocks_; }
  [[nodiscard]] bool Matches(const RecoveryFlow&) const;
  [[nodiscard]] const SharedFlowTopologyIndex& Index() const { return index_; }
  [[nodiscard]] FlowDominance::SharedTree ShareTree() const {
    return {index_, index_ ? &index_->tree : nullptr};
  }
  [[nodiscard]] bool VerifiedLinks() const { return verified_links_; }
 private:
  friend std::variant<FlowInitializationProgram, TreeStructureError> BuildFlowInitializationProgram(
      const RecoveryFlow&, std::optional<FlowInitializationOrder>*, RecoveryTopology*,
      FlowDominanceCache*, FlowInitializationBuffers*, FlowObservationLayout);
  void Capture(const RecoveryFlow&, FlowDominance&, FlowReachability&, FlowInitializationBuffers*);
  // Indexed by event, valid only after candidate scope boundaries match.
  std::vector<Location> blocks_;
  struct Heads { FlowLink incoming, outgoing; };
  FlowPoint entry_;
  bool verified_links_ = false;
  std::vector<Heads> heads_;
  std::vector<FlowEdge> edges_;
  SharedFlowTopologyIndex index_;
};
}
#endif
