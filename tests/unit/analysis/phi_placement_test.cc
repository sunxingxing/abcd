// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/phi_placement.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <random>

#include "abcd/analysis/dominators.h"

namespace {
using namespace abcd::analysis;
void Check(bool value) {
  if (!value) std::abort();
}
void Edge(NormalFlow& graph, std::uint32_t from, std::uint32_t to) {
  auto& block = graph.blocks[from];
  block.successors[block.successor_count++] = {{to}, FlowEdgeKind::kTaken};
}
std::vector<BlockId> Subset(std::uint32_t bits, std::uint32_t count) {
  std::vector<BlockId> result;
  for (std::uint32_t i = 0; i < count; ++i)
    if (bits & (1U << i)) result.push_back({i});
  return result;
}
// Small-graph oracle from the mathematical DF definition, intentionally not
// the production deepest-first algorithm. Never run it on scaling fixtures.
void Compare(const NormalFlow& graph, const DominatorTree& tree,
             const IdfIndex& index, std::span<const BlockId> definitions,
             std::optional<std::span<const BlockId>> live = {}) {
  const auto size = graph.blocks.size();
  std::vector<bool> defined(size), placed(size), live_in(size, !live);
  for (const auto id : definitions)
    if (tree.nodes[id.value].begin != 0) defined[id.value] = true;
  if (live)
    for (const auto id : *live) live_in[id.value] = true;
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::uint32_t a = 0; a < size; ++a) {
      if (!defined[a]) continue;
      for (std::uint32_t pred = 0; pred < size; ++pred) {
        if (!tree.Dominates({a}, {pred})) continue;
        const auto& block = graph.blocks[pred];
        for (std::size_t e = 0; e < block.successor_count; ++e) {
          const auto target = block.successors[e].target;
          if (!live_in[target.value] ||
              (target.value != a && tree.Dominates({a}, target)))
            continue;
          placed[target.value] = true;
          if (!defined[target.value]) {
            changed = true;
            defined[target.value] = true;
          }
        }
      }
    }
  }
  std::vector<BlockId> expected;
  for (std::uint32_t i = 0; i < size; ++i)
    if (placed[i]) expected.push_back({i});

  const auto actual =
      std::get<PhiPlacement>(index.Place(definitions, live));
  Check(std::ranges::equal(actual.Blocks(), expected));
}
}  // namespace

