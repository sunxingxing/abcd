// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/control_skeleton.h"
#include "../../../src/source/forward_control.h"
#include "abcd/source/tree_printer.h"
#include "analysis/ssa_fixture.h"
#include "analysis/shared_exit_fixture.h"

#include <sstream>
#include <string_view>

namespace {
using namespace abcd;
using namespace abcd::source;
void ForwardProjectedIteratorExit() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId entry{0}, bypass{1}, header{2}, body{3}, exhausted{4}, selected{5}, join{6};
  const ScopedControlEntry root{entry, {}};
  for (const auto steps : {0U, 1U, 200U, 201U, 400U}) {
    for (const auto done : {Kind::kTaken, Kind::kFallthrough}) {
      const bool taken = done == Kind::kTaken;
      std::vector<ControlVertex> nodes(join.value + 1 + steps);
      std::vector<ControlLink> arcs;
      ControlLoopLayout loops;
      loops.loops.push_back({header, {}});
      loops.owners.resize(nodes.size(), LoopId{0});
      analysis::EdgeId selected_edge{};
      for (std::uint32_t n = 0; n < nodes.size(); ++n) {
        const ControlNodeId site{n};
        auto& node = nodes[n];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          arcs.push_back({site, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
        };
        if (site == header) { add(taken ? exhausted : body); add(taken ? body : exhausted); }
        else if (site == body) {
          add(steps ? ControlNodeId{join.value + 1} : header);
          selected_edge = {static_cast<std::uint32_t>(arcs.size())};
          add(selected);
        } else if (n > join.value) {
          add(n + 1 < nodes.size() ? ControlNodeId{n + 1} : header);
        } else {
          loops.owners[n].reset();
          if (site == entry) { add(header); add(bypass); }
          else if (site == bypass) { add(exhausted); add(selected); }
          else if (site != join) add(join);
          else node.termination = ControlTermination::kAbrupt;
        }
      }
      const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
      const LoopExitConstraint exhaustion{header, header, done};
      for (const auto fallback : {ControlFallback::kNone, ControlFallback::kForward}) {
        const auto proof = fallback == ControlFallback::kNone ? std::span{&exhaustion, 1} :
            std::span<const LoopExitConstraint>{};
        bool refused = false;
        try {
          (void)BuildLoopControl(graph, {&root, 1}, loops, fallback, {}, proof);
        } catch (ControlError error) {
          refused = error == ControlError::kLoopExits;
        }
        test::Check(refused);
      }
      auto plan = BuildLoopControl(graph, {&root, 1}, loops, ControlFallback::kForward, {}, {&exhaustion, 1});
      VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, {&exhaustion, 1});
      test::Check(plan.forward_regions && plan.loops[0].exit == analysis::WorkBlockId{exhausted.value});
      const auto label = std::ranges::find_if(plan.nodes, [&](const auto& node) {
        const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        return transfer && transfer->source == RegionTransferSource{selected_edge};
      });
      test::Check(label != plan.nodes.end());
      std::get<RegionTransfer>(label->synthetic).source = LoopId{0};
      bool refused = false;
      try {
        VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, {&exhaustion, 1});
      } catch (ControlError error) {
        refused = error == ControlError::kInvalidGraph;
      }
      test::Check(refused);
    }
  }
}

void ProjectedIteratorAfterOrdinaryLoop() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId head{0}, body{1}, left{2}, right{3}, next{4}, latch{5}, done{6};
  const ScopedControlEntry root{head, {}};
  std::vector<ControlVertex> nodes{
      {{0}, 2}, {{2}, 2}, {{4}, 1}, {{5}, 1}, {{6}, 2}, {{8}, 1},
      {{9}, 0, ControlTermination::kAbrupt}};
  nodes[left.value].acquires_iterator = nodes[right.value].acquires_iterator = true;
  const std::vector<ControlLink> arcs{
      {head, body, Kind::kTaken, 0}, {head, left, Kind::kFallthrough, 1},
      {body, head, Kind::kTaken, 0}, {body, right, Kind::kFallthrough, 1},
      {left, next, Kind::kTaken, 0}, {right, next, Kind::kTaken, 0},
      {next, latch, Kind::kTaken, 0}, {next, done, Kind::kFallthrough, 1},
      {latch, next, Kind::kTaken, 0}};
  ControlLoopLayout loops;
  loops.loops = {{next, {}, 2, 4}, {head, {}, 0, 7}};
  loops.owners = {LoopId{1}, LoopId{1}, {}, {}, LoopId{0}, LoopId{0}, {}};
  loops.complete_iterator_exhaustions = true;
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  const LoopExitConstraint constraint{next, next, Kind::kFallthrough};
  auto plan = BuildLoopControl(graph, {&root, 1}, loops, ControlFallback::kForward, {}, {&constraint, 1});
  VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, {&constraint, 1});
  test::Check(plan.forward_regions && plan.loops[0].exit == analysis::WorkBlockId{done.value} &&
              !plan.loops[1].exit);
  // An unproved iterator census must not authorize ordinary forwarding.
  loops.complete_iterator_exhaustions = false;
  bool refused = false;
  try {
    VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, {&constraint, 1});
  } catch (ControlError error) {
    refused = error == ControlError::kCrossEntry || error == ControlError::kLoopExits ||
              error == ControlError::kInvalidGraph;
  }
  test::Check(refused);
}

void ForwardNestedIteratorExhaustion() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{2}, inner{4}, outer_exit{6}, inner_exit{7};
  const std::vector<ControlVertex> nodes{
      {{0}, 2}, {{2}, 2}, {{4}, 2}, {{6}, 2}, {{8}, 2}, {{10}, 1},
      {{11}, 1}, {{12}, 1}, {{13}, 0, ControlTermination::kAbrupt}};
  const std::vector<ControlLink> arcs{
      {{0}, outer, Kind::kTaken, 0}, {{0}, {1}, Kind::kFallthrough, 1},
      {{1}, outer_exit, Kind::kTaken, 0}, {{1}, inner_exit, Kind::kFallthrough, 1},
      {outer, {3}, Kind::kTaken, 0}, {outer, outer_exit, Kind::kFallthrough, 1},
      {{3}, inner, Kind::kTaken, 0}, {{3}, outer, Kind::kFallthrough, 1},
      {inner, {5}, Kind::kTaken, 0}, {inner, inner_exit, Kind::kFallthrough, 1},
      {{5}, inner, Kind::kTaken, 0},
      {outer_exit, {8}, Kind::kTaken, 0}, {inner_exit, {8}, Kind::kTaken, 0}};
  ControlLoopLayout loops;
  loops.loops = {{inner, LoopId{1}}, {outer, {}}};
  loops.owners = {{}, {}, LoopId{1}, LoopId{1}, LoopId{0}, LoopId{0}, {}, {}, {}};
  const ScopedControlEntry root{{0}, {}};
  const auto constraints = std::array{
      LoopExitConstraint{inner, inner, Kind::kFallthrough},
      LoopExitConstraint{outer, outer, Kind::kFallthrough}};
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  bool refused = false;
  try {
    (void)BuildLoopControl(graph, {&root, 1}, loops, ControlFallback::kForward, {}, std::span{constraints}.first(1));
  } catch (ControlError error) {
    refused = error == ControlError::kLoopExits;
  }
  test::Check(refused);
  // With the same arcs, a complete protocol census identifying only
  // the inner iterator proves that the outer loop is ordinary. Its two
  // labels can use the raw branch and the completed inner wrapper.
  auto mixed = loops;
  mixed.complete_iterator_exhaustions = true;
  const auto inner_only = std::span{constraints}.first(1);
  const auto ordinary = BuildLoopControl(graph, {&root, 1}, mixed, ControlFallback::kForward, {}, inner_only);
  VerifyLoopForwardControl(graph, {&root, 1}, mixed, ordinary, {}, inner_only);
  test::Check(ordinary.forward_regions && ordinary.loops[0].exit == analysis::WorkBlockId{inner_exit.value} &&
              !ordinary.loops[1].exit);
  refused = false;
  try {
    VerifyLoopForwardControl(graph, {&root, 1}, loops, ordinary, {}, inner_only);
  } catch (ControlError error) {
    refused = error == ControlError::kLoopExits;
  }
  test::Check(refused);
  const auto plan = BuildLoopControl(graph, {&root, 1}, loops, ControlFallback::kForward, {}, constraints);
  VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, constraints);
  test::Check(plan.forward_regions && plan.loops[0].exit == analysis::WorkBlockId{inner_exit.value} &&
      plan.loops[1].exit == analysis::WorkBlockId{outer_exit.value});
  test::Check(std::ranges::any_of(plan.nodes, [&](const auto& node) {
    const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
    return transfer && transfer->source == RegionTransferSource{LoopId{0}} &&
        plan.forward_regions->regions[transfer->scope.value].target == analysis::WorkBlockId{inner_exit.value};
  }));
}

void ExhaustionContinuesEnclosingLoop() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, inner{1}, body{2}, selected{3}, finish{4};
  const ScopedControlEntry root{outer, {}};
  for (const auto padding : {0U, 1U, 200U, 201U}) {
    for (const auto done_kind : {Kind::kTaken, Kind::kFallthrough}) {
      std::vector<ControlVertex> nodes(finish.value + 1 + padding);
      std::vector<ControlLink> arcs;
      ControlLoopLayout loops;
      loops.loops = {{inner, LoopId{1}}, {outer, {}}};
      loops.owners.resize(nodes.size(), LoopId{0});
      loops.owners[outer.value] = loops.owners[selected.value] = LoopId{1};
      loops.owners[finish.value].reset();
      analysis::EdgeId exhausted{}, selected_edge{};
      for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        const ControlNodeId at{i};
        auto& node = nodes[i];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          const analysis::EdgeId edge{static_cast<std::uint32_t>(arcs.size())};
          arcs.push_back({at, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
          return edge;
        };
        if (at == outer) { add(inner); add(finish); }
        else if (at == inner) {
          if (done_kind == Kind::kTaken) { exhausted = add(outer); add(body); }
          else { add(body); exhausted = add(outer); }
        } else if (at == body) {
          add(padding ? ControlNodeId{finish.value + 1} : inner);
          selected_edge = add(selected);
        } else if (at == selected) add(outer);
        else if (at == finish) node.termination = ControlTermination::kAbrupt;
        else add(i + 1 == nodes.size() ? inner : ControlNodeId{i + 1});
      }
      const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
      const LoopExitConstraint constraint{inner, inner, done_kind};
      const auto proof = std::span{&constraint, 1};
      auto plan = BuildLoopControl(graph, {&root, 1}, loops, ControlFallback::kForward, {}, proof);
      VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, proof);
      const auto& iterator = plan.loops[0];
      test::Check(plan.forward_regions && iterator.exit == analysis::WorkBlockId{outer.value});
      const auto exhausted_from = std::ranges::find_if(plan.nodes, [&](const auto& node) {
        const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic);
        return transfer && transfer->loop == LoopId{0} && transfer->kind == LoopTransferKind::kBreak &&
            transfer->source == ControlTransferSource{exhausted};
      });
      test::Check(exhausted_from != plan.nodes.end());
      const auto explicit_exit = std::ranges::find_if(plan.nodes, [&](const auto& node) {
        const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        return transfer && transfer->source == RegionTransferSource{selected_edge};
      });
      test::Check(explicit_exit != plan.nodes.end());
      const auto scope = std::get<RegionTransfer>(explicit_exit->synthetic).scope;
      test::Check(plan.forward_regions->regions[scope.value].target == analysis::WorkBlockId{selected.value});
      std::get<RegionTransfer>(explicit_exit->synthetic).source = exhausted;
      bool refused = false;
      try { VerifyLoopForwardControl(graph, {&root, 1}, loops, plan, {}, proof); }
      catch (ControlError error) { refused = error == ControlError::kInvalidGraph; }
      test::Check(refused);
    }
  }
}

