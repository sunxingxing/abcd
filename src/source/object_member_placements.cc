// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_member_placements.h"

#include <algorithm>
namespace abcd::source {
namespace {
using Error = TreeFlowError;
void Require(bool condition, Error error) {
  if (!condition) throw error;
}
}  // namespace
std::size_t IndexObjectMemberPlacements(const analysis::ValueProgram& graph,
                                        const EvaluationPlan& evaluation,
                                        const FunctionTree& tree,
                                        TreeFlow& flow,
                                        std::vector<std::uint8_t>& allocations,
                                        TreeCheckBudget& budget) {
  if (evaluation.object_definitions.empty()) return 0;
  Require(flow.expressions.size() == graph.ops.size() &&
              (flow.initializers.empty() || flow.initializers.size() == graph.ops.size()) &&
              flow.defined_properties.size() == tree.properties.size() &&
              evaluation.operations.size() == graph.ops.size(),
          Error::kPlacement);
  budget.Array(allocations, graph.ops.size());
  std::vector<std::optional<std::size_t>> definitions;
  budget.Array(definitions, graph.ops.size());
  std::vector<const FunctionBinding*> children;
  budget.Array(children, evaluation.functions.size());
  for (std::size_t i = 0; i < children.size(); ++i) {
    budget.Step();
    children[i] = &evaluation.functions[i];
  }
  std::sort(children.begin(), children.end(), [&](auto a, auto b) {
    budget.Step();
    return a->child < b->child;
  });
  for (std::size_t i = 1; i < children.size(); ++i) {
    budget.Step();
    Require(children[i - 1]->child != children[i]->child, Error::kPlacement);
  }
  const auto owners = EvaluationMemberOwners(evaluation);
  for (std::size_t i = 0; i < evaluation.object_definitions.size(); ++i) {
    budget.Step();
    const auto& site = evaluation.object_definitions[i];
    Require(site.creation.value < allocations.size() &&
                site.definition.value < graph.ops.size() &&
                std::holds_alternative<analysis::ValueObjectAllocation>(
                    graph.ops[site.creation.value].operation) &&
                site.definition.value < owners.size() &&
                owners[site.definition.value] == site.creation,
            Error::kPlacement);
    Require(!flow.Initializer(site.definition), Error::kPlacement);
    for (const auto& member : site.Methods()) {
      budget.Step();
      if (!member.operation) continue;
      const auto id = *member.operation;
      Require(id.value < graph.ops.size() && !definitions[id.value] &&
                  !flow.expressions[id.value] &&
                  evaluation.operations[id.value].kind ==
                      EvaluationKind::kMemberProjection &&
                  id.value < owners.size() && owners[id.value] == site.creation,
              Error::kPlacement);
      definitions[id.value] = i;
    }
    allocations[site.creation.value] = 1;
  }
  std::size_t count = 0;
  for (std::size_t i = 0; i < allocations.size(); ++i) {
    budget.Step();
    if (!allocations[i]) continue;
    Require(flow.expressions[i].has_value(), Error::kPlacement);
    const auto& node = tree.expressions[flow.expressions[i]->value];
    const auto* object = std::get_if<ObjectExpr>(&node.expression);
    Require(object && object->kind == AggregateKind::kObject &&
                object->buffered == 0,
            Error::kPlacement);
    for (std::size_t p = object->properties.first;
         p < std::size_t(object->properties.first) + object->properties.count;
         ++p) {
      budget.Step();
      const auto& property = tree.properties[p];
      const auto& value = tree.expressions[property.value.value];
      if (property.origin.value == graph.ops[i].origin.value) {
        // Buffer constants/methods remain allocation-owned. Their values,
        // names and literal ordinals are checked by operand correspondence.
        Require(value.origin == property.origin &&
                    !flow.defined_properties[p] &&
                    (property.kind == ObjectPropertyKind::kData ||
                     property.kind == ObjectPropertyKind::kMethod),
                Error::kPlacement);
        continue;
      }
      // The ordinary initializer binding already owns this property. Its
      // literal range, original origin and operands are checked separately.
      if (property.kind == ObjectPropertyKind::kData && flow.defined_properties[p]) continue;
      const auto* function = std::get_if<FunctionExpr>(&value.expression);
      Require(function && function->child != tree.owner, Error::kPlacement);
      const auto found =
          std::lower_bound(children.begin(), children.end(), function->child,
                           [&](auto child, auto id) {
                             budget.Step();
                             return child->child < id;
                           });
      Require(found != children.end() && (*found)->child == function->child,
              Error::kPlacement);
      const auto* binding = *found;
      Require(binding->creation.value < definitions.size() &&
                  definitions[binding->creation.value] &&
                  binding->property == analysis::kNoLiteralProperty,
              Error::kPlacement);
      const auto& site =
          evaluation.object_definitions[*definitions[binding->creation.value]];
      const bool computed = std::holds_alternative<ComputedMemberKey>(site.key);
      Require(site.creation.value == i &&
                  property.origin.value ==
                      graph.ops[site.definition.value].origin.value &&
                  property.effect == ObjectPropertyEffect::kDefine &&
                  (computed ? !property.key && property.computed_key &&
                      property.kind == ObjectPropertyKind::kMethod &&
                      property.name_setting == analysis::PropertyNameSetting::kPropertyKey :
                    property.key && !property.computed_key &&
                      property.name_setting == analysis::PropertyNameSetting::kNone),
              Error::kPlacement);
      std::optional<analysis::OpId> method;
      switch (property.kind) {
        case ObjectPropertyKind::kMethod:
          method = site.Method(abc::ClassMethodKind::kOrdinary);
          break;
        case ObjectPropertyKind::kGetter:
          method = site.Method(abc::ClassMethodKind::kGetter);
          break;
        case ObjectPropertyKind::kSetter:
          method = site.Method(abc::ClassMethodKind::kSetter);
          break;
        case ObjectPropertyKind::kData:
          break;
      }
      Require(method && method->value < graph.ops.size() &&
                  !flow.expressions[method->value] &&
                  evaluation.operations[method->value].kind ==
                      EvaluationKind::kMemberProjection &&
                  method->value < owners.size() &&
                  owners[method->value] == site.creation &&
                  value.origin.value == graph.ops[method->value].origin.value,
              Error::kPlacement);
      Require(binding->creation == *method &&
                  function->captures.count == binding->captures.size(),
              Error::kPlacement);
      for (std::size_t c = 0; c < binding->captures.size(); ++c) {
        budget.Step();
        const auto cell = binding->captures[c];
        Require(cell.value < flow.cells.size() && flow.cells[cell.value] &&
                    tree.closure_captures[function->captures.first + c] ==
                        *flow.cells[cell.value],
                Error::kPlacement);
      }
      Require(!flow.defined_properties[p], Error::kPlacement);
      flow.defined_properties[p] = 1;
      flow.expressions[method->value] = property.value;
      if (computed) flow.expressions[site.definition.value] = property.value;
      // Paired accessors need not be adjacent. This representative does not
      // replace the individual creation/expression correspondences above.
      if (!flow.Initializer(site.definition))
        flow.SetInitializer(site.definition, PropertyId{static_cast<std::uint32_t>(p)}, budget);
    }
    count += object->properties.count;
  }
  for (const auto& site : evaluation.object_definitions) {
    budget.Step();
    Require(flow.Initializer(site.definition).has_value(),
            Error::kPlacement);
    for (const auto& member : site.Methods()) {
      budget.Step();
      if (!member.operation) continue;
      Require(flow.expressions[member.operation->value].has_value(),
              Error::kPlacement);
    }
  }
  // PC anchors still certify the original control boundary. These additional
  // mappings describe actual native properties; operand/effect/capture-scope
  // verification must independently establish their execution equivalence.
  return count;
}
}  // namespace abcd::source