int main() {
  using namespace abcd::analysis;
  constexpr std::uint64_t kTestSteps = 100000000;

  NormalFlow graph;
  graph.blocks.resize(4);
  Edge(graph, 0, 1);
  Edge(graph, 0, 2);
  Edge(graph, 1, 3);
  Edge(graph, 2, 3);
  auto index = std::get<IdfIndex>(IdfIndex::Build(graph));
  const std::array<BlockId, 1> definitions{{{1}}};
  const auto placement =
      std::get<PhiPlacement>(index.Place(definitions));
  Check(placement.Blocks().size() == 1 && placement.Blocks()[0].value == 3);

  Check(std::holds_alternative<PhiPlacement>(
      index.Place(definitions)));

  Check(std::get<PhiPlacement>(
            index.Place(definitions, std::span<const BlockId>{}))
            .Blocks()
            .empty());
  const std::array<BlockId, 3> duplicates{{{1}, {1}, {1}}};
  Check(std::ranges::equal(
      std::get<PhiPlacement>(index.Place(duplicates)).Blocks(),
      placement.Blocks()));
  const std::array<BlockId, 1> invalid{{{4}}};
  Check(std::get<IdfError>(index.Place(invalid)) ==
        IdfError::kInvalidBlock);
  Check(std::get<IdfError>(index.Place({}, invalid)) ==
        IdfError::kInvalidBlock);
  Check(
      std::get<PhiPlacement>(index.Place({}, {})).Blocks().empty());
  auto moved = std::move(index);
  Check(std::get<IdfError>(index.Place(definitions)) ==
        IdfError::kInvalidBlock);
  Check(std::get<PhiPlacement>(index.Place({})).Blocks().empty());
  auto movable = std::get<PhiPlacement>(moved.Place(definitions));
  auto retained = std::move(movable);
  Check(movable.Blocks().empty() && movable.AllocatedBytes() == 0);
  Check(retained.Blocks().size() == 1);
  graph.blocks.clear();
  Check(std::ranges::equal(
      std::get<PhiPlacement>(moved.Place(definitions)).Blocks(),
      placement.Blocks()));

  constexpr std::uint32_t kSmall = 3;
  for (std::uint32_t mask = 0; mask < (1U << (kSmall * kSmall)); ++mask) {
    NormalFlow small;
    small.blocks.resize(kSmall);
    bool valid = true;
    for (std::uint32_t a = 0; a < kSmall; ++a)
      for (std::uint32_t b = 0; b < kSmall; ++b)
        if (mask & (1U << (a * kSmall + b))) {
          if (small.blocks[a].successor_count == kMaxNormalSuccessors)
            valid = false;
          else
            Edge(small, a, b);
        }
    if (!valid) continue;
    for (std::uint32_t entry = 0; entry < kSmall; ++entry) {
      const auto snapshot = std::get<IdfIndex>(IdfIndex::Build(small, {entry}));
      const auto tree =
          std::get<DominatorTree>(BuildNormalDominators(small, {entry}));
      for (std::uint32_t defs = 0; defs < (1U << kSmall); ++defs) {
        const auto inputs = Subset(defs, kSmall);
        Compare(small, tree, snapshot, inputs);
        for (std::uint32_t live = 0; live < (1U << kSmall); ++live) {
          const auto live_in = Subset(live, kSmall);
          Compare(small, tree, snapshot, inputs, live_in);
        }
      }
    }
  }
  std::mt19937 random(0x1df);
  for (std::uint32_t trial = 0; trial < 500; ++trial) {
    NormalFlow sample;
    sample.blocks.resize(16);
    for (std::uint32_t a = 0; a < sample.blocks.size(); ++a) {
      const auto degree = random() % (kMaxNormalSuccessors + 1);
      for (std::size_t e = 0; e < degree; ++e)
        Edge(sample, a, random() % sample.blocks.size());
    }
    const BlockId entry{static_cast<std::uint32_t>(random() % 16)};
    const auto snapshot = std::get<IdfIndex>(IdfIndex::Build(sample, entry));
    const auto tree =
        std::get<DominatorTree>(BuildNormalDominators(sample, entry));
    const auto inputs = Subset(random(), 16), live = Subset(random(), 16);
    Compare(sample, tree, snapshot, inputs);
    Compare(sample, tree, snapshot, inputs, live);
  }
  for (const std::uint32_t count : {200, 201, 4096, 65536}) {
    NormalFlow chain;
    chain.blocks.resize(count);
    for (std::uint32_t i = 0; i + 1 < count; ++i) Edge(chain, i, i + 1);
    const auto snapshot = std::get<IdfIndex>(IdfIndex::Build(chain));
    const std::array<BlockId, 1> root{{{0}}}, leaf{{{count - 1}}};
    const auto whole = std::get<PhiPlacement>(snapshot.Place(root));
    Check(whole.Blocks().empty());
    for (std::size_t query = 0; query < count; ++query) {
      const auto sparse = std::get<PhiPlacement>(snapshot.Place(leaf));
      Check(sparse.Blocks().empty());
      const auto entry_query =
          std::get<PhiPlacement>(snapshot.Place(root));
    }
    Edge(chain, count - 1, 0);
    const auto loop = std::get<IdfIndex>(IdfIndex::Build(chain));
    const auto loop_result = std::get<PhiPlacement>(loop.Place(leaf));
    Check(loop_result.Blocks().size() == 1 &&
          loop_result.Blocks()[0].value == 0);

    // Reverse physical order, nested definition subtrees and a frontier at
    // every block: stresses interval merging, queue/output growth and pruning.
    NormalFlow nested;
    nested.blocks.resize(count);
    std::vector<BlockId> all, even;
    for (std::uint32_t i = 0; i < count; ++i) {
      Edge(nested, i, i);
      if (i != 0) Edge(nested, i, i - 1);
      all.push_back({i});
      if (i % 2 == 0) even.push_back({i});
    }
    const auto nested_index =
        std::get<IdfIndex>(IdfIndex::Build(nested, {count - 1}));
    const auto dense = std::get<PhiPlacement>(nested_index.Place(all));
    Check(std::ranges::equal(dense.Blocks(), all));
    Check(dense.AllocatedBytes() == count * sizeof(BlockId));
    Check(std::ranges::equal(
        std::get<PhiPlacement>(nested_index.Place(all, even)).Blocks(),
        even));
  }
  for (const std::uint32_t count : {200, 201, 4096, 65536}) {
    // Many edges can produce just one phi. RMQ cannot collapse repeated
    // targets: retain honest counts and require shared batch admission.
    NormalFlow backedges;
    backedges.blocks.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      Edge(backedges, i, 0);
      if (i + 1 < count) Edge(backedges, i, i + 1);
    }
    const auto back_index = std::get<IdfIndex>(IdfIndex::Build(backedges));
    const std::array<BlockId, 1> root{{{0}}};
    const auto one_phi = std::get<PhiPlacement>(back_index.Place(root));
    Check(one_phi.Blocks().size() == 1 && one_phi.Blocks()[0].value == 0);

    std::size_t completed = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::array<BlockId, 1> definition{{{i}}};
      auto next = back_index.Place(definition);
      if (const auto* error = std::get_if<IdfError>(&next)) {
        break;
      }
      ++completed;
    }
    Check(completed == count);
  }
  NormalFlow invalid_graph;
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph)) ==
        IdfError::kEmptyGraph);
  invalid_graph.blocks.resize(1);
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph, {1})) ==
        IdfError::kInvalidEntry);
  Edge(invalid_graph, 0, 0);
  invalid_graph.blocks[0].successors[0].kind = static_cast<FlowEdgeKind>(255);
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph)) ==
        IdfError::kInvalidEdge);
  invalid_graph.blocks[0].successors[0].kind = FlowEdgeKind::kResume;
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph)) ==
        IdfError::kResumeEdge);
  invalid_graph.blocks[0].successors[0] = {{1}, FlowEdgeKind::kTaken};
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph)) ==
        IdfError::kInvalidEdge);
  invalid_graph.blocks[0].successor_count = kMaxNormalSuccessors + 1;
  Check(std::get<IdfError>(IdfIndex::Build(invalid_graph)) ==
        IdfError::kInvalidEdge);
}