void RetainIteratorAcquisitionWithItsWrapper() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, inner{1}, body{2}, acquisition{3},
      following{4}, item{5}, resume{6}, finish{7};
  constexpr LoopId following_loop{0}, inner_loop{1}, outer_loop{2};
  const ScopedControlEntry root{outer, {}};
  std::vector<ControlVertex> nodes{
      {{0}, 2}, {{2}, 2}, {{4}, 2}, {{6}, 1}, {{7}, 2}, {{9}, 1},
      {{10}, 1}, {{11}, 0, ControlTermination::kAbrupt}};
  nodes[acquisition.value].acquires_iterator = true;
  const std::vector<ControlLink> arcs{
      {outer, inner, Kind::kTaken, 0}, {outer, finish, Kind::kFallthrough, 1},
      {inner, body, Kind::kTaken, 0}, {inner, outer, Kind::kFallthrough, 1},
      {body, inner, Kind::kTaken, 0}, {body, acquisition, Kind::kFallthrough, 1},
      {acquisition, following, Kind::kTaken, 0},
      {following, item, Kind::kTaken, 0}, {following, resume, Kind::kFallthrough, 1},
      {item, following, Kind::kTaken, 0}, {resume, outer, Kind::kTaken, 0}};
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  const LoopExitConstraint exhaustion{inner, inner, Kind::kFallthrough};
  const auto proof = std::span{&exhaustion, 1};
  enum class Enclosure {
    kSibling, kNaturalChild, kAcquisitionOnly, kConflictingEntries, kMissingDominance, kVerifiedBody
  };
  for (const auto enclosure : {Enclosure::kSibling, Enclosure::kNaturalChild,
          Enclosure::kAcquisitionOnly, Enclosure::kConflictingEntries, Enclosure::kMissingDominance,
          Enclosure::kVerifiedBody}) {
    const bool body_proved = enclosure == Enclosure::kVerifiedBody;
    const bool dominates = enclosure != Enclosure::kMissingDominance;
    const auto natural = enclosure == Enclosure::kNaturalChild ? inner_loop : outer_loop;
    const auto parent = body_proved ? inner_loop : natural;
    ControlLoopLayout layout;
    layout.loops = {{following, natural, 5, 8}, {inner, outer_loop, 2, dominates ? 8u : 4u}, {outer, {}, 1, 9}};
    layout.owners = {outer_loop, inner_loop, inner_loop, outer_loop, following_loop, following_loop, outer_loop, {}};
    layout.iterator_entries = {{acquisition, following}};
    if (body_proved || !dominates || enclosure == Enclosure::kConflictingEntries)
      layout.iterator_body_scopes = {{acquisition, inner}, {following, inner}, {resume, inner}};
    if (enclosure == Enclosure::kConflictingEntries) layout.iterator_entries.push_back({acquisition, inner});
    if (enclosure == Enclosure::kAcquisitionOnly) layout.iterator_body_scopes = {{acquisition, inner}};
    ExtendLoopExitCorridors(graph, {&outer, 1}, layout, proof);
    test::Check(layout.loops[following_loop.value].parent == parent);
    if (enclosure == Enclosure::kConflictingEntries) continue;
    test::Check(layout.owners[acquisition.value] == parent);
    if (body_proved) test::Check(layout.owners[resume.value] == inner_loop);
    if (parent == outer_loop) {
      const auto plan = BuildLoopControl(graph, {&root, 1}, layout, ControlFallback::kForward, {}, proof);
      VerifyLoopForwardControl(graph, {&root, 1}, layout, plan, {}, proof);
      test::Check(plan.loops[inner_loop.value].exit == analysis::WorkBlockId{outer.value});
      const auto entry = std::ranges::find_if(plan.nodes, [&](const auto& node) {
        const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        return transfer && transfer->source == RegionTransferSource{analysis::EdgeId{5}};
      });
      test::Check(entry != plan.nodes.end());
      const auto scope = std::get<RegionTransfer>(entry->synthetic).scope;
      test::Check(plan.forward_regions->regions[scope.value].target == analysis::WorkBlockId{acquisition.value});
    }
  }
}

void OrdinaryLoopBeforeClose() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId acquisition{0}, iterator{1}, branch{2}, child{3}, close{4}, finish{5};
  constexpr LoopId ordinary{0}, native{1};
  std::vector<ControlVertex> nodes{{{0}, 1}, {{1}, 2}, {{3}, 2}, {{5}, 2}, {{7}, 1},
      {{8}, 0, ControlTermination::kAbrupt}};
  nodes[acquisition.value].acquires_iterator = true;
  nodes[close.value].completion = ControlCompletion::kAfterClose;
  const std::vector<ControlLink> arcs{
      {acquisition, iterator, Kind::kTaken, 0},
      {iterator, branch, Kind::kTaken, 0}, {iterator, finish, Kind::kFallthrough, 1},
      {branch, iterator, Kind::kTaken, 0}, {branch, child, Kind::kFallthrough, 1},
      {child, child, Kind::kTaken, 0}, {child, close, Kind::kFallthrough, 1},
      {close, finish, Kind::kTaken, 0}};
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  const LoopExitConstraint exhausted{iterator, iterator, Kind::kFallthrough};
  for (bool covered : {false, true}) for (bool dominates : {false, true}) for (bool complete : {false, true}) {
    ControlLoopLayout layout;
    layout.loops = {{child, {}, 4, 5}, {iterator, {}, 1, dominates ? 6u : 3u}};
    layout.owners = {{}, native, native, ordinary, {}, {}};
    layout.iterator_entries = {{acquisition, iterator}};
    layout.complete_iterator_exhaustions = complete;
    if (covered) layout.iterator_body_scopes.push_back({child, iterator});
    layout.iterator_body_scopes.push_back({close, iterator});
    ExtendLoopExitCorridors(graph, {&acquisition, 1}, layout, {&exhausted, 1});
    const bool nested = covered && dominates && complete;
    test::Check((layout.loops[ordinary.value].parent == native) == nested);
    test::Check((layout.owners[close.value] == native) == nested);
    test::Check(!layout.owners[finish.value]);
  }
}

