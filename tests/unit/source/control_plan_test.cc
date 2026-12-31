// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/control_plan.h"
#include "../../../src/source/control_skeleton.h"
#include "../../../src/source/exception_topology.h"
#include "../../../src/source/normal_plan_checks.h"
#include "abcd/source/source_tree.h"

#include <array>
#include <bit>
#include <cstdlib>
#include <span>
#include <type_traits>
#include <source_location>
#include <cstdio>

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool condition, std::source_location location = std::source_location::current()) {
  if (!condition) { std::fprintf(stderr, "%s:%u\n", location.file_name(), location.line()); std::abort(); }
}
struct Targets { std::optional<std::uint32_t> taken; std::optional<std::uint32_t> fallthrough; };
analysis::ValueProgram Graph(std::span<const Targets> targets) {
  analysis::ValueProgram graph;
  for (std::size_t i = 0; i < targets.size(); ++i) {
    analysis::WorkBlock block{{static_cast<std::uint32_t>(graph.ops.size())}, 0,
        {static_cast<std::uint32_t>(graph.edges.size())}, 0};
    const auto edge = [&](std::optional<std::uint32_t> target, analysis::FlowEdgeKind kind) {
      if (target) graph.edges.push_back({{static_cast<std::uint32_t>(i)}, {*target}, kind, block.edge_count++});
    };
    edge(targets[i].taken, analysis::FlowEdgeKind::kTaken);
    edge(targets[i].fallthrough, analysis::FlowEdgeKind::kFallthrough);
    if (!block.edge_count) {
      analysis::ValueOp terminal{}; terminal.operation = analysis::ValueReturn{};
      terminal.block = {static_cast<std::uint32_t>(i)};
      graph.ops.push_back(terminal); block.op_count = 1;
    }
    graph.blocks.push_back(block);
  }
  return graph;
}
void ReuseCheckedControl() {
  const std::array<Targets, 4> targets{{{1, 2}, {3, {}}, {{}, 3}, {}}};
  auto graph = Graph(targets);
  const auto checked = std::get<CheckedNormalControl>(CheckedNormalControl::Build(graph));
  const auto& plan = checked.Plan();
  const auto work = std::get<std::uint64_t>(VerifyControlPlan(graph, plan));
  const auto other_graph = graph;
  auto copy = plan;
  {
    const ScopedNormalPlans reuse(nullptr, &checked);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
    ++copy.cfg_revision.value;
    Check(std::get<ControlError>(VerifyControlPlan(graph, copy)) == ControlError::kRevision);
    ++graph.revision.value;
    Check(std::get<ControlError>(VerifyControlPlan(graph, plan)) == ControlError::kRevision);
    --graph.revision.value;
  }
}
void GuardedModuleStore() {
  for (const bool taken : {false, true}) {
    const std::array<Targets, 4> targets{{{taken ? 1U : 2U, taken ? 2U : 1U}, {}, {3, {}}, {}}};
    auto graph = Graph(targets);
    graph.ops[0].operation = analysis::ValueThrow{};
    analysis::ValueOp store{};
    store.operation = analysis::ValueModuleWrite{};
    store.block = {2};
    graph.ops.insert(graph.ops.begin() + 1, store);
    graph.blocks[2].op_count = 1;
    graph.blocks[3].first_op = {2};
    const auto plan = std::get<ControlPlan>(BuildControlPlan(graph));
    Check(plan.nodes[0].next == ControlId{2});
    Check(plan.nodes[0].arms.has_value());
    Check((taken ? plan.nodes[0].arms->taken : plan.nodes[0].arms->fallthrough) == ControlId{1});
    // A phase projection has no borrowed operations. Its store hint is
    // valid only at the live execution site, never the corresponding peer.
    graph.phases.resize(graph.blocks.size());
    graph.phases[2].operation = analysis::OpId{1};
    const auto project = [&](bool expect_follow) {
      const ControlGraphView normal(graph);
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> arcs;
      for (unsigned i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
      for (unsigned i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
      ProjectPhasePrefix(graph, {2}, nodes[2]);
      const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
      const std::array entries{ControlId{0}};
      const auto projected = BuildControlSkeleton(view, entries);
      VerifyControlSkeleton(view, entries, projected);
      Check(projected.nodes[0].next == (expect_follow ? std::optional{ControlId{2}} : std::nullopt));
    };
    project(true);
    graph.ops[1].life = analysis::ValueLife::kRemoved;
    project(false);
    graph.ops[1].life = analysis::ValueLife::kLive;
    graph.phases[3].operation = analysis::OpId{1};
    ControlVertex peer{};
    ProjectPhasePrefix(graph, {3}, peer);
    Check(!peer.module_store);
    graph.phases.clear();
    // A second successful return cannot be treated as a guard failure.
    graph.ops[0].operation = analysis::ValueReturn{};
    const auto alternative = std::get<ControlPlan>(BuildControlPlan(graph));
    Check(!alternative.nodes[0].next);
    graph.phases.resize(graph.blocks.size());
    graph.phases[2].operation = analysis::OpId{1};
    project(false);
  }
}
void Diamond() {
  const std::array<Targets, 4> targets{{{1, 2}, {3, {}}, {{}, 3}, {}}};
  auto graph = Graph(targets);
  auto built = BuildControlPlan(graph);
  auto* plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->nodes[0].next == ControlId{3});
  Check(plan->nodes[0].arms->taken == ControlId{1});
  Check(plan->nodes[0].arms->fallthrough == ControlId{2});
  Check(plan->edges[2].placement == EdgePlacement::kJoin);
  Check(plan->edges[3].placement == EdgePlacement::kJoin);
  plan->nodes[0].arms->taken = ControlId{2};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, *plan)));
  plan->nodes[0].arms->taken = ControlId{1};
  ++graph.revision.value;
  Check(std::get<ControlError>(VerifyControlPlan(graph, *plan)) == ControlError::kRevision);
}
void LoopOnExitPath() {
  const auto run = [](std::uint32_t count, bool independent_entry) {
    // The outer loop (1–2) exits directly or through a subgraph selecting
    // among disjoint downstream loops. Each subgraph owns its exit to the
    // common continuation. A loop with an independent entry keeps its
    // original nesting and the outer loop can reach it by a forward exit.
    constexpr std::uint32_t kFirstArm = 3;
    constexpr std::uint32_t kArmSize = 4;
    const auto join = kFirstArm + count * kArmSize;
    std::vector<Targets> targets(join + 1);
    targets[0] = {1, independent_entry ? std::optional{kFirstArm + 1} : std::nullopt};
    targets[1] = {2, join};
    targets[2] = {1, kFirstArm};
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto choice = kFirstArm + i * kArmSize;
      const auto header = choice + 1;
      const auto latch = header + 1;
      const auto tail = latch + 1;
      targets[choice] = {header, i + 1 < count ? std::optional{choice + kArmSize} : std::nullopt};
      targets[header] = {latch, tail};
      targets[latch] = {header, {}};
      targets[tail] = {join, {}};
    }
    const auto graph = Graph(targets);
    constexpr std::uint64_t kWorkPerNodeLogBound = 512;
    const auto built = BuildControlPlan(graph);
    if (independent_entry) {
      const auto* plan = std::get_if<ControlPlan>(&built);
      Check(plan && plan->forward_regions && plan->loops.size() == count + 1);
      const auto external = std::ranges::find(plan->loops, analysis::WorkBlockId{kFirstArm + 1}, &ControlLoop::header);
      Check(external != plan->loops.end() && !external->parent);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
      return plan->nodes.size();
    }
    const auto* plan = std::get_if<ControlPlan>(&built);
    Check(plan && plan->loops.size() == count + 1);
    const auto& outer = plan->loops[count];
    Check(outer.header == analysis::WorkBlockId{1} && outer.exit == analysis::WorkBlockId{join});
    for (std::uint32_t l = 0; l < count; ++l) Check(plan->loops[l].parent == LoopId{count});
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
    auto wrong = *plan;
    wrong.loops[0].parent.reset();
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, wrong)));
    return plan->nodes.size();
  };
  run(1, true);
  run(2, true);
  for (const auto count : {1U, 2U, 200U, 201U}) run(count, false);
  const auto work_400 = run(400, false);
  Check(run(800, false) <= 3 * work_400);
}
void SharedBoundaryHeights() {
  // In the first graph 5 and 4 share a stop. In the second 5 has
  // an empty arm to its private join, followed by a linear suffix.
  // Neither layout should charge the parent for nesting the suffix.
  for (bool guard : {false,true}) {
    for (unsigned mask = 0; mask < 8; ++mask) {
      std::array<Targets,10> edges{{{1,4},{2,3},{},{},{5,8},{6,7},
          {9,{}},{9,{}},{9,{}},{}}};
      if (guard) edges[6].taken = 7;
      for (auto [id,bit] : {std::pair{0U,1U},std::pair{4U,2U},std::pair{5U,4U}})
        if (mask & bit) std::swap(edges[id].taken,edges[id].fallthrough);
      const auto graph = Graph(edges);
      const auto plan = std::get<ControlPlan>(BuildControlPlan(graph));
      Check(plan.nodes[0].next == ControlId{4} && plan.nodes[4].next == ControlId{9});
      if (guard) Check(plan.nodes[5].next == ControlId{7});
      else Check(!plan.nodes[5].next);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));

      const ControlGraphView normal(graph);
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> arcs;
      for (unsigned i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
      for (unsigned i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
      nodes[6].completion = ControlCompletion::kAfterClose;
      const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
      const std::array entries{ControlId{0}};
      const auto protected_plan = BuildControlSkeleton(view,entries);
      VerifyControlSkeleton(view,entries,protected_plan);
      Check(!protected_plan.nodes[0].next);
    }
  }
}
void Shapes() {
  const std::array<Targets, 3> early_return{{{1, 2}, {}, {}}};
  auto built = BuildControlPlan(Graph(early_return));
  auto* plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->nodes[0].arms && !plan->nodes[0].next);
  // Independent terminal subtrees. The balanced subtree is deeper
  // than the sibling decision, regardless of the edge orientation.
  std::array<Targets, 11> asymmetric{{{1,4},{2,3},{},{},{5,8},{6,7},{},{},{9,10},{},{}}};
  for (unsigned direction = 0; direction != 2; ++direction) {
    const auto graph = Graph(asymmetric);
    const auto layout = std::get<ControlPlan>(BuildControlPlan(graph));
    Check(layout.nodes[0].next == ControlId{4});
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,layout)));
    const ControlGraphView original(graph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    for (unsigned i = 0; i < original.NodeCount(); ++i) nodes.push_back(original.Node({i}));
    for (unsigned i = 0; i < original.ArcCount(); ++i) arcs.push_back(original.Arc({i}));
    const std::array entries{ControlId{0}};
    for (unsigned barrier = 0; barrier < 6; ++barrier) {
      nodes[6] = original.Node({6});
      if (barrier == 1) nodes[6].completion = ControlCompletion::kAfterClose;
      if (barrier == 2) nodes[6].try_transfer = true;
      if (barrier == 3) nodes[6].lexical_store = true;
      if (barrier == 4) nodes[6].MarkAbrupt(AbruptKind::kContinue);
      if (barrier == 5) nodes[6].prefix = ControlPrefixPlacement::kRegion;
      const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
      const auto projected = BuildControlSkeleton(view,entries);
      VerifyControlSkeleton(view,entries,projected);
      if (!barrier) Check(projected.nodes[0].next == ControlId{4});
      else Check(!projected.nodes[0].next);
    }
    std::swap(asymmetric[0].taken,asymmetric[0].fallthrough);
  }
  // The asymmetric subtree at 1 becomes just as shallow as the
  // balanced sibling at 12 after choosing 5 as its continuation.
  const std::array<Targets,19> asymmetric_pair{{{1,12},{2,5},{3,4},{},{},{6,9},{7,8},{},{},
      {10,11},{},{},{13,16},{14,15},{},{},{17,18},{},{}}};
  const auto nested_graph = Graph(asymmetric_pair);
  const auto reduced = std::get<ControlPlan>(BuildControlPlan(nested_graph));
  Check(!reduced.nodes[0].next && reduced.nodes[1].next == ControlId{5});
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(nested_graph,reduced)));
  // The nested diamond at 5 joins at 8, inside the diamond at 4.
  // Its arms add depth, while the shared suffix at 10 stays at level 4.
  std::array<Targets,11> diamonds{{{1,4},{2,3},{},{},{5,9},{6,7},
      {8,{}},{8,{}},{10,{}},{10,{}},{}}};
  for (unsigned direction = 0; direction < 2; ++direction) {
    const auto graph = Graph(diamonds);
    const auto layout = std::get<ControlPlan>(BuildControlPlan(graph));
    Check(layout.nodes[0].next == ControlId{4} && layout.nodes[4].next == ControlId{10} &&
          layout.nodes[5].next == ControlId{8});
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,layout)));
    const ControlGraphView original(graph);
    std::vector<ControlVertex> vertices;
    std::vector<ControlLink> links;
    for (unsigned i = 0; i < original.NodeCount(); ++i) vertices.push_back(original.Node({i}));
    for (unsigned i = 0; i < original.ArcCount(); ++i) links.push_back(original.Arc({i}));
    const std::array entries{ControlId{0}};
    for (auto barrier : {6U,8U,10U}) {
      vertices[barrier].lexical_store = true;
      const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,vertices,links});
      const auto kept = BuildControlSkeleton(view,entries);
      VerifyControlSkeleton(view,entries,kept);
      Check(!kept.nodes[0].next);
      vertices[barrier] = original.Node({barrier});
    }
    std::swap(diamonds[0].taken,diamonds[0].fallthrough);
  }
  // A straight guard already leaves its deeper sibling at the same
  // lexical level. Equal effective heights must keep both arms.
  const std::array<Targets, 9> tied{{{1,4},{2,3},{},{},{5,6},{},{7,8},{},{}}};
  const auto balanced = Graph(tied);
  const auto tied_layout = std::get<ControlPlan>(BuildControlPlan(balanced));
  Check(!tied_layout.nodes[0].next);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(balanced,tied_layout)));
  const std::array<Targets, 3> skip{{{2, 1}, {{}, 2}, {}}};
  built = BuildControlPlan(Graph(skip));
  plan = std::get_if<ControlPlan>(&built);
  Check(plan && !plan->nodes[0].arms->taken && plan->nodes[0].arms->fallthrough == ControlId{1});
  Check(plan->nodes[0].next == ControlId{2});
  const std::array<Targets, 2> parallel{{{1, 1}, {}}};
  built = BuildControlPlan(Graph(parallel));
  plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->edges.size() == 2 && plan->nodes[0].arms);
  Check(!plan->nodes[0].arms->taken && !plan->nodes[0].arms->fallthrough);
  const std::array<Targets, 6> nested{{{1, 4}, {2, 3}, {5, {}}, {5, {}}, {5, {}}, {}}};
  built = BuildControlPlan(Graph(nested));
  plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->nodes[0].next == ControlId{5});
  Check(plan->nodes[1].arms && !plan->nodes[1].next);
  const std::array<Targets, 4> cross_entry{{{1, 2}, {2, 3}, {3, {}}, {}}};
  // This shared arm is a short-circuit decision, not an illegal body entry.
  built = BuildControlPlan(Graph(cross_entry));
  plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->nodes[0].decision && plan->nodes[0].decision->evaluate == ControlId{1});
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(Graph(cross_entry), *plan)));
  auto changed = *plan;
  changed.nodes[0].decision->evaluate = {2};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(Graph(cross_entry), changed)));
  changed = *plan; changed.nodes[0].decision->shared_on_taken = false;
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(Graph(cross_entry), changed)));
  changed = *plan; changed.nodes[0].decision->join = {2};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(Graph(cross_entry), changed)));
  changed = *plan; changed.nodes[3].decision = *changed.nodes[0].decision;
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(Graph(cross_entry), changed)));
  const std::array<Targets, 6> overlapping{{{1, 2}, {3, 4}, {3, 4}, {5, {}}, {5, {}}, {}}};
  // Empty test vertices have no observable semantics. Their shared epsilon
  // corridors now have distinct verified ports, not duplicated operations.
  // The real switch_optional fixture supplies the source differential.
  auto epsilon = Graph(overlapping);
  built = BuildControlPlan(epsilon); plan = std::get_if<ControlPlan>(&built);
  Check(plan && !plan->forwarding.empty());
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(epsilon, *plan)));
  // The identical control edges with an observable operation cannot use this
  // epsilon proof. Forward regions retain the effectful body exactly once.
  analysis::ValueOp observed{}; observed.block = {3};
  observed.operation = analysis::ValueNop{}; observed.normal = analysis::LanguageEffect::kHeapRead;
  epsilon.ops.insert(epsilon.ops.begin(), observed);
  epsilon.blocks[3].op_count = 1;
  epsilon.blocks[4].first_op = {1}; epsilon.blocks[5].first_op = {1};
  built=BuildControlPlan(epsilon);plan=std::get_if<ControlPlan>(&built);
  Check(plan && plan->forward_regions && plan->forwarding.empty());
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(epsilon,*plan)));
  const std::array<Targets, 2> cycle{{{1, {}}, {0, {}}}};
  built = BuildControlPlan(Graph(cycle));
  plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->loops.size() == 1 && !plan->loops[0].exit);
  const std::array<Targets, 2> unreachable{{{}, {}}};
  Check(std::get<ControlError>(BuildControlPlan(Graph(unreachable))) == ControlError::kUncoveredBlock);
}
void ConditionalDecisionPrefix() {
  // if (a || ((b ? c : d) == e)) yes(); else no();
  // The RHS prefix owns a diamond before its final predicate. Shared yes/no
  // bodies remain single nodes, even when they contain observable operations.
  std::uint64_t previous = 0;
  for (const std::uint32_t count : {1U, 2U, 200U, 201U, 402U}) {
    constexpr std::uint32_t kNodes = 8;
    std::vector<Targets> targets;
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto base = i * kNodes;
      targets.insert(targets.end(), {{base + 6, base + 1}, {base + 2, base + 3},
          {base + 4, {}}, {base + 4, {}}, {base + 6, base + 5},
          {base + 7, {}}, {base + 7, {}},
          {i + 1 == count ? std::nullopt : std::optional{base + kNodes}, {}}});
    }
    const auto graph = Graph(targets);
    const auto built = BuildControlPlan(graph);
    Check(std::holds_alternative<ControlPlan>(built));
    const auto& plan = std::get<ControlPlan>(built);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto base = i * kNodes;
      Check(plan.nodes[base].decision && plan.nodes[base].decision->evaluate == ControlId{base + 1} &&
          plan.nodes[base].decision->predicate == ControlId{base + 4} &&
          plan.nodes[base].decision->prefix == DecisionPrefix::kRegion);
      Check(plan.nodes[base + 1].next == ControlId{base + 4});
    }
    if (count == 1) {
      auto wrong = plan; wrong.nodes[0].decision->prefix = DecisionPrefix::kLinear;
      Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, wrong)));
      wrong = plan; wrong.nodes[0].decision->predicate = ControlId{1};
      Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, wrong)));
      wrong = plan; wrong.nodes[1].arms->taken = ControlId{6};
      Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, wrong)));
    }

    previous = plan.nodes.size();
  }
}
void Loops() {
  const std::array<Targets, 3> targets{{{1, 2}, {0, {}}, {}}};
  const auto graph = Graph(targets);
  const auto built = BuildControlPlan(graph);
  const auto* plan = std::get_if<ControlPlan>(&built);
  Check(plan && plan->loops.size() == 1 && plan->edges.size() == graph.edges.size());
  Check(plan->loops[0].exit == analysis::WorkBlockId{2});
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
  for (std::size_t i = 0; i < plan->nodes.size(); ++i) {
    if (!std::holds_alternative<LoopTransfer>(plan->nodes[i].synthetic)) continue;
    auto changed = *plan;
    auto& transfer = std::get<LoopTransfer>(changed.nodes[i].synthetic);
    transfer.kind = transfer.kind == LoopTransferKind::kBreak ?
        LoopTransferKind::kContinue : LoopTransferKind::kBreak;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, changed)));
    changed = *plan;
    std::get<LoopTransfer>(changed.nodes[i].synthetic).source = LoopId{0};
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, changed)));
  }
  auto changed = *plan;
  changed.loops[0].body = {1};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, changed)));
  changed = *plan;
  changed.loops[0].exit = analysis::WorkBlockId{0};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, changed)));
  // Two backedges to the same header must retain separate incoming identities.
  const std::array<Targets, 1> parallel{{{0, 0}}};
  const auto parallel_built = BuildControlPlan(Graph(parallel));
  const auto* parallel_plan = std::get_if<ControlPlan>(&parallel_built);
  Check(parallel_plan && parallel_plan->nodes[0].arms->taken !=
      parallel_plan->nodes[0].arms->fallthrough);
  // Inner-loop exit becomes an outer continue, without duplicating its body.
  const std::array<Targets, 4> nested{{{1, 3}, {2, 0}, {1, {}}, {}}};
  const auto nested_graph = Graph(nested);
  const auto nested_built = BuildControlPlan(nested_graph);
  const auto* nested_plan = std::get_if<ControlPlan>(&nested_built);
  Check(nested_plan && nested_plan->loops.size() == 2);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(nested_graph, *nested_plan)));
  // The inner normal exit (4) and an abrupt outer continue (0) coexist.
  const std::array<Targets, 6> outer_continue{{{1, 5}, {2, 4}, {0, 3}, {1, {}}, {0, {}}, {}}};
  const auto outer_graph = Graph(outer_continue);
  const auto outer_result = BuildControlPlan(outer_graph);
  const auto* outer = std::get_if<ControlPlan>(&outer_result);
  Check(outer && outer->loops.size() == 2 &&
      std::holds_alternative<std::uint64_t>(VerifyControlPlan(outer_graph, *outer)));
  bool crossed = false;
  for (std::size_t i = 0; i < outer->nodes.size(); ++i) {
    const auto* transfer = std::get_if<LoopTransfer>(&outer->nodes[i].synthetic);
    if (!transfer || transfer->source != ControlTransferSource{analysis::EdgeId{4}}) continue;
    crossed = true;
    Check(transfer->kind == LoopTransferKind::kContinue && outer->loops[transfer->loop.value].header.value == 0);
    auto wrong = *outer;
    const auto inner = transfer->loop.value == 0 ? LoopId{1} : LoopId{0};
    std::get<LoopTransfer>(wrong.nodes[i].synthetic).loop = inner;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(outer_graph, wrong)));
  }
  Check(crossed);
  const std::array<Targets, 4> multi_exit{{{1, 2}, {0, 3}, {}, {}}};
  // Private returns stay inside the loop. Normal landing ports share the
  // same label projector as exits to executable CFG blocks.
  auto exit_graph = Graph(multi_exit);
  const auto exit_built = BuildControlPlan(exit_graph);
  const auto* exit_plan = std::get_if<ControlPlan>(&exit_built);
  Check(exit_plan && std::holds_alternative<std::uint64_t>(VerifyControlPlan(exit_graph, *exit_plan)));
  exit_graph.blocks[2].op_count = 0; exit_graph.blocks[3].op_count = 0;
  const auto normal_exits = BuildControlPlan(exit_graph);
  const auto* normal_plan = std::get_if<ControlPlan>(&normal_exits);
  Check(normal_plan && normal_plan->forward_regions &&
      std::holds_alternative<std::uint64_t>(VerifyControlPlan(exit_graph, *normal_plan)));
  for (const std::uint32_t depth : {1U, 2U, 200U, 201U, 4096U}) {
    // Each child exits to its parent's latch/header; only the outer loop exits
    // the function region. Compact ownership must not expand ancestor bodies.
    std::vector<Targets> nesting(depth + 1);
    for (std::uint32_t i = 0; i < depth; ++i)
      nesting[i] = {i + 1 < depth ? i + 1 : i, i == 0 ? depth : i - 1};
    const auto deep_graph = Graph(nesting);
    // Deep synthetic graphs need an explicit bounded grant; exhausting the
    // production default is not evidence of an invalid loop representation.
    constexpr std::uint64_t kWorkPerNodeLogBound = 512;
    const auto deep_built = BuildControlPlan(deep_graph);
    const auto* deep = std::get_if<ControlPlan>(&deep_built);
    Check(deep && deep->loops.size() == depth);
    Check(deep->nodes.size() <= deep_graph.blocks.size() +
        deep_graph.edges.size() + 2 * deep->loops.size());
    Check(std::holds_alternative<ControlPlan>(BuildControlPlan(deep_graph)));
  }
}
void LinearExitCorridors() {
  for (const std::uint32_t length : {1U, 200U, 201U, 402U}) {
    const auto exit = length + 3;
    std::vector<Targets> targets(exit + 1);
    targets[0] = {1, exit}; targets[1] = {2, 3}; targets[2] = {0, {}};
    for (std::uint32_t node = 3; node < exit; ++node) targets[node] = {node + 1, {}};
    const auto graph = Graph(targets);
    const auto built = BuildControlPlan(graph);
    const auto* plan = std::get_if<ControlPlan>(&built);
    Check(plan && plan->loops.size() == 1 && plan->loops[0].exit == analysis::WorkBlockId{exit});
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
  }
  for (const std::uint32_t length : {1U, 200U, 201U, 402U}) {
    const auto inner_exit = length + 4, outer_exit = inner_exit + 1;
    std::vector<Targets> targets(outer_exit + 1);
    targets[0] = {1, outer_exit}; targets[1] = {2, inner_exit};
    targets[2] = {3, 4}; targets[3] = {1, {}};
    for (std::uint32_t node = 4; node < inner_exit; ++node) targets[node] = {node + 1, {}};
    targets[inner_exit] = {0, {}};
    const auto graph = Graph(targets);
    const auto built = BuildControlPlan(graph);
    const auto* plan = std::get_if<ControlPlan>(&built);
    Check(plan && plan->loops.size() == 2);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
  }
  // An exit arm may branch and reconverge internally. Its join belongs to
  // the loop when all predecessors do, while the header continuation stays out.
  const std::array<Targets, 7> branching{{{1, 6}, {2, 3}, {0, {}}, {4, 5}, {6, {}}, {6, {}}, {}}};
  const auto branching_graph = Graph(branching);
  const auto branched = BuildControlPlan(branching_graph);
  Check(std::holds_alternative<ControlPlan>(branched));
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(branching_graph, std::get<ControlPlan>(branched))));
  const std::array<Targets, 8> shared{{{1, 7}, {2, 3}, {0, {}}, {4, 5}, {6, {}}, {6, {}}, {7, {}}, {}}};
  const auto shared_graph = Graph(shared);
  const auto shared_plan = BuildControlPlan(shared_graph);
  Check(std::holds_alternative<ControlPlan>(shared_plan));
  Check(std::get<ControlPlan>(shared_plan).loops.front().exit == analysis::WorkBlockId{7});
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(shared_graph, std::get<ControlPlan>(shared_plan))));
}
void Scaling() {
  for (const std::uint32_t size : {200U, 201U, 4096U}) {
    std::vector<Targets> targets(size);
    for (std::uint32_t i = 0; i + 1 < size; ++i) targets[i].fallthrough = i + 1;
    const auto graph = Graph(targets);
    const auto built = BuildControlPlan(graph);
    const auto* plan = std::get_if<ControlPlan>(&built);
    Check(plan && plan->nodes.size() == size && plan->edges.size() + 1 == size);
    Check(std::holds_alternative<ControlPlan>(BuildControlPlan(graph)));
  }
}
void EarlyExitSequences() {
  // A zero-arc projection port completes its region normally. Treating it as
  // abrupt would run the other arm after it and skip the wrapper continuation.
  const std::array<Targets, 5> normal_port{{{1, 2}, {}, {3, 4}, {}, {}}};
  auto port_graph = Graph(normal_port); port_graph.blocks[1].op_count = 0;
  const auto port_built = BuildControlPlan(port_graph);
  const auto* port_plan = std::get_if<ControlPlan>(&port_built);
  Check(port_plan && !port_plan->nodes[0].next && port_plan->nodes[0].arms->taken == ControlId{1});
  Check(port_plan && std::holds_alternative<std::uint64_t>(VerifyControlPlan(port_graph, *port_plan)));
  // The normal port may be the follow after an all-abrupt opposite arm. It
  // must never become an early exit followed by that opposite arm's effects.
  auto wrong_port = *port_plan; wrong_port.nodes[0].next = ControlId{2};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(port_graph, wrong_port)));
  // Nesting each continuing arm makes indentation/output quadratic even
  // though these guards have a single sequential continuation.
  for (const std::uint32_t count : {2U, 200U, 201U, 402U}) {
    for (const bool taken_exit : {false, true}) {
      std::vector<Targets> targets(2 * count + 1);
      for (std::uint32_t i = 0; i < count; ++i)
        targets[2 * i] = taken_exit ? Targets{2 * i + 1, 2 * i + 2} :
                                     Targets{2 * i + 2, 2 * i + 1};
      const auto graph = Graph(targets);
      const auto built = BuildControlPlan(graph);
      const auto* plan = std::get_if<ControlPlan>(&built);
      Check(plan && std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, *plan)));
      for (std::uint32_t i = 0; i + 1 < count; ++i) {
        const auto& node = plan->nodes[2 * i];
        Check(node.next == ControlId{2 * i + 2});
        Check((taken_exit ? node.arms->taken : node.arms->fallthrough) == ControlId{2 * i + 1});
        Check(!(taken_exit ? node.arms->fallthrough : node.arms->taken));
      }
      auto changed = *plan;
      changed.nodes[0].next = ControlId{1};
      Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, changed)));
    }
  }
}
}  // namespace

int main() {
  ReuseCheckedControl();
  ConditionalDecisionPrefix();
  const std::array<Targets, 1> targets{};
  auto phased = Graph(targets);
  const auto normal = BuildControlPlan(phased);
  Check(std::holds_alternative<ControlPlan>(normal));
  phased.phases.push_back({{0}, {0}, analysis::ExceptionPhase::kBefore, {}});
  Check(std::get<ControlError>(BuildControlPlan(phased)) == ControlError::kInvalidGraph);
  Check(std::get<ControlError>(VerifyControlPlan(phased, std::get<ControlPlan>(normal))) ==
      ControlError::kInvalidGraph);
  // Executable AST operands are syntax IDs; VM register/value IDs do not convert.
  static_assert(!std::is_convertible_v<analysis::ValueId, ExprId>);
  static_assert(!std::is_convertible_v<analysis::WorkBlockId, ScopeId>);
  GuardedModuleStore();
  Diamond();
  LoopOnExitPath();
  Shapes();
  SharedBoundaryHeights();
  Loops();
  LinearExitCorridors();
  Scaling();
  EarlyExitSequences();
}
