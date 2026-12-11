// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/object_installation_flow.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

#include "../../../src/source/flow_next_anchors.h"
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value,
           std::source_location at = std::source_location::current()) {
  if (!value) {
    std::cerr << at.line() << '\n';
    std::abort();
  }
}
struct Fixture {
  FunctionTree tree;
  RecoveryFlow flow;
  std::shared_ptr<OriginalFlow> original = std::make_shared<OriginalFlow>();
  Fixture(std::uint32_t count) {
    const auto properties = count * 2;
    tree.expressions.push_back(
        {ObjectExpr{{0, properties}, AggregateKind::kObject, 0}, {0}});
    original->operations.resize(count + 1);
    original->operations[0].intrinsic_expression = ExprId{0};
    flow.original = original.get();
    flow.expressions.resize(properties + 1);
    flow.normal_exits.resize(properties + 1);
    flow.events.resize(properties * 3 + 1);
    flow.property_initializers.resize(properties);
    const FlowExceptionContext exceptions{FlowPoint{properties * 3}, {}};
    flow.aggregates.push_back(
        {ExprId{0}, {0}, {0}, {properties * 3}, {0, properties}, exceptions});
    for (std::uint32_t p = 0; p < properties; ++p) {
      const ExprId expression{p + 1};
      tree.expressions.push_back(
          {FunctionExpr{FunctionOwnerId{p + 1}, {}}, {p + 1}});
      DataProperty property{NameId{p / 2}, expression, {p + 1}};
      property.kind =
          p % 2 ? ObjectPropertyKind::kSetter : ObjectPropertyKind::kGetter;
      tree.properties.push_back(property);
      flow.expressions[expression.value] = {3 * p};
      flow.normal_exits[expression.value] = FlowPoint{3 * p + 1};
      flow.events[3 * p + 1].kind = FlowEventKind::kAggregateDefinition;
      flow.events[3 * p + 1].expression = ExprId{0};
      flow.edges.push_back({FlowPoint{3 * p},
                            FlowPoint{3 * p + 1},
                            FlowCompletion::kNormal,
                            {},
                            {}});
      flow.edges.push_back({FlowPoint{3 * p + 1},
                            FlowPoint{3 * p + 3},
                            FlowCompletion::kNormal,
                            {},
                            {}});
      flow.property_initializers[p] =
          FlowAction{{3 * p + 1}, {3 * p + 3}, exceptions};
      original->object_installations.properties.push_back({p});
    }
    for (std::uint32_t i = 0; i < count; ++i)
      original->object_installations.installations.push_back(
          {{i + 1}, {0}, 2 * i, 2});
  }
  analysis::SemanticBudget Run(analysis::SemanticBudget limit = {}) {
    TreeCheckBudget budget(limit);
    ResolveObjectInstallationActions(tree, flow, budget);
    return {budget.Bytes(), budget.Work()};
  }
};
std::uint64_t Run(std::uint32_t count) {
  Fixture fixture(count);
  const auto cost = fixture.Run();
  Check(fixture.flow.object_installation_contexts.size() == count);
  for (auto context : fixture.flow.object_installation_contexts)
    Check(context.has_value());
  for (auto ordered : fixture.flow.object_installation_ordered) Check(ordered);
  fixture.Run(cost);
  auto short_work = cost;
  --short_work.work;
  bool refused = false;
  try {
    fixture.Run(short_work);
  } catch (TreeStructureError e) {
    refused = e == TreeStructureError::kWorkLimit;
  }
  Check(refused);
  auto short_bytes = cost;
  --short_bytes.bytes;
  refused = false;
  try {
    fixture.Run(short_bytes);
  } catch (TreeStructureError e) {
    refused = e == TreeStructureError::kResourceLimit;
  }
  Check(refused);
  std::cout << count << " work=" << cost.work << '\n';
  if (count != 1) return cost.work;
  const auto action = *fixture.flow.property_initializers[1];
  fixture.flow.property_initializers[1].reset();
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  fixture.flow.property_initializers[1] = action;
  fixture.flow.property_initializers[1]->exceptions.thrown = FlowPoint{0};
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  fixture.flow.property_initializers[1] = action;
  fixture.flow.property_initializers[1]->exceptions.finalizer = FlowPoint{0};
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  fixture.flow.property_initializers[1] = action;
  fixture.flow.property_initializers[1]->normal = FlowPoint{0};
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  fixture.flow.property_initializers[1] = action;
  std::swap(fixture.flow.property_initializers[0],
            fixture.flow.property_initializers[1]);
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  std::swap(fixture.flow.property_initializers[0],
            fixture.flow.property_initializers[1]);
  fixture.tree.properties[1].effect = ObjectPropertyEffect::kSetPrototype;
  fixture.Run();
  Check(!fixture.flow.object_installation_contexts[0]);
  fixture.tree.properties[1].effect = ObjectPropertyEffect::kDefine;
  fixture.Run();
  Check(fixture.flow.object_installation_contexts[0].has_value());
  return cost.work;
}
}  // namespace
void PathVariants() {
  for (unsigned variant = 0; variant < 8; ++variant) {
    Fixture fixture(1);
    // Source value evaluation can split into pure paths and rejoin before
    // its definition. Point IDs deliberately do not describe path order.
    fixture.flow.edges.push_back({{3}, {5}, FlowCompletion::kTaken, {}, {}});
    fixture.flow.edges.push_back({{5}, {4}, FlowCompletion::kNormal, {}, {}});
    switch (variant) {
      case 0:
        break;
      case 1:
        fixture.flow.events[5].effects = CallbackEffects();
        break;
      case 2:
        fixture.flow.edges.push_back(
            {{5}, {5}, FlowCompletion::kNormal, {}, {}});
        break;
      case 3:
        fixture.flow.edges.push_back(
            {{3}, {6}, FlowCompletion::kNotTaken, {}, {}});
        break;
      case 4:
        fixture.flow.edges.push_back(
            {{3}, {6}, FlowCompletion::kThrow, {}, {}});
        break;
      case 5:
        fixture.flow.events[5].read = SymbolId{0};
        break;
      case 6:
        fixture.flow.events[5].kind = FlowEventKind::kEnterScope;
        break;
      case 7:
        fixture.flow.events[1].effects = CallbackEffects();
        break;
    }
    fixture.Run();
    Check(fixture.flow.object_installation_contexts[0].has_value());
    Check(bool(fixture.flow.object_installation_ordered[0]) == (variant == 0));
  }
}
void AnchorGraphs() {
  std::uint64_t previous = 0;
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    RecoveryFlow flow;
    flow.events.resize(count * 3 + 1);
    std::vector<ExecutionAnchor> anchors(flow.events.size(),
                                         ExecutionAnchor::kNone);
    anchors.back() = ExecutionAnchor::kRequired;
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto start = i * 3;
      for (const auto [from, to] : {std::pair{start, start + 1},
                                    {start, start + 2},
                                    {start + 1, start + 3},
                                    {start + 2, start + 3}})
        flow.edges.push_back({{from}, {to}, FlowCompletion::kNormal, {}, {}});
    }
    const auto built = AnalyzeFlowNextAnchors(flow, anchors);
    Check(std::holds_alternative<FlowNextAnchors>(built));
    const auto& proof = std::get<FlowNextAnchors>(built);
    if (count >= 201) Check(proof.work < previous * 3);
    previous = proof.work;
    std::cout << count << " anchor_work=" << proof.work << '\n';
    for (const auto point : proof.first) Check(point == FlowPoint{count * 3});
    analysis::SemanticBudget exact{proof.allocated_bytes, proof.work};
    Check(std::holds_alternative<FlowNextAnchors>(
        AnalyzeFlowNextAnchors(flow, anchors, exact)));
    --exact.work;
    Check(std::get<TreeStructureError>(AnalyzeFlowNextAnchors(
              flow, anchors, exact)) == TreeStructureError::kWorkLimit);
    exact = {proof.allocated_bytes - 1, proof.work};
    Check(std::get<TreeStructureError>(AnalyzeFlowNextAnchors(
              flow, anchors, exact)) == TreeStructureError::kResourceLimit);
    auto linked = flow;
    for (std::size_t edge = 0; edge < linked.edges.size(); ++edge) {
      auto& arc = linked.edges[edge];
      auto& target = linked.events[arc.to.value].incoming;
      arc.incoming = target;
      target = FlowLink{edge};
    }
    const auto borrowed = std::get<FlowNextAnchors>(AnalyzeFlowNextAnchors(linked, anchors));
    Check(borrowed.first == proof.first && borrowed.allocated_bytes < proof.allocated_bytes);
    // A second reachable anchor destroys the common next-anchor proof.
    anchors[1] = ExecutionAnchor::kRequired;
    Check(!std::get<FlowNextAnchors>(AnalyzeFlowNextAnchors(flow, anchors))
               .first[0]);
  }
}
void InstallationCompletionPorts() {
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    Fixture fixture(count);
    fixture.flow.original_actions.resize(count + 1);
    fixture.Run();
    TreeCheckBudget budget({});
    ProjectObjectInstallationActions(fixture.tree, fixture.flow, budget);
    VerifyObjectInstallationActions(fixture.tree, fixture.flow, budget);
    Check(budget.Work() == 2 * count && budget.Bytes() == 0);
    fixture.flow.original_actions.assign(count + 1, {});
    TreeCheckBudget exact({0, 2 * count});
    ProjectObjectInstallationActions(fixture.tree, fixture.flow, exact);
    VerifyObjectInstallationActions(fixture.tree, fixture.flow, exact);
    fixture.flow.original_actions.assign(count + 1, {});
    TreeCheckBudget short_work({0, 2 * count - 1});
    bool exhausted = false;
    try {
      ProjectObjectInstallationActions(fixture.tree, fixture.flow, short_work);
      VerifyObjectInstallationActions(fixture.tree, fixture.flow, short_work);
    } catch (TreeStructureError e) {
      exhausted = e == TreeStructureError::kWorkLimit;
    }
    Check(exhausted);
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto& action = *fixture.flow.original_actions[i + 1];
      Check(action.before == FlowPoint{6 * i + 1});
      Check(action.normal == FlowPoint{6 * i + 6});
    }
    const auto reject = [&] {
      TreeCheckBudget checked({});
      try { VerifyObjectInstallationActions(fixture.tree, fixture.flow, checked); }
      catch (TreeStructureError e) {
        Check(e == TreeStructureError::kOwnership); return;
      }
      Check(false);
    };
    auto& action = *fixture.flow.original_actions[1];
    action.normal = fixture.flow.property_initializers[0]->normal;
    reject(); // A getter's completion cannot stand for a paired installation.
    action.normal = fixture.flow.property_initializers[1]->normal;
    fixture.flow.events[4].effects = CallbackEffects();
    fixture.Run();
    reject(); // Fresh effects withdraw the previously valid group witness.
    fixture.flow.events[4].effects = SourceEffects{};
    fixture.Run();
    fixture.flow.original_actions[1].reset();
    reject();
    std::cout << count << " completion_work=" << budget.Work() << '\n';
  }
}
void ComputedMethodConversionPort() {
  Fixture fixture(1);
  auto& tree = fixture.tree;
  auto& flow = fixture.flow;
  auto& member = tree.properties[0];
  member.kind = ObjectPropertyKind::kMethod;
  member.key.reset();
  member.computed_key = ExprId{3};
  member.name_setting = analysis::PropertyNameSetting::kPropertyKey;
  tree.expressions.push_back({TreeLiteral{BooleanLiteral{true}}, {3}});
  fixture.original->object_installations.installations[0].count = 1;
  flow.original_actions.resize(2);
  const FlowPoint entry{7}, conversion{8};
  flow.events.resize(9);
  flow.expressions.push_back(entry);
  flow.normal_exits.push_back(conversion);
  auto& event = flow.events[conversion.value];
  event.kind = FlowEventKind::kEvaluation;
  event.effects = CallbackEffects();
  const auto add = [&](FlowPoint before, FlowPoint after, FlowCompletion completion) {
    flow.edges.emplace_back(before, after, completion, flow.events[after.value].incoming,
        flow.events[before.value].outgoing);
    flow.events[after.value].incoming = flow.events[before.value].outgoing = flow.edges.size() - 1;
  };
  add(entry, conversion, FlowCompletion::kNormal);
  add(conversion, flow.expressions[member.value.value], FlowCompletion::kNormal);
  add(conversion, flow.property_initializers[0]->exceptions.thrown, FlowCompletion::kThrow);
  fixture.Run();
  Check(flow.object_installation_contexts[0].has_value());
  TreeCheckBudget budget({});
  ProjectObjectInstallationActions(tree, flow, budget);
  VerifyObjectInstallationActions(tree, flow, budget);
  Check(flow.original_actions[1]->before == conversion);
  Check(flow.original_actions[1]->normal == flow.property_initializers[0]->normal);
  flow.edges.back().to = entry;
  fixture.Run();
  Check(!flow.object_installation_contexts[0]);
  flow.edges.back().to = flow.property_initializers[0]->exceptions.thrown;
  event.effects = SourceEffects{};
  fixture.Run();
  Check(!flow.object_installation_contexts[0]);
}
int main() {
  InstallationCompletionPorts();
  ComputedMethodConversionPort();
  PathVariants();
  AnchorGraphs();
  std::uint64_t previous = 0;
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto work = Run(count);
    if (count >= 201) Check(work < previous * 3);
    previous = work;
  }
  Fixture interleaved(2);
  std::swap(interleaved.tree.properties[1], interleaved.tree.properties[2]);
  for (std::uint32_t p = 0; p < interleaved.tree.properties.size(); ++p) {
    const auto value = interleaved.tree.properties[p].value;
    interleaved.flow.expressions[value.value] = FlowPoint{3 * p};
    interleaved.flow.normal_exits[value.value] = FlowPoint{3 * p + 1};
  }
  std::swap(interleaved.original->object_installations.properties[1],
            interleaved.original->object_installations.properties[2]);
  interleaved.Run();
  Check(interleaved.flow.object_installation_contexts[0].has_value());
  Check(interleaved.flow.object_installation_contexts[1].has_value());
  Check(interleaved.flow.object_installation_ordered[0]);
  Check(interleaved.flow.object_installation_ordered[1]);
  interleaved.flow.original_actions.resize(3);
  TreeCheckBudget completed({});
  ProjectObjectInstallationActions(interleaved.tree, interleaved.flow, completed);
  VerifyObjectInstallationActions(interleaved.tree, interleaved.flow, completed);
  Check(interleaved.flow.original_actions[1]->normal == FlowPoint{9});
  Check(interleaved.flow.original_actions[2]->normal == FlowPoint{12});
  interleaved.flow.events[4].effects = CallbackEffects();
  interleaved.Run();
  Check(!interleaved.flow.object_installation_ordered[0]);
  Check(!interleaved.flow.object_installation_ordered[1]);
}
