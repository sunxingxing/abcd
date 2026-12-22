// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "loop_forest.h"

#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

#include "../analysis/dominator_builder.h"
#include "../analysis/method_analysis_context.h"

namespace abcd::source {
namespace {
using Error = LoopError;
void Require(bool condition, Error error) { if (!condition) throw error; }

// Natural-loop discovery already owns the incoming arc index. Dominance
// sees the same arcs and the virtual-entry chain without copying either.
struct LoopAdjacency {
  ControlGraphView graph;
  std::span<const ControlNodeId> entries;
  std::span<const std::uint32_t> offsets, root_of;
  std::span<const ControlArcId> incoming;

  std::size_t Size() const { return graph.NodeCount() + (root_of.empty() ? 0 : entries.size()); }
  bool Valid(std::uint32_t) const { return true; }  // Checked while indexing.
  std::size_t Count(std::uint32_t node) const {
    return node < graph.NodeCount() ? graph.Node({node}).arc_count : 1 + (node + 1 < Size());
  }
  analysis::BlockId Target(std::uint32_t node, std::size_t ordinal) const {
    if (node >= graph.NodeCount())
      return {ordinal == 0 ? entries[node - graph.NodeCount()].value : node + 1};
    return {graph.Arc({graph.Node({node}).first_arc.value + static_cast<std::uint32_t>(ordinal)}).target.value};
  }
  std::size_t PredecessorCount(std::uint32_t node) const {
    if (node >= graph.NodeCount()) return node > graph.NodeCount();
    return offsets[node + 1] - offsets[node] +
        (!root_of.empty() && root_of[node] != analysis::detail::kAbsent);
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    if (node >= graph.NodeCount()) return node - 1;
    const auto position = offsets[node] + ordinal;
    return position < offsets[node + 1] ? graph.Arc(incoming[position]).source.value : root_of[node];
  }
};

class LoopBuilder {
 public:
  LoopBuilder(ControlGraphView graph, std::span<const ControlNodeId> entries)
      : graph_(graph), entries_(entries) {}
  LoopForest Build(analysis::DominatorTree* dominance,
                   const analysis::DominatorTree* execution_dominance = nullptr) {
    Require(graph_.NodeCount() != 0 && graph_.NodeCount() < std::numeric_limits<std::uint32_t>::max() &&
        graph_.ArcCount() < std::numeric_limits<std::uint32_t>::max(), Error::kInvalidGraph);
    Require(execution_dominance ?
        entries_.empty() && execution_dominance->nodes.size() == graph_.NodeCount() &&
            execution_dominance->nodes.front().begin == 1 :
        !entries_.empty() && entries_.size() <= graph_.NodeCount(), Error::kInvalidGraph);
    Index();
    if (!execution_dominance) {
      auto dominated = [&]() -> analysis::DominatorResult {
        try {
          return analysis::detail::DominatorBuilder(
              LoopAdjacency{graph_, entries_, offsets_, root_of_, predecessors_}, dominance_entry_).Build();
        } catch (analysis::DominatorError error) {
          return error;
        }
      }();
      if (const auto* error = std::get_if<analysis::DominatorError>(&dominated)) {
        if (*error == analysis::DominatorError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == analysis::DominatorError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kInvalidGraph;
      }
      dominators_ = std::get<analysis::DominatorTree>(std::move(dominated));
    }
    const auto& tree = execution_dominance ? *execution_dominance : dominators_;
    const auto count = graph_.NodeCount();
    order_.resize(tree.nodes.size());
    result_.owners.resize(count);
    result_.backedges.resize(graph_.ArcCount());
    std::size_t unreachable = 0;
    for (std::size_t i = 0; i < tree.nodes.size(); ++i) {
      const auto stamp = tree.nodes[i].begin;
      if (stamp == 0) {
        Require(execution_dominance, Error::kUnreachable);
        ++unreachable;
        continue;
      }
      Require(stamp <= tree.nodes.size(), Error::kInvalidGraph);
      order_[stamp - 1] = {static_cast<std::uint32_t>(i)};
    }
    order_.resize(order_.size() - unreachable);
    Discover(tree);
    // Reverse dominance order is dead. Reuse its storage for the
    // persistent DAG order, stripping any synthetic entry slots.
    result_.forward_order = std::move(order_);
    result_.forward_order.resize(count);
    ForwardOrder();
    result_.revision = graph_.Revision();
    result_.cfg_revision = graph_.CfgRevision();
    result_.view = graph_.Kind();
    if (dominance) *dominance = std::move(dominators_);
    return std::move(result_);
  }

 private:
  void Index() {
    const auto count = graph_.NodeCount();
    const auto extra = entries_.size() > 1 ? entries_.size() : 0;
    Require(extra <= std::numeric_limits<std::uint32_t>::max() - count, Error::kResourceLimit);
    offsets_.resize(count + 1);
    predecessors_.resize(graph_.ArcCount());
    indegree_.resize(count);
    std::size_t next = 0;
    for (std::size_t b = 0; b < count; ++b) {
      const auto block = graph_.Node({static_cast<std::uint32_t>(b)});
      Require(block.first_arc.value == next && block.arc_count <= analysis::kMaxNormalSuccessors &&
          block.arc_count <= graph_.ArcCount() - next, Error::kInvalidGraph);
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto edge = graph_.Arc({static_cast<std::uint32_t>(next++)});
        Require(edge.source.value == b && edge.successor == e && edge.target.value < count &&
            (edge.kind == analysis::FlowEdgeKind::kTaken || edge.kind == analysis::FlowEdgeKind::kFallthrough),
            Error::kInvalidGraph);
        ++indegree_[edge.target.value];
      }
    }
    Require(next == graph_.ArcCount(), Error::kInvalidGraph);
    if (entries_.size() == 1) {
      Require(entries_[0].value < count, Error::kInvalidGraph);
      dominance_entry_ = {entries_[0].value};
    } else if (extra) {
      root_of_.resize(count);
      std::fill(root_of_.begin(), root_of_.end(), analysis::detail::kAbsent);
      dominance_entry_ = {static_cast<std::uint32_t>(count)};
      for (std::size_t i = 0; i < entries_.size(); ++i) {
        const auto entry = entries_[i].value;
        Require(entry < count && root_of_[entry] == analysis::detail::kAbsent, Error::kInvalidGraph);
        root_of_[entry] = static_cast<std::uint32_t>(count + i);
      }
    }
    for (std::size_t b = 0; b < count; ++b) {
      offsets_[b + 1] = offsets_[b] + indegree_[b]; indegree_[b] = 0;
    }
    for (std::size_t e = 0; e < graph_.ArcCount(); ++e) {
      const auto target = graph_.Arc({static_cast<std::uint32_t>(e)}).target.value;
      predecessors_[offsets_[target] + indegree_[target]++] = {static_cast<std::uint32_t>(e)};
    }
  }
  LoopId Root(LoopId id) {
    auto root = id;
    while (sets_[root.value] != root) { root = sets_[root.value]; }
    while (sets_[id.value] != id) {
      const auto next = sets_[id.value]; sets_[id.value] = root; id = next;
    }
    return root;
  }
  void Attach(LoopId child, LoopId parent) {
    Require(!result_.loops[child.value].parent, Error::kIrreducible);
    result_.loops[child.value].parent = parent;
    auto a = Root(child);
    auto b = Root(parent);
    Require(a != b, Error::kIrreducible);
    // Union rank bounds depth; the label preserves the semantic outer loop
    // independently of which union-find root wins. Do not walk loop parents.
    if (ranks_[a.value] < ranks_[b.value]) std::swap(a, b);
    sets_[b.value] = a;
    if (ranks_[a.value] == ranks_[b.value]) ++ranks_[a.value];
    labels_[a.value] = parent;
  }
  void Push(ControlNodeId block) {
    Require(pending_count_ < pending_.size(), Error::kResourceLimit);
    pending_[pending_count_++] = block;
  }
  void Predecessors(ControlNodeId block) {
    for (auto p = offsets_[block.value]; p < offsets_[block.value + 1]; ++p) {
      Push(graph_.Arc(predecessors_[p]).source);
    }
  }
  void Discover(const analysis::DominatorTree& tree) {
    // Dominator reverse preorder processes nested headers before ancestors.
    // See loop-discovery.md for provenance and the compact ownership invariant.
    for (std::size_t ordinal = order_.size(); ordinal != 0; --ordinal) {
      const auto header = order_[ordinal - 1];
      if (header.value >= graph_.NodeCount()) continue;
      std::optional<LoopId> loop;
      for (auto p = offsets_[header.value]; p < offsets_[header.value + 1]; ++p) {
        const auto edge = predecessors_[p];
        const auto source = graph_.Arc(edge).source;
        if (!tree.Dominates({header.value}, {source.value})) continue;
        if (!loop) {
          if (result_.loops.empty()) {
            // Acyclic methods never need contraction or a reverse walk.
            sets_.resize(graph_.NodeCount());
            ranks_.resize(graph_.NodeCount());
            labels_.resize(graph_.NodeCount());
            // Each arc can seed a backedge and a predecessor expansion.
            Require(graph_.ArcCount() <= std::numeric_limits<std::size_t>::max()/2,
                    Error::kResourceLimit);
            pending_.resize(graph_.ArcCount()*2);
          }
          loop = LoopId{static_cast<std::uint32_t>(result_.loops.size())};
          const auto& dominance = tree.nodes[header.value];
          result_.loops.push_back({header, {}, dominance.begin, dominance.end});
          sets_[loop->value] = *loop; labels_[loop->value] = *loop;
          Require(!result_.owners[header.value], Error::kIrreducible);
          result_.owners[header.value] = *loop;
        }
        result_.backedges[edge.value] = *loop;
        // Each arc occurs exactly once in its target's predecessor slice.
        --indegree_[header.value];
        Push(source);
      }
      if (!loop) continue;
      while (pending_count_ != 0) {
        const auto block = pending_[--pending_count_];
        Require(tree.Dominates({header.value}, {block.value}), Error::kIrreducible);
        const auto owner = result_.owners[block.value];
        if (!owner) {
          result_.owners[block.value] = *loop;
          Predecessors(block);
        } else {
          const auto outer = labels_[Root(*owner).value];
          if (outer == *loop) continue;
          Attach(outer, *loop);
          Predecessors(result_.loops[outer.value].header);
        }
      }
    }
  }
  void ForwardOrder() {
    // Removing all and only dominance backedges must leave a DAG. Remaining
    // cycles are irreducible and cannot be given invented lexical loop owners.
    std::size_t ready = 0;
    for (std::size_t b = 0; b < graph_.NodeCount(); ++b) {
      if (indegree_[b] == 0) result_.forward_order[ready++] = {static_cast<std::uint32_t>(b)};
    }
    for (std::size_t i = 0; i < ready; ++i) {
      const auto block = graph_.Node(result_.forward_order[i]);
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto id = block.first_arc.value + e;
        if (result_.backedges[id]) continue;
        const auto target = graph_.Arc({id}).target;
        if (--indegree_[target.value] == 0) result_.forward_order[ready++] = target;
      }
    }
    Require(ready == graph_.NodeCount(), Error::kIrreducible);
  }
  ControlGraphView graph_;
  std::span<const ControlNodeId> entries_;
  LoopForest result_;
  analysis::BlockId dominance_entry_;
  analysis::DominatorTree dominators_;
  std::vector<std::uint32_t> offsets_, indegree_, ranks_, root_of_;
  std::vector<ControlArcId> predecessors_;
  std::vector<ControlNodeId> order_, pending_;
  std::vector<LoopId> sets_, labels_;
  std::size_t pending_count_ = 0;
};
std::variant<LoopForest, LoopError> DiscoverLoopForest(
    ControlGraphView graph, std::span<const ControlNodeId> entries,
    analysis::DominatorTree* dominance,
    const analysis::DominatorTree* execution_dominance) {
  try {
    return LoopBuilder(graph, entries).Build(dominance, execution_dominance);
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace

std::variant<LoopForest, LoopError> BuildLoopForest(
    const analysis::ValueProgram& graph) {
  // Only the ordinary graph at entry zero can borrow this proof.
  // Projected, multi-entry and phased callers keep their original domain.
  if (graph.phases.empty()) {
    try {
      if (const auto dom = analysis::MethodAnalysisContext::ShareNormalDominators(graph))
        return BuildLoopForestWithExecutionDominance(ControlGraphView{graph}, *dom);
    } catch (const std::bad_alloc&) { return LoopError::kResourceLimit; }
  }
  constexpr ControlNodeId entry{0};
  return BuildLoopForest(ControlGraphView{graph}, std::span{&entry, 1});
}
std::variant<LoopForest, LoopError> BuildLoopForest(
    ControlGraphView graph, std::span<const ControlNodeId> entries,
    analysis::DominatorTree* dominance) {
  return DiscoverLoopForest(graph, entries, dominance, nullptr);
}
std::variant<LoopForest, LoopError> BuildLoopForestWithExecutionDominance(
    ControlGraphView graph, const analysis::DominatorTree& execution_dominance) {
  return DiscoverLoopForest(graph, {}, nullptr, &execution_dominance);
}
}  // namespace abcd::source

namespace abcd::analysis {
class MethodAnalysisContext::NormalLoops final {
 public:
  explicit NormalLoops(source::LoopForest forest) : forest_(std::move(forest)) {}
  static std::variant<source::LoopDiscovery, source::LoopError> Discover(
      source::ControlGraphView view, std::span<const source::ControlNodeId> entries,
      DominatorTree* standalone) {
    const auto* graph = view.NormalSource();
    if (graph && graph->phases.empty() && entries.size() == 1 && entries.front().value == 0) {
      if (auto* scope = Match(*graph)) {
        if (!scope->normal_loops_) {
          // Both paths prove the entire entry-zero domain reachable.
          // A control-first build publishes only CFG facts. Value uses
          // and terminators are still checked by CheckNormalValueFlow.
          auto dom = ShareNormalDominators(*graph);
          DominatorTree local;
          auto found = dom ? source::BuildLoopForestWithExecutionDominance(view,*dom)
                           : source::BuildLoopForest(view,entries,&local);
          if (const auto* error = std::get_if<source::LoopError>(&found)) return *error;
          auto index = std::make_shared<const NormalLoops>(
              std::get<source::LoopForest>(std::move(found)));
          if (!dom) dom = std::make_shared<const DominatorTree>(std::move(local));
          scope->control_dominators_ = std::move(dom);
          scope->normal_loops_ = std::move(index);
        }
        return source::LoopDiscovery{{}, &scope->normal_loops_->forest_,
                                     scope->control_dominators_.get()};
      }
    }
    auto found = source::BuildLoopForest(view,entries,standalone);
    if (const auto* error = std::get_if<source::LoopError>(&found)) return *error;
    return source::LoopDiscovery{std::get<source::LoopForest>(std::move(found))};
  }
 private:
  source::LoopForest forest_;
};
}  // namespace abcd::analysis

namespace abcd::source {
std::variant<LoopDiscovery, LoopError> DiscoverControlLoops(
    ControlGraphView graph, std::span<const ControlNodeId> entries,
    analysis::DominatorTree* standalone_dominance) {
  try {
    return analysis::MethodAnalysisContext::NormalLoops::Discover(graph,entries,standalone_dominance);
  } catch (const std::bad_alloc&) { return LoopError::kResourceLimit; }
}
}  // namespace abcd::source