void NestedIteratorExitOwnership(bool local_break) {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, parent{1}, select{2}, inner{3}, item{4},
      parent_latch{5}, outer_latch{6}, outer_exit{7}, first_tail{8};
  constexpr LoopId inner_loop{0}, parent_loop{1}, outer_loop{2};
  for (const auto length : {1U, 200U, 201U, 400U}) {
    for (const bool outside_entry : {false, true}) {
      const ControlNodeId close{first_tail.value + length};
      std::vector<ControlVertex> nodes(close.value + 1);
      std::vector<ControlLink> arcs;
      ControlLoopLayout layout;
      layout.loops = {{inner, parent_loop}, {parent, outer_loop}, {outer, {}}};
      layout.owners.resize(nodes.size());
      for (const auto node : {outer, outer_latch}) layout.owners[node.value] = outer_loop;
      for (const auto node : {parent, select, parent_latch}) layout.owners[node.value] = parent_loop;
      for (const auto node : {inner, item}) layout.owners[node.value] = inner_loop;
      ControlArcId inner_done{};
      for (std::uint32_t n = 0; n < nodes.size(); ++n) {
        const ControlNodeId site{n};
        auto& node = nodes[n];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          const ControlArcId id{static_cast<std::uint32_t>(arcs.size())};
          arcs.push_back({site, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
          return id;
        };
        if (site == outer) { add(parent); add(outer_exit); }
        else if (site == parent) { add(select); add(outer_latch); }
        else if (site == select) { add(inner); add(parent_latch); }
        else if (site == inner) { add(item); inner_done = add(local_break ? outer_exit : first_tail); }
        else if (site == item) {
          add(inner);
          if (local_break) add(first_tail);
        }
        else if (site == parent_latch) add(parent);
        else if (site == outer_latch) {
          add(outer);
          if (outside_entry) add(first_tail);
        } else if (site == close && local_break) {
          add(outer_exit);
        } else if (site == outer_exit || site == close) {
          node.termination = ControlTermination::kAbrupt;
        } else add({n + 1});
      }
      const auto constraints = std::array{
          LoopExitConstraint{inner, inner, Kind::kFallthrough},
          LoopExitConstraint{parent, parent, Kind::kFallthrough},
          LoopExitConstraint{outer, outer, Kind::kFallthrough}};
      const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
      std::vector<std::optional<EnclosingLoopExit>> crossing(arcs.size());
      crossing[inner_done.value] = EnclosingLoopExit{inner_loop, outer_loop};
      if (local_break) {
        // Exhaustion crosses every enclosing loop. A private break prefix
        // still belongs to the inner activation up to the shared exit.
        ExtendLoopExitCorridors(graph, {&outer, 1}, layout, constraints, crossing);
        for (auto n = first_tail.value; n <= close.value; ++n)
          test::Check((layout.owners[n] == inner_loop) != outside_entry);
        test::Check(!layout.owners[outer_exit.value]);
        continue;
      }
      auto baseline = layout;
      ExtendLoopExitCorridors(graph, {&outer, 1}, baseline, constraints, crossing);
      test::Check(baseline.owners[close.value] != parent_loop);
      for (auto n = first_tail.value; n <= close.value; ++n) {
        layout.iterator_body_scopes.push_back({{n}, parent});
      }
      ExtendLoopExitCorridors(graph, {&outer, 1}, layout, constraints, crossing);
      for (auto n = first_tail.value; n <= close.value; ++n) {
        test::Check((layout.owners[n] == parent_loop) != outside_entry);
      }
    }
  }
}

void ProjectedSharedContinuation() {
  // The protected entry and header have the same loop owner but separate
  // lexical roots. Only the loop wrapper can emit their common continuation.
  constexpr ControlNodeId head{0}, latch{1}, protected_entry{2}, join{3}, tail{4}, arm{5};
  constexpr ControlNodeId roots[]{head, protected_entry};
  constexpr LoopId loop{0};
  for (const auto length : {1U, 200U, 201U, 402U}) for (bool required : {false, true}) {
    std::vector<ControlVertex> nodes(arm.value + length);
    std::vector<ControlLink> arcs;
    ControlLoopLayout layout;
    layout.loops.push_back({head, {}});
    layout.owners.resize(nodes.size());
    layout.owners[head.value] = layout.owners[latch.value] = layout.owners[protected_entry.value] = loop;
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      auto& node = nodes[b];
      node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](ControlNodeId target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{b}, target, slot ? analysis::FlowEdgeKind::kFallthrough :
                                            analysis::FlowEdgeKind::kTaken, slot});
      };
      if (b == head.value) { add(latch); add(join); }
      else if (b == latch.value) { add(head); add(arm); }
      else if (b == protected_entry.value) add(join);
      else if (b == join.value) add(tail);
      else if (b == tail.value || b + 1 == nodes.size()) {
        if (b == tail.value || !required) node.termination = ControlTermination::kAbrupt;
      } else add({b + 1});
    }
    std::vector<std::optional<EnclosingLoopExit>> crossings(arcs.size());
    ExtendLoopExitCorridors(ControlGraphView{ControlProjection{{}, {}, nodes, arcs}}, roots, layout, {}, crossings);
    if (!required) {
      test::Check(!layout.owners[join.value] && layout.owners.back() == loop);
    } else {
      test::Check(!layout.owners.back());
    }
  }
}
void PreservingContinuation() {
  enum class Placement { kHeader, kLatch, kBoth };
  for (const auto placement : {Placement::kHeader, Placement::kLatch, Placement::kBoth})
    for (const std::uint32_t length : {1U, 200U, 201U, 402U}) {
    // Header 0 can return via 2; the post-test 1 exits via 3 or follows a
    // private phased/jump corridor back to 0. Either terminal can preserve RETURN;
    // neither arc order nor header/latch shape identifies that semantic role.
    std::vector<ControlVertex> nodes(length + 4);
    std::vector<ControlLink> arcs;
    ControlLoopLayout loops; loops.loops.push_back({{0}, {}});
    loops.owners.resize(nodes.size(), LoopId{0});
    loops.owners[2].reset(); loops.owners[3].reset();
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      auto& node = nodes[b]; node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](std::uint32_t target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{b}, {target}, slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
      };
      if (b == 0) { add(1); add(2); }
      else if (b == 1) { add(3); add(4); }
      else if (b < 4) {
        node.termination = ControlTermination::kAbrupt;
        if ((b == 2 && placement != Placement::kLatch) ||
            (b == 3 && placement != Placement::kHeader))
          node.completion = ControlCompletion::kPreserving;
      }
      else add(b + 1 == nodes.size() ? 0 : b + 1);
    }
    constexpr ControlNodeId root{0};
    ExtendLoopExitCorridors(ControlGraphView{ControlProjection{{}, {}, nodes, arcs}}, {&root, 1}, loops);
    test::Check(loops.owners[2].has_value() == (placement == Placement::kLatch));
    test::Check(loops.owners[3].has_value() == (placement == Placement::kHeader));
  }
}
void YieldExitOwnership() {
  // A branching RETURN cleanup competes with a separate normal continuation.
  // Both start with nonterminal nodes. Only the certified dispatch overrides
  // arc order, and an independently routed try exit is never absorbed.
  for (unsigned mode = 0; mode < 3; ++mode) {
    std::vector<ControlVertex> nodes(7);
    std::vector<ControlLink> arcs;
    const auto link = [&](unsigned from, unsigned to) {
      auto& node = nodes[from];
      if (!node.arc_count) node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto slot = node.arc_count++;
      arcs.push_back({{from}, {to}, slot ? analysis::FlowEdgeKind::kFallthrough :
          analysis::FlowEdgeKind::kTaken, slot});
    };
    link(0, 1); link(0, 2); link(1, 0); link(1, 3);
    link(2, 4); link(2, 5); link(3, 6);
    nodes[4].termination = nodes[5].termination = ControlTermination::kAbrupt;
    nodes[0].yield_return_test = mode == 1;
    nodes[1].try_transfer = mode == 2;
    ControlLoopLayout loops;
    loops.ordinary_exception_projection = true;
    loops.loops.push_back({{0}, {}});
    loops.owners.resize(nodes.size());
    loops.owners[0] = loops.owners[1] = LoopId{0};
    constexpr ControlNodeId root{0};
    ExtendLoopExitCorridors(ControlGraphView{ControlProjection{{}, {}, nodes, arcs}}, {&root, 1}, loops);
    test::Check(loops.owners[2].has_value() == (mode == 1));
    test::Check(loops.owners[3].has_value() == (mode == 0));
  }
  // A resumed RETURN may finish in the suspension loop. A loop entered
  // only during cleanup must leave its preserving return outside.
  for (const auto length : {1U, 200U, 201U, 402U}) {
    for (const bool inside : {false, true}) {
      const auto terminal = length + 3;
      std::vector<ControlVertex> nodes(terminal + 1);
      std::vector<ControlLink> arcs;
      ControlLoopLayout loops;
      loops.loops.push_back({{1}, {}});
      loops.owners.resize(nodes.size());
      loops.owners[1] = loops.owners[2] = LoopId{0};
      loops.yield_exits.push_back({{terminal}, {inside ? 2U : 0U}});
      for (std::uint32_t b = 0; b <= terminal; ++b) {
        auto& node = nodes[b];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto link = [&](std::uint32_t target) {
          const auto ordinal = node.arc_count++;
          arcs.push_back({{b}, {target}, ordinal ? analysis::FlowEdgeKind::kFallthrough :
              analysis::FlowEdgeKind::kTaken, ordinal});
        };
        if (!b) link(1);
        else if (b == 1) { link(2); link(3); }
        else if (b == 2) { link(1); link(4); }
        else if (b == terminal) {
          node.completion = ControlCompletion::kPreserving;
          node.termination = ControlTermination::kAbrupt;
        } else if (b > 3) link(b + 1);
      }
      constexpr ControlNodeId root{0};
      ExtendLoopExitCorridors(ControlGraphView{ControlProjection{{}, {}, nodes, arcs}}, {&root, 1}, loops);
      test::Check(!loops.owners[3]);
      for (auto i = 4U; i <= terminal; ++i) test::Check(loops.owners[i].has_value() == inside);
    }
  }
}
void TerminalBoundaries() {
  // 0->1->0 is the natural loop. Its normal port 2 is not a return;
  // 1->3->4 is a private abrupt arm unless 4 has another entry/predecessor.
  for (const unsigned boundary : {0U, 1U, 2U}) {
    const std::vector<ControlVertex> nodes{
        {{0}, 2}, {{2}, 2}, {{4}, 0}, {{4}, 1},
        {{5}, 0, ControlTermination::kAbrupt}, {{5}, static_cast<std::uint8_t>(boundary == 2)}};
    std::vector<ControlLink> arcs{
        {{0}, {1}, analysis::FlowEdgeKind::kTaken, 0},
        {{0}, {2}, analysis::FlowEdgeKind::kFallthrough, 1},
        {{1}, {0}, analysis::FlowEdgeKind::kTaken, 0},
        {{1}, {3}, analysis::FlowEdgeKind::kFallthrough, 1},
        {{3}, {4}, analysis::FlowEdgeKind::kTaken, 0}};
    if (boundary == 2) arcs.push_back({{5}, {4}, analysis::FlowEdgeKind::kTaken, 0});
    std::vector<ControlNodeId> roots{{0}, {5}};
    if (boundary == 1) roots.push_back({4});
    ControlLoopLayout loops;
    loops.loops.push_back({{0}, {}});
    loops.owners = {LoopId{0}, LoopId{0}, {}, {}, {}, {}};

    ExtendLoopExitCorridors(ControlGraphView{ControlProjection{{}, {}, nodes, arcs}}, roots, loops);
    test::Check(!loops.owners[2]);
    test::Check(loops.owners[3] == LoopId{0});
    test::Check(loops.owners[4] == (boundary == 0 ? std::optional<LoopId>{LoopId{0}} : std::nullopt));
  }
}
void RequiredLoopActivation() {
  using Kind = analysis::FlowEdgeKind;
  enum class Boundary { kPrivate, kForeignEntry, kPreserving, kAfterClose, kNativeExit, kNormalPort };
  constexpr ControlNodeId header{0}, body{1}, selection{2}, left{3}, right{4}, access{5}, foreign{6}, early{7};
  constexpr LoopId loop{0};
  for (const auto boundary : {Boundary::kPrivate, Boundary::kForeignEntry, Boundary::kPreserving,
                             Boundary::kAfterClose, Boundary::kNativeExit, Boundary::kNormalPort}) {
    std::vector<ControlVertex> nodes(8);
    std::vector<ControlLink> arcs;
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      auto& node = nodes[b];
      node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](ControlNodeId target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{b}, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
      };
      if (b == header.value) { add(body); add(selection); }
      else if (b == body.value) { add(header); add(early); }
      else if (b == selection.value) { add(left); add(right); }
      else if (b == left.value || b == right.value) add(access);
      else if (b == foreign.value && boundary == Boundary::kForeignEntry) add(access);
    }
    if (boundary == Boundary::kPreserving) nodes[access.value].completion = ControlCompletion::kPreserving;
    if (boundary == Boundary::kAfterClose) nodes[left.value].completion = ControlCompletion::kAfterClose;
    if (boundary != Boundary::kNormalPort) nodes[access.value].termination = ControlTermination::kAbrupt;
    nodes[early.value].termination = ControlTermination::kAbrupt;
    const LoopExitConstraint native{header, header, Kind::kFallthrough};
    const auto cuts = boundary == Boundary::kNativeExit ? std::span{&native, 1} : std::span<const LoopExitConstraint>{};
    const std::array roots{header, foreign};
    const ControlGraphView graph(ControlProjection{{}, {}, nodes, arcs});
    for (const bool demanded : {false, true}) {
      ControlLoopLayout loops;
      loops.loops.push_back({header, {}});
      loops.owners.resize(nodes.size());
      loops.owners[header.value] = loops.owners[body.value] = loop;

      ExtendLoopExitCorridors(graph, roots, loops, cuts, {}, nullptr,
          demanded ? std::optional{header} : std::nullopt);
      test::Check((loops.owners[access.value] == loop) == (demanded && boundary == Boundary::kPrivate));
      test::Check(!loops.owners[foreign.value]);
    }
  }
}
void SiblingLoopContinuation() {
  using Kind = analysis::FlowEdgeKind;
  enum class Entry { kForeignPrefix, kForeignHeader, kLoopAcquisition };
  constexpr ControlNodeId head{0}, body{1}, bypass{2}, following{3}, latch{4}, done{5}, prefix{6};
  constexpr LoopId current{0}, sibling{1};
  for (const auto length : {1U, 200U, 201U, 400U, 800U}) {
    for (const auto entry : {Entry::kForeignPrefix, Entry::kForeignHeader, Entry::kLoopAcquisition})
      for (const bool derive_follow : {false, true}) {
        std::vector<ControlVertex> nodes(prefix.value + length);
        std::vector<ControlLink> arcs;
        for (std::uint32_t b = 0; b < nodes.size(); ++b) {
          auto& node = nodes[b];
          node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
          const auto add = [&](ControlNodeId target) {
            const auto slot = node.arc_count++;
            arcs.push_back({{b}, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
          };
          if (b == head.value) { add(body); add(prefix); }
          else if (b == body.value) { add(head); add(following); }
          else if (b == bypass.value) add(entry == Entry::kForeignPrefix ? prefix : following);
          else if (b == following.value) { add(latch); add(done); }
          else if (b == latch.value) add(following);
          else if (b == done.value) node.termination = ControlTermination::kAbrupt;
          else add(b + 1 == nodes.size() ? following : ControlNodeId{b + 1});
        }
        if (entry == Entry::kLoopAcquisition)
          nodes[prefix.value].acquires_iterator = true;
        ControlLoopLayout loops;
        loops.loops = {{head, {}}, {following, {}}};
        loops.owners.resize(nodes.size());
        loops.owners[head.value] = loops.owners[body.value] = current;
        loops.owners[following.value] = loops.owners[latch.value] = sibling;
        const std::array roots{head, bypass};
        std::vector<std::optional<EnclosingLoopExit>> crossings(derive_follow ? arcs.size() : 0);

        const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
        if (entry == Entry::kForeignHeader) {
          const ControlNodeId allocation{prefix.value + length / 2};
          for (const auto header : {head, following}) {
            auto candidate = loops;
            candidate.boundary = LoopExitBoundary{header, allocation};
            ExtendLoopExitCorridors(graph, roots, candidate, {}, crossings);
            for (std::size_t i = prefix.value; i < nodes.size(); ++i)
              test::Check((candidate.owners[i] == current) == (header != head || i < allocation.value));
            test::Check(candidate.owners[body.value] == current && candidate.owners[latch.value] == sibling);
          }
        }
        ExtendLoopExitCorridors(graph, roots, loops, {}, crossings);
        test::Check(loops.owners[following.value] == sibling && loops.owners[latch.value] == sibling);
        test::Check(!loops.owners[bypass.value] && !loops.owners[done.value]);
        // A separate entry to the sibling's header is legal. One entering the
        // retained prefix prevents the original loop from owning that prefix.
        // A proved acquisition must also stay with its wrapper's activation.
        for (std::size_t i = prefix.value; i < nodes.size(); ++i)
          test::Check(loops.owners[i] == (entry == Entry::kForeignHeader ? std::optional{current} : std::nullopt));
      }
  }
}
void NestedPrivateTerminal() {
  enum class Boundary { kPrivate, kPreserving, kOtherEntry, kProjected };
  constexpr ControlNodeId outer{0}, inner{1}, continuation{2}, foreign{3}, first{4};
  constexpr LoopId inner_loop{0}, outer_loop{1};
  for (const auto length : {1U, 200U, 201U, 400U, 800U}) {
    for (const auto boundary : {Boundary::kPrivate, Boundary::kPreserving, Boundary::kOtherEntry, Boundary::kProjected}) {
      const ControlNodeId terminal{first.value + length - 1};
      std::vector<ControlVertex> nodes(terminal.value + 1);
      std::vector<ControlLink> arcs;
      std::vector<std::optional<EnclosingLoopExit>> exits;
      for (std::uint32_t b = 0; b < nodes.size(); ++b) {
        auto& node = nodes[b];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId to, std::optional<EnclosingLoopExit> crossing = {}) {
          const auto slot = node.arc_count++;
          arcs.push_back({{b}, to, slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
          exits.push_back(crossing);
        };
        if (b == outer.value) { add(inner); add(continuation); }
        else if (b == inner.value) { add(inner); add(first, EnclosingLoopExit{inner_loop, outer_loop}); }
        else if (b == foreign.value && boundary == Boundary::kOtherEntry) add(terminal);
        else if (b == terminal.value) {
          node.termination = ControlTermination::kAbrupt;
          if (boundary == Boundary::kPreserving) node.completion = ControlCompletion::kPreserving;
        } else if (b >= first.value) add({b + 1});
      }
      ControlLoopLayout loops;
      loops.loops = {{inner, outer_loop}, {outer, {}}};
      loops.owners.resize(nodes.size());
      loops.owners[outer.value] = outer_loop;
      loops.owners[inner.value] = inner_loop;
      std::vector<ControlNodeId> roots{outer};
      if (boundary == Boundary::kOtherEntry) roots.push_back(foreign);
      analysis::ValueProgram normal;
      for (std::uint32_t b = 0; b < nodes.size(); ++b) {
        const auto& node = nodes[b];
        normal.blocks.push_back({{b}, 1, {node.first_arc.value}, node.arc_count});
        analysis::ValueOp op;
        op.operation = node.termination == ControlTermination::kAbrupt
            ? analysis::ValueOperation{analysis::ValueReturn{}} : analysis::ValueOperation{analysis::ValueNop{}};
        normal.ops.push_back(op);
      }
      for (const auto& arc : arcs)
        normal.edges.push_back({{arc.source.value}, {arc.target.value}, arc.kind, arc.successor});
      const auto graph = boundary == Boundary::kPrivate || boundary == Boundary::kOtherEntry
          ? ControlGraphView{normal} : ControlGraphView{ControlProjection{{}, {}, nodes, arcs}};

      ExtendLoopExitCorridors(graph, roots, loops, {}, exits);
      test::Check(!loops.owners[continuation.value]);
      for (auto b = first.value; b <= terminal.value; ++b)
        test::Check((loops.owners[b] == inner_loop) == (boundary == Boundary::kPrivate));
      if (boundary == Boundary::kPrivate) {
      } else if (boundary != Boundary::kProjected) test::Check(!loops.owners[terminal.value]);
    }
  }
}
void SharedExitCorridor(bool retained) {
  for (const unsigned boundary : {0U, 1U, 2U})
    for (const std::uint32_t length : {1U, 200U, 201U, 400U, 800U}) {
    // The direct and split exits reconverge at 5. Exercise both choices of
    // retained exit, and ensure an independent entry keeps the corridor out.
    std::vector<ControlVertex> nodes(length + 6 + (boundary == 2));
    std::vector<ControlLink> arcs;
    ControlLoopLayout loops; loops.loops.push_back({{0}, {}});
    loops.owners.resize(nodes.size());
    for (unsigned i = 0; i < 4; ++i) loops.owners[i] = LoopId{0};
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      auto& node = nodes[b]; node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](std::uint32_t target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{b}, {target}, slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
      };
      const auto corridor_entry = retained ? 6 + length / 2 : 4;
      if (b == 0) { add(1); add(retained ? 6 : 5); }
      else if (b == 1) { add(2); add(3); }
      else if (b == 2 || b == 3) { add(0); add(4); }
      else if (b == 4) add(retained ? 5 : 6);
      else if (b == 5) node.termination = ControlTermination::kAbrupt;
      else if (boundary == 2 && b + 1 == nodes.size()) add(corridor_entry);
      else if (b + 1 == length + 6) add(5);
      else add(b + 1);
    }
    std::vector<ControlNodeId> roots{{0}};
    if (boundary == 1) roots.push_back({retained ? 6 + length / 2 : 4});
    // An external predecessor must remain a separate reachable island.
    if (boundary == 2) roots.push_back({static_cast<std::uint32_t>(nodes.size() - 1)});
    const auto original = arcs;
    const ControlGraphView view{ControlProjection{{}, {}, nodes, arcs}};

    ExtendLoopExitCorridors(view, roots, loops);
    test::Check(loops.owners[4].has_value() == (retained || boundary == 0));
    test::Check(!loops.owners[5]);
    test::Check(arcs.size() == original.size());
    for (std::size_t e = 0; e < arcs.size(); ++e)
      test::Check(arcs[e].source == original[e].source && arcs[e].target == original[e].target);
    const auto end = nodes.size() - (boundary == 2);
    for (std::size_t b = 6; b < end; ++b)
      test::Check(loops.owners[b].has_value() == (boundary == 0));
    if (boundary == 0) {
      std::vector<ScopedControlEntry> entries{{{0}, {}}};
      const auto plan = BuildLoopControl(view, entries, std::move(loops));
      VerifyControlRegions(view, entries, plan);
      test::Check(plan.loops.size() == 1 && plan.loops.front().exit == analysis::WorkBlockId{5});
      if (!retained || length > 1) {
        auto changed = plan;
        changed.nodes[retained ? 6 : 4].next = ControlId{5};
        bool rejected = false;
        try { VerifyControlRegions(view, entries, changed); }
        catch (ControlError error) { rejected = error == ControlError::kInvalidGraph; }
        test::Check(rejected);
      }
    }
  }
}
void NestedSharedExitContinuation() {
  constexpr ControlNodeId entry{0}, outer_header{1}, outer_body{2}, inner_header{3},
      skip_outer_tail{4}, break_inner{5}, inner_latch{6}, iteration_tail{7}, outer_latch{8},
      outer_tail{9};
  constexpr std::uint32_t first_split = outer_tail.value + 1;
  for (const bool foreign_entry : {false, true}) {
    for (const auto splits : {0U, 1U, 200U, 201U, 400U, 800U}) {
      std::vector<ControlVertex> nodes(first_split + splits);
      std::vector<ControlLink> arcs;
      for (std::uint32_t b = 0; b < nodes.size(); ++b) {
        auto& node = nodes[b];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          arcs.push_back({{b}, target,
              slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
        };
        if (b == entry.value) add(outer_header);
        else if (b == outer_header.value) { add(outer_tail); add(outer_body); }
        else if (b == outer_body.value) {
          add(inner_header);
          if (foreign_entry) add(iteration_tail);
        } else if (b == inner_header.value) { add(iteration_tail); add(skip_outer_tail); }
        else if (b == skip_outer_tail.value) { add(outer_latch); add(break_inner); }
        else if (b == break_inner.value) { add(iteration_tail); add(inner_latch); }
        else if (b == inner_latch.value) add(inner_header);
        else if (b == iteration_tail.value) add(splits ? ControlNodeId{first_split} : outer_latch);
        else if (b == outer_latch.value) add(outer_header);
        else if (b == outer_tail.value) node.termination = ControlTermination::kAbrupt;
        else add(b + 1 == nodes.size() ? outer_latch : ControlNodeId{b + 1});
      }
      const ControlGraphView view{ControlProjection{{}, {}, nodes, arcs}};

      if (foreign_entry) {
        bool refused = false;
        try { (void)BuildLoopControl(view, {&entry, 1}); }
        catch (ControlError error) { refused = error == ControlError::kLoopExits; }
        test::Check(refused);
      } else {
        const auto plan = BuildLoopControl(view, {&entry, 1});
        VerifyControlRegions(view, {&entry, 1}, plan);
        auto changed = plan;
        for (auto& loop : changed.loops) {
          if (loop.header == analysis::WorkBlockId{inner_header.value}) {
            test::Check(loop.exit == analysis::WorkBlockId{outer_latch.value});
            loop.exit = analysis::WorkBlockId{iteration_tail.value};
          }
        }
        bool refused = false;
        try { VerifyControlRegions(view, {&entry, 1}, changed); }
        catch (ControlError error) { refused = error == ControlError::kInvalidGraph; }
        test::Check(refused);
      }
    }
  }
}
void NestedExitPrefixScope() {
  enum class Entries { kOne, kTwo, kForeign };
  constexpr std::uint32_t entry = 0, outer = 1, bypass = 2, inner = 3, body = 4,
      next_iteration = 5, after = 6, prefix = 7;
  for (const auto entries : {Entries::kOne, Entries::kTwo, Entries::kForeign}) {
    for (const auto length : {1U, 200U, 201U, 400U, 800U}) {
      analysis::ValueProgram graph;
      const auto split = prefix + length;
      const auto node_count = split + static_cast<std::uint32_t>(entries == Entries::kTwo);
      for (std::uint32_t b = 0; b < node_count; ++b) {
        const auto start = graph.edges.size();
        const auto add = [&](std::uint32_t target) {
          const auto slot = static_cast<std::uint8_t>(graph.edges.size() - start);
          graph.edges.push_back({{b}, {target},
              slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
        };
        if (b == entry) {
          add(outer);
          if (entries == Entries::kForeign) add(prefix);
        } else if (b == outer) { add(after); add(bypass); }
        else if (b == bypass) { add(inner); add(next_iteration); }
        else if (b == inner) { add(prefix); add(body); }
        else if (b == body) {
          add(next_iteration);
          add(entries == Entries::kTwo ? split : inner);
        } else if (b == next_iteration) add(outer);
        else if (b == split) { add(prefix); add(inner); }
        else if (b >= prefix) add(b + 1 == split ? after : b + 1);
        graph.blocks.push_back({{b}, 1, {static_cast<std::uint32_t>(start)},
                               static_cast<std::uint8_t>(graph.edges.size() - start)});
        analysis::ValueOp op;
        op.operation = b == after ? analysis::ValueOperation{analysis::ValueReturn{}}
                                  : analysis::ValueOperation{analysis::ValueNop{}};
        graph.ops.push_back(op);
      }
      const ControlGraphView view{graph};
      constexpr ControlNodeId root{entry};

      if (entries == Entries::kForeign) {
        const auto plan = BuildLoopControl(view, {&root, 1});
        test::Check(plan.forward_regions && !plan.loops[1].exit);
        VerifyLoopForwardControl(graph, plan);
        test::Check(std::ranges::any_of(plan.forward_regions->regions, [](const auto& region) {
          return region.target == analysis::WorkBlockId{prefix};
        }));
        continue;
      }
      const auto plan = BuildLoopControl(view, {&root, 1});
      VerifyControlRegions(view, {&root, 1}, plan);
      test::Check(plan.loops.size() == 2);
      test::Check(plan.loops[0].header.value == inner && plan.loops[0].exit == analysis::WorkBlockId{next_iteration});
      test::Check(plan.loops[1].header.value == outer && plan.loops[1].exit == analysis::WorkBlockId{after});
    }
  }
}
void RetainedExitAcrossLoops() {
  constexpr std::uint32_t entry = 0, middle = 1, inner = 2, prefix = 3,
      inner_latch = 4, middle_latch = 5, outer_latch = 6, after = 7, outer = 8,
      first_split = 9;
  for (const bool foreign_entry : {false, true}) {
    for (const auto splits : {0U, 1U, 200U, 201U, 400U, 800U}) {
      analysis::ValueProgram graph;
      const auto count = first_split + splits;
      for (std::uint32_t b = 0; b < count; ++b) {
        const auto start = graph.edges.size();
        const auto add = [&](std::uint32_t target) {
          const auto slot = static_cast<std::uint8_t>(graph.edges.size() - start);
          graph.edges.push_back({{b}, {target},
              slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
        };
        if (b == entry) {
          add(outer);
          if (foreign_entry) add(prefix);
        } else if (b == outer) add(middle);
        else if (b == middle || b == inner_latch) { add(inner); add(middle_latch); }
        else if (b == inner) { add(inner_latch); add(prefix); }
        else if (b == middle_latch) { add(middle); add(outer_latch); }
        else if (b == outer_latch) { add(outer); add(after); }
        else if (b == prefix) add(splits ? first_split : after);
        else if (b >= first_split) add(b + 1 == count ? after : b + 1);
        graph.blocks.push_back({{b}, 1, {static_cast<std::uint32_t>(start)},
                               static_cast<std::uint8_t>(graph.edges.size() - start)});
        analysis::ValueOp op;
        op.operation = b == after ? analysis::ValueOperation{analysis::ValueReturn{}}
                                  : analysis::ValueOperation{analysis::ValueNop{}};
        graph.ops.push_back(op);
      }
      const ControlGraphView view{graph};
      constexpr ControlNodeId root{entry};

      if (foreign_entry) {
        const auto plan = BuildLoopControl(view, {&root, 1});
        test::Check(plan.forward_regions && !plan.loops[2].exit);
        VerifyLoopForwardControl(graph, plan);
        test::Check(std::ranges::any_of(plan.forward_regions->regions, [](const auto& region) {
          return region.target == analysis::WorkBlockId{prefix};
        }));
        continue;
      }
      // The middle loop keeps its normal latch; the private prefix is on
      // the inner loop's labelled break to the common outer continuation.
      const auto plan = BuildLoopControl(view, {&root, 1});
      VerifyControlRegions(view, {&root, 1}, plan);
      test::Check(plan.loops.size() == 3);
      test::Check(plan.loops[0].header.value == inner && plan.loops[0].exit == analysis::WorkBlockId{middle_latch});
      test::Check(plan.loops[1].header.value == middle && plan.loops[1].exit == analysis::WorkBlockId{outer_latch});
      test::Check(plan.loops[2].header.value == outer && plan.loops[2].exit == analysis::WorkBlockId{after});
      const auto edge = graph.blocks[splits ? count - 1 : prefix].first_edge;
      const LoopTransfer transfer{{2}, LoopTransferKind::kBreak, edge};
      test::Check(std::ranges::any_of(plan.nodes, [&](const auto& node) {
        const auto* action = std::get_if<LoopTransfer>(&node.synthetic);
        return action && *action == transfer;
      }));
    }
  }
}
void SharedLoopLandings() {
  constexpr std::uint32_t entry = 0, header = 1, body = 2, latch = 3,
      first = 4, middle = 5, tail = 6, split = 7;
  for (const auto length : {0U, 1U, 200U, 201U, 400U, 800U}) {
    for (const bool secondary_entry : {false, true}) {
      analysis::ValueProgram graph;
      auto edge_to_tail = analysis::EdgeId{};
      auto edge_to_middle = analysis::EdgeId{};
      for (std::uint32_t b = 0; b < split + length; ++b) {
        const auto start = graph.edges.size();
        const auto add = [&](std::uint32_t target) {
          const auto ordinal = static_cast<std::uint8_t>(graph.edges.size() - start);
          const analysis::EdgeId id{static_cast<std::uint32_t>(graph.edges.size())};
          graph.edges.push_back({{b}, {target},
              ordinal ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, ordinal});
          return id;
        };
        if (b == entry) { add(header); add(secondary_entry ? body : first); }
        else if (b == header) { add(body); add(first); }
        else if (b == body) { add(latch); edge_to_middle = add(middle); }
        else if (b == latch) { add(header); edge_to_tail = add(tail); }
        else if (b == first) add(length ? split : middle);
        else if (b == middle) add(tail);
        else if (b >= split) add(b + 1 < split + length ? b + 1 : middle);
        graph.blocks.push_back({{b}, 1, {static_cast<std::uint32_t>(start)},
                                static_cast<std::uint8_t>(graph.edges.size() - start)});
        analysis::ValueOp op;
        op.operation = b == tail ? analysis::ValueOperation{analysis::ValueReturn{}}
                                 : analysis::ValueOperation{analysis::ValueNop{}};
        graph.ops.push_back(op);
      }
      const auto candidate = BuildControlPlan(graph);
      if (secondary_entry) {
        test::Check(std::get<ControlError>(candidate) == ControlError::kIrreducible);
        continue;
      }
      const auto& plan = std::get<ControlPlan>(candidate);
      test::Check(plan.loops.size() == 1 && !plan.loops.front().exit && plan.forward_regions);
      const auto owns = [&](const ControlNode& node, analysis::EdgeId edge, std::uint32_t landing) {
        const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        return transfer && transfer->source == RegionTransferSource{edge} &&
            plan.forward_regions->regions[transfer->scope.value].target == analysis::WorkBlockId{landing};
      };
      test::Check(std::ranges::any_of(plan.nodes, [&](const auto& node) { return owns(node, edge_to_tail, tail); }));
      auto forged = plan;
      const auto port = std::ranges::find_if(forged.nodes,
          [&](const auto& node) { return owns(node, edge_to_middle, middle); });
      test::Check(port != forged.nodes.end());
      std::get<RegionTransfer>(port->synthetic).source = edge_to_tail;
      test::Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, forged)));
    }
  }
}
void ProjectedSharedExitContinuation() {
  enum class Boundary { kLoopOnly, kForeignEntry, kPinnedContinuation, kPinnedPrefix };
  constexpr ControlNodeId entry{0}, header{1}, test{2}, latch{3}, prefix{4}, continuation{5};
  constexpr std::uint32_t split = continuation.value + 1;
  const ScopedControlEntry root{entry, {}};
  const auto fallthrough = analysis::FlowEdgeKind::kFallthrough;
  for (const auto splits : {1U, 200U, 201U, 400U, 800U}) {
    for (const auto boundary : {Boundary::kLoopOnly, Boundary::kForeignEntry,
          Boundary::kPinnedContinuation, Boundary::kPinnedPrefix}) {
      std::vector<ControlVertex> nodes(split + splits);
      std::vector<ControlLink> arcs;
      for (std::uint32_t b = 0; b < nodes.size(); ++b) {
        auto& node = nodes[b];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          arcs.push_back({{b}, target, slot ? fallthrough : analysis::FlowEdgeKind::kTaken, slot});
        };
        if (b == entry.value) { add(header); add(boundary == Boundary::kForeignEntry ? prefix : continuation); }
        else if (b == header.value) { add(test); add(prefix); }
        else if (b == test.value) { add(latch); add(prefix); }
        else if (b == latch.value) { add(header); add(continuation); }
        else if (b == prefix.value) add({split});
        else if (b == continuation.value) node.termination = ControlTermination::kAbrupt;
        else add(b + 1 == nodes.size() ? continuation : ControlNodeId{b + 1});
      }
      ControlLoopLayout layout;
      layout.loops.push_back({header, {}});
      layout.owners.resize(nodes.size());
      for (const auto node : {header, test, latch}) layout.owners[node.value] = LoopId{0};
      const ControlGraphView view{ControlProjection{{}, {}, nodes, arcs}};
      std::vector<LoopExitConstraint> constraints;
      if (boundary == Boundary::kPinnedContinuation) constraints.push_back({header, latch, fallthrough});
      if (boundary == Boundary::kPinnedPrefix) constraints.push_back({header, header, fallthrough});

      if (boundary == Boundary::kForeignEntry || boundary == Boundary::kPinnedPrefix) {
        bool refused = false;
        try { (void)BuildLoopControl(view, {&root, 1}, std::move(layout),
            ControlFallback::kNone, {}, constraints); }
        catch (ControlError error) { refused = error == ControlError::kLoopExits; }
        test::Check(refused);
        continue;
      }
      const auto plan = BuildLoopControl(view, {&root, 1}, std::move(layout),
          ControlFallback::kNone, {}, constraints);
      if (boundary == Boundary::kLoopOnly) {
      }
      test::Check(plan.loops.size() == 1 && plan.loops.front().exit == analysis::WorkBlockId{continuation.value});
      VerifyControlRegions(view, {&root, 1}, plan);
    }
  }
}
void PinnedExhaustionCrossingTwoLoops() {
  enum class Premise { kPhysicalOwner, kCrossingOwner, kInternalEdge };
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer_head{0}, branch{1}, inner_head{2}, inner_latch{3},
      outer_latch{4}, continuation{5}, prefix{6};
  constexpr LoopId inner{0}, outer{1};
  for (const auto length : {1U, 200U, 201U, 400U, 800U}) {
    std::vector<ControlVertex> nodes(prefix.value + length);
    std::vector<ControlLink> arcs;
    std::optional<ControlArcId> exhaustion;
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
      auto& node = nodes[i];
      node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](ControlNodeId target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{i}, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
      };
      if (i == outer_head.value) { add(branch); add(continuation); }
      else if (i == branch.value) { add(inner_head); add(outer_latch); }
      else if (i == inner_head.value) {
        add(inner_latch);
        exhaustion = ControlArcId{static_cast<std::uint32_t>(arcs.size())};
        add(prefix);
      } else if (i == inner_latch.value) add(inner_head);
      else if (i == outer_latch.value) add(outer_head);
      else if (i == continuation.value) node.termination = ControlTermination::kAbrupt;
      else add(i + 1 == nodes.size() ? continuation : ControlNodeId{i + 1});
    }
    std::vector<std::optional<EnclosingLoopExit>> crossings(arcs.size());
    crossings[exhaustion->value] = EnclosingLoopExit{inner, outer};
    const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
    for (const auto premise : {Premise::kPhysicalOwner, Premise::kCrossingOwner, Premise::kInternalEdge}) {
      ControlLoopLayout layout;
      layout.loops = {{inner_head, outer}, {outer_head, {}}};
      layout.owners.resize(nodes.size());
      for (const auto node : {outer_head, branch, outer_latch}) layout.owners[node.value] = outer;
      for (const auto node : {inner_head, inner_latch}) layout.owners[node.value] = inner;
      const LoopExitConstraint pinned{premise == Premise::kCrossingOwner ? outer_head : inner_head,
          inner_head, premise == Premise::kInternalEdge ? Kind::kTaken : Kind::kFallthrough};

      bool refused = false;
      try { ExtendLoopExitCorridors(graph, {&outer_head, 1}, layout, {&pinned, 1}, crossings); }
      catch (ControlError error) { test::Check(error == ControlError::kLoopExits); refused = true; }
      test::Check(refused == (premise != Premise::kPhysicalOwner));
      if (!refused) {
        test::Check(layout.owners[inner_head.value] == inner);
        test::Check(layout.owners[prefix.value] != inner && !layout.owners[continuation.value]);
      }
    }
  }
}
void DominatedExitLoopChain() {
  constexpr ControlNodeId entry{0}, outer{1}, entry_test{2}, inner{3},
      inner_latch{4}, first_child{5}, child_latch{6}, outer_latch{7}, terminal{8};
  constexpr std::uint32_t chain_start = terminal.value + 1;
  constexpr std::uint32_t stage_width = 5;
  for (const auto count : {3U, 200U, 201U, 400U, 800U}) {
    for (const bool external_entry : {false, true}) {
      if (external_entry && count != 3) continue;
      std::vector<ControlVertex> nodes(chain_start + stage_width * count);
      std::vector<ControlLink> arcs;
      for (std::uint32_t b = 0; b < nodes.size(); ++b) {
        auto& node = nodes[b];
        node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
        const auto add = [&](ControlNodeId target) {
          const auto slot = node.arc_count++;
          arcs.push_back({{b}, target,
              slot ? analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken, slot});
        };
        if (b == entry.value) add(outer);
        else if (b == outer.value) { add(terminal); add(entry_test); }
        else if (b == entry_test.value) {
          add(inner);
          if (external_entry) add({chain_start});
        } else if (b == inner.value) { add(outer_latch); add(inner_latch); }
        else if (b == inner_latch.value) { add(inner); add(first_child); }
        else if (b == first_child.value) { add({chain_start}); add(child_latch); }
        else if (b == child_latch.value) add(first_child);
        else if (b == outer_latch.value) add(outer);
        else if (b == terminal.value) node.termination = ControlTermination::kAbrupt;
        else {
          // Each fork enters either of two loops with a shared next fork.
          // Natural backedges place the forks in outer's body since the
          // entire chain only executes after leaving inner's backedge paths.
          const auto slot = (b - chain_start) % stage_width;
          const auto next_fork = b - slot + stage_width;
          switch (slot) {
            case 0: add({b + 1}); add({b + 3}); break;
            case 1: case 3:
              add(next_fork < nodes.size() ? ControlNodeId{next_fork} : outer_latch);
              add({b + 1});
              break;
            case 2: case 4: add({b - 1}); break;
          }
        }
      }
      const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};

      if (external_entry) {
        bool refused = false;
        try { (void)BuildLoopControl(graph, {&entry, 1}); }
        catch (ControlError error) { refused = error == ControlError::kLoopExits; }
        test::Check(refused);
        continue;
      }
      const auto plan = BuildLoopControl(graph, {&entry, 1});
      VerifyControlRegions(graph, {&entry, 1}, plan);
      test::Check(plan.loops.size() == 2 * count + 3);
      for (const auto& loop : plan.loops) {
        if (loop.header.value < chain_start) continue;
        test::Check(loop.parent && plan.loops[loop.parent->value].header.value == inner.value);
      }
    }
  }
}
void ProjectedExitLoopNesting() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, inner{3}, continuation{5}, handler{6};
  const std::vector<ControlVertex> nodes{
      {{0}, 2}, {{2}, 2}, {{4}, 1}, {{5}, 2}, {{7}, 1}, {{8}, 0},
      {{8}, 0, ControlTermination::kAbrupt}};
  const std::vector<ControlLink> arcs{
      {outer, {1}, Kind::kTaken, 0}, {outer, continuation, Kind::kFallthrough, 1},
      {{1}, {2}, Kind::kTaken, 0}, {{1}, inner, Kind::kFallthrough, 1},
      {{2}, outer, Kind::kTaken, 0},
      {inner, {4}, Kind::kTaken, 0}, {inner, continuation, Kind::kFallthrough, 1},
      {{4}, inner, Kind::kTaken, 0}};
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  const std::array roots{outer, handler};
  analysis::DominatorTree dominance;
  const auto forest = std::get<LoopForest>(BuildLoopForest(graph, roots, &dominance));
  test::Check(forest.loops.size() == 2 && !forest.loops[0].parent && !forest.loops[1].parent);
  for (const bool permute : {false, true}) {
    ControlLoopLayout input{forest.loops, forest.owners, {}, {}, dominance};
    if (permute) {
      std::swap(input.loops[0], input.loops[1]);
      for (auto& owner : input.owners) if (owner) owner = LoopId{1 - owner->value};
    }
    // The separate handler starts in the inherited outer scope. Its scope
    // must follow the parent remap when the input IDs are permuted.
    const auto scope = input.owners[outer.value];
    input.owners[handler.value] = scope;
    const std::array scoped{ScopedControlEntry{outer, {}}, ScopedControlEntry{handler, scope}};

    const auto plan = BuildLoopControl(graph, scoped, input);
    test::Check(plan.loops.size() == 2 && plan.loops[0].header.value == inner.value &&
        plan.loops[0].parent == LoopId{1} && plan.loops[1].header.value == outer.value &&
        plan.loops[1].exit == analysis::WorkBlockId{continuation.value});
    VerifyScopedLoopControl(graph, scoped, input, plan);
    auto changed = plan;
    changed.loops[1].exit = analysis::WorkBlockId{handler.value};
    bool rejected = false;
    try { VerifyScopedLoopControl(graph, scoped, input, changed); }
    catch (ControlError error) { rejected = error == ControlError::kInvalidGraph; }
    test::Check(rejected);
  }
  // A second entry into the would-be inner loop invalidates dominance. The
  // catch scope must not be moved into a loop which it can bypass.
  auto entered_nodes = nodes;
  auto entered_arcs = arcs;
  entered_nodes[handler.value] = {{static_cast<std::uint32_t>(arcs.size())}, 1};
  entered_arcs.push_back({handler, inner, Kind::kTaken, 0});
  const ControlGraphView entered{ControlProjection{{}, {}, entered_nodes, entered_arcs}};
  analysis::DominatorTree entered_dominance;
  auto entered_forest = std::get<LoopForest>(BuildLoopForest(entered, roots, &entered_dominance));
  const std::array independent{ScopedControlEntry{outer, {}}, ScopedControlEntry{handler, {}}};

  bool rejected = false;
  try {
    (void)BuildLoopControl(entered, independent,
        {std::move(entered_forest.loops), std::move(entered_forest.owners), {}, {}, std::move(entered_dominance)});
  } catch (ControlError error) {
    rejected = error == ControlError::kLoopExits;
  }
  test::Check(rejected);
}

