// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_installation_ports.h"

#include <algorithm>

#include "tree_semantics.h"
#include "tree_flow.h"
namespace abcd::source {
namespace {
void Require(bool value) {
  if (!value) throw TreeSemanticError::kOperand;
}
}  // namespace
ObjectInstallationPorts IndexObjectInstallationPorts(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const FunctionTree& tree, const TreeFlow& flow, TreeCheckBudget& budget) {
  ObjectInstallationPorts result;
  if (evaluation.object_definitions.empty()) return result;
  Require(flow.expressions.size() == graph.ops.size());
  std::vector<std::optional<PropertyId>> properties;
  budget.Array(properties, tree.expressions.size());
  for (std::size_t p = 0; p < tree.properties.size(); ++p) {
    budget.Step();
    const auto& property = tree.properties[p];
    if (property.kind == ObjectPropertyKind::kData) continue;
    Require(property.value.value < properties.size() &&
            !properties[property.value.value]);
    properties[property.value.value] =
        PropertyId{static_cast<std::uint32_t>(p)};
  }
  std::size_t count = 0;
  for (const auto& site : evaluation.object_definitions)
    for (const auto& member : site.Methods()) {
      budget.Step();
      count += member.operation.has_value();
    }
  budget.Array(result.installations, evaluation.object_definitions.size());
  budget.Array(result.properties, count);
  std::vector<std::uint8_t> used;
  budget.Array(used, tree.properties.size());
  std::size_t next = 0;
  for (std::size_t i = 0; i < evaluation.object_definitions.size(); ++i) {
    budget.Step();
    const auto& site = evaluation.object_definitions[i];
    Require(site.creation.value < graph.ops.size() &&
            site.definition.value < graph.ops.size() &&
            flow.expressions[site.creation.value]);
    const auto object_id = *flow.expressions[site.creation.value];
    Require(object_id.value < tree.expressions.size());
    const auto* object =
        std::get_if<ObjectExpr>(&tree.expressions[object_id.value].expression);
    Require(object && object->kind == AggregateKind::kObject);
    const auto first = next;
    for (const auto& member : site.Methods()) {
      budget.Step();
      if (!member.operation) continue;
      const auto op = *member.operation;
      Require(op.value < graph.ops.size() && flow.expressions[op.value]);
      const auto expression = *flow.expressions[op.value];
      Require(expression.value < properties.size() &&
              properties[expression.value]);
      const auto id = *properties[expression.value];
      Require(id.value >= object->properties.first &&
              id.value - object->properties.first < object->properties.count &&
              !used[id.value]);
      used[id.value] = 1;
      const auto& property = tree.properties[id.value];
      Require(property.origin.value ==
                  graph.ops[site.definition.value].origin.value &&
              tree.expressions[expression.value].origin.value ==
                  graph.ops[op.value].origin.value &&
              std::holds_alternative<FunctionExpr>(
                  tree.expressions[expression.value].expression));
      switch (member.kind) {
        case abc::ClassMethodKind::kOrdinary:
          Require(property.kind == ObjectPropertyKind::kMethod);
          break;
        case abc::ClassMethodKind::kGetter:
          Require(property.kind == ObjectPropertyKind::kGetter);
          break;
        case abc::ClassMethodKind::kSetter:
          Require(property.kind == ObjectPropertyKind::kSetter);
          break;
        case abc::ClassMethodKind::kGenerator:
        case abc::ClassMethodKind::kAsyncGenerator:
          Require(false);
          break;
      }
      result.properties[next++] = id;
    }
    Require(next != first);
    std::sort(result.properties.begin() + first,
              result.properties.begin() + next, [&](auto a, auto b) {
                budget.Step();
                return a < b;
              });
    result.installations[i] = {site.definition, site.creation,
                               static_cast<std::uint32_t>(first),
                               static_cast<std::uint32_t>(next - first)};
  }
  Require(next == result.properties.size());
  return result;
}
}  // namespace abcd::source
