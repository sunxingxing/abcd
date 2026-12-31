// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/control_skeleton.h"
#include "../../../src/source/control_reaching.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <source_location>
#include <iostream>

using namespace abcd;
using namespace abcd::source;
namespace {
// Keep graph proofs and operations with side effects active in Release.
void Require(const auto& value, std::source_location site = std::source_location::current()) {
  if (value) return;
  std::cerr << site.file_name() << ':' << site.line() << '\n';
  std::abort();
}

using Targets = std::array<std::optional<std::uint32_t>, 2>;
analysis::ValueProgram Graph(const std::vector<Targets>& targets) {
  analysis::ValueProgram graph;
  for (std::uint32_t i = 0; i < targets.size(); ++i) {
    analysis::WorkBlock block{{static_cast<std::uint32_t>(graph.ops.size())}, 0,
        {static_cast<std::uint32_t>(graph.edges.size())}, 0};
    for (std::uint8_t e = 0; e < 2; ++e) if (targets[i][e])
      graph.edges.push_back({{i}, {*targets[i][e]}, e ? analysis::FlowEdgeKind::kFallthrough :
          analysis::FlowEdgeKind::kTaken, block.edge_count++});
    // These graph stubs retain one operation per vertex. The real fixture
    // separately checks that effectful shared tails are never duplicated.
    analysis::ValueOp op{}; op.block = {i};
    op.operation = block.edge_count ? analysis::ValueOperation{analysis::ValueNop{}} :
        analysis::ValueOperation{analysis::ValueReturn{}};
    graph.ops.push_back(op); block.op_count = 1; graph.blocks.push_back(block);
  }
  return graph;
}
analysis::ValueProgram Shared(std::uint32_t count) {
  // Two nested logical guards, an early completion shared by both predicates,
  // and a continuing suffix also entered from outside the inner decision.
  std::vector<Targets> targets(9 + 4 * count);
  targets[0] = {8, 1}; targets[1] = {8, 2}; targets[2] = {5, 3};
  targets[3] = {5, 4}; targets[5] = {7, 6}; targets[6] = {8, 7};
  targets[7] = {9, {}};
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto b = 9 + 4 * i;
    targets[b] = {b + 1, b + 2}; targets[b + 1] = {b + 3, {}};
    targets[b + 2] = {b + 3, {}};
    if (i + 1 < count) targets[b + 3] = {b + 4, {}};
  }
  return Graph(targets);
}
analysis::ValueProgram Split(const analysis::ValueProgram& graph) {
  std::vector<Targets> targets(graph.blocks.size());
  for (const auto& edge : graph.edges) {
    if (graph.blocks[edge.source.value].edge_count == 1) {
      const auto id = static_cast<std::uint32_t>(targets.size());
      targets.push_back({edge.target.value, {}}); targets[edge.source.value][edge.successor] = id;
    } else targets[edge.source.value][edge.successor] = edge.target.value;
  }
  return Graph(targets);
}
void Rejected(const analysis::ValueProgram& graph, const ControlPlan& plan) {
  Require(std::holds_alternative<ControlError>(VerifyControlPlan(graph, plan)));
}
// Two predecessors reach the same conditional subtree. Either its
// taken edge reaches the continuation or its miss completes abruptly.
// Keep an independent path straight to the continuation as well.
void ConditionalContinuation() {
  std::vector<Targets> targets(6);
  targets[0] = {1, 2};
  targets[1] = {3, 4};
  targets[2] = {3, {}};
  targets[3] = {4, 5};
  const auto graph = Graph(targets);
  const ControlGraphView original(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (std::uint32_t i = 0; i < original.NodeCount(); ++i) nodes.push_back(original.Node({i}));
  for (std::uint32_t i = 0; i < original.ArcCount(); ++i) arcs.push_back(original.Arc({i}));
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
  std::vector<std::uint8_t> roots(nodes.size());
  roots[0] = 1;
  const ControlAnalysisDomain domain(view, roots);
  const auto query = [&] {
    return ReachingConditions::Analyze(domain, {0}, {4}, std::pmr::get_default_resource());
  };
  for (const auto kind : {AbruptKind::kReturn, AbruptKind::kThrow,
                           AbruptKind::kBreak, AbruptKind::kContinue}) {
    nodes[5].MarkAbrupt(kind);
    const auto result = query();
    Require(result && result->Follow(0, 6) == 4);
    // Compare the sparse invalidation set to independent follow queries.
    // Nodes with a mandatory join or an abrupt bypass are not dirty.
    std::array<bool, 6> changed{};
    for (const auto id : result->Affected()) {
      Require(id.value < changed.size() && !changed[id.value]);
      changed[id.value] = true;
    }
    for (std::uint32_t i = 0; i < changed.size(); ++i)
      Require(changed[i] == result->Follow(i, 4).has_value());
    Require(result->Follow(1, 4) == 4 && result->Follow(3, 4) == 4);
    Require(!result->Follow(3, 5) && !result->Follow(2, 4) && !result->Follow(4, 4));
  }
  {
    const auto proved = query();
    Require(proved && proved->AppliesTo(domain));
    auto other_roots = roots;
    other_roots[3] = 1;
    const ControlAnalysisDomain handler(view, other_roots);
    Require(!proved->AppliesTo(handler));
    Require(!ReachingConditions::Analyze(handler, {0}, {4}, std::pmr::get_default_resource()));
    auto other_nodes = nodes;
    const ControlAnalysisDomain projected(
        ControlGraphView(ControlProjection{graph.revision, graph.cfg_revision, other_nodes, arcs}), roots);
    Require(!proved->AppliesTo(projected));
    auto changed = graph;
    const ControlAnalysisDomain normal(ControlGraphView{changed}, roots);
    Require(!proved->AppliesTo(normal) && normal.Current());
    ++changed.cfg_revision.value;
    Require(!normal.Current());
  }
  nodes[5].MarkAbrupt(AbruptKind::kOpaque);
  Require(!query());
  nodes[5].termination = ControlTermination::kNormal;
  Require(!query());
  nodes[5].termination = ControlTermination::kExitless;
  Require(!query());
  nodes[5] = original.Node({5});
  for (const auto completion : {ControlCompletion::kPreserving, ControlCompletion::kAfterClose}) {
    nodes[3].completion = completion;
    Require(!query());
  }
  nodes[3] = original.Node({3});
  nodes[3].try_transfer = true;
  Require(!query());
  nodes[3] = original.Node({3});
  nodes[3].prefix = ControlPrefixPlacement::kLinearDeclaration;
  Require(!query());
  nodes[3] = original.Node({3});
  // Both arms reach node 3, but a single arc now enters 4. Opening
  // a guard at the outer header would steal the nearer join.
  const auto direct = nodes[1].first_arc.value + 1;
  arcs[direct].target = {5};
  Require(!query());
  arcs[direct].target = {4};
  const auto miss = nodes[3].first_arc.value + 1;
  arcs[miss].target = {4}; // Every path now reaches the same ordinary postdominator.
  Require(!query());
  arcs[miss].target = {1}; // No interpretation as an acyclic expression.
  Require(!query());
  arcs[miss] = original.Arc({miss});
  Require(query());
}

// The suffix has one physical terminal even with many independent
// diamonds. Its isolated layout supplies the reference for the same
// nodes beneath an outer guard whose other path terminates elsewhere.
void SharedPostdominatorRows() {
  for (const unsigned count : {1U, 3U, 16U, 129U}) {
    const unsigned sink = 3 * count;
    std::vector<Targets> edges(sink + 1);
    for (unsigned h = 0; h < sink; h += 3) {
      edges[h] = {h+1, h+2};
      edges[h+1] = edges[h+2] = {h+3, {}};
    }
    const auto isolated = Graph(edges);
    const ControlId root{0};
    const auto reference = BuildControlSkeleton(isolated, {&root, 1});
    VerifyControlSkeleton(ControlGraphView{isolated}, {&root, 1}, reference);
    for (unsigned h = 0; h < sink; h += 3)
      Require(reference.nodes[h].next == ControlId{h + 3});

    const ControlId entry{sink + 1};
    edges.push_back({0, sink + 2});
    edges.push_back({});
    for (unsigned direction = 0; direction < 2; ++direction) {
      const auto graph = Graph(edges);
      const ControlGraphView original(graph);
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> arcs;
      for (unsigned i = 0; i < original.NodeCount(); ++i) nodes.push_back(original.Node({i}));
      for (unsigned i = 0; i < original.ArcCount(); ++i) arcs.push_back(original.Arc({i}));
      for (bool port : {false, true}) {
        if (port) nodes[sink].termination = ControlTermination::kNormal;
        const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
        const auto plan = BuildControlSkeleton(view, {&entry, 1});
        VerifyControlSkeleton(view, {&entry, 1}, plan);
        Require(plan.nodes[entry.value].next == root);
        Require(std::ranges::equal(reference.nodes, std::span(plan.nodes).first(reference.nodes.size())));
        Require(std::ranges::equal(reference.edges, std::span(plan.edges).first(reference.edges.size())));
        auto wrong = plan;
        wrong.nodes[0].next = ControlId{sink + 2};
        bool refused = false;
        try { VerifyControlSkeleton(view, {&entry, 1}, wrong); }
        catch (ControlError) { refused = true; }
        Require(refused);
      }
      std::swap(edges[entry.value][0], edges[entry.value][1]);
    }
  }
}

void CompletionKinds() {
  ControlVertex normal{};
  ControlCompletions kinds(normal);
  Require(kinds.OnlyNormal() && !kinds.AllAbrupt() && !kinds.Protected());
  ControlVertex close{};
  close.arc_count = 1;
  close.completion = ControlCompletion::kAfterClose;
  ControlCompletions corridor(close);
  Require(!corridor.HasNormal() && !corridor.AllAbrupt() && corridor.Protected());
  corridor.Include(kinds);
  Require(corridor.OnlyNormal() && corridor.Protected());
  ControlCompletions abrupt;
  for (const auto kind : {AbruptKind::kReturn, AbruptKind::kThrow,
                           AbruptKind::kBreak, AbruptKind::kContinue, AbruptKind::kOpaque}) {
    ControlVertex terminal{};
    terminal.MarkAbrupt(kind);
    const ControlCompletions leaf(terminal);
    Require(!abrupt.Contains(kind));
    abrupt.Include(leaf);
    abrupt.Include(leaf);
    Require(abrupt.Contains(kind) && abrupt.AllAbrupt() && !abrupt.HasNormal());
  }
  kinds.Include(abrupt);
  Require(kinds.HasNormal() && !kinds.OnlyNormal() && !kinds.AllAbrupt());
  ControlVertex exitless{};
  exitless.termination = ControlTermination::kExitless;
  abrupt.Include(ControlCompletions(exitless));
  Require(!abrupt.HasNormal() && !abrupt.AllAbrupt());
  const auto graph = Graph(std::vector<Targets>(1));
  Require(ControlGraphView{graph}.Node({0}).abrupt == AbruptKind::kReturn);
}

// Independent roots share an analysis workspace, not a condition scope.
// One prefix has a lexical declaration. The other needs a follow query
// across a diamond and its linear continuation.
void MixedPredicateQueries() {
  std::vector<Targets> targets(16);
  targets[0] = {1, 5};
  targets[1] = {2, {}};
  targets[2] = {3, {}};
  targets[3] = {5, 4};
  targets[4] = {6, {}};
  targets[5] = {6, {}};
  targets[7] = {8, 13};
  targets[8] = {9, 10};
  targets[9] = {11, {}};
  targets[10] = {11, {}};
  targets[11] = {12, {}};
  targets[12] = {13, 14};
  targets[13] = {15, {}};
  targets[14] = {15, {}};
  const auto graph = Graph(targets);
  const ControlGraphView normal(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (std::uint32_t i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
  for (std::uint32_t i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
  const std::array<ControlId, 2> entries{ControlId{0}, ControlId{7}};
  for (const bool declare : {true, false}) {
    nodes[2].prefix = declare ? ControlPrefixPlacement::kLinearDeclaration : ControlPrefixPlacement::kLinear;
    const auto plan = BuildControlSkeleton(view, entries);
    VerifyControlSkeleton(view, entries, plan);
    const auto& linear = plan.nodes[0].decision;
    const auto& regional = plan.nodes[7].decision;
    Require(linear && linear->predicate == ControlId{3} && linear->prefix == DecisionPrefix::kLinear);
    Require(linear->declaration == declare);
    Require(regional && regional->predicate == ControlId{12} && regional->prefix == DecisionPrefix::kRegion);
    Require(!regional->declaration);
  }

  // A separate component forces follow refinement. Swap the conflicting
  // component across both a linear declaration and a regional predicate.
  // A chain of immutable single-sink reductions shares the same
  // workspace. Compare its original nodes against a cold construction
  // without any conflict, including the nested decision tails.
  targets.resize(23);
  targets[16] = {17,21};
  targets[17] = {21,18};
  targets[18] = {19,21};
  targets[19] = {21,20};
  targets[20] = {22,{}};
  targets[21] = {22,{}};
  const std::array<ControlId,3> clean_entries{entries[0],entries[1],ControlId{16}};
  const auto shared = Shared(1);
  const auto base = static_cast<std::uint32_t>(targets.size());
  targets.resize(base + shared.blocks.size());
  for (const auto& edge : shared.edges)
    targets[base + edge.source.value][edge.successor] = base + edge.target.value;
  const auto combined = Graph(targets);
  const ControlGraphView raw(combined);
  std::vector<ControlVertex> vertices;
  std::vector<ControlLink> links;
  for (std::uint32_t i = 0; i < raw.NodeCount(); ++i) vertices.push_back(raw.Node({i}));
  for (std::uint32_t i = 0; i < raw.ArcCount(); ++i) links.push_back(raw.Arc({i}));
  const ControlGraphView projected(ControlProjection{combined.revision, combined.cfg_revision, vertices, links});
  std::array<ControlId, 4> roots{entries[0], entries[1], ControlId{16}, ControlId{base}};
  for (const bool declare : {true, false}) {
    vertices[2].prefix = declare ? ControlPrefixPlacement::kLinearDeclaration : ControlPrefixPlacement::kLinear;
    const ControlGraphView original(ControlProjection{combined.revision, combined.cfg_revision,
        std::span(vertices).first(base), std::span(links).first(vertices[base].first_arc.value)});
    const auto cold = BuildControlSkeleton(original,clean_entries);
    VerifyControlSkeleton(original,clean_entries,cold);
    Require(cold.nodes[16].decision && cold.nodes[17].decision && cold.nodes[18].decision);
    const auto before = BuildControlSkeleton(projected, roots);
    VerifyControlSkeleton(projected, roots, before);
    std::swap(roots.front(), roots.back());
    const auto after = BuildControlSkeleton(projected, roots);
    VerifyControlSkeleton(projected, roots, after);
    Require(before.nodes == after.nodes && before.edges == after.edges);
    for (unsigned id = 16; id < base; ++id) Require(after.nodes[id] == cold.nodes[id]);
    Require(after.nodes[0].decision && after.nodes[0].decision->declaration == declare);
    Require(after.nodes[7].decision && after.nodes[7].decision->prefix == DecisionPrefix::kRegion);
  }
}

// Nested SESE prefix, followed by a second test of the shared branch.
// The join is an exclusive boundary and remains a distinct predicate.
void NestedPrefix() {
  std::vector<Targets> targets(11);
  targets[0] = {1, 7};
  targets[1] = {2, 3};
  targets[2] = {4, 5};
  targets[4] = {6, {}};
  targets[5] = {6, {}};
  targets[6] = {8, {}};
  targets[3] = {8, {}};
  targets[8] = {7, 9};
  targets[7] = {10, {}};
  targets[9] = {10, {}};
  const auto graph = Graph(targets);
  const ControlId root{0};
  const auto plan = BuildControlSkeleton(graph, {&root, 1});
  VerifyControlSkeleton(ControlGraphView{graph}, {&root, 1}, plan);
  const auto& decision = plan.nodes[0].decision;
  Require(decision && decision->predicate == ControlId{8});
  Require(decision->prefix == DecisionPrefix::kRegion);
  Require(plan.nodes[2].next == ControlId{6});
  auto invalid = plan;
  invalid.nodes[0].decision->predicate = ControlId{6};
  Rejected(graph, invalid);
  // Topology is shared, but prefix placement belongs to the current
  // projection. Reuse the same physical IDs across distinct views and
  // ensure neither a closed prefix nor its declaration leaks across them.
  const ControlGraphView normal(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (std::uint32_t i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
  for (std::uint32_t i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
  for (auto placement : {ControlPrefixPlacement::kLinearDeclaration,
                         ControlPrefixPlacement::kExcluded, ControlPrefixPlacement::kLinear}) {
    nodes[1].prefix = placement;
    const ControlGraphView projected(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
      const auto raw = normal.Successors({i});
      const auto range = projected.Successors({i});
      Require(raw.first_arc == nodes[i].first_arc && raw.arc_count == nodes[i].arc_count);
      Require(range.first_arc == raw.first_arc && range.arc_count == raw.arc_count);
    }
    if (placement == ControlPrefixPlacement::kExcluded) {
      // Without a legal prefix, both paths claim 7. The skeleton must
      // report that conflict to the enclosing forward-layout fallback.
      try { (void)BuildControlSkeleton(projected, {&root,1}); }
      catch (const ControlFailure& failure) {
        Require(failure.kind == ControlError::kCrossEntry && failure.control.node.node == 7);
        Require(std::get<ControlOwnershipError>(failure.cause) == ControlOwnershipError::kDuplicate);
        continue;
      }
      Require(false);
    }
    const auto candidate = BuildControlSkeleton(projected, {&root,1});
    VerifyControlSkeleton(projected, {&root,1}, candidate);
    const auto& head = candidate.nodes[0].decision;
    Require(head && head->predicate == ControlId{8} && head->prefix == DecisionPrefix::kRegion);
    Require(head->declaration == (placement == ControlPrefixPlacement::kLinearDeclaration));
  }
  // An independent branch entering the nested arm breaks its SESE proof.
  targets[3] = {4, {}};
  Rejected(Graph(targets), plan);

  // A direct bypass to the exclusive exit is still a valid one-arm
  // region. The following branch cannot be swallowed into that arm.
  std::vector<Targets> bypass(6);
  bypass[0] = {1, 2};
  bypass[1] = {2, {}};
  bypass[2] = {3, 4};
  bypass[3] = {5, {}};
  bypass[4] = {5, {}};
  const auto sequential = Graph(bypass);
  const auto layout = BuildControlSkeleton(sequential, {&root, 1});
  VerifyControlSkeleton(ControlGraphView{sequential}, {&root, 1}, layout);
  Require(layout.nodes[0].next == ControlId{2});
  Require(layout.nodes[2].next == ControlId{5});
}

// A shared suffix may itself branch to several distinct abrupt leaves.
// Its owner is determined by paths, independently of terminal identity.
// Kahn order deliberately disagrees with the physical predecessor order.
// The shared target has three incoming arcs, two of them at distinct
// depths below the same entry. Their meet must not depend on insertion.
void ReversedSharedTail() {
  const auto original = Shared(2);
  const auto n = static_cast<std::uint32_t>(original.blocks.size());
  const auto reverse = [n](auto i) { return n - 1 - i; };
  std::vector<Targets> targets(n);
  for (const auto& edge : original.edges)
    targets[reverse(edge.source.value)][edge.successor] = reverse(edge.target.value);
  // The retained continuation is a physical successor, not a fixed
  // taken/fallthrough preference. Mirror each fork independently.
  std::vector<unsigned> forks;
  for (unsigned i = 0; i < n; ++i) if (targets[i][1]) forks.push_back(i);
  const ControlId entry{reverse(0U)};
  for (unsigned mask = 0; mask < (1U << forks.size()); ++mask) {
    auto variant = targets;
    for (unsigned i = 0; i < forks.size(); ++i) if (mask & (1U << i))
      std::swap(variant[forks[i]][0],variant[forks[i]][1]);
    const auto reversed = Graph(variant);
    const auto plan = BuildControlSkeleton(reversed, {&entry, 1});
    VerifyControlSkeleton(ControlGraphView{reversed}, {&entry, 1}, plan);
    Require(plan.nodes[entry.value].next == ControlId{reverse(8U)});
    Require(plan.nodes[reverse(9U)].next == ControlId{reverse(12U)});
  }
}

void MultiExit() {
  const auto base = Shared(1);
  std::vector<Targets> targets(base.blocks.size() + 2);
  for (const auto& edge : base.edges)
    targets[edge.source.value][edge.successor] = edge.target.value;
  const auto n = static_cast<std::uint32_t>(base.blocks.size());
  targets[n - 1] = {n, n + 1};
  const auto graph = Graph(targets);
  const ControlId root{0};
  const auto plan = BuildControlSkeleton(graph, {&root, 1});
  VerifyControlSkeleton(ControlGraphView{graph}, {&root, 1}, plan);
  Require(plan.nodes[0].next == ControlId{8});
  Require(plan.nodes[n - 1].arms);
  auto damaged = plan;
  damaged.nodes[n - 1].arms->taken = ControlId{8};
  Rejected(graph, damaged);
}
// Two independent components in one projection. One has a shared
// suffix ending in distinct abrupt leaves. The other has a normal port
// and an early exit. Entry order must not change completion semantics.
void MixedExitComponents() {
  const auto part = Shared(1);
  const auto n = static_cast<std::uint32_t>(part.blocks.size());
  const auto offset = n + 2;
  const auto prefix = offset + 6;
  std::vector<Targets> targets(prefix + 5);
  targets[prefix] = {prefix+1, prefix+2};
  targets[prefix+1] = {prefix+3, prefix+2};
  targets[prefix+2] = targets[prefix+3] = {prefix+4, {}};
  for (const auto& edge : part.edges)
    targets[edge.source.value][edge.successor] = edge.target.value;
  targets[n-1] = {n, n+1};
  targets[offset] = {offset+2, offset+1};
  targets[offset+1] = {offset+2, offset+3};
  targets[offset+2] = {offset+4, offset+5};
  const auto graph = Graph(targets);
  const ControlGraphView normal(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (unsigned i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
  for (unsigned i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
  nodes[n+1].MarkAbrupt(AbruptKind::kThrow);
  nodes[offset+4].termination = ControlTermination::kNormal;
  const ControlGraphView pair(ControlProjection{graph.revision, graph.cfg_revision,
      std::span(nodes).first(prefix),std::span(arcs).first(nodes[prefix].first_arc.value)});
  std::array original{ControlId{0},ControlId{offset}};
  for (unsigned i = 0; i < 2; ++i) {
    const auto bare = BuildControlSkeleton(pair,original);
    VerifyControlSkeleton(pair,original,bare);
    Require(bare.nodes[0].next == ControlId{8} && bare.nodes[n-1].arms.has_value());
    std::swap(original[0],original[1]);
  }
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
  // Move an independent short-circuit prefix across both conflicting
  // components. It can be queued, fully owned or between the two.
  std::array entries{ControlId{0}, ControlId{offset}, ControlId{prefix}};
  const auto reference = BuildControlSkeleton(view, entries);
  VerifyControlSkeleton(view, entries, reference);
  do {
    const auto plan = BuildControlSkeleton(view, entries);
    Require(std::ranges::equal(std::span(plan.nodes).subspan(prefix),
                               std::span(reference.nodes).subspan(prefix)));
    const auto first = nodes[prefix].first_arc.value;
    Require(std::ranges::equal(std::span(plan.edges).subspan(first),
                               std::span(reference.edges).subspan(first)));
    VerifyControlSkeleton(view, entries, plan);
    Require(plan.nodes[0].next == ControlId{8});
    Require(plan.nodes[n-1].arms.has_value());
    auto wrong = plan;
    wrong.nodes[n-1].arms->taken = ControlId{offset+4};
    bool refused = false;
    try { VerifyControlSkeleton(view, entries, wrong); }
    catch (ControlError) { refused = true; }
    Require(refused);
  } while (std::next_permutation(entries.begin(),entries.end(),
      [](ControlId a, ControlId b) { return a.value < b.value; }));
}

// Both arms of 1 contribute through private prefixes. The abrupt
// bypass at 5 prevents a true postdominator at 7. Sharing prefix 4
// instead must leave its ownership to the nearer merge.
void IndirectContributors() {
  std::vector<Targets> edges(8);
  edges[1] = {2,3};
  edges[2] = {4,5};
  edges[3] = {6,{}};
  edges[4] = {7,{}};
  // A third layout has an independent arm through 2 and an extra
  // predecessor of 6. Only the arm through 2 supplies the proof.
  for (const auto layout : {0U,1U,2U}) {
    const bool shared = layout == 1;
    edges[0] = {1,layout == 2 ? 6U : 7U};
    edges[6] = {shared ? 4U : 7U,{}};
    const auto graph = Graph(edges);
    std::array<std::uint8_t,8> roots{1};
    std::array<std::uint32_t,8> counts{};
    for (const auto& edge : graph.edges) ++counts[edge.target.value];
    const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts);
    auto proof = ReachingConditions::Analyze(domain, {0}, {7}, std::pmr::get_default_resource());
    Require(proof && proof->Follow(0,8) == 7);
    Require(proof->PrivateJoin(1,7) == !shared);
    Require(!proof->PrivateJoin(1,4) && !proof->PrivateJoin(2,7));
    Require(!proof->Follow(1,7) && !proof->PrivateJoin(3,7));
    Require(proof->Affected().size() == (shared ? 1U : 2U));
    proof->Reset();
    Require(!proof->PrivateJoin(1,7) && proof->Affected().empty());
    Require(proof->Extend({0},{7}) && proof->PrivateJoin(1,7) == !shared);
  }
}

// Small acyclic graphs only. Compute depth by deleting each vertex
// and testing reachability. Check arm ownership independently by
// counting physical entries into the slice before the disputed cut.
template <std::size_t N>
void CheckCutOwnership(const std::vector<Targets>& edges, unsigned target,
                       const analysis::ValueProgram& graph,
                       const std::array<std::uint32_t,N>& counts) {
  std::array<std::uint8_t,N> roots{};
  std::array<std::uint32_t,N> depths{};
  for (unsigned id = 0; id < N; ++id) roots[id] = counts[id] == 0;
  for (unsigned omit = 0; omit < N; ++omit) {
    std::array<bool,N> reachable{};
    const auto visit = [&](auto&& self, unsigned id) -> void {
      if (id == omit) return;
      reachable[id] = true;
      for (auto to : edges[id]) if (to) self(self,*to);
    };
    for (unsigned id = 0; id < N; ++id) if (roots[id]) visit(visit,id);
    for (unsigned id = 0; id < N; ++id) if (!reachable[id]) ++depths[id];
  }
  const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts, depths);
  const auto proof = ReachingConditions::Analyze(domain, {0}, {target}, std::pmr::get_default_resource());
  Require(proof);
  const auto slice = [&](unsigned start) {
    std::array<bool,N> seen{};
    const auto visit = [&](auto&& self, unsigned id) -> void {
      seen[id] = true;
      if (id != target) for (auto to : edges[id]) if (to) self(self,*to);
    };
    visit(visit,start);
    return seen;
  };
  const auto inside = slice(0);
  for (unsigned id = 1; id < N; ++id) {
    bool eligible = inside[id] && id != target && edges[id][1];
    bool bypass = false, separate = false;
    if (eligible) for (auto arm : edges[id]) {
      const auto seen = slice(*arm);
      eligible &= *arm != target && seen[target];
      unsigned entries = 0;
      for (unsigned from = 0; from < N; ++from) {
        if (seen[from] && from != target) {
          bypass |= !edges[from][0];
          continue;
        }
        for (auto to : edges[from]) if (to && *to != target && seen[*to]) ++entries;
      }
      separate |= entries == 1;
    }
    Require(proof->PrivateJoin(id,target) == (eligible && bypass && separate));
  }
}

// The first diamond merges at a second predicate. Its incoming paths
// share the test, but neither may enter an arm behind the test.
void JoinAsPredicate() {
  std::vector<Targets> edges(10);
  edges[0] = {1,8};
  edges[1] = {2,3};
  edges[2] = edges[3] = {4,{}};
  edges[4] = {5,6};
  edges[5] = {7,9};
  edges[7] = {8,{}};
  const std::array<std::uint8_t,10> roots{1};
  for (const bool shared : {false,true}) {
    edges[6] = {shared ? 7U : 8U,{}};
    for (unsigned mask = 0; mask < 16; ++mask) {
      auto variant = edges;
      unsigned bit = 1;
      for (auto id : {0U,1U,4U,5U}) {
        if (mask & bit) std::swap(variant[id][0],variant[id][1]);
        bit <<= 1;
      }
      const auto graph = Graph(variant);
      std::array<std::uint32_t,10> counts{};
      for (const auto& edge : graph.edges) ++counts[edge.target.value];
      CheckCutOwnership(variant,8,graph,counts);
      const ControlGraphView view{graph};
      const ControlAnalysisDomain domain(view,roots,counts);
      auto proof = ReachingConditions::Analyze(domain,{0},{8},std::pmr::get_default_resource());
      Require(proof && proof->PrivateJoin(4,8) == !shared);
      Require(!proof->PrivateJoin(1,8) && !proof->PrivateJoin(4,7));
      proof->Reset();
      Require(!proof->PrivateJoin(4,8));
      auto entries = roots;
      entries[4] = 1;
      const ControlAnalysisDomain handler(view,entries,counts);
      Require(!ReachingConditions::Analyze(handler,{0},{8},std::pmr::get_default_resource()));
      if (!shared) {
        const ControlId entry{0};
        const auto plan = BuildControlSkeleton(view,{&entry,1});
        VerifyControlSkeleton(view,{&entry,1},plan);
      }
    }
  }
}

// The last predicate of (0 || 1) reaches a shared arm at 2 and a
// fallback diamond at 3. Its internal merge at 6 is harmless unless
// the other arm also enters 6. Mirror the predicates and diamond to
// exercise both discovery orders for cached successors.
void DecisionCutOwnership() {
  std::vector<Targets> edges(10);
  edges[0] = {1,2};
  edges[1] = {2,3};
  edges[2] = {7,8};
  edges[3] = {4,5};
  edges[4] = edges[5] = {6,{}};
  edges[6] = {7,{}};
  const std::array<std::uint8_t,10> roots{1};
  auto* memory = std::pmr::get_default_resource();
  for (const bool cross : {false,true}) {
    edges[8] = cross ? Targets{6,9} : Targets{9,{}};
    const std::array<std::uint32_t,10> depths{1,2,2,3,4,4,cross ? 2U : 4U,2,3,4};
    for (unsigned mask = 0; mask < 16; ++mask) {
      auto variant = edges;
      for (unsigned id = 0; id < 4; ++id)
        if (mask & (1U << id)) std::swap(variant[id][0],variant[id][1]);
      const auto graph = Graph(variant);
      std::array<std::uint32_t,10> counts{};
      for (const auto& edge : graph.edges) ++counts[edge.target.value];
      CheckCutOwnership(variant,7,graph,counts);
      const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts, depths);
      const ControlAnalysisDomain unindexed_depth(ControlGraphView{graph}, roots, counts);
      auto proof = ReachingConditions::Analyze(domain, {0}, {7}, memory);
      const auto conservative = ReachingConditions::Analyze(unindexed_depth, {0}, {7}, memory);
      Require(proof && proof->PrivateJoin(1,7) == !cross);
      Require(conservative && !conservative->PrivateJoin(1,7));
      Require(!proof->AppliesTo(unindexed_depth) && !proof->PrivateJoin(1,6));
      proof->Reset();
      Require(proof->Extend({0},{7}) && proof->PrivateJoin(1,7) == !cross);
      if (!cross) {
        const ControlId entry{0};
        const auto plan = BuildControlSkeleton(graph, {&entry,1});
        VerifyControlSkeleton(ControlGraphView{graph}, {&entry,1}, plan);
        Require(plan.nodes[0].decision && plan.nodes[0].decision->join == ControlId{7});
      }
    }
  }
}

// A disputed continuation through four tests. The second operand
// crosses a closed diamond. The first and last cross linear prefixes.
// The final fallback has an independent merge before the shared cut.
// Compare physical entry counts, the chosen operands, and the verifier
// independently for both directions of every predicate.
void MixedDecisionCuts() {
  constexpr unsigned shared = 4, stop = 9;
  const std::array<unsigned,3> prefixes{12,13,16};
  for (unsigned mask = 0; mask < 16; ++mask) {
    std::vector<Targets> edges(17);
    for (unsigned i = 0; i < 4; ++i) {
      edges[i] = {shared, i == 3 ? 5U : prefixes[i]};
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    }
    edges[4] = {stop,10};
    edges[5] = {6,7};
    edges[6] = edges[7] = {8,{}};
    edges[8] = {stop,{}};
    edges[10] = {11,{}};
    edges[12] = {1,{}};
    edges[13] = {14,15};
    edges[14] = edges[15] = {2,{}};
    edges[16] = {3,{}};
    const auto graph = Graph(edges);
    std::array<std::uint32_t,17> counts{};
    for (const auto& arc : graph.edges) ++counts[arc.target.value];
    CheckCutOwnership(edges,stop,graph,counts);
    const ControlId entry{0};
    const auto plan = BuildControlSkeleton(graph,{&entry,1});
    VerifyControlSkeleton(ControlGraphView{graph},{&entry,1},plan);
    for (unsigned i = 0; i < prefixes.size(); ++i) {
      const auto& decision = plan.nodes[i].decision;
      Require(decision && decision->evaluate == ControlId{prefixes[i]} &&
              decision->predicate == ControlId{i+1} && decision->join == ControlId{stop});
      Require(decision->prefix == (i == 1 ? DecisionPrefix::kRegion : DecisionPrefix::kLinear));
      Require(decision->evaluate_on_taken == bool(mask & (1U << i)));
      Require(decision->shared_on_taken == !(mask & (1U << (i+1))));
    }
    auto bad = plan;
    bad.nodes[1].decision->prefix = DecisionPrefix::kLinear;
    Rejected(graph,bad);
    bad = plan;
    bad.nodes[2].decision->shared_on_taken = !bad.nodes[2].decision->shared_on_taken;
    Rejected(graph,bad);
  }
}

// Both graphs used to fail the region ownership check. The first
// join belongs to a separate decision. A later duplicate must reopen
// only the affected cursor, including a consumed predicate in case B.
void ReopenBoundedChoice() {
  const auto check = [](const std::vector<Targets>& edges, unsigned head, unsigned stop,
                        bool decision) {
    const auto graph = Graph(edges);
    const ControlGraphView base(graph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    for (unsigned i=0; i<base.NodeCount(); ++i) nodes.push_back(base.Node({i}));
    for (unsigned i=0; i<base.ArcCount(); ++i) arcs.push_back(base.Arc({i}));
    const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
    const ControlId entry{0};
    const auto plan = BuildControlSkeleton(view,{&entry,1});
    VerifyControlSkeleton(view,{&entry,1},plan);
    Require(plan.nodes[head].next == ControlId{stop});
    const auto& branch = plan.nodes[head+2];
    Require(branch.decision.has_value() == decision);
    if (decision) Require(branch.decision->join == ControlId{stop});
    else Require(branch.arms && branch.arms->taken == ControlId{8} &&
                 branch.arms->fallthrough == ControlId{9});
  };
  check({{1,4},{2,5},{5,3},{4,5},{},{6,12},{7,{}},{8,9},{12,{}},
         {10,11},{11,12},{},{}},5,12,false);
  check({{1,3},{4,2},{3,4},{},{5,13},{6,{}},{7,9},{8,9},{13,{}},
         {10,13},{11,12},{12,13},{},{}},4,13,true);
}

// Enumerate all forward graphs on five vertices with distinct ordered
// branches. The oracle enumerates paths, without borrowing DFS summaries.
void CheckReachingPaths() {
  constexpr unsigned n = 5;
  std::array<std::vector<Targets>, n> choices;
  unsigned combinations = 1;
  for (unsigned i = 0; i < n; ++i) {
    if (i) choices[i].push_back({});
    for (unsigned a = i+1; a < n; ++a) {
      if (i) choices[i].push_back({a, {}});
      for (unsigned b = i+1; b < n; ++b)
        if (a != b) choices[i].push_back({a, b});
    }
    combinations *= static_cast<unsigned>(choices[i].size());
  }
  std::vector<Targets> edges(n);
  std::array<std::uint8_t, n> roots{1};
  for (unsigned value = 0; value < combinations; ++value) {
    auto code = value;
    for (unsigned i = 0; i < n; ++i) {
      edges[i] = choices[i][code % choices[i].size()];
      code /= static_cast<unsigned>(choices[i].size());
    }
    const auto graph = Graph(edges);
    const ControlAnalysisDomain domain(ControlGraphView{graph}, roots);
    std::array<std::uint32_t,n> indegree{};
    for (const auto& edge : graph.edges) ++indegree[edge.target.value];
    const ControlAnalysisDomain indexed(ControlGraphView{graph}, roots, indegree);
    bool has_candidate = false;
    for (unsigned target = 1; target < n; ++target) {
      std::array<bool, n> direct{}, bypass{}, inside{};
      inside[0] = true;
      const auto walk = [&](auto&& self, unsigned id) -> bool {
        bool hit = false;
        inside[id] = true;
        bypass[id] = !edges[id][0];
        for (const auto to : edges[id]) {
          if (!to) continue;
          if (*to == target) {
            direct[id] = hit = true;
          } else {
            hit |= self(self, *to);
            bypass[id] |= bypass[*to];
          }
        }
        return hit;
      };
      const auto arm = [&](unsigned id) { return id == target || walk(walk, id); };
      const bool a = arm(*edges[0][0]);
      const bool b = arm(*edges[0][1]);
      direct[0] = edges[0][0] == target || edges[0][1] == target;
      bypass[0] = bypass[*edges[0][0]] || bypass[*edges[0][1]];
      unsigned incoming = 0;
      for (bool seen : direct) incoming += seen;
      const auto plan = ReachingConditions::Analyze(domain, {0}, {target}, std::pmr::get_default_resource());
      const bool reachable = a && b && bypass[0] && incoming > 1;
      Require(plan.has_value() == reachable);
      // Independent boundary oracle: inspect actual predecessor identities,
      // including vertices unreachable from the proposed header.
      bool closed = true;
      for (const auto& edge : graph.edges) {
        if ((edge.target.value == target || inside[edge.target.value]) && !inside[edge.source.value])
          closed = false;
      }
      const auto region = ReachingConditions::Analyze(indexed, {0}, {target}, std::pmr::get_default_resource());
      Require(region.has_value() == (reachable && closed));
      if (region) CheckCutOwnership(edges,target,graph,indegree);
      if (!plan) continue;
      has_candidate = true;
      for (unsigned id = 0; id < n; ++id) {
        Require((plan->Follow(id, target) == target) == (!id || (direct[id] && bypass[id])));
        Require((plan->Follow(id, n) == target) == !id);
        Require(!plan->PrivateJoin(id,target));
        if (!region) continue;
        Require(region->Follow(id,target) == plan->Follow(id,target));
        // Independently enumerate paths up to the cut. At least one
        // contributing arm must be disjoint from every other path.
        const auto private_hit = [&](auto&& self, unsigned at, bool& unique) -> bool {
          if (at == target) return true;
          unique &= indegree[at] == 1;
          bool reached = false;
          for (auto to : edges[at]) if (to) reached |= self(self,*to,unique);
          return reached;
        };
        bool left = true, right = true;
        const bool indirect = id && inside[id] && !direct[id] && bypass[id] &&
            edges[id][1] && private_hit(private_hit,*edges[id][0],left) &&
            private_hit(private_hit,*edges[id][1],right) && (left || right);
        Require(region->PrivateJoin(id,target) == indirect);
      }
    }
    if (!has_candidate) continue;
    std::array<bool,n> reachable{true};
    for (unsigned i = 0; i < n; ++i)
      if (reachable[i]) for (auto target : edges[i]) if (target) reachable[*target] = true;
    if (std::ranges::find(reachable, false) != reachable.end()) continue;
    // The extra component has a capture followed by a deferred declaration.
    // It cannot affect any control ownership decision in the original DAG.
    auto combined = edges;
    combined.push_back({n+1, {}});
    combined.push_back({});
    const auto extended = Graph(combined);
    const ControlGraphView view(extended);
    const std::array<ControlId,2> entries{ControlId{0}, ControlId{n}};
    const std::array demands{ControlScopeDemand{{n+1},{n}}};
    ControlPlan baseline;
    try { baseline = BuildControlSkeleton(view, entries); }
    catch (const ControlFailure&) { continue; }
    catch (ControlError e) {
      Require(e == ControlError::kUncoveredBlock || e == ControlError::kCrossEntry);
      continue;
    }
    VerifyControlSkeleton(view, entries, baseline);
    const auto scoped = BuildControlSkeleton(view, entries, demands);
    VerifyControlSkeleton(view, entries, scoped);
    Require(scoped.nodes == baseline.nodes && scoped.edges == baseline.edges);
  }
}

// A branch can be both the evaluation entry for its predecessor and
// the owner of another decision. Reverse polarity independently at every
// level and require the verifier to reject a corrupted interior direction.
void NestedDecisionSlots() {
  constexpr unsigned count = 5;
  constexpr unsigned shared = count, fallback = count+1, join = count+2;
  for (unsigned mask = 0; mask < (1U << count); ++mask) {
    std::vector<Targets> edges(join+1);
    for (unsigned i = 0; i < count; ++i) {
      edges[i] = {shared, i+1 == count ? fallback : i+1};
      if (mask & (1U << i)) std::swap(edges[i][0], edges[i][1]);
    }
    edges[shared] = edges[fallback] = {join, {}};
    const auto graph = Graph(edges);
    const ControlId root{0};
    auto plan = BuildControlSkeleton(graph, {&root,1});
    VerifyControlSkeleton(ControlGraphView{graph}, {&root,1}, plan);
    for (unsigned i = 0; i+1 < count; ++i) {
      const auto& decision = plan.nodes[i].decision;
      Require(decision && decision->evaluate == ControlId{i+1});
      Require(decision->evaluate_on_taken == bool(mask & (1U << i)));
      Require(decision->shared_on_taken == !(mask & (1U << (i+1))));
      Require(decision->join == ControlId{join} && decision->prefix == DecisionPrefix::kLinear);
    }
    Require(!plan.nodes[count-1].decision);

    // A sibling requiring shared-tail recovery changes the proposal
    // mode. Compare all operand placements against the isolated decision
    // both before its claims are visited and after they have been made.
    const auto sibling = Shared(1);
    const auto base = join + 1;
    edges.resize(base + sibling.blocks.size());
    for (const auto& edge : sibling.edges)
      edges[base + edge.source.value][edge.successor] = base + edge.target.value;
    const auto combined = Graph(edges);
    const ControlGraphView view(combined);
    std::array entries{root, ControlId{base}};
    for (unsigned order = 0; order < 2; ++order) {
      const auto recovered = BuildControlSkeleton(view, entries);
      VerifyControlSkeleton(view, entries, recovered);
      Require(std::ranges::equal(plan.nodes, std::span(recovered.nodes).first(plan.nodes.size())));
      Require(std::ranges::equal(plan.edges, std::span(recovered.edges).first(plan.edges.size())));
      std::swap(entries.front(), entries.back());
    }
    // The same prefix is also independent of a sibling that needs a
    // normal-completion proposal. Compare with a cold, isolated layout
    // rather than comparing just the two orders of the retry itself.
    edges.resize(base + 6);
    edges[base] = {base+2, base+1};
    edges[base+1] = {base+2, base+3};
    edges[base+2] = {base+4, base+5};
    edges[base+3] = edges[base+4] = edges[base+5] = {};
    const auto mixed = Graph(edges);
    const ControlGraphView raw(mixed);
    std::vector<ControlVertex> vertices;
    std::vector<ControlLink> links;
    for (unsigned i=0; i<raw.NodeCount(); ++i) vertices.push_back(raw.Node({i}));
    for (unsigned i=0; i<raw.ArcCount(); ++i) links.push_back(raw.Arc({i}));
    vertices[base+4].termination = ControlTermination::kNormal;
    const ControlGraphView projected(ControlProjection{mixed.revision,mixed.cfg_revision,vertices,links});
    for (unsigned order = 0; order < 2; ++order) {
      const auto recovered = BuildControlSkeleton(projected,entries);
      VerifyControlSkeleton(projected,entries,recovered);
      Require(std::ranges::equal(plan.nodes,std::span(recovered.nodes).first(plan.nodes.size())));
      Require(std::ranges::equal(plan.edges,std::span(recovered.edges).first(plan.edges.size())));
      std::swap(entries.front(),entries.back());
    }
    auto& middle = *plan.nodes[2].decision;
    middle.shared_on_taken = !middle.shared_on_taken;
    Rejected(graph, plan);
  }
}

// A normal-only decision has a real join before two distinct normal
// ports. Neither that join nor its operands can gain an abrupt follow
// when a separate mixed component changes the lexical proposal.
void NormalPortIsolation() {
  std::vector<Targets> edges{{1,2},{2,3},{4,{}},{4,{}},{5,6},{},{}};
  const auto build = [&](const std::vector<Targets>& input, std::span<const ControlId> roots) {
    const auto graph = Graph(input);
    const ControlGraphView source(graph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> links;
    for (unsigned i = 0; i < input.size(); ++i) nodes.push_back(source.Node({i}));
    for (unsigned i = 0; i < source.ArcCount(); ++i) links.push_back(source.Arc({i}));
    nodes[5].termination = nodes[6].termination = ControlTermination::kNormal;
    nodes[6].completion = ControlCompletion::kAfterClose;
    if (input.size() > 7) nodes[11].termination = ControlTermination::kNormal;
    const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
    auto plan = BuildControlSkeleton(view,roots);
    VerifyControlSkeleton(view,roots,plan);
    return plan;
  };
  std::array entries{ControlId{0},ControlId{7}};
  const auto isolated = build(edges,std::span(entries).first(1));
  Require(isolated.nodes[0].decision && isolated.nodes[0].decision->join == ControlId{4});
  Require(!isolated.nodes[4].next);
  edges.insert(edges.end(),{{9,8},{9,10},{11,12},{},{},{}});
  for (unsigned order = 0; order < 2; ++order) {
    const auto mixed = build(edges,entries);
    Require(std::ranges::equal(isolated.nodes,std::span(mixed.nodes).first(isolated.nodes.size())));
    Require(std::ranges::equal(isolated.edges,std::span(mixed.edges).first(isolated.edges.size())));
    std::swap(entries[0],entries[1]);
  }
}

void LoopCaptureBoundaries() {
  // Both exits terminate. The earlier closure must still resolve the
  // declaration even if the other arm has the earlier edge ID.
  for (bool reverse : {false, true}) {
    const auto graph = reverse ? Graph({{1, {}}, {3, 2}, {4, 1}, {}, {}})
                               : Graph({{1, {}}, {2, 3}, {1, 4}, {}, {}});
    for (unsigned declaration : {3U, 4U}) {
      const std::array demands{ControlScopeDemand{{declaration}, {0}}};
      auto result = BuildControlPlan(graph, demands);
      Require(std::holds_alternative<ControlPlan>(result));
      const auto& plan = std::get<ControlPlan>(result);
      Require(plan.loops.size() == 1 && plan.loops[0].exit == analysis::WorkBlockId{declaration});
      Require(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
    }
  }
  // Two disjuncts share the throwing arm. Its extra incoming edge cannot
  // displace the closure's declaration from the normal continuation.
  auto graph = Graph({{1, {}}, {2, 5}, {4, 3}, {4, 1}, {}, {6, {}}, {}});
  graph.ops[4].operation = analysis::ValueThrow{};
  const std::array demands{ControlScopeDemand{{6}, {0}}};
  const auto result = BuildControlPlan(graph, demands);
  Require(std::holds_alternative<ControlPlan>(result));
  const auto& plan = std::get<ControlPlan>(result);
  Require(plan.loops.size() == 1 && plan.loops[0].exit == analysis::WorkBlockId{5});
  Require(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
  for (auto invalid : {ControlScopeDemand{{7}, {0}}, ControlScopeDemand{{6}, {7}}}) {
    const auto rejected = BuildControlPlan(graph, {&invalid, 1});
    Require(std::holds_alternative<ControlError>(rejected));
    Require(std::get<ControlError>(rejected) == ControlError::kInvalidGraph);
  }
}

void NestedCaptureBoundaries() {
  // The outer decision has a separate terminal continuation at 5. Neither
  // path through 10 reaches it. Two closures in this arm capture the same
  // binding, so its declaration must follow the final guard in their scope.
  const auto graph = Graph({{6,1},{3,2},{4,{}},{4,{}},{6,5},{},
                            {8,7},{8,{}},{10,9},{10,{}},{12,11},{},{}});
  const std::array entries{ControlId{0}};
  const ControlGraphView view(graph);
  for (const auto declaration : {11U,12U}) {
    const std::array demands{ControlScopeDemand{{declaration},{7}},
                             ControlScopeDemand{{declaration},{9}}};
    const auto plan = BuildControlSkeleton(view, entries, demands);
    VerifyControlSkeleton(view, entries, plan);
    Require(plan.nodes[10].next == ControlId{declaration});
  }
  const std::array conflicting{ControlScopeDemand{{11},{7}}, ControlScopeDemand{{12},{9}}};
  const auto unchanged = BuildControlSkeleton(view, entries, conflicting);
  VerifyControlSkeleton(view, entries, unchanged);
  Require(!unchanged.nodes[10].next);
  // Arm 11 now reaches the real outer continuation. A capture cannot
  // move that continuation into the sibling branch.
  const auto joined = Graph({{6,1},{3,2},{4,{}},{4,{}},{6,5},{},
                             {8,7},{8,{}},{10,9},{10,{}},{12,11},{5,{}},{}});
  const ControlGraphView joined_view(joined);
  const auto baseline = BuildControlSkeleton(joined_view, entries);
  const std::array sibling{ControlScopeDemand{{12},{7}}};
  const auto scoped = BuildControlSkeleton(joined_view, entries, sibling);
  VerifyControlSkeleton(joined_view, entries, scoped);
  Require(scoped.nodes[10] == baseline.nodes[10]);
}

void CaptureBoundaries() {
  const auto graph = Graph({{1, 2}, {}, {}});
  const ControlGraphView view(graph);
  const std::array entries{ControlId{0}};
  for (unsigned declaration : {1U, 2U}) {
    // An outer capture forces the declaration into the parent scope.
    // Marking the sibling capture must not request widening on that arm.
    const std::array demands{ControlScopeDemand{{declaration},{0}},
                             ControlScopeDemand{{declaration},{3-declaration}}};
    const auto scoped = BuildControlSkeleton(view, entries, demands);
    VerifyControlSkeleton(view, entries, scoped);
    Require(scoped.nodes[0].next == ControlId{declaration});
  }
  for (const auto invalid : {ControlScopeDemand{{3},{0}}, ControlScopeDemand{{1},{3}}}) {
    try { (void)BuildControlSkeleton(view, entries, {&invalid, 1}); }
    catch (ControlError e) { Require(e == ControlError::kInvalidGraph); continue; }
    Require(false);
  }
}

// The inner contribution ends at 4, then 4 can bypass the outer
// continuation at 7. Only the join after 7 is shared by another root.
void BoundedContinuations() {
  std::vector<Targets> edges(11);
  edges[0] = {1,7};
  edges[1] = {2,3};
  edges[2] = {4,5};
  edges[3] = {4,6};
  edges[4] = {7,8};
  edges[7] = {9,{}};
  std::array<std::uint8_t,11> roots{};
  roots[0] = roots[10] = 1;
  for (const unsigned outside : {9U, 8U, 7U, 5U, 4U, 2U}) {
    edges[10] = {outside,{}};
    const auto graph = Graph(edges);
    std::array<std::uint32_t,11> counts{};
    for (const auto& arc : graph.edges) ++counts[arc.target.value];
    const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts);
    auto* memory = std::pmr::get_default_resource();
    const auto cold = ReachingConditions::Analyze(domain, {0}, {7}, memory);
    Require(bool(cold) == (outside == 9));
    auto nested = ReachingConditions::Analyze(domain, {1}, {4}, memory);
    Require(bool(nested) == (outside >= 7));
    if (!nested) continue;
    Require(!nested->Extend({0}, {4}));
    Require(nested->Extend({0}, {7}) == bool(cold));
    Require(nested->Follow(1,11) == 4 && nested->Follow(2,4) == 4 && nested->Follow(3,4) == 4);
    for (unsigned id = 0; id < edges.size(); ++id) {
      if (id == 1) continue; // independently committed inner header
      if (cold) Require(nested->Follow(id,7) == cold->Follow(id,7));
      else Require(!nested->Follow(id,7));
    }
    if (cold) Require(nested->Affected().size() == 2);
    else Require(nested->Affected().size() == 3);
  }
}

// Arm 3 contains a contracted multi-exit region. Its continuation 6
// reaches the outer cut 9 via 11. The sibling enters 11 only in the
// crossing variant. In either case 2 is shared, so 3 is the only
// possible independent contributor to the last predicate at 1.
void ContractedCutOwnership() {
  std::vector<Targets> edges(12);
  edges[0] = {1,2};
  edges[1] = {2,3};
  edges[2] = {9,10};
  edges[3] = {4,5};
  edges[4] = {6,7};
  edges[5] = {6,8};
  edges[6] = {11,{}};
  edges[11] = {9,{}};
  const std::array<std::uint8_t,12> roots{1};
  auto* memory = std::pmr::get_default_resource();
  for (const bool cross : {false,true}) {
    edges[10] = cross ? Targets{11,{}} : Targets{};
    const std::array<std::uint32_t,12> depths{1,2,2,3,4,4,4,5,5,2,3,cross ? 2U : 5U};
    for (unsigned mask = 0; mask < 64; ++mask) {
      auto variant = edges;
      for (unsigned i = 0; i < 6; ++i)
        if (mask & (1U << i)) std::swap(variant[i][0],variant[i][1]);
      const auto graph = Graph(variant);
      std::array<std::uint32_t,12> counts{};
      for (const auto& arc : graph.edges) ++counts[arc.target.value];
      CheckCutOwnership(variant,9,graph,counts);
      const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts, depths);
      const ControlAnalysisDomain counts_only(ControlGraphView{graph}, roots, counts);
      const auto cold = ReachingConditions::Analyze(domain,{0},{9},memory);
      Require(cold && cold->PrivateJoin(1,9) == !cross);
      auto nested = ReachingConditions::Analyze(domain,{3},{6},memory);
      Require(nested && !nested->Extend({0},{6}));
      Require(nested->Follow(3,12) == 6 && nested->Extend({0},{9}));
      Require(nested->PrivateJoin(1,9) == cold->PrivateJoin(1,9));
      Require(nested->Follow(3,9) == 6 && nested->Follow(4,6) == 6 &&
              nested->Follow(5,6) == 6 && nested->Follow(0,12) == 9);
      nested->Reset();
      Require(!nested->Follow(3,9) && nested->Extend({0},{9}));
      Require(nested->PrivateJoin(1,9) == !cross);
      auto conservative = ReachingConditions::Analyze(counts_only,{3},{6},memory);
      Require(conservative && conservative->Extend({0},{9}) && !conservative->PrivateJoin(1,9));
    }
  }
}

// Two guards share both a continuation and an abrupt diamond. The
// latter contributes no hit, but an outside edge into its entry must
// still invalidate the cut. Compare every role with the physical DFS.
void SealedBypass() {
  auto* memory = std::pmr::get_default_resource();
  for (unsigned mask = 0; mask < 32; ++mask) {
    const bool outside = (mask & 16) != 0;
    std::vector<Targets> edges(outside ? 9 : 8);
    edges[0] = {1,2};
    edges[1] = edges[2] = Targets{3,7};
    edges[3] = {4,5};
    edges[4] = edges[5] = Targets{6,{}};
    if (outside) edges[8] = {3,{}};
    for (unsigned id = 0; id != 4; ++id)
      if (mask & (1U << id)) std::swap(edges[id][0],edges[id][1]);
    const auto graph = Graph(edges);
    std::vector<std::uint8_t> roots(edges.size());
    roots[0] = 1;
    if (outside) roots[8] = 1;
    std::vector<std::uint32_t> counts(edges.size());
    for (const auto& edge : graph.edges) ++counts[edge.target.value];
    std::vector<std::uint32_t> depths{1,2,2,2,3,3,3,2};
    if (outside) {
      depths.push_back(1);
      for (unsigned id = 3; id <= 6; ++id) --depths[id];
    }
    const ControlAnalysisDomain domain(ControlGraphView{graph},roots,counts,depths);
    const auto physical = ReachingConditions::Analyze(domain,{0},{7},memory);
    struct Summary {
      mutable unsigned visits = 0;
      bool ClosedBypass(std::uint32_t id) const {
        Require(id < 4);
        if (id == 3) ++visits;
        return id == 3;
      }
      std::optional<std::uint32_t> LinearJoin(std::uint32_t) const { return {}; }
    } summary;
    ReachingConditions compact(domain,memory);
    const bool accepted = compact.ExtendDominated({0},{7},summary);
    Require(summary.visits == 1 && accepted == !outside && accepted == physical.has_value());
    if (!accepted) {
      Require(compact.Affected().empty());
      continue;
    }
    Require(std::ranges::equal(physical->Affected(),compact.Affected()));
    for (unsigned i = 0; i < edges.size(); ++i) {
      Require(physical->Follow(i,7) == compact.Follow(i,7));
      Require(physical->PrivateJoin(i,7) == compact.PrivateJoin(i,7));
    }
  }
}

void IncrementalBypassOwnership() {
  // Both 3 and 8 are closed abrupt suffixes before the cut at 9.
  // Only 3 dominates the inner contribution at 4. A second independent
  // component can seed a different proposal after rollback.
  const std::vector<Targets> edges{{1,2},{3,9},{8,9},{4,{}},{5,7},{6,7},{},{},
                                   {10,{}},{},{},{12,14},{13,14},{},{}};
  const auto graph = Graph(edges);
  const ControlGraphView view(graph);
  std::array<std::uint8_t,15> roots{};
  roots[0] = roots[11] = 1;
  std::array<std::uint32_t,15> counts{};
  for (const auto& edge : graph.edges) ++counts[edge.target.value];
  const std::array<std::uint32_t,15> depths{1,2,2,3,4,5,6,5,3,2,4,1,2,3,2};
  const std::array<std::uint32_t,15> parents{15,0,0,1,3,4,5,4,2,0,8,15,11,12,11};
  std::array<std::uint32_t,30> lifting{};
  for (unsigned i = 0; i < parents.size(); ++i) lifting[2*i] = parents[i];
  const ControlAnalysisDomain indexed(view,roots,counts,depths,{lifting,2});
  const ControlAnalysisDomain physical(view,roots,counts,depths);
  Require(indexed.Current() && !ControlAnalysisDomain(view,roots,counts,depths,{lifting,3}).Current());
  struct Summary {
    mutable bool walked_left = false, walked_right = false;
    bool ClosedBypass(std::uint32_t id) const { return id == 3 || id == 8; }
    std::optional<std::uint32_t> LinearJoin(std::uint32_t id) const {
      walked_left |= id == 3;
      walked_right |= id == 8;
      return {};
    }
  };
  auto* memory = std::pmr::get_default_resource();
  ReachingConditions compact(indexed,memory), full(physical,memory);
  {
    // A repeated initial cut keeps its physical answer. A second
    // component and any speculative guards must disappear on restart.
    Summary summary;
    ReachingProposals proposals(indexed,summary,memory);
    Require(proposals.Begin({0},{9}) && !summary.walked_left && !summary.walked_right);
    const auto cold = ReachingConditions::Analyze(physical,{0},{9},memory);
    Require(cold && proposals.Extend({11},{14}));
    Require(proposals.Proof().Follow(11,15) == 14);
    Require(proposals.Begin({0},{9}) && !proposals.Proof().Follow(11,15));
    Require(std::ranges::equal(proposals.Proof().Affected(),cold->Affected()));
    for (unsigned id = 0; id < edges.size(); ++id) {
      Require(proposals.Proof().Follow(id,9) == cold->Follow(id,9));
      Require(proposals.Proof().PrivateJoin(id,9) == cold->PrivateJoin(id,9));
    }
    // Extension 4 -> 7 prevents sealing 3. The next query materializes
    // its ancestor marks together with those of the retained component.
    Require(proposals.Begin({11},{14}) && proposals.Extend({4},{7}));
    Require(proposals.Extend({0},{9}) && summary.walked_left);
    summary.walked_left = false;
    Require(proposals.Begin({11},{14}) && proposals.Proof().Follow(11,15) == 14);
    Require(!proposals.Proof().Follow(4,15) && !proposals.Proof().Follow(0,15));
    Require(proposals.Extend({0},{9}) && !summary.walked_left && !summary.walked_right);
    // Reverse the ownership. The retained header must still prevent
    // sealing 3 after rolling back both indexed and unindexed extensions.
    Require(proposals.Begin({4},{7}));
    for (unsigned retry = 0; retry < 3; ++retry) {
      summary = {};
      Require(proposals.Extend({11},{14}));
      Require(proposals.Extend({0},{9}) && !summary.walked_right);
      Require(summary.walked_left == (retry == 0));
      Require(proposals.Begin({4},{7}) && proposals.Proof().Follow(4,15) == 7);
      Require(!proposals.Proof().Follow(11,15) && !proposals.Proof().Follow(0,15));
    }
    // A full change of seed releases the previously retained ancestors.
    summary = {};
    Require(proposals.Begin({11},{14}) && proposals.Extend({0},{9}));
    Require(!summary.walked_left && !summary.walked_right);
    // An outside contribution to the cut at 9 invalidates header 1.
    // Count the physical bypass query, not just its final outcome.
    struct Physical {
      mutable unsigned visits = 0;
      bool ClosedBypass(std::uint32_t) const { ++visits; return false; }
      std::optional<std::uint32_t> LinearJoin(std::uint32_t) const { return {}; }
    } counted;
    ReachingProposals retried(indexed,counted,memory);
    Require(!retried.Begin({1},{9}) && counted.visits);
    const auto refused = counted.visits;
    Require(!retried.Begin({1},{9}) && counted.visits == refused);
    Require(!retried.Extend({11},{14}));
    Require(retried.Begin({0},{9}) && counted.visits > refused);
    const auto accepted = counted.visits;
    Require(retried.Begin({0},{9}) && counted.visits == accepted);
    Require(!retried.Begin({1},{9}) && retried.Proof().Affected().empty());

    // A failed extension is a fact about the entire ordered prefix.
    // Replaying it must not walk the physical graph again or publish
    // any of its speculative guards.
    Require(retried.Begin({11},{14}) && retried.Extend({4},{7}));
    const auto prefix = counted.visits;
    Require(!retried.Extend({1},{9}) && counted.visits > prefix);
    const auto rejected = counted.visits;
    Require(retried.Begin({11},{14}) && retried.Extend({4},{7}));
    Require(!retried.Extend({1},{9}) && counted.visits == rejected);
    Require(retried.Proof().Follow(4,15) == 7 && !retried.Proof().Follow(1,9));
    // Same header and target, different ownership. The old refusal
    // cannot be consulted even if the independent cold answer agrees.
    Require(retried.Begin({11},{14}));
    Require(!retried.Extend({1},{9}) && counted.visits > rejected);
    Require(!retried.Proof().Follow(4,15));
    Require(retried.Extend({0},{9}) && retried.Proof().Follow(0,15) == 9);
    // Two extensions, one nested inside the last cut. Compare each
    // exposed slice with a separate cold traversal. Interrupt replay
    // after one contribution, then consume the original tail again.
    Require(retried.Begin({4},{7}) && retried.Extend({11},{14}) && retried.Extend({0},{9}));
    const auto visits = counted.visits;
    for (bool partial : {true,false,false}) {
      ReachingConditions cold(indexed,memory);
      const auto compare = [&] {
        const auto& warm = retried.Proof();
        Require(std::ranges::equal(warm.Affected(),cold.Affected()));
        for (unsigned id = 0; id < edges.size(); ++id) {
          for (unsigned stop : {7U,9U,14U,15U}) {
            Require(warm.Follow(id,stop) == cold.Follow(id,stop));
            Require(warm.PrivateJoin(id,stop) == cold.PrivateJoin(id,stop));
          }
        }
        Require(counted.visits == visits);
      };
      Require(retried.Begin({4},{7}) && cold.Extend({4},{7}));
      compare();
      Require(retried.Extend({11},{14}) && cold.Extend({11},{14}));
      compare();
      if (partial) continue;
      Require(retried.Extend({0},{9}) && cold.Extend({0},{9}));
      compare();
    }
    // The same targets in a different order require a fresh proof.
    Require(retried.Begin({4},{7}) && retried.Extend({0},{9}));
    Require(counted.visits > visits && !retried.Proof().Follow(11,15));
    const auto reordered = counted.visits;
    Require(retried.Begin({4},{7}) && retried.Extend({0},{9}) && counted.visits == reordered);
    Require(retried.Extend({11},{14}) && counted.visits > reordered);
  }
  for (bool inside : {true,false,true}) {
    const ControlNodeId header{inside ? 4U : 11U}, target{inside ? 7U : 14U};
    Require(compact.Extend(header,target) && full.Extend(header,target));
    // A rejected cut must leave the old contribution and its
    // outstanding ancestor work intact. Only one arc enters 8.
    const auto published = compact.Affected().size();
    Require(!compact.Extend({2},{8}) && compact.Affected().size() == published);
    Require(compact.Follow(header.value,target.value) == target.value);
    Summary local, conservative;
    Require(compact.ExtendDominated({0},{9},local));
    Require(full.ExtendDominated({0},{9},conservative));
    Require(local.walked_left == inside && !local.walked_right);
    Require(conservative.walked_left && conservative.walked_right);
    Require(std::ranges::equal(compact.Affected(),full.Affected()));
    for (unsigned id = 0; id < edges.size(); ++id) {
      Require(compact.Follow(id,9) == full.Follow(id,9));
      Require(compact.PrivateJoin(id,9) == full.PrivateJoin(id,9));
    }
    compact.Reset();
    full.Reset();
  }
}

void ReachingCorridors() {
  // Predicate 1 reaches 8 through two private corridors. The second
  // one can also return early. No corridor is itself a predicate.
  const std::vector<Targets> edges{{1,8},{2,5},{3,{}},{4,{}},{8,{}},
                                   {6,{}},{7,{}},{8,9},{},{}};
  const auto graph = Graph(edges);
  const ControlGraphView physical(graph);
  std::array<std::uint8_t,10> roots{1};
  std::array<std::uint32_t,10> counts{};
  for (const auto& edge : graph.edges) ++counts[edge.target.value];
  CheckCutOwnership(edges,8,graph,counts);
  const std::array<std::uint32_t,10> depths{1,2,3,4,5,3,4,5,2,6};
  const ControlAnalysisDomain domain(physical,roots,counts,depths);
  struct Boundaries {
    bool ClosedBypass(std::uint32_t id) const {
      Require(id != 3 && id != 4 && id != 6);
      return false;
    }
    std::optional<std::uint32_t> LinearJoin(std::uint32_t) const { return {}; }
  } boundaries;
  ReachingConditions compact(domain,std::pmr::get_default_resource());
  Require(compact.ExtendDominated({0},{8},boundaries));
  Require(compact.PrivateJoin(1,8) && compact.Follow(7,8) == 8);
  compact.Reset();
  Require(compact.Extend({0},{8}) && compact.PrivateJoin(1,8));

  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> links;
  for (unsigned i = 0; i < edges.size(); ++i) nodes.push_back(physical.Node({i}));
  for (unsigned i = 0; i < graph.edges.size(); ++i) links.push_back(physical.Arc({i}));
  for (unsigned id : {3U,4U,6U}) {
    nodes[id].lexical_store = true;
    const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
    const ControlAnalysisDomain blocked(view,roots,counts,depths);
    Require(!ReachingConditions::Analyze(blocked,{0},{8},std::pmr::get_default_resource()));
    nodes[id].lexical_store = false;
  }
}

void SealedInterior() {
  std::vector<Targets> edges(8);
  edges[0] = {1,2};
  edges[1] = {3,4};
  edges[3] = edges[4] = Targets{5,{}};
  edges[2] = {7,{}};
  edges[5] = {7,6};
  const std::array<std::uint8_t,8> roots{1};
  const std::array<std::uint32_t,8> depths{1,2,2,3,3,3,4,2};
  auto* memory = std::pmr::get_default_resource();
  for (unsigned mask = 0; mask < 8; ++mask) {
    auto variant = edges;
    for (unsigned i : {0U,1U,5U})
      if (mask & (1U << (i == 5 ? 2 : i))) std::swap(variant[i][0],variant[i][1]);
    const auto graph = Graph(variant);
    std::array<std::uint32_t,8> counts{};
    for (const auto& arc : graph.edges) ++counts[arc.target.value];
    CheckCutOwnership(variant,7,graph,counts);
    const ControlAnalysisDomain domain(ControlGraphView{graph}, roots, counts, depths);
    const auto physical = ReachingConditions::Analyze(domain,{0},{7},memory);
    struct Sealed {
      bool ClosedBypass(std::uint32_t) const { return false; }
      mutable bool visited = false;
      std::optional<std::uint32_t> LinearJoin(std::uint32_t id) const {
        Require(id != 3 && id != 4);
        if (id != 1) return {};
        visited = true;
        return 5;
      }
    } sealed;
    ReachingConditions compact(domain,memory);
    Require(physical && compact.ExtendDominated({0},{7},sealed) && sealed.visited);
    Require(std::ranges::equal(physical->Affected(),compact.Affected()));
    for (unsigned i = 0; i < edges.size(); ++i) {
      Require(physical->Follow(i,7) == compact.Follow(i,7));
      Require(physical->PrivateJoin(i,7) == compact.PrivateJoin(i,7));
    }
    compact.Reset();
    Require(compact.Extend({0},{7}));
  }
}

void ContinuationLocalScopes() {
  // Two disputed cuts. The second continuation owns both pairs.
  // A separate entry also carries a demand unrelated to either cut.
  const auto graph = Graph({{1,4},{2,5},{5,3},{4,5},{},{6,12},{7,{}},{8,9},{12,{}},
                            {10,11},{11,12},{},{13,{}},{14,{}},{15,{}},{},{17,{}},{}});
  const ControlGraphView physical(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
  for (unsigned i = 0; i < physical.ArcCount(); ++i) arcs.push_back(physical.Arc({i}));
  const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
  const std::array entries{ControlId{0},ControlId{16}};
  const auto plain = BuildControlSkeleton(view,entries);
  VerifyControlSkeleton(view,entries,plain);
  Require(plain.nodes[5].next == ControlId{12});
  const std::array demands{ControlScopeDemand{{14},{12}},ControlScopeDemand{{15},{13}},
                           ControlScopeDemand{{17},{16}}};
  for (std::size_t count = 1; count <= demands.size(); ++count) {
    const auto plan = BuildControlSkeleton(view,entries,std::span(demands).first(count));
    VerifyControlSkeleton(view,entries,plan);
    Require(plan.nodes == plain.nodes && plan.edges == plain.edges);
    // Duplicating the same confinement requirement cannot change a
    // continuation, including when it forces a mixed-ancestor index.
    auto repeated = std::vector<ControlScopeDemand>(demands.begin(),demands.begin()+count);
    repeated.insert(repeated.end(),demands.begin(),demands.begin()+count);
    const auto again = BuildControlSkeleton(view,entries,repeated);
    VerifyControlSkeleton(view,entries,again);
    Require(again.nodes == plain.nodes && again.edges == plain.edges);
  }
}

void SharedTailScope() {
  // The disputed follow 16 has two sources under 3. Beyond it the
  // terminal at 19 also receives an edge from outside this region.
  const auto graph = Graph({{1,{}}, {15,2}, {3,{}}, {4,16}, {5,{}}, {9,6},
      {7,9}, {9,8}, {16,{}}, {12,10}, {11,13}, {}, {}, {14,{}}, {},
      {19,{}}, {18,17}, {18,19}, {}, {}, {0,{}}});
  const ControlGraphView normal(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (unsigned i = 0; i < normal.NodeCount(); ++i) nodes.push_back(normal.Node({i}));
  for (unsigned i = 0; i < normal.ArcCount(); ++i) arcs.push_back(normal.Arc({i}));
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
  // Entry 20 and its successor 0 precede both regions. Node 2 is
  // outside the inner region but reachable from the outer header 1
  // whose join at 19 must also be recovered.
  const std::array entries{ControlId{20}};
  const auto plain = BuildControlSkeleton(view, entries);
  VerifyControlSkeleton(view, entries, plain);
  Require(plain.nodes[3].next == ControlId{16});
  const std::array outside{ControlScopeDemand{{20},{0}}};
  const auto scoped = BuildControlSkeleton(view, entries, outside);
  VerifyControlSkeleton(view, entries, scoped);
  Require(plain.nodes == scoped.nodes && plain.edges == scoped.edges);
  for (unsigned capture : {2U, 3U, 16U, 19U}) {
    // The declaration at 0 must remain visible through its capture.
    // Compare a single pair, an independent pair forcing the index,
    // and two demands with the same common ancestor.
    const ControlScopeDemand pair{{0},{capture}};
    const std::array mixed{pair,outside.front()};
    const std::array uniform{pair,ControlScopeDemand{{0},{16}}};
    using Demands = std::span<const ControlScopeDemand>;
    for (auto demands : {Demands{&pair,1}, Demands{mixed}, Demands{uniform}}) {
      try { (void)BuildControlSkeleton(view, entries, demands); }
      catch (const ControlFailure& failure) {
        Require(failure.control.node.node == 16);
        continue;
      }
      Require(false);
    }
  }
}

void MultipleContinuations() {
  std::vector<Targets> targets(19);
  for (auto base : {0U, 6U, 13U}) {
    targets[base] = {base+1, base+2};
    targets[base+1] = {base+3, base+4};
    targets[base+2] = {base+3, {}};
    targets[base+3] = {base+4, base+5};
  }
  // An independent query can enter the same conditional contributors.
  // Even with a distinct header it cannot replace the first proof.
  targets[12] = {1, 4};
  const auto graph = Graph(targets);
  std::vector<std::uint8_t> roots(targets.size());
  roots[0] = roots[6] = roots[12] = roots[13] = 1;
  const ControlGraphView original{graph};
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (std::uint32_t i = 0; i < original.NodeCount(); ++i) nodes.push_back(original.Node({i}));
  for (std::uint32_t i = 0; i < original.ArcCount(); ++i) arcs.push_back(original.Arc({i}));
  nodes[16].completion = ControlCompletion::kAfterClose;
  const ControlAnalysisDomain domain(
      ControlGraphView(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs}), roots);
  for (auto base : {0U, 6U}) {
    const auto other = 6U - base;
    auto plan = ReachingConditions::Analyze(domain, {base}, {base+4}, std::pmr::get_default_resource());
    Require(plan);
    const auto initial = plan->Affected().size();
    Require(!plan->Extend({base}, {base+4}));
    Require(!plan->Extend({13}, {17}) && !plan->Follow(13, 19));
    if (!base) Require(!plan->Extend({12}, {4}));
    // This unsuccessful query walks a bypass before the next valid one.
    Require(!plan->Extend({other}, {other+5}));
    Require(plan->Affected().size() == initial && plan->Follow(base, 19) == base+4);
    // Recycle the full query stamp space with failed DFS attempts. The
    // first committed header must survive and the next guard must not
    // inherit a bypass or a pending frame from a different query.
    if (!base) {
      // 65535 nonzero stamps. Reuse the exact stamp of the other+5 query.
      for (unsigned i = 1; i < 65535; ++i) Require(!plan->Extend({13}, {17}));
    }
    Require(plan->Affected().size() == initial && plan->Follow(base, 19) == base+4);
    Require(plan->Extend({other}, {other+4}));
    for (const auto id : plan->Affected()) Require(id.value >= other && id.value < other+4);
    for (auto start : {0U, 6U}) {
      Require(plan->Follow(start, 19) == start+4);
      Require(plan->Follow(start+3, start+4) == start+4);
      Require(!plan->Follow(start+3, 19));
    }
    Require(!plan->Extend({12}, {4}) && !plan->Follow(12, 19));
    // Roll back both accepted contributions and the rejected extension.
    // Compare the next target with a fresh proof in the same domain.
    plan->Reset();
    Require(plan->Affected().empty());
    for (auto start : {0U, 6U}) {
      Require(!plan->Follow(start, 19) && !plan->Follow(start+3, start+4));
    }
    Require(!plan->Extend({13}, {17}));
    Require(plan->Extend({other}, {other+4}));
    const auto fresh = ReachingConditions::Analyze(domain, {other}, {other+4},
                                                   std::pmr::get_default_resource());
    Require(fresh);
    for (unsigned i = 0; i < targets.size(); ++i) {
      for (unsigned stop : {4U, 10U, 19U})
        Require(fresh->Follow(i, stop) == plan->Follow(i, stop));
    }
  }
}

// Alternate the order of two independent entries. A layout retry in the
// shared suffix must preserve both a completed prefix and a pending entry.
void IndependentEntryOrder() {
  auto graph = Shared(3);
  const auto start = static_cast<std::uint32_t>(graph.blocks.size());
  std::vector<Targets> targets(start + 4);
  for (const auto& edge : graph.edges)
    targets[edge.source.value][edge.successor] = edge.target.value;
  targets[start] = {start + 1, start + 2};
  targets[start + 1] = {start + 3, {}};
  targets[start + 2] = {start + 3, {}};
  const auto combined = Graph(targets);
  const ControlGraphView view(combined);
  std::array<ControlId, 2> entries{ControlId{0}, ControlId{start}};
  const auto before = BuildControlSkeleton(view, entries);
  VerifyControlSkeleton(view, entries, before);
  std::swap(entries[0], entries[1]);
  const auto after = BuildControlSkeleton(view, entries);
  VerifyControlSkeleton(view, entries, after);
  Require(before.entry != after.entry);
  Require(before.nodes == after.nodes && before.edges == after.edges);
  Require(after.nodes[start].next == ControlId{start + 3});
}

// A queued component can change its own follow preferences without
// affecting the duplicate already reached in a crossing component.
// Neither membership nor the original failure witness may move.
void QueuedRefinementFailure() {
  std::vector<Targets> edges{{1,2},{3,4},{4,3},{},{}};
  const auto separate = Graph(edges);
  const auto queued = Shared(2);
  const auto offset = static_cast<std::uint32_t>(edges.size());
  edges.resize(offset + queued.blocks.size());
  for (auto arc : queued.edges)
    edges[offset + arc.source.value][arc.successor] = offset + arc.target.value;
  const auto combined = Graph(edges);
  const auto witness = [](const auto& graph, std::span<const ControlId> entries) {
    try { (void)BuildControlSkeleton(ControlGraphView{graph},entries); }
    catch (const ControlFailure& failure) {
      Require(failure.kind == ControlError::kCrossEntry);
      Require(std::get<ControlOwnershipError>(failure.cause) == ControlOwnershipError::kDuplicate);
      return failure.control;
    }
    std::abort();
  };
  const std::array single{ControlId{0}};
  const std::array both{ControlId{offset},ControlId{0}};
  const auto expected = witness(separate,single);
  const auto actual = witness(combined,both);
  Require(actual == expected);
}

// Each entry has its own disputed follow. A rewind in one component
// must leave the queued siblings and all prior claims in their own
// namespaces, even after an older stack slot would have been overwritten.
void QueuedSiblingContinuations() {
  const auto part = Shared(2);
  const auto width = static_cast<std::uint32_t>(part.blocks.size());
  std::array<ControlId, 5> entries{};
  std::vector<Targets> targets(width * entries.size());
  for (std::uint32_t i = 0; i < entries.size(); ++i) {
    const auto base = width * i;
    entries[i] = ControlId{base};
    for (const auto& edge : part.edges)
      targets[base + edge.source.value][edge.successor] = base + edge.target.value;
  }
  const auto graph = Graph(targets);
  const ControlGraphView view(graph);
  const auto first = BuildControlSkeleton(view, entries);
  VerifyControlSkeleton(view, entries, first);
  for (const auto entry : entries)
    Require(first.nodes[entry.value].next == ControlId{entry.value + 8});
  for (std::size_t round = 1; round < entries.size(); ++round) {
    std::rotate(entries.begin(), entries.begin() + 1, entries.end());
    const auto rotated = BuildControlSkeleton(view, entries);
    VerifyControlSkeleton(view, entries, rotated);
    Require(rotated.entry == entries.front());
    Require(first.nodes == rotated.nodes && first.edges == rotated.edges);
  }
}

void Check(std::uint32_t count) {
  const auto graph = Shared(count);
  const auto result = BuildControlPlan(graph);
  if (!std::holds_alternative<ControlPlan>(result)) {
    std::cerr << "count=" << count << " error=" << static_cast<unsigned>(ControlResultError(result));
    if (const auto* failure = std::get_if<ControlFailure>(&result))
      std::cerr << " node=" << failure->control.node.node << " current=" << failure->control.current.first.node;
    std::cerr << '\n';
  }
  Require(std::holds_alternative<ControlPlan>(result));
  const auto& plan = std::get<ControlPlan>(result);
  Require(plan.nodes.size() == graph.blocks.size() && plan.edges.size() == graph.edges.size());
  Require(plan.nodes[0].next == ControlId{8});
  Require(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
  auto bad = plan; bad.nodes[5].next = ControlId{7}; Rejected(graph, bad);
  bad = plan; bad.nodes[6].arms->taken = ControlId{7}; Rejected(graph, bad);
  bad = plan; bad.edges[0].owner = ControlId{1}; Rejected(graph, bad);
  bad = plan; bad.nodes[7].next.reset(); Rejected(graph, bad);
  auto changed = graph; changed.edges[0].target = {9}; Rejected(changed, plan);
  changed = graph; changed.ops.back().operation = analysis::ValueNop{}; Rejected(changed, plan);
  const auto split = Split(graph);
  const auto split_result = BuildControlPlan(split);
  Require(std::holds_alternative<ControlPlan>(split_result));
  Require(std::holds_alternative<std::uint64_t>(VerifyControlPlan(split, std::get<ControlPlan>(split_result))));
  std::vector<Targets> reordered(graph.blocks.size());
  const auto renamed = [&](std::uint32_t id) {
    return id == 0 ? 0U : static_cast<std::uint32_t>(graph.blocks.size()) - id;
  };
  for (const auto& edge : graph.edges)
    reordered[renamed(edge.source.value)][edge.successor] = renamed(edge.target.value);
  const auto permuted = Graph(reordered);
  const auto permuted_result = BuildControlPlan(permuted);
  Require(std::holds_alternative<ControlPlan>(permuted_result));
  Require(std::holds_alternative<std::uint64_t>(VerifyControlPlan(permuted, std::get<ControlPlan>(permuted_result))));
  // A projection carries completion facts separately; an unknown normal port
  // must not gain source-return semantics from the candidate layout.
  const ControlGraphView normal(graph);
  std::vector<ControlVertex> nodes; std::vector<ControlLink> edges;
  for (std::uint32_t n = 0; n < normal.NodeCount(); ++n) nodes.push_back(normal.Node({n}));
  for (std::uint32_t e = 0; e < normal.ArcCount(); ++e) edges.push_back(normal.Arc({e}));
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, nodes, edges});
  const ControlId root{0};
  const auto projected = BuildControlSkeleton(view, {&root, 1});
  VerifyControlSkeleton(view, {&root, 1}, projected);
  nodes.back().termination = ControlTermination::kNormal;
  bool refused = false;
  try { VerifyControlSkeleton(view, {&root, 1}, projected); }
  catch (ControlError) { refused = true; }
  Require(refused);

  Require(std::holds_alternative<ControlPlan>(BuildControlPlan(graph)));
}
}  // namespace
int main() {
  ConditionalContinuation();
  IndirectContributors();
  JoinAsPredicate();
  DecisionCutOwnership();
  MixedDecisionCuts();
  ReopenBoundedChoice();
  CheckReachingPaths();
  NormalPortIsolation();
  CaptureBoundaries();
  NestedCaptureBoundaries();
  LoopCaptureBoundaries();
  NestedDecisionSlots();
  BoundedContinuations();
  ContractedCutOwnership();
  SealedBypass();
  IncrementalBypassOwnership();
  ReachingCorridors();
  SealedInterior();
  ContinuationLocalScopes();
  SharedTailScope();
  MultipleContinuations();
  IndependentEntryOrder();
  QueuedRefinementFailure();
  QueuedSiblingContinuations();
  CompletionKinds();
  SharedPostdominatorRows();
  MixedPredicateQueries();
  ReversedSharedTail();
  MultiExit();
  MixedExitComponents();
  NestedPrefix();
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) Check(count);
}