void OptionalContinuationLoop() {
  // The break arm runs the inner loop. After the shared exit a conditional
  // loop may be skipped, then both paths enter the final iterator.
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, decision{1}, choose{2}, latch{3}, inner{4}, inner_latch{5},
      shared{6}, bypass{7}, left{8}, right{9}, join{10}, ready{11}, optional{12},
      optional_latch{13}, next{14}, acquire{15}, last{16}, last_latch{17}, finish{18};
  std::vector<ControlVertex> nodes(finish.value + 1);
  std::vector<ControlLink> arcs;
  const auto link = [&](ControlNodeId from, ControlNodeId to) {
    auto& node = nodes[from.value];
    if (!node.arc_count) node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
    const auto slot = node.arc_count++;
    arcs.push_back({from, to, slot ? Kind::kFallthrough : Kind::kTaken, slot});
  };
  link(outer, decision); link(outer, shared);
  link(decision, choose); link(decision, shared);
  link(choose, latch); link(choose, inner);
  link(latch, outer);
  link(inner, inner_latch); link(inner, shared);
  link(inner_latch, inner);
  link(shared, bypass);
  link(bypass, next); link(bypass, left);
  link(left, join); link(left, right);
  link(right, join); link(right, ready);
  link(join, ready);
  link(ready, optional);
  link(optional, optional_latch); link(optional, next);
  link(optional_latch, optional);
  link(next, acquire);
  link(acquire, last);
  link(last, last_latch); link(last, finish);
  link(last_latch, last);
  nodes[finish.value].first_arc = {static_cast<std::uint32_t>(arcs.size())};
  nodes[finish.value].termination = ControlTermination::kAbrupt;
  nodes[acquire.value].acquires_iterator = true;
  const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
  analysis::DominatorTree dominance;
  auto forest = std::get<LoopForest>(BuildLoopForest(graph, {&outer, 1}, &dominance));
  ControlLoopLayout input{std::move(forest.loops), std::move(forest.owners), {{acquire, last}}, {}, std::move(dominance)};
  input.complete_iterator_exhaustions = true;
  const LoopExitConstraint cut{last, last, Kind::kFallthrough};
  const ScopedControlEntry root{outer, {}};
  const auto plan = BuildLoopControl(graph, {&root, 1}, input, ControlFallback::kForward, {}, {&cut, 1});
  VerifyScopedLoopControl(graph, {&root, 1}, input, plan, {&cut, 1});
  test::Check(plan.loops.size() == 4);
  for (const auto& loop : plan.loops) {
    if (loop.header.value == inner.value)
      test::Check(loop.parent && plan.loops[loop.parent->value].header.value == outer.value);
    else
      test::Check(!loop.parent);
    if (loop.header.value == outer.value) test::Check(loop.exit == analysis::WorkBlockId{shared.value});
  }
  // The final loop has an entry bypassing the optional loop. Restoring
  // its provisional outer owner would cross the verified shared exit.
  auto changed = plan;
  const auto parent = std::ranges::find_if(plan.loops, [&](const auto& loop) {
    return loop.header.value == outer.value;
  });
  test::Check(parent != plan.loops.end());
  for (auto& loop : changed.loops) if (loop.header.value == last.value)
    loop.parent = LoopId{static_cast<std::uint32_t>(parent - plan.loops.begin())};
  bool rejected = false;
  try { VerifyScopedLoopControl(graph, {&root, 1}, input, changed, {&cut, 1}); }
  catch (ControlError error) { rejected = error == ControlError::kInvalidGraph; }
  test::Check(rejected);
}
void LoopsAfterSharedContinuation() {
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, choose{1}, outer_latch{2}, inner{3}, inner_latch{4}, continuation{5};
  for (const std::uint32_t prefix_length : {2U, 8U, 200U, 201U, 400U, 0U}) {
    const ControlNodeId following{continuation.value + prefix_length};
    const ControlNodeId final_loop{following.value + 2};
    const ControlNodeId finish{final_loop.value + 2};
    std::vector<ControlVertex> nodes(finish.value + 1);
    std::vector<ControlLink> arcs;
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      auto& node = nodes[b];
      node.first_arc = {static_cast<std::uint32_t>(arcs.size())};
      const auto add = [&](ControlNodeId target) {
        const auto slot = node.arc_count++;
        arcs.push_back({{b}, target, slot ? Kind::kFallthrough : Kind::kTaken, slot});
      };
      if (b == outer.value) { add(choose); add(continuation); }
      else if (b == choose.value) { add(outer_latch); add(inner); }
      else if (b == outer_latch.value) add(outer);
      else if (b == inner.value) { add(inner_latch); add(continuation); }
      else if (b == inner_latch.value) add(inner);
      else if (b < following.value) add({b + 1});
      else if (b == following.value) { add({b + 1}); add(final_loop); }
      else if (b == final_loop.value) { add({b + 1}); add(finish); }
      else if (b == finish.value) node.termination = ControlTermination::kAbrupt;
      else add({b - 1});
    }
    const ControlGraphView graph{ControlProjection{{}, {}, nodes, arcs}};
    analysis::DominatorTree dominance;
    auto forest = std::get<LoopForest>(BuildLoopForest(graph, {&outer, 1}, &dominance));
    const ControlLoopLayout input{std::move(forest.loops), std::move(forest.owners), {}, {}, std::move(dominance)};
    const ScopedControlEntry root{outer, {}};
    const auto plan = BuildLoopControl(graph, {&root, 1}, input);
    VerifyScopedLoopControl(graph, {&root, 1}, input, plan);
    test::Check(plan.loops.size() == 4);
    for (const auto& loop : plan.loops) {
      if (loop.header.value == inner.value) {
        test::Check(loop.parent && plan.loops[loop.parent->value].header.value == outer.value);
      } else if (prefix_length) {
        test::Check(!loop.parent);
        if (loop.header.value == outer.value)
          test::Check(loop.exit == analysis::WorkBlockId{continuation.value});
      }
    }
  }
}

