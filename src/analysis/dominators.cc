// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/dominators.h"
#include "abcd/analysis/exception_flow.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

#include "dominator_builder.h"
#include "exception_dominance.h"
#include "value_flow.h"

namespace abcd::analysis {
namespace {
using detail::DominatorBuilder;
using detail::ExceptionAdjacency;
using detail::kAbsent;

struct NormalAdjacency {
  const NormalFlow& graph;
  std::size_t Size() const {return graph.blocks.size();}
  bool Valid(std::size_t node) const {return graph.blocks[node].successor_count<=graph.blocks[node].successors.size();}
  std::size_t Count(std::size_t node) const {return graph.blocks[node].successor_count;}
  BlockId Target(std::size_t node,std::size_t edge) const {return graph.blocks[node].successors[edge].target;}
};
struct ValueAdjacency {
  const ValueProgram& graph;
  std::size_t Size() const { return graph.blocks.size(); }
  bool Valid(std::size_t node) const {
    const auto& block = graph.blocks[node];
    const std::size_t first = block.first_edge.value;
    if (first > graph.edges.size() || block.edge_count > graph.edges.size() - first ||
        (!node && first != 0))
      return false;
    const auto end = first + block.edge_count;
    if (end != (node + 1 == graph.blocks.size() ? graph.edges.size() :
                                                   graph.blocks[node + 1].first_edge.value))
      return false;
    return true;
  }
  bool ValidEdge(std::size_t node, std::size_t edge) const {
    return graph.edges[graph.blocks[node].first_edge.value + edge].source.value == node;
  }
  std::size_t Count(std::size_t node) const { return graph.blocks[node].edge_count; }
  BlockId Target(std::size_t node, std::size_t edge) const {
    return {graph.edges[graph.blocks[node].first_edge.value + edge].target.value};
  }
};
struct CompletionAdjacency {
  DominatorAdjacency graph;
  std::size_t Size() const {return graph.offsets.empty()?0:graph.offsets.size()-1;}
  bool Valid(std::size_t node) const {
    return graph.offsets.front()==0 && graph.offsets.back()==graph.successors.size() &&
        graph.offsets[node]<=graph.offsets[node+1] && graph.offsets[node+1]<=graph.successors.size();
  }
  std::size_t Count(std::size_t node) const {return graph.offsets[node+1]-graph.offsets[node];}
  BlockId Target(std::size_t node,std::size_t edge) const {return graph.successors[graph.offsets[node]+edge];}
};
struct GroupedArcAdjacency {
  std::span<const std::uint32_t> offsets;
  std::span<const std::pair<BlockId, BlockId>> arcs;
  std::size_t Size() const { return offsets.empty() ? 0 : offsets.size()-1; }
  bool Valid(std::size_t node) const {
    return offsets.front() == 0 && offsets.back() == arcs.size() &&
        offsets[node] <= offsets[node+1] && offsets[node+1] <= arcs.size();
  }
  std::size_t Count(std::size_t node) const { return offsets[node+1]-offsets[node]; }
  bool ValidEdge(std::size_t node, std::size_t edge) const {
    return arcs[offsets[node]+edge].first.value == node;
  }
  BlockId Target(std::size_t node, std::size_t edge) const {
    return arcs[offsets[node]+edge].second;
  }
};
template<class Adjacency>
DominatorResult BuildPostdominators(Adjacency original, DominatorBudget budget) try {
  const auto blocks = original.Size();
  if (blocks >= kAbsent - 1) return DominatorError::kResourceLimit;
  std::uint64_t work = 0;
  const auto step = [&](std::size_t amount = 1) {
    if (budget.work && amount > *budget.work - work) throw DominatorError::kWorkLimit;
    work += amount;
  };
  std::size_t charged = 0, peak = 0;
  const auto size = [&]<class Item>(std::vector<Item>& data, std::size_t count) {
    if (count > (budget.bytes - charged) / sizeof(Item)) throw DominatorError::kResourceLimit;
    step(count);
    data.resize(count);
    if (data.capacity() > (budget.bytes - charged) / sizeof(Item)) throw DominatorError::kResourceLimit;
    charged += data.capacity() * sizeof(Item);
    peak = std::max(peak, charged);
  };
  std::vector<std::uint32_t> offsets;
  std::vector<BlockId> predecessors;
  {
    std::vector<std::uint32_t> cursor;
    detail::IndexDominatorPredecessors(original, true, size, [&] { step(); },
                                     offsets, predecessors, cursor);
    charged -= cursor.capacity() * sizeof(std::uint32_t);
  }
  DominatorBudget allowance{budget.bytes - charged, budget.work};
  if (allowance.work) *allowance.work -= work;
  auto result = DominatorBuilder(detail::TransposedDominatorAdjacency<Adjacency>{original, {offsets, predecessors}},
      {static_cast<std::uint32_t>(blocks)}, allowance).Build();
  if (auto* tree = std::get_if<DominatorTree>(&result)) {
    tree->work.steps += work;
    tree->work.allocated_bytes = std::max(peak, charged + tree->work.allocated_bytes);
  }
  return result;
} catch (DominatorError error) { return error; }
  catch (const std::bad_alloc&) { return DominatorError::kResourceLimit; }
  catch (const std::length_error&) { return DominatorError::kResourceLimit; }
}  // namespace

bool DominatorTree::Dominates(BlockId ancestor, BlockId descendant) const {
  if (ancestor.value >= nodes.size() || descendant.value >= nodes.size())
    return false;
  const auto& a = nodes[ancestor.value];
  const auto& b = nodes[descendant.value];
  return a.begin != 0 && b.begin != 0 && a.begin <= b.begin && b.begin < a.end;
}

DominatorResult BuildNormalDominators(const NormalFlow& graph, BlockId entry,
                                      DominatorBudget budget) {
  try {
    return DominatorBuilder(NormalAdjacency{graph}, entry, budget).Build();
  } catch (DominatorError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return DominatorError::kResourceLimit;
  }
}
DominatorResult BuildValueDominators(const ValueProgram& graph, BlockId entry,
                                     DominatorBudget budget) {
  try {
    return DominatorBuilder(ValueAdjacency{graph}, entry, budget).Build();
  } catch (DominatorError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return DominatorError::kResourceLimit;
  }
}
DominatorResult BuildDominators(DominatorAdjacency graph,BlockId entry,DominatorBudget budget) {
  try {return DominatorBuilder(CompletionAdjacency{graph},entry,budget).Build();}
  catch(DominatorError error){return error;}
  catch(const std::bad_alloc&){return DominatorError::kResourceLimit;}
}
DominatorResult BuildExceptionDominators(const ExceptionFlow& graph, BlockId entry,
                                         DominatorBudget budget) try {
  return DominatorBuilder(ExceptionAdjacency{graph}, entry, budget).Build();
} catch(DominatorError error) { return error; }
  catch(const std::bad_alloc&) { return DominatorError::kResourceLimit; }
DominatorResult detail::BuildExceptionDominatorsWithIncoming(const ExceptionFlow& graph,
    std::span<const std::uint32_t> offsets, std::span<const CompletionEdge> edges,
    DominatorBudget budget) try {
  struct IndexedException : ExceptionAdjacency {
    std::span<const std::uint32_t> offsets;
    std::span<const CompletionEdge> edges;
    std::size_t PredecessorCount(std::uint32_t node) const {
      return offsets[node + 1] - offsets[node];
    }
    std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
      return edges[offsets[node] + ordinal].source.value;
    }
  };
  return DominatorBuilder(IndexedException{{graph}, offsets, edges}, {}, budget).Build();
} catch (DominatorError error) { return error; }
  catch (const std::bad_alloc&) { return DominatorError::kResourceLimit; }
