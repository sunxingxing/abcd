// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_DOMINANCE_H_
#define ABCD_SOURCE_FLOW_DOMINANCE_H_
#include "recovery_flow.h"
#include "flow_liveness.h"
#include "abcd/analysis/dominators.h"
#include <algorithm>
#include <limits>
namespace abcd::source {
struct FlowDominance {
  analysis::DominatorTree tree;
  const RecoveryFlow* owner = nullptr;
  FlowTopologyStamp topology{};
  [[nodiscard]] bool Matches(const RecoveryFlow& flow) const {
    return owner == &flow && topology == flow.TopologyStamp();
  }
  [[nodiscard]] bool Dominates(FlowPoint before,FlowPoint after) const {
    return tree.Dominates({before.value},{after.value});
  }
};
// Include EVERY completion edge, including exceptions and conservative cleanup.
// CSR adjacency feeds the existing LT implementation directly. Arbitrary
// fanout needs no synthetic events and never becomes a recovery admission.
[[nodiscard]] std::variant<FlowDominance,TreeStructureError> AnalyzeFlowDominance(
    const RecoveryFlow&);
// One proof for the verifiers of the same flow.
class FlowDominanceCache {
 public:
  FlowDominanceCache(const RecoveryFlow& flow)
      : flow_(flow) {}
  ~FlowDominanceCache();
  // Consume only an existing proof for this exact entry and revision.
  [[nodiscard]] std::optional<FlowDominance> Take(const RecoveryFlow&);
  FlowDominanceCache(const FlowDominanceCache&) = delete;
  FlowDominanceCache& operator=(const FlowDominanceCache&) = delete;
  [[nodiscard]] const FlowDominance& For(const RecoveryFlow&);

 private:
  void Reset();
  const RecoveryFlow& flow_;
  FlowPoint entry_{};
  std::optional<FlowDominance> order_;
};
// For one completion proof, reachability with the commit removed is
// equivalent to a reachable reference that the commit fails to dominate.
[[nodiscard]] bool HasReferenceBypassing(const RecoveryFlow&, SymbolId,
    FlowPoint commit);
// A one-time handoff between analyses of the same conservative graph.
// Parallel physical edges count separately. The graph has fewer edges than
// UINT32_MAX, leaving two sentinels in each adjacency slot.
class SoleFlowEdge {
 public:
  void Add(std::uint32_t edge) { index_ = index_ == kNone ? edge : kMultiple; }
  void Reset() { index_ = kNone; }
  [[nodiscard]] FlowLink Only() const { return index_ < kMultiple ? FlowLink(index_) : FlowLink{}; }
  [[nodiscard]] bool Is(std::uint32_t edge) const { return index_ < kMultiple && index_ == edge; }

 private:
  static constexpr auto kNone = std::numeric_limits<std::uint32_t>::max();
  static constexpr auto kMultiple = kNone - 1;
  std::uint32_t index_ = kNone;
};

class FlowReachability {
 public:
  struct Adjacency {
    std::vector<std::uint8_t> points;
    std::vector<SoleFlowEdge> incoming;
  };
  FlowReachability() = default;
  FlowReachability(FlowReachability&&) noexcept = default;
  FlowReachability& operator=(FlowReachability&&) noexcept = default;
  [[nodiscard]] static FlowReachability FromDominance(
      const RecoveryFlow&, const FlowDominance&, std::vector<SoleFlowEdge>&&);
  [[nodiscard]] std::size_t Bytes() const {
    return adjacency_.points.capacity() * sizeof(std::uint8_t) +
        adjacency_.incoming.capacity() * sizeof(SoleFlowEdge);
  }
  [[nodiscard]] Adjacency Take(const RecoveryFlow&);
 private:
  const RecoveryFlow* owner_ = nullptr;
  FlowTopologyStamp topology_{};
  FlowPoint entry_;
  friend class RecoveryTopology;
  Adjacency adjacency_;
};
// An immutable conservative topology. Reuse is structural only: no
// initialization, binding or exception proof is stored with the adjacency.
class RecoveryTopology {
 public:
  void Capture(const RecoveryFlow&, const FlowDominance&, const FlowReachability&);
  [[nodiscard]] bool Matches(const RecoveryFlow&) const;
  [[nodiscard]] const analysis::DominatorTree& Order() const { return order_; }
  [[nodiscard]] const std::vector<SoleFlowEdge>& Incoming() const { return incoming_; }
 private:
  struct Heads { FlowLink incoming, outgoing; };
  FlowPoint entry_;
  std::vector<Heads> heads_;
  std::vector<FlowEdge> edges_;
  analysis::DominatorTree order_;
  std::vector<SoleFlowEdge> incoming_;
};
struct FlowInitializationId {std::uint32_t value;auto operator<=>(const FlowInitializationId&)const=default;};
enum class FlowInitializationValue : std::uint8_t {kUninitialized,kInitialized};
using FlowInitializationInput=std::variant<FlowInitializationValue,FlowInitializationId>;
struct FlowInitializationClause {
  FlowInitializationId target;
  FlowInitializationInput input;
  std::optional<std::size_t> completion;
};
// Shared reset-aware equations. Completion indices refer to this unchanged
// conservative graph; consumers may activate them, never infer lexical facts
// again from statement shapes. Observations follow the owner's reference order.
struct FlowInitializationProgram {
  const RecoveryFlow* owner=nullptr;
  FlowTopologyStamp topology{};
  std::size_t events=0,completions=0,states=0;
  std::vector<FlowInitializationClause> clauses;
  std::vector<FlowInitializationInput> observations;
  FlowReachability reachability;
};
// Placement queries only need declaration anchors and conservative dominance.
struct FlowInitializationOrder {
  FlowDominance order;
  std::vector<std::optional<FlowPoint>> declarations;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return order.tree.nodes.capacity()*sizeof(analysis::DominatorNode)+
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
    if(!order.tree.nodes[occurrence.value].begin)return true;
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
    RecoveryTopology* topology = nullptr, FlowDominanceCache* local = nullptr);
}
#endif