// The acquisition and loop are entered only on one outer arm. Exhaustion
// either joins the outer exit or reaches the enclosing header directly.
void NestedIteratorExhaustion() {
  enum class Entry { kMatched, kUnrelated, kShared };
  using Kind = analysis::FlowEdgeKind;
  constexpr ControlNodeId outer{0}, choose{1}, latch{2}, acquisition{3},
      inner{4}, step{5}, finish{6}, sibling{7};
  const std::array scoped{ScopedControlEntry{outer, {}}, ScopedControlEntry{sibling, {}}};
  const std::array roots{outer, sibling};
  const LoopExitConstraint exhausted{inner, inner, Kind::kFallthrough};
  for (const bool continues : {false, true}) {
    for (const auto entry : {Entry::kMatched, Entry::kUnrelated, Entry::kShared}) {
      if (continues && entry != Entry::kMatched) continue;
      const auto landing = continues ? outer : finish;
      std::vector<ControlVertex> nodes{
          {{0}, 2}, {{2}, 2}, {{4}, 1}, {{5}, 1}, {{6}, 2}, {{8}, 1},
          {{9}, 0, ControlTermination::kAbrupt}, {{9}, 0, ControlTermination::kAbrupt}};
      nodes[acquisition.value].acquires_iterator = true;
      std::vector<ControlLink> arcs{
          {outer, choose, Kind::kTaken, 0}, {outer, finish, Kind::kFallthrough, 1},
          {choose, latch, Kind::kTaken, 0}, {choose, acquisition, Kind::kFallthrough, 1},
          {latch, outer, Kind::kTaken, 0}, {acquisition, inner, Kind::kTaken, 0},
          {inner, step, Kind::kTaken, 0}, {inner, landing, Kind::kFallthrough, 1},
          {step, inner, Kind::kTaken, 0}};
      if (entry == Entry::kShared) {
        nodes[sibling.value].arc_count = 1;
        nodes[sibling.value].termination = ControlTermination::kNormal;
        arcs.push_back({sibling, acquisition, Kind::kTaken, 0});
      }
      const ControlGraphView view{ControlProjection{{}, {}, nodes, arcs}};
      auto forest = std::get<LoopForest>(BuildLoopForest(view, roots));
      ControlLoopLayout layout{std::move(forest.loops), std::move(forest.owners),
          {{acquisition, entry == Entry::kUnrelated ? outer : inner}}};
      if (continues) {
        // The backedge discovery includes the inner exhaustion in the outer
        // loop. Its original nearest owner remains the inner natural loop.
        test::Check(layout.loops[layout.owners[inner.value]->value].parent.has_value());
      }

      if (entry != Entry::kMatched) {
        bool refused = false;
        try { (void)BuildLoopControl(view, scoped, layout, ControlFallback::kNone, {}, {&exhausted, 1}); }
        catch (ControlError error) { refused = error == ControlError::kLoopExits; }
        test::Check(refused);
        continue;
      }
      const auto plan = BuildLoopControl(view, scoped, layout, ControlFallback::kNone, {}, {&exhausted, 1});
      VerifyScopedLoopControl(view, scoped, layout, plan, {&exhausted, 1});
      const auto child = std::ranges::find(plan.loops, analysis::WorkBlockId{inner.value}, &ControlLoop::header);
      test::Check(child != plan.loops.end() && child->parent && child->exit == analysis::WorkBlockId{landing.value});
      const auto after = plan.nodes[child->wrapper.value].next;
      test::Check(after.has_value());
      const auto* resume = std::get_if<LoopTransfer>(&plan.nodes[after->value].synthetic);
      test::Check(resume && resume->loop == *child->parent &&
          resume->kind == (continues ? LoopTransferKind::kContinue : LoopTransferKind::kBreak));
    }
  }
}

