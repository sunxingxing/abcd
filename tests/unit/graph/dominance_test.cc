// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>
#include <vector>

#include "abcd/graph/dominance_index.h"
#include "abcd/graph/ordered_region.h"
#include "abcd/graph/region_tree.h"
#include "abcd/graph/structural_recovery.h"

namespace {
using namespace abcd;
enum class Transfer { kFallthrough };
using Block = ir::BasicBlock<unsigned, Transfer>;
using Rows = std::array<unsigned, 4>;

// Independent vertex-deletion oracle. Exit is reachable only from a
// terminating block. A closed loop has no postdominators on this view.
unsigned Reach(const Rows& rows, unsigned from, unsigned omitted = 4) {
  unsigned seen = 1u << from;
  const unsigned allowed = ~(1u << omitted);
  seen &= allowed;
  for (unsigned round = 0; round < rows.size(); ++round)
    for (unsigned node = 0; node < rows.size(); ++node)
      if (seen & (1u << node)) seen |= rows[node] & allowed;
  return seen;
}

bool Matches(const graph::DominatorResult& result, const Rows& rows,
             unsigned entry, unsigned size) {
  auto* tree = std::get_if<graph::DominatorTree>(&result);
  if (!tree || tree->nodes.size() != size) return false;
  for (unsigned ancestor = 0; ancestor < size; ++ancestor) {
    const unsigned dominated =
        Reach(rows, entry) & ~Reach(rows, entry, ancestor);
    for (unsigned node = 0; node < size; ++node)
      if (tree->Dominates({ancestor}, {node}) != bool(dominated & (1u << node)))
        return false;
  }
  return true;
}

// Forward interpreter for all lexical edges, independent of reverse replay.
// Resolve only punctuation between real blocks. Every branch outcome is
// checked even on a cycle whose concrete executions may never terminate.
bool CheckTransitions(ir::ControlFlow<Block> flow,
                      std::span<const graph::StructuredBlock> plan) {
  using K = graph::Structure;
  std::vector<std::size_t> jump(plan.size()), loops, arms;
  std::vector<bool> seen(flow.Size());
  for (std::size_t i = 0; i < plan.size(); ++i) {
    switch (plan[i].kind) {
      case K::kLoop:
        loops.push_back(i);
        break;
      case K::kLoopEnd:
        if (loops.empty()) return false;
        jump[i] = loops.back() + 1;
        jump[loops.back()] = i + 1;
        loops.pop_back();
        break;
      case K::kLeave: {
        bool found = false;
        for (auto start : loops)
          if (plan[start].block == plan[i].block) {
            jump[i] = start;
            found = true;
          }
        if (!found || jump[i] == loops.back()) return false;
        break;
      }
      case K::kBreak:
      case K::kContinue:
        if (loops.empty()) return false;
        jump[i] = loops.back();
        break;
      case K::kIfTaken:
      case K::kIfFallthrough:
        arms.push_back(i);
        break;
      case K::kElse:
      case K::kEnd:
        if (arms.empty()) return false;
        jump[arms.back()] = i + 1;
        arms.pop_back();
        if (plan[i].kind == K::kElse) arms.push_back(i);
        break;
      case K::kSequence:
        break;
    }
  }
  if (!loops.empty() || !arms.empty()) return false;
  auto next = [&](std::size_t at) {
    std::vector<bool> visited(plan.size());
    while (at < plan.size() && !visited[at]) {
      visited[at] = true;
      switch (plan[at].kind) {
        case K::kLoop:
        case K::kEnd:
          ++at;
          break;
        case K::kLoopEnd:
        case K::kElse:
          at = jump[at];
          break;
        case K::kContinue:
          at = jump[at] + 1;
          break;
        case K::kLeave:
        case K::kBreak:
          at = jump[jump[at]];
          break;
        default:
          return plan[at].block;
      }
    }
    return UINT32_MAX;
  };
  if (next(0) != 0) return false;
  for (std::size_t i = 0; i < plan.size(); ++i) {
    const auto [kind, id] = plan[i];
    if (kind != K::kSequence && kind != K::kIfTaken &&
        kind != K::kIfFallthrough)
      continue;
    if (id >= flow.Size() || seen[id]) return false;
    seen[id] = true;
    for (unsigned e = 0; e < flow.Count(id); ++e) {
      const bool skip =
          (kind == K::kIfTaken && e == 1) || (kind == K::kIfFallthrough && !e);
      if (next(skip ? jump[i] : i + 1) != flow.Target(id, e).value)
        return false;
    }
  }
  for (bool owned : seen)
    if (!owned) return false;
  return true;
}

auto RecoverLoops(ir::ControlFlow<Block> flow) {
  const auto dom = graph::DominatorBuilder(flow, ir::BlockId{}).Build();
  const auto post = graph::BuildPostdominators(flow);
  std::vector<std::uint32_t> offsets;
  std::vector<ir::BlockId> incoming;
  graph::IndexDominatorPredecessors(flow, true, offsets, incoming);
  return graph::RecoverStructured(flow, std::get<graph::DominatorTree>(dom),
                                  std::get<graph::DominatorTree>(post),
                                  {offsets, incoming});
}

bool CheckLoops() {
  using K = graph::Structure;
  std::array<Block, 6> blocks{};
  auto branch = [&](unsigned node, unsigned a, unsigned b) {
    blocks[node].successor_count = 2;
    blocks[node].successors[0] = {{a}, ir::FlowEdgeKind::kTaken};
    blocks[node].successors[1] = {{b}, ir::FlowEdgeKind::kFallthrough};
  };
  branch(0, 5, 1);
  branch(1, 4, 2);
  branch(2, 1, 3);
  branch(3, 1, 4);
  blocks[4].successor_count = 1;
  blocks[4].successors[0].target = {0};
  const ir::ControlFlow<Block> flow{blocks};
  auto plan = RecoverLoops(flow);
  if (plan.empty() || !CheckTransitions(flow, plan)) return false;
  unsigned loops = 0, breaks = 0, continues = 0;
  for (auto& action : plan) {
    if (action.kind == K::kLoop) ++loops;
    if (action.kind != K::kBreak && action.kind != K::kContinue) continue;
    const auto original = action;
    if (action.kind == K::kBreak)
      ++breaks;
    else
      ++continues;
    action.kind = action.kind == K::kBreak ? K::kContinue : K::kBreak;
    if (graph::VerifyStructure(flow, plan)) return false;
    action = original;
    action.block = UINT32_MAX;
    if (graph::VerifyStructure(flow, plan)) return false;
    action = original;
  }
  if (loops != 2 || breaks != 3 || continues != 3) return false;
  // A second exit goes straight to the outer continuation. It cannot
  // execute block 4, which is required on the normal inner exit.
  branch(3, 1, 5);
  plan = RecoverLoops(flow);
  if (plan.empty() || !CheckTransitions(flow, plan)) return false;
  unsigned leaves = 0;
  for (auto& action : plan) {
    if (action.kind != K::kLeave) continue;
    if (action.block != 0) return false;
    ++leaves;
    const auto original = action;
    action = {K::kBreak, 1};
    if (graph::VerifyStructure(flow, plan) || CheckTransitions(flow, plan))
      return false;
    action = {K::kLeave, 1};
    if (graph::VerifyStructure(flow, plan)) return false;
    action = {K::kLeave, 4};
    if (graph::VerifyStructure(flow, plan)) return false;
    action = original;
  }
  if (leaves != 1) return false;
  branch(3, 1, 4);
  branch(0, 2, 1);
  branch(4, 0, 5);  // Second entry into the inner cycle.
  return RecoverLoops(flow).empty();
}

static_assert(graph::DominatorRows<ir::ControlFlow<Block>>);
static_assert(!graph::DominatorRows<Rows>);

bool CheckIndex(ir::ControlFlow<Block> view, const Rows& forward) {
  // Rebuild in dirty storage, including same-sized rebuilds and toggling
  // the virtual exit. Preserve duplicates and order, not just reachability.
  std::vector<std::uint32_t> offsets(view.Size() + 2, 17);
  std::vector<ir::BlockId> incoming(8, {42});
  for (bool exit : {true, true, false, true}) {
    graph::IndexDominatorPredecessors(view, exit, offsets, incoming);
    if (offsets.size() != view.Size() + 1 + exit || offsets.front())
      return false;
    std::size_t at = 0;
    for (unsigned to = 0; to < view.Size() + exit; ++to) {
      for (unsigned from = 0; from < view.Size(); ++from) {
        auto count = view.Count(from);
        for (unsigned edge = 0; edge < (count ? count : 1); ++edge) {
          auto target = count ? view.Target(from, edge).value : view.Size();
          if (target != to) continue;
          if (at >= incoming.size() || incoming[at++].value != from)
            return false;
        }
      }
      if (offsets[to + 1] != at) return false;
    }
    if (at != incoming.size()) return false;
    const graph::IndexedDominatorAdjacency<ir::ControlFlow<Block>> indexed{
        view, {offsets, incoming}};
    for (unsigned entry = 0; entry < view.Size(); ++entry)
      if (!Matches(graph::DominatorBuilder(indexed, ir::BlockId{entry}).Build(),
                   forward, entry, 3))
        return false;
  }
  return true;
}

bool Check(unsigned code) {
  std::array<Block, 3> blocks{};
  const ir::ControlFlow<Block> view{blocks};
  Rows forward{}, reverse{};
  for (unsigned node = 0; node < blocks.size(); ++node, code /= 13) {
    auto& block = blocks[node];
    unsigned row = code % 13;
    if (!row) {
      reverse[3] |= 1u << node;
      continue;
    }
    block.successor_count = row <= 3 ? 1 : 2;
    row -= block.successor_count == 1 ? 1 : 4;
    for (unsigned edge = 0; edge < block.successor_count; ++edge, row /= 3) {
      const unsigned target = row % 3;
      const auto kind =
          edge ? ir::FlowEdgeKind::kFallthrough : ir::FlowEdgeKind::kTaken;
      block.successors[edge] = {{target}, kind};
      if (view.Edge({{node}, edge}).kind != kind) return false;
      forward[node] |= 1u << target;
      reverse[target] |= 1u << node;
    }
  }
  if (!CheckIndex(view,forward)) return false;
  // A synthetic entry is never a predecessor of the synthetic exit.
  // Duplicate roots remain independent edges in the forward view.
  const std::array<ir::BlockId, 3> roots{{{0}, {2}, {0}}};
  auto multi = graph::BuildDominanceIndex(view, std::span{roots},
                                          graph::DominanceMode::kBoth);
  auto rooted = forward;
  rooted[3] = 5;
  if (!Matches(std::move(multi.forward), rooted, 3, 4) ||
      !Matches(std::move(multi.reverse), reverse, 3, 4))
    return false;
  auto single = graph::BuildDominanceIndex(view, ir::BlockId{1},
                                           graph::DominanceMode::kForward);
  if (!single.reverse.nodes.empty() || single.Incoming().offsets.size() != 4 ||
      !Matches(std::move(single.forward), forward, 1, 3))
    return false;
  for (unsigned entry = 0; entry < blocks.size(); ++entry)
    if (!Matches(graph::DominatorBuilder(view, ir::BlockId{entry}).Build(),
                 forward, entry, 3))
      return false;
  const auto post = graph::BuildPostdominators(view);
  if (!Matches(post, reverse, 3, 4)) return false;
  const auto reachable = Reach(forward, 0);
  bool cycle = false;
  for (unsigned from = 0; from < 3; ++from)
    if (reachable & (1u << from))
      for (unsigned to = 0; to < 3; ++to)
        if ((forward[from] & (1u << to)) && (Reach(forward, to) & (1u << from)))
          cycle = true;
  if (cycle) {
    const auto candidate = RecoverLoops(view);
    if (!candidate.empty() &&
        (reachable != 7 || !CheckTransitions(view, candidate)))
      return false;
  }
  if (cycle || reachable != 7) {
    const auto dom = graph::DominatorBuilder(view, ir::BlockId{}).Build();
    if (!graph::RecoverAcyclic(view, std::get<graph::DominatorTree>(dom),
                               std::get<graph::DominatorTree>(post))
             .empty())
      return false;
    if (!graph::IndexForwardRegions(view, std::get<graph::DominatorTree>(dom),
                                    std::get<graph::DominatorTree>(post))
             .empty())
      return false;
  }
  return true;
}
// Interpret the emitted scopes in forward order for every combination
// of test outcomes. Compare the full execution trace, not just the sink.
bool Trace(ir::ControlFlow<Block> flow,
           std::span<const graph::StructuredBlock> program) {
  using Action = graph::Structure;
  for (unsigned bits = 0; bits < (1u << flow.Size()); ++bits) {
    unsigned pc = 0;
    std::array<bool, 6> active{true};
    unsigned depth = 0;
    for (const auto& item : program) {
      if (item.kind == Action::kEnd) {
        if (!depth) return false;
        --depth;
        continue;
      }
      if (item.kind == Action::kElse) {
        if (!depth) return false;
        active[depth] = active[depth - 1] && !active[depth];
        continue;
      }
      const bool taken = bits & (1u << item.block);
      if (active[depth]) {
        if (pc != item.block) return false;
        if (!flow.Count(pc)) {
          pc = flow.Size();
          break;
        }
        pc = flow.Target(pc, flow.Count(pc) == 2 && !taken).value;
      }
      if (item.kind != Action::kSequence) {
        if (depth + 1 == active.size()) return false;
        active[depth + 1] =
            active[depth] && (taken == (item.kind == Action::kIfTaken));
        ++depth;
      }
    }
    if (pc != flow.Size()) return false;
  }
  return true;
}

// Enumerate ordered successor pairs (including duplicates), single arcs
// and sinks in every five-block forward projection. Removing a physical
// stop must disconnect every terminal. Removing its header must cut the
// stop off from the entry, independently of either immediate-parent tree.
bool CheckRegions(unsigned code) {
  std::array<Block, 5> blocks{};
  constexpr unsigned count = blocks.size();
  std::array<unsigned, count> edges{};
  unsigned sinks = 0;
  for (unsigned id = 0; id < count; ++id) {
    const unsigned choices = count - id - 1;
    const unsigned radix = 1 + choices + choices * choices;
    unsigned row = code % radix;
    code /= radix;
    if (row == 0) {
      sinks |= 1u << id;
      continue;
    }
    auto& block = blocks[id];
    block.successor_count = row <= choices ? 1 : 2;
    row -= block.successor_count == 1 ? 1 : choices + 1;
    for (unsigned e = 0; e < block.successor_count; ++e, row /= choices) {
      auto target = id + 1 + row % choices;
      block.successors[e].target = {target};
      block.successors[e].kind =
          e ? ir::FlowEdgeKind::kFallthrough : ir::FlowEdgeKind::kTaken;
      edges[id] |= 1u << target;
    }
  }
  const auto reach = [&](unsigned start, unsigned omit = 5) {
    unsigned seen = 1u << start;
    for (unsigned i = start; i < count; ++i)
      if (i != omit && (seen & (1u << i))) seen |= edges[i];
    return seen & ~(1u << omit);
  };
  const ir::ControlFlow<Block> flow{blocks};
  const auto forward = graph::DominatorBuilder(flow, ir::BlockId{}).Build();
  const auto reverse = graph::BuildPostdominators(flow);
  const auto sites =
      graph::IndexForwardRegions(flow, std::get<graph::DominatorTree>(forward),
                                 std::get<graph::DominatorTree>(reverse));
  const auto structure =
      graph::RecoverAcyclic(flow, std::get<graph::DominatorTree>(forward),
                            std::get<graph::DominatorTree>(reverse));
  if (reach(0) != (1u << count) - 1) return sites.empty() && structure.empty();
  if (!structure.empty() && !Trace(flow, structure)) return false;
  if (sites.size() != count) return false;
  std::array<unsigned, count> owners;
  owners.fill(count);
  for (unsigned id = 0; id < count; ++id) {
    if (sites[id].enclosing != owners[id]) return false;
    unsigned stop = id + 1;
    while (stop < count && (reach(id, stop) & sinks)) ++stop;
    const bool distinct = edges[id] & (edges[id] - 1);
    const bool opens =
        distinct && stop < count && !(reach(0, id) & (1u << stop));
    if (sites[id].opens_region != opens) return false;
    if (opens) {
      const auto inside = reach(id, stop);
      for (unsigned j = id + 1; j < count; ++j)
        if (inside & (1u << j)) owners[j] = id;
    }
  }
  // Renumber all non-entry blocks, including layouts in which a parent
  // follows its descendants. Compare against the vertex-deletion oracle
  // above, with the synthetic boundary mapped to itself.
  std::array<unsigned, count + 1> ids{0, 1, 2, 3, 4, count};
  do {
    std::array<Block, count> moved{};
    for (unsigned id = 0; id < count; ++id) {
      auto& block = moved[ids[id]];
      block = blocks[id];
      for (unsigned i = 0; i < block.successor_count; ++i) {
        auto& target = block.successors[i].target.value;
        target = ids[target];
      }
    }
    const ir::ControlFlow<Block> view{moved};
    const auto index = graph::BuildDominanceIndex(view, ir::BlockId{},
                                                  graph::DominanceMode::kBoth);
    const auto reordered = graph::IndexForwardRegions(view, index.forward, index.reverse);
    if (reordered.size() != count) return false;
    const auto program = graph::RecoverAcyclic(view, index.forward, index.reverse);
    if (!program.empty() && !Trace(view, program)) return false;
    for (unsigned id = 0; id < count; ++id) {
      const auto& site = reordered[ids[id]];
      if (site.enclosing != ids[owners[id]] ||
          site.opens_region != sites[id].opens_region)
        return false;
    }
  } while (std::next_permutation(ids.begin() + 1, ids.end() - 1));
  return true;
}

bool CheckReverseChain() {
  // The first physical child must wait for the entire descending chain.
  constexpr unsigned count = 65536;
  std::vector<Block> blocks(count);
  for (unsigned id = 0; id < count; ++id) {
    if (id == 1) continue;
    blocks[id].successor_count = 1;
    blocks[id].successors[0] = {{id ? id - 1 : count - 1}, ir::FlowEdgeKind::kTaken};
  }
  const ir::ControlFlow<Block> flow{blocks};
  auto index = graph::BuildDominanceIndex(flow, ir::BlockId{}, graph::DominanceMode::kBoth);
  const auto regions = [&] {
    return graph::IndexForwardRegions(flow, index.forward, index.reverse);
  };
  const auto sites = regions();
  if (sites.size() != count) return false;
  for (const auto& site : sites)
    if (site.enclosing != count || site.opens_region) return false;

  // A mismatched view must not turn a temporary link into a region owner.
  index.forward.nodes[2].parent = ir::BlockId{1};
  if (!regions().empty()) return false;
  index.forward.nodes[2].parent = ir::BlockId{3};
  blocks[2].successors[0].target = {count};
  return regions().empty();
}

bool CheckPredicateOwnership() {
  std::array<Block, 5> blocks{};
  blocks[0].successor_count = 1;
  blocks[0].successors[0] = {{1}, ir::FlowEdgeKind::kFallthrough};
  for (unsigned i : {1u, 2u}) {
    blocks[i].successor_count = 2;
    blocks[i].successors[0] = {{4}, ir::FlowEdgeKind::kTaken};
    blocks[i].successors[1] = {{i + 1}, ir::FlowEdgeKind::kFallthrough};
  }
  const ir::ControlFlow<Block> flow{blocks};
  auto term = [](unsigned i) {
    graph::SingleTests::Leaf leaf;
    if (i == 1) leaf.after = graph::Junction::kOr;
    return leaf;
  };
  auto recover = [&] {
    const auto dom = graph::DominatorBuilder(flow, ir::BlockId{}).Build();
    const auto post = graph::BuildPostdominators(flow);
    return graph::RecoverAcyclic(flow, std::get<graph::DominatorTree>(dom),
                                 std::get<graph::DominatorTree>(post), term);
  };
  auto plan = recover();
  if (plan.empty() || !graph::VerifyStructure(flow, plan, term)) return false;
  // The same pair of tests has acquired an independent entry into its
  // second leaf. Their local truth table alone no longer proves ownership.
  blocks[0].successor_count = 2;
  blocks[0].successors[1] = blocks[0].successors[0];
  blocks[0].successors[0] = {{2}, ir::FlowEdgeKind::kTaken};
  return recover().empty() && !graph::VerifyStructure(flow, plan, term);
}

bool CheckReplay() {
  std::array<Block, 4> blocks{};
  blocks[0].successor_count = 2;
  blocks[0].successors[0] = {{3}, ir::FlowEdgeKind::kTaken};
  blocks[0].successors[1] = {{1}, ir::FlowEdgeKind::kFallthrough};
  for (unsigned i : {1u, 3u}) {
    blocks[i].successor_count = 1;
    blocks[i].successors[0].target = {2};
  }
  const ir::ControlFlow<Block> flow{blocks};
  const auto dom = graph::DominatorBuilder(flow, ir::BlockId{}).Build();
  const auto post = graph::BuildPostdominators(flow);
  auto recover = [&] {
    return graph::RecoverAcyclic(flow, std::get<graph::DominatorTree>(dom),
                                 std::get<graph::DominatorTree>(post));
  };
  const auto plan = recover();
  if (plan.empty() || !Trace(flow, plan)) return false;
  auto broken = plan;
  broken[0].kind = graph::Structure::kIfTaken;
  if (graph::VerifyStructure(flow, broken)) return false;
  broken = plan;
  broken.pop_back();
  if (graph::VerifyStructure(flow, broken)) return false;
  broken = plan;
  broken.push_back(plan.back());
  if (graph::VerifyStructure(flow, broken)) return false;
  broken = plan;
  for (auto& step : broken)
    if (step.kind == graph::Structure::kElse) step.block = 3;
  if (graph::VerifyStructure(flow, broken)) return false;
  // A collapsed decision still owns two distinct physical outcomes.
  // Reusing the same endpoint must not hide a duplicate or swapped kind.
  blocks[1].successor_count = 2;
  blocks[1].successors[1] = blocks[1].successors[0];
  blocks[1].successors[0].kind = ir::FlowEdgeKind::kTaken;
  if (!graph::VerifyStructure(flow, plan)) return false;
  blocks[1].successors[1].kind = ir::FlowEdgeKind::kTaken;
  if (!recover().empty() || graph::VerifyStructure(flow, plan)) return false;
  blocks[1].successors[0].kind = ir::FlowEdgeKind::kFallthrough;
  if (!recover().empty() || graph::VerifyStructure(flow, plan)) return false;
  blocks[1].successor_count = 1;
  blocks[1].successors[0].kind = ir::FlowEdgeKind::kException;
  return recover().empty() && !graph::VerifyStructure(flow, plan);
}

bool CheckProjection() {
  // A branch may exit without storing a physical edge for its second arm.
  struct PartialExit : ir::ControlFlow<Block> {
    bool Exits(std::size_t node, std::size_t count) const {
      return node == 0 || count == 0;
    }
  };
  std::array<Block, 2> blocks{};
  blocks[0].successor_count = 1;
  blocks[0].successors[0] = {{1}, ir::FlowEdgeKind::kTaken};
  const PartialExit view{{blocks}};
  auto index = graph::BuildDominanceIndex(view, ir::BlockId{},
                                          graph::DominanceMode::kBoth);
  if (index.reverse.nodes[0].parent != ir::BlockId{2} ||
      index.reverse.Dominates({1}, {0}) ||
      index.Incoming().successors.size() != 3)
    return false;
  const auto rejects = [&](auto root, graph::DominatorError expected) {
    try {
      (void)graph::BuildDominanceIndex(view, root, graph::DominanceMode::kBoth);
    } catch (graph::DominatorError error) {
      return error == expected;
    }
    return false;
  };
  const std::array<ir::BlockId, 2> invalid{{{0}, {2}}};
  if (!rejects(std::span{invalid}, graph::DominatorError::kInvalidEntry) ||
      !rejects(std::span<const ir::BlockId>{},
               graph::DominatorError::kInvalidEntry) ||
      !rejects(ir::BlockId{2}, graph::DominatorError::kInvalidEntry))
    return false;
  blocks[0].successors[0] = {{2}, ir::FlowEdgeKind::kTaken};
  return rejects(ir::BlockId{}, graph::DominatorError::kInvalidEdge);
}

bool CheckOrderedGuards() {
  // Disjoint children, a child at the alternative header, a shared end
  // and a second enclosing region. Compare the compressed traversal to
  // walking every surviving arc separately for every arm.
  constexpr std::array<graph::OrderedGuard, 6> forest{{
      {2, 4, 4}, {4, 6, 6}, {8, 10, 10}, {7, 11, 14}, {1, 7, 14}, {0, 14, 14}}};
  for (std::size_t source = 0; source < 16; ++source) {
    for (std::size_t target = 0; target < 15; ++target) {
      for (unsigned mask = 0; mask < 8; ++mask) {
        const std::array<std::pair<std::size_t, std::size_t>, 3> arcs{{
            {source, target}, {1, 3}, {15, target}}};
        std::array<graph::EntryBounds, 15> incoming{};
        for (unsigned i = 0; i < arcs.size(); ++i)
          if (mask & (1u << i))
            incoming[arcs[i].second].Include({arcs[i].first, arcs[i].first});
        auto guards = forest;
        std::size_t seen = 0;
        bool valid = true;
        graph::RecheckOrderedGuards(guards, [&](auto id) { return incoming[id]; },
            [&](const graph::OrderedGuard& guard, bool left, bool right) {
              const auto& expected = forest[seen++];
              valid &= expected.first == guard.first && expected.split == guard.split &&
                       expected.end == guard.end;
              bool a = true, b = true;
              for (unsigned i = 0; i < arcs.size(); ++i) {
                if (!(mask & (1u << i))) continue;
                const auto [from, to] = arcs[i];
                if (guard.first < to && to < guard.split)
                  a &= from >= guard.first && from < guard.split &&
                       (guard.split == guard.end || from != guard.split - 1);
                if (guard.split < to && to < guard.end)
                  b &= from >= guard.split && from < guard.end;
              }
              valid &= left == a && right == b;
            });
        if (!valid || seen != forest.size()) return false;
      }
    }
  }
  // Nested guards must not repeatedly visit their child interiors.
  constexpr std::size_t depth = 16384;
  std::vector<graph::OrderedGuard> guards;
  for (std::size_t i = depth; i-- > 0;)
    guards.push_back({i, depth + 1, depth + 1});
  std::size_t reads = 0, blocked = 0;
  graph::RecheckOrderedGuards(guards, [&](std::size_t i) {
    ++reads;
    return i == depth ? graph::EntryBounds{depth + 1, depth + 1} : graph::EntryBounds{};
  }, [&](const auto&, bool left, bool) { blocked += !left; });
  return reads == depth && blocked == depth;
}

bool CheckBoundaries() {
  struct Parents {
    std::array<unsigned, 5> values;
    unsigned Parent(unsigned id) const { return values[id]; }
  };
  const Parents dom{{5, 0, 0, 0, 3}}, post{{3, 3, 3, 4, 5}};
  for (bool crossing : {false, true}) {
    std::array<graph::RegionSite, 5> sites{};
    graph::RegionTree regions(dom, post, sites);
    regions.Open(0, true);
    for (unsigned i = 0; i < sites.size(); ++i) regions.Attach(i);
    regions.ObserveArc(0, 1);
    regions.ObserveArc(0, 2);
    regions.ObserveArc(1, 3);
    regions.ObserveArc(2, 3);
    regions.ObserveArc(3, 4);
    regions.ObserveSite(2, false);
    if (regions.Join(0)) return false;
    if (crossing) regions.ObserveArc(1, 4);
    if (regions.Seal() == crossing || regions.LinearJoin(0)) return false;
    if ((regions.Join(0) == 3) == crossing) return false;
  }
  return true;
}
}  // namespace

int main() {
  if (!CheckReverseChain()) return 6;
  if (!CheckLoops()) return 5;
  if (!CheckBoundaries() || !CheckProjection() || !CheckOrderedGuards()) return 2;
  if (!CheckReplay() || !CheckPredicateOwnership()) return 4;
  for (unsigned code = 0; code < 21 * 13 * 7 * 3; ++code)
    if (!CheckRegions(code)) {
      std::fprintf(stderr, "region mismatch for graph %u\n", code);
      return 3;
    }
  // Empty, three single and nine ordered pairs of successors per row.
  for (unsigned code = 0; code < 13 * 13 * 13; ++code)
    if (!Check(code)) {
      std::fprintf(stderr, "dominance mismatch for graph %u\n", code);
      return 1;
    }
}