DominatorResult BuildGroupedArcDominators(std::span<const std::uint32_t> offsets,
    std::span<const std::pair<BlockId, BlockId>> arcs, BlockId entry, DominatorBudget budget) try {
  return DominatorBuilder(GroupedArcAdjacency{offsets, arcs}, entry, budget).Build();
} catch(DominatorError error) { return error; }
  catch(const std::bad_alloc&) { return DominatorError::kResourceLimit; }
DominatorResult BuildNormalPostdominators(const NormalFlow& graph, DominatorBudget budget) {
  return BuildPostdominators(NormalAdjacency{graph}, budget);
}
DominatorResult BuildValuePostdominators(const ValueProgram& graph, DominatorBudget budget) {
  return BuildPostdominators(ValueAdjacency{graph}, budget);
}

bool EdgeDominance::Dominates(const DominatorTree& tree, DominatorEdge edge,
                              BlockId target, BlockId descendant) const {
  return target.value < entry_edges.size() && entry_edges[target.value] == edge &&
         tree.Dominates(target, descendant);
}

namespace {
template<class Adjacency>
std::variant<EdgeDominance, DominatorError> IndexEdgeDominance(
    Adjacency adjacency, const DominatorTree& tree, BlockId entry,
    DominatorBudget budget) try {
  const auto count = adjacency.Size();
  if (count == 0) return DominatorError::kEmptyGraph;
  if (count >= kAbsent)
    return DominatorError::kResourceLimit;
  if (entry.value >= count || tree.nodes.size() != count ||
      !tree.nodes[entry.value].begin || tree.nodes[entry.value].parent)
    return DominatorError::kInvalidEntry;
  EdgeDominance index;
  const auto step = [&](std::uint64_t work) {
    if (budget.work && work > *budget.work - index.work)
      throw DominatorError::kWorkLimit;
    index.work += work;
  };
  std::vector<std::uint8_t> multiple;
  const auto allocate = [&]<class Item>(std::vector<Item>& storage) {
    if (count > storage.max_size() || count > budget.bytes / sizeof(Item))
      throw DominatorError::kResourceLimit;
    step(count);
    storage.resize(count);
    if (storage.capacity() > budget.bytes / sizeof(Item))
      throw DominatorError::kResourceLimit;
    const auto bytes = storage.capacity() * sizeof(Item);
    budget.bytes -= bytes;
    index.allocated_bytes += bytes;
  };
  allocate(index.entry_edges);
  allocate(multiple);
  // The first visit to a block uses an incoming edge whose source is reachable
  // without the block. Exactly one such edge can dominate the block and its
  // descendants. Other incoming edges only return from inside its subtree.
  for (std::uint32_t from = 0; from < count; ++from) {
    step(1);
    if (!adjacency.Valid(from)) return DominatorError::kInvalidEdge;
    for (std::uint32_t e = 0; e < adjacency.Count(from); ++e) {
      step(1);
      if constexpr (requires { adjacency.ValidEdge(from, e); })
        if (!adjacency.ValidEdge(from, e)) return DominatorError::kInvalidEdge;
      const auto target = adjacency.Target(from, e);
      if (target.value >= count) return DominatorError::kInvalidEdge;
      if (!tree.nodes[from].begin || target == entry ||
          tree.Dominates(target, {from}) || multiple[target.value])
        continue;
      auto& candidate = index.entry_edges[target.value];
      if (candidate) {
        candidate.reset();
        multiple[target.value] = true;
      } else {
        candidate = DominatorEdge{{from}, e};
      }
    }
  }
  return index;
} catch (DominatorError error) { return error; }
catch (const std::bad_alloc&) { return DominatorError::kResourceLimit; }
}  // namespace
std::variant<EdgeDominance, DominatorError> BuildEdgeDominance(
    DominatorAdjacency graph, const DominatorTree& tree, BlockId entry, DominatorBudget budget) {
  if (graph.successors.size() >= kAbsent) return DominatorError::kResourceLimit;
  return IndexEdgeDominance(CompletionAdjacency{graph}, tree, entry, budget);
}
std::variant<EdgeDominance, DominatorError> BuildValueEdgeDominance(
    const ValueProgram& graph, const DominatorTree& tree, BlockId entry, DominatorBudget budget) {
  if (graph.edges.size() >= kAbsent) return DominatorError::kResourceLimit;
  return IndexEdgeDominance(ValueAdjacency{graph}, tree, entry, budget);
}
std::variant<EdgeDominance, DominatorError> BuildExceptionEdgeDominance(
    const ExceptionFlow& graph, const DominatorTree& tree, BlockId entry, DominatorBudget budget) {
  return IndexEdgeDominance(ExceptionAdjacency{graph}, tree, entry, budget);
}
}  // namespace abcd::analysis