std::string EarlyTerminal(abc::ProfileId profile, bool raised) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  constexpr unsigned kByteBits = 8;
  const auto extra = static_cast<std::uint8_t>(raised);
  // while (condition()) { const value = callback(); if (value) return/throw value; }
  // return payload; Both exit corridors are private, but only one is fallthrough.
  std::vector<std::uint8_t> code{
      op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), static_cast<std::uint8_t>(11 + extra),
      op(abc::Opcode::kLDA_V8), 1, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), static_cast<std::uint8_t>(3 + extra)};
  if (raised) code.insert(code.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> kByteBits)});
  else code.push_back(op(abc::Opcode::kRETURN));
  code.insert(code.end(), {op(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-13 - extra),
      op(abc::Opcode::kLDA_V8), 2, op(abc::Opcode::kRETURN)});
  const auto body = test::Body(code);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 3, {}));
  RouteInputIdentity identity; identity.profile = profile;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {300}, {100}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto& graph = values.graph;
  const auto built = BuildControlPlan(graph);
  test::Check(std::holds_alternative<ControlPlan>(built));
  const auto& control = std::get<ControlPlan>(built);
  test::Check(control.loops.size() == 1);
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {300};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.texts = {u"number"}; syntax.parameters.resize(frame.parameters);
  const std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExpressionConstants resolved{constants, 0, 1, TextId{0}};
  const auto constructed = BuildFunctionTree(graph, control, evaluation, syntax, resolved);
  test::Check(std::holds_alternative<ConstructedFunction>(constructed));
  const auto& tree = std::get<ConstructedFunction>(constructed).tree;
  test::Check(tree.recovery_issues.empty());
  test::Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, evaluation, tree, resolved)));
  std::ostringstream source;
  test::Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, source)));
  return source.str();
}
std::string StructuredSource(abc::ProfileId profile, const abc::MethodBody& body,
    std::uint32_t parameters, std::size_t loops) {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, parameters, {}));
  RouteInputIdentity identity; identity.profile = profile;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {300}, {100}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto& graph = values.graph;
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  test::Check(control.loops.size() == loops);
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {300};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.texts = {u"number"}; syntax.parameters.resize(frame.parameters);
  const std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExpressionConstants resolved{constants, 0, 1, TextId{0}};
  const auto constructed = std::get<ConstructedFunction>(BuildFunctionTree(graph, control, evaluation, syntax, resolved));
  test::Check(constructed.tree.recovery_issues.empty());
  test::Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(
      graph, control, evaluation, constructed.tree, resolved)));
  std::ostringstream source;
  test::Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(constructed.tree, source)));
  return source.str();
}
std::string OuterTransfer(abc::ProfileId profile, bool stop, bool carried) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  // outer: while (nextOuter()) { while (nextInner()) {
  //   if (skip()) continue/break outer; body(); } after(); }
  // The inner loop has a normal exit at PC24 and an abrupt exit to PC0/30.
  const auto body = carried ? test::Body({
      op(abc::Opcode::kLDA_V8), 1, op(abc::Opcode::kSTA_V8), 0,
      op(abc::Opcode::kLDA_V8), 2, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), 32,
      op(abc::Opcode::kLDA_V8), 3, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), 17,
      op(abc::Opcode::kLDA_V8), 4, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJNEZ_IMM8), static_cast<std::uint8_t>(stop ? 20 : -16),
      op(abc::Opcode::kLDA_V8), 5, op(abc::Opcode::kCALLARG1_IMM8_V8), 0, 0,
      op(abc::Opcode::kSTA_V8), 0,
      op(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-19),
      op(abc::Opcode::kLDA_V8), 6, op(abc::Opcode::kCALLARG1_IMM8_V8), 0, 0,
      op(abc::Opcode::kSTA_V8), 0,
      op(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-34),
      op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kRETURN)}) : test::Body({
      op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), 26,
      op(abc::Opcode::kLDA_V8), 1, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJEQZ_IMM8), 14,
      op(abc::Opcode::kLDA_V8), 2, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJNEZ_IMM8), static_cast<std::uint8_t>(stop ? 14 : -16),
      op(abc::Opcode::kLDA_V8), 3, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-16),
      op(abc::Opcode::kLDA_V8), 4, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-28),
      op(abc::Opcode::kRETURNUNDEFINED)});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(carried ? 1 : 0, carried ? 6 : 5, {}));
  RouteInputIdentity identity; identity.profile = profile;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {300}, {100}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto& graph = values.graph;
  const auto built = BuildControlPlan(graph);
  if (const auto* error = std::get_if<ControlError>(&built))
    std::cerr << "outer transfer control error " << static_cast<unsigned>(*error) << '\n';
  test::Check(std::holds_alternative<ControlPlan>(built));
  const auto& control = std::get<ControlPlan>(built);
  test::Check(control.loops.size() == 2);
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {300};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.texts = {u"number"};
  syntax.parameters.resize(frame.parameters);
  const std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExpressionConstants resolved{constants, 0, 1, TextId{0}};
  auto tree_result = BuildFunctionTree(graph, control, evaluation, syntax, resolved);
  if (const auto* error = std::get_if<FunctionTreeFailure>(&tree_result))
    std::cerr << "outer transfer tree error " << static_cast<unsigned>(error->kind) << '\n';
  test::Check(std::holds_alternative<ConstructedFunction>(tree_result));
  const auto& tree = std::get<ConstructedFunction>(tree_result).tree;
  test::Check(tree.recovery_issues.empty());
  test::Check(tree.labels.size() == 1);
  bool labelled = false;
  for (std::size_t i = 0; i < tree.statements.size(); ++i) {
    const auto* continued = std::get_if<ContinueStmt>(&tree.statements[i].statement);
    const auto* broken = std::get_if<BreakStmt>(&tree.statements[i].statement);
    if (!(continued && continued->label) && !(broken && broken->label)) continue;
    labelled = true;
    auto missing = tree;
    if (continued) std::get<ContinueStmt>(missing.statements[i].statement).label.reset();
    else std::get<BreakStmt>(missing.statements[i].statement).label.reset();
    test::Check(std::get<TreeStructureError>(VerifyTreeStructure(missing)) == TreeStructureError::kTarget);
    std::ostringstream refused;
    test::Check(std::holds_alternative<TreePrintFailure>(PrintFunctionTree(missing, refused)) && refused.str().empty());
  }
  test::Check(labelled);
  test::Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, evaluation, tree, resolved)));
  std::ostringstream source;
  test::Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, source)));
  return source.str();
}
}
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--shared-decision") {
    std::cout << "export const functions = [\n";
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
      for (const std::uint32_t count : {2U, 200U, 201U, 400U}) for (const bool select_false : {false, true})
        std::cout << StructuredSource(profile, test::SharedDecisionBody(count, select_false), 4, 0) << ",\n";
    std::cout << "];\n"; return 0;
  }
  ProjectedSharedContinuation();
  PreservingContinuation();
  YieldExitOwnership();
  ForwardProjectedIteratorExit();
  ProjectedIteratorAfterOrdinaryLoop();
  ForwardNestedIteratorExhaustion();
  ExhaustionContinuesEnclosingLoop();
  RetainIteratorAcquisitionWithItsWrapper();
  OrdinaryLoopBeforeClose();
  NestedIteratorExitOwnership(false);
  NestedIteratorExitOwnership(true);
  TerminalBoundaries();
  RequiredLoopActivation();
  SiblingLoopContinuation();
  NestedPrivateTerminal();
  SharedExitCorridor(false);
  SharedExitCorridor(true);
  NestedSharedExitContinuation();
  NestedExitPrefixScope();
  RetainedExitAcrossLoops();
  SharedLoopLandings();
  ProjectedSharedExitContinuation();
  PinnedExhaustionCrossingTwoLoops();
  DominatedExitLoopChain();
  ProjectedExitLoopNesting();
  OptionalContinuationLoop();
  LoopsAfterSharedContinuation();
  NestedIteratorExhaustion();
  const bool emit = argc == 2 && std::string_view(argv[1]) == "--emit";
  if (emit) std::cout << "export const functions = [\n";
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    for (const bool carried : {false, true}) for (const bool stop : {false, true}) {
      const auto source = OuterTransfer(profile, stop, carried);
      if (emit) std::cout << source << ",\n";
    }
  }
  if (emit) std::cout << "];\n";
  if (emit) std::cout << "export const terminals = [\n";
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    for (const bool raised : {false, true}) {
      const auto source = EarlyTerminal(profile, raised);
      if (emit) std::cout << source << ",\n";
    }
  }
  if (emit) std::cout << "];\n";
  if (emit) std::cout << "export const shared = [\n";
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    const auto source = StructuredSource(profile, test::SharedExitBody(), 7, 1);
    if (emit) std::cout << source << ",\n";
  }
  if (emit) std::cout << "];\n";
}
