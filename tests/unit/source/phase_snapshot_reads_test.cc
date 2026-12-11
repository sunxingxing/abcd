// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/phase_snapshot_reads.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <numeric>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Route { kStraight, kBypass, kThrowBypass, kLoop, kPhi, kEarlyPhi };
struct Fixture {
  ValueProgram graph;
  EvaluationPlan plan;
  static constexpr std::uint32_t kOperations = 4, kBlocks = kOperations * 2;
  std::uint32_t count;
  bool reverse;
  OpId Op(std::uint32_t n) const { return {reverse ? count * kOperations - 1 - n : n}; }
  WorkBlockId Block(std::uint32_t n) const { return {reverse ? count * kBlocks - 1 - n : n}; }
  Fixture(std::uint32_t n, bool reversed, Route route, bool alias) : count(n), reverse(reversed) {
    graph.ops.resize(n * kOperations); graph.blocks.resize(n * kBlocks); graph.phases.resize(n * kBlocks);
    plan.operations.resize(graph.ops.size());
    for (std::uint32_t i = 0; i < n * kOperations; ++i) {
      auto& op = graph.ops[Op(i).value]; op.block = Block(i * 2); op.order = 0;
      op.operation = ValueBinary{BinaryOperator::kAdd};
      graph.blocks[op.block.value].first_op = Op(i); graph.blocks[op.block.value].op_count = 1;
      graph.phases[op.block.value].phase = ExceptionPhase::kBefore;
      graph.phases[op.block.value].operation = Op(i);
      graph.phases[Block(i * 2 + 1).value].phase = ExceptionPhase::kCommit;
      graph.phases[Block(i * 2 + 1).value].operation = Op(i);
    }
    for (std::uint32_t i = 0; i + 1 < n * kBlocks; ++i)
      graph.edges.push_back({Block(i), Block(i + 1), FlowEdgeKind::kFallthrough, 0});
    for (std::uint32_t i = 0; i < n; ++i) {
      const ValueId value{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{Op(i * kOperations), Block(i * kBlocks + 1)}, ValueKinds::Language(), {}});
      graph.ops[Op(i * kOperations).value].result = value; plan.aliases.push_back(value);
      const ValueId copied{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{Op(i * kOperations + 1), Block(i * kBlocks + 3)}, ValueKinds::Language(), {}});
      plan.aliases.push_back(value);
      auto& copy = graph.ops[Op(i * kOperations + 1).value];
      copy.operation = ValueCopy{}; copy.result = copied;
      copy.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())}; copy.use_count = 1;
      graph.uses.push_back({Op(i * kOperations + 1), OperandRole::kInput, ReadPurpose::kOperand, value});
      plan.operations[Op(i * kOperations + 1).value].kind = EvaluationKind::kAlias;
      const auto read = alias ? copied : value;
      for (std::uint32_t j = 2; j <= 3; ++j) {
        auto& op = graph.ops[Op(i * kOperations + j).value];
        op.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())}; op.use_count = 2;
        for (std::uint32_t k = 0; k < 2; ++k)
          graph.uses.push_back({Op(i * kOperations + j), OperandRole::kInput, ReadPurpose::kOperand, read});
      }
      if (route == Route::kBypass || route == Route::kThrowBypass)
        graph.edges.push_back({Block(i * kBlocks + 1), Block(i * kBlocks + 6),
            route == Route::kBypass ? FlowEdgeKind::kFallthrough : FlowEdgeKind::kException, 0});
      if (route == Route::kLoop)
        graph.edges.push_back({Block(i * kBlocks + 7), Block(i * kBlocks + 4), FlowEdgeKind::kFallthrough, 0});
      if (route == Route::kPhi || route == Route::kEarlyPhi) {
        const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
        graph.edges.push_back({Block(i * kBlocks + (route == Route::kPhi ? 4 : 1)), Block(i * kBlocks + 7), FlowEdgeKind::kException, 0});
        graph.uses.push_back({value, OperandRole::kInput, ReadPurpose::kOperand, read, IncomingKey{edge}});
      }
    }
    // The stand-alone fixture can number its blocks backwards. Group its
    // original edges by source and keep each Phi input's physical edge.
    auto original = std::move(graph.edges);
    graph.edges.clear();
    graph.edges.reserve(original.size());
    std::vector<std::size_t> order(original.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) { return original[a].source < original[b].source; });
    std::vector<EdgeId> edge_ids(original.size());
    for (std::size_t i = 0; i < graph.blocks.size(); ++i) {
      auto& block = graph.blocks[i];
      block.first_edge = EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
      while (graph.edges.size() < order.size() && original[order[graph.edges.size()]].source.value == i) {
        const auto old = order[graph.edges.size()];
        auto& edge = original[old];
        edge.successor = block.edge_count++;
        edge_ids[old] = EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
        graph.edges.push_back(edge);
      }
    }
    for (auto& use : graph.uses)
      if (use.incoming)
        if (auto* edge = std::get_if<EdgeId>(&*use.incoming)) *edge = edge_ids[edge->value];
  }
};
std::uint64_t Check(std::uint32_t count, bool reverse, Route route, bool alias) {
  Fixture fixture(count, reverse, route, alias);
  const auto order = std::get<DominatorTree>(BuildValueDominators(fixture.graph, {fixture.Block(0).value}));
  const auto completed = [&](OpId enclosure, UseId read) {
    return PhaseCompletionPrecedes(fixture.graph, order, enclosure, read);
  };
  const auto run = [&](TreeCheckBudget& budget) {
    PhaseSnapshotReads reads(fixture.graph, fixture.plan, fixture.Block(0), budget);
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto first = fixture.graph.ops[fixture.Op(i * Fixture::kOperations + 2).value].first_use;
      const auto later = fixture.graph.ops[fixture.Op(i * Fixture::kOperations + 3).value].first_use;
      const bool expected = route != Route::kBypass && route != Route::kThrowBypass && route != Route::kEarlyPhi;
      test::Check(reads.Available(fixture.Op(i * Fixture::kOperations), first) == expected);
      test::Check(!reads.Available(fixture.Op(i * Fixture::kOperations), UseId{first.value + 1}));
      test::Check(!reads.Available(fixture.Op(i * Fixture::kOperations), later));
      test::Check(!reads.Available(fixture.Op(i * Fixture::kOperations + 2), first));
      const auto enclosure = fixture.Op(i * Fixture::kOperations + 2);
      // The enclosure has no retained result: its real Commit still owns
      // completion. Include exception bypasses and incoming-edge phi reads.
      test::Check(completed(enclosure, later) ==
          (route != Route::kBypass && route != Route::kThrowBypass));
      test::Check(!completed(enclosure, first));
      test::Check(!completed(fixture.Op(i * Fixture::kOperations + 3), first));
      if (route == Route::kPhi || route == Route::kEarlyPhi) {
        test::Check(!completed(enclosure, UseId{later.value + 2}));
        test::Check(completed(fixture.Op(i * Fixture::kOperations), UseId{later.value + 2}));
      }
    }
  };
  if (count == 1 && route == Route::kStraight) {
    const auto enclosure = fixture.Op(2);
    const auto read = fixture.graph.ops[fixture.Op(3).value].first_use;
    const auto before = fixture.graph.ops[enclosure.value].block;
    const auto edge = fixture.graph.blocks[before.value].first_edge;
    const auto commit = fixture.graph.edges[edge.value].target;
    auto wrong = fixture.graph;
    wrong.phases[commit.value].operation = fixture.Op(3);
    test::Check(!PhaseCompletionPrecedes(wrong, order, enclosure, read));
    wrong = fixture.graph;
    wrong.edges[edge.value].kind = FlowEdgeKind::kException;
    test::Check(!PhaseCompletionPrecedes(wrong, order, enclosure, read));
  }
  TreeCheckBudget budget({}); run(budget);
  TreeCheckBudget exact({budget.Bytes(), budget.Work()}); run(exact);
  for (bool work : {false, true}) {
    bool refused = false;
    try { TreeCheckBudget short_budget({budget.Bytes() - !work, budget.Work() - work}); run(short_budget); }
    catch (TreeStructureError error) { refused = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit); }
    test::Check(refused);
  }
  if (!reverse && !alias && route == Route::kStraight)
    std::cout << "reads " << count << " work " << budget.Work() << " bytes " << budget.Bytes() << '\n';
  return budget.Work();
}
void ElidedTransport() {
  for (bool reverse : {false, true}) {
    Fixture fixture(1, reverse, Route::kStraight, false);
    const auto producer = fixture.Op(0), transport = fixture.Op(1), consumer = fixture.Op(2);
    const auto first = fixture.graph.ops[transport.value].first_use;
    const auto save = fixture.graph.ops[consumer.value].first_use;
    TreeCheckBudget budget({});
    fixture.plan.operations[transport.value].kind = EvaluationKind::kElidedPure;
    const PhaseSnapshotReads elided(fixture.graph, fixture.plan, fixture.Block(0), budget);
    test::Check(elided.Available(producer, save) && !elided.Available(producer, first));
    fixture.plan.operations[transport.value].kind = EvaluationKind::kRoot;
    const PhaseSnapshotReads retained(fixture.graph, fixture.plan, fixture.Block(0), budget);
    test::Check(!retained.Available(producer, save) && retained.Available(producer, first));
  }
}
}
int main() {
  ElidedTransport();
  for (bool reverse : {false, true}) for (bool alias : {false, true})
    for (auto route : {Route::kStraight, Route::kBypass, Route::kThrowBypass, Route::kLoop, Route::kPhi, Route::kEarlyPhi}) {
      std::uint64_t previous = 0;
      for (auto count : {1U, 200U, 201U, 400U, 800U}) {
        const auto work = Check(count, reverse, route, alias);
        if (count >= 400) test::Check(work < previous * 3);
        previous = work;
      }
    }
}
