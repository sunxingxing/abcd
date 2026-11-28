#include "flow_dominance.h"
#include "tree_checks.h"
#include "recovery_scratch.h"
#include <limits>
#include <stdexcept>
namespace abcd::source {
std::variant<FlowDominance,TreeStructureError> AnalyzeFlowDominance(
    const RecoveryFlow& flow,analysis::SemanticBudget allowance) {
  try {
    TreeCheckBudget budget(allowance);
    constexpr auto limit=std::numeric_limits<std::uint32_t>::max();
    RequireTree(flow.events.size()<limit && flow.edges.size()<limit,TreeStructureError::kResourceLimit);
    std::vector<std::uint32_t> offsets;
    std::vector<analysis::BlockId> successors;
    budget.Array(offsets,flow.events.size()+1);budget.Array(successors,flow.edges.size());
    std::size_t count=0;
    for(std::size_t i=0;i<flow.events.size();++i) {
      budget.Step();offsets[i]=static_cast<std::uint32_t>(count);
      for(auto edge=flow.events[i].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        budget.Step();RequireTree(count<successors.size(),TreeStructureError::kTarget);
        successors[count++]={flow.edges[*edge].to.value};
      }
    }
    offsets.back()=static_cast<std::uint32_t>(count);successors.resize(count);
    const auto remaining=budget.Remaining();
    auto analyzed=analysis::BuildDominators({offsets,successors},{flow.entry.value},{remaining.bytes,remaining.work});
    if(const auto* error=std::get_if<analysis::DominatorError>(&analyzed)) {
      switch(*error) {
        case analysis::DominatorError::kEmptyGraph: case analysis::DominatorError::kInvalidEntry:
        case analysis::DominatorError::kInvalidEdge: return TreeStructureError::kTarget;
        case analysis::DominatorError::kWorkLimit:return TreeStructureError::kWorkLimit;
        case analysis::DominatorError::kResourceLimit:return TreeStructureError::kResourceLimit;
      }
    }
    auto tree=std::get<analysis::DominatorTree>(std::move(analyzed));
    budget.Admit(tree.work.allocated_bytes,1);budget.Step(tree.work.steps);
    return FlowDominance{std::move(tree),budget.Bytes(),budget.Work(),&flow};
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
bool HasReferenceBypassing(const RecoveryFlow& flow, SymbolId binding,
    FlowPoint commit, TreeCheckBudget& budget) {
  const auto size = flow.events.size();
  RequireTree(flow.entry.value < size && commit.value < size, TreeStructureError::kTarget);
  if (flow.entry == commit) return false;
  enum class Visit : std::uint8_t { kUnseen, kSeen, kReference };
  RecoveryScratch memory(budget);
  std::pmr::vector<Visit> visited(&memory);
  std::pmr::vector<FlowPoint> pending(&memory);
  budget.Step(size);
  visited.resize(size);
  for (const auto& reference : flow.references) {
    budget.Step();
    if (reference.binding != binding) continue;
    RequireTree(reference.point.value < size, TreeStructureError::kTarget);
    visited[reference.point.value] = Visit::kReference;
  }
  const auto reach = [&](FlowPoint point) {
    auto& flag = visited[point.value];
    if (point == commit || flag == Visit::kSeen) return false;
    if (flag == Visit::kReference) return true;
    flag = Visit::kSeen;
    pending.push_back(point);
    return false;
  };
  if (reach(flow.entry)) return true;
  while (!pending.empty()) {
    budget.Step();
    const auto point = pending.back();
    pending.pop_back();
    for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
      budget.Step();
      const auto target = flow.edges[*edge].to;
      RequireTree(target.value < size, TreeStructureError::kTarget);
      if (reach(target)) return true;
    }
  }
  return false;
}

FlowReachability FlowReachability::FromDominance(const RecoveryFlow& flow,
    const FlowDominance& dominance, std::vector<SoleFlowEdge>&& incoming, TreeCheckBudget& budget) {
  RequireTree(dominance.owner == &flow && dominance.tree.nodes.size() == flow.events.size() &&
      incoming.size() == flow.events.size(),
              TreeStructureError::kOwnership);
  FlowReachability result;
  result.owner_ = &flow;
  result.edges_ = flow.edges.size();
  result.entry_ = flow.entry;
  auto& points = result.adjacency_.points;
  budget.Array(points, flow.events.size());
  budget.Step(flow.events.size());
  for (std::size_t i = 0; i < points.size(); ++i)
    points[i] = dominance.tree.nodes[i].begin != 0;
  result.adjacency_.incoming = std::move(incoming);
  return result;
}
FlowReachability::Adjacency FlowReachability::Take(const RecoveryFlow& flow) {
  RequireTree(owner_ == &flow && edges_ == flow.edges.size() && entry_ == flow.entry &&
      adjacency_.points.size() == flow.events.size(), TreeStructureError::kOwnership);
  owner_ = nullptr;
  return std::move(adjacency_);
}

}
