// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_installation_flow.h"

#include "flow_next_anchors.h"
namespace abcd::source {
namespace {
bool OrderingBarrier(const FlowEvent& event) {
  const auto ordering =
      event.effects ? event.effects->Ordering() : event.effect;
  return ordering == ExpressionEvaluation::kRequired || event.read ||
         event.definition || event.ResetsScopeUnit() || event.ResetsLoopUnit();
}
bool VerifyComputedMethodKey(const DataProperty& property, const FlowAction& definition,
                             const RecoveryFlow& flow) {
  const auto key = *property.computed_key;
  if (property.kind != ObjectPropertyKind::kMethod || property.key ||
      property.name_setting != analysis::PropertyNameSetting::kPropertyKey ||
      property.key_coercion != PropertyKeyCoercion::kBeforeValue ||
      key.value >= flow.normal_exits.size() || !flow.normal_exits[key.value] ||
      property.value.value >= flow.expressions.size()) return false;
  const auto conversion = *flow.normal_exits[key.value];
  if (conversion.value >= flow.events.size()) return false;
  const auto& event = flow.events[conversion.value];
  const auto effects = CallbackEffects();
  if (event.kind != FlowEventKind::kEvaluation || event.expression || !event.effects ||
      event.effects->normal != effects.normal || event.effects->before_throw != effects.before_throw ||
      event.effects->exceptional != effects.exceptional) return false;
  bool normal = false, thrown = false;
  for (auto e=event.outgoing;e;e=flow.edges[*e].outgoing) {
    const auto& edge = flow.edges[*e];
    if (!edge.active) continue;
    if (edge.completion == FlowCompletion::kNormal && edge.to == flow.expressions[property.value.value] && !normal)
      normal = true;
    else if (edge.completion == FlowCompletion::kThrow && edge.to == definition.exceptions.thrown && !thrown)
      thrown = true;
    else return false;
  }
  return normal && thrown;
}
}  // namespace
void ResolveObjectInstallationActions(const FunctionTree& tree,
                                      RecoveryFlow& flow) {
  flow.object_installation_contexts.clear();
  flow.object_installation_ordered.clear();
  if (!flow.original ||
      flow.original->object_installations.installations.empty())
    return;
  const auto& ports = flow.original->object_installations;
  flow.object_installation_contexts.resize(ports.installations.size());
  std::vector<const FlowAggregate*> aggregates;
  aggregates.resize(tree.expressions.size());
  for (const auto& aggregate : flow.aggregates) {
    RequireTree(aggregate.expression.value < aggregates.size() &&
                    !aggregates[aggregate.expression.value],
                TreeStructureError::kOwnership);
    aggregates[aggregate.expression.value] = &aggregate;
  }
  for (std::size_t i = 0; i < ports.installations.size(); ++i) {
    const auto& port = ports.installations[i];
    RequireTree(port.allocation.value < flow.original->operations.size() &&
                    port.first <= ports.properties.size() &&
                    port.count <= ports.properties.size() - port.first &&
                    port.count,
                TreeStructureError::kOwnership);
    const auto expression =
        flow.original->operations[port.allocation.value].intrinsic_expression;
    if (!expression || expression->value >= aggregates.size() ||
        !aggregates[expression->value])
      continue;
    const auto& aggregate = *aggregates[expression->value];
    const auto* object = std::get_if<ObjectExpr>(
        &tree.expressions[expression->value].expression);
    if (!object || object->kind != AggregateKind::kObject ||
        object->properties.first != aggregate.properties.first ||
        object->properties.count != aggregate.properties.count ||
        object->properties.first > tree.properties.size() ||
        object->properties.count >
            tree.properties.size() - object->properties.first)
      continue;
    bool complete = true;
    for (std::uint32_t p = 0; p < port.count; ++p) {
      const auto id = ports.properties[port.first + p];
      if (id.value < object->properties.first ||
          id.value - object->properties.first >= object->properties.count ||
          id.value >= flow.property_initializers.size() ||
          !flow.property_initializers[id.value]) {
        complete = false;
        continue;
      }
      const auto& property = tree.properties[id.value];
      const auto& action = *flow.property_initializers[id.value];
      if ((property.computed_key ? port.count != 1 || !VerifyComputedMethodKey(property, action, flow) : !property.key) ||
          property.kind == ObjectPropertyKind::kData ||
          property.effect != ObjectPropertyEffect::kDefine ||
          action.exceptions != aggregate.exceptions ||
          action.before.value >= flow.events.size() ||
          action.normal.value >= flow.events.size() ||
          flow.events[action.before.value].kind !=
              FlowEventKind::kAggregateDefinition ||
          flow.events[action.before.value].expression != expression ||
          property.value.value >= flow.normal_exits.size() ||
          flow.normal_exits[property.value.value] != action.before) {
        complete = false;
        continue;
      }
      // Native initializer semantics: define follows this value's completion
      // and precedes the next key/value (or the aggregate's completion). This
      // uses actual expression ports, not event numbering or graph adjacency.
      auto next = aggregate.normal;
      if (id.value - object->properties.first + 1 < object->properties.count) {
        const auto& following = tree.properties[id.value + 1];
        const auto input =
            following.computed_key ? *following.computed_key : following.value;
        if (input.value >= flow.expressions.size()) {
          complete = false;
          continue;
        }
        next = flow.expressions[input.value];
      }
      if (action.normal != next) complete = false;
    }
    if (complete) flow.object_installation_contexts[i] = aggregate.exceptions;
  }
  flow.object_installation_ordered.resize(ports.installations.size());
  std::vector<ExecutionAnchor> anchors;
  anchors.resize(flow.events.size());
  for (std::size_t i = 0; i < flow.events.size(); ++i) {
    const auto& event = flow.events[i];
    if (OrderingBarrier(event)) anchors[i] = ExecutionAnchor::kRequired;
  }
  for (const auto& action : flow.property_initializers) {
    if (action) {
      RequireTree(action->before.value < anchors.size(),
                  TreeStructureError::kTarget);
      anchors[action->before.value] = ExecutionAnchor::kRequired;
    }
  }
  auto analyzed = AnalyzeFlowNextAnchors(flow, anchors);
  if (const auto* error = std::get_if<TreeStructureError>(&analyzed))
    throw *error;
  const auto& next = std::get<FlowNextAnchors>(analyzed);
  // One prefix census across properties answers every installation span;
  // overlapping/interleaved groups never trigger repeated graph walks.
  std::vector<std::size_t> failures, observations;
  failures.resize(tree.properties.size() + 1);
  observations.resize(tree.properties.size() + 1);
  for (std::size_t p = 0; p < tree.properties.size(); ++p) {
    bool observable = true;
    if (p < flow.property_initializers.size() &&
        flow.property_initializers[p]) {
      const auto before = flow.property_initializers[p]->before;
      if (before.value < flow.events.size()) {
        const auto& event = flow.events[before.value];
        observable = OrderingBarrier(event);
      }
    }
    observations[p + 1] = observations[p] + observable;
  }
  for (const auto& aggregate : flow.aggregates) {
    for (std::uint32_t p = 0; p + 1 < aggregate.properties.count; ++p) {
      const auto id = std::size_t(aggregate.properties.first) + p;
      RequireTree(id + 1 < tree.properties.size(), TreeStructureError::kTarget);
      bool ordered = id + 1 < flow.property_initializers.size() &&
                     flow.property_initializers[id] &&
                     flow.property_initializers[id + 1];
      if (ordered) {
        const auto& before = *flow.property_initializers[id];
        const auto& after = *flow.property_initializers[id + 1];
        ordered = before.normal.value < next.first.size() &&
                  next.first[before.normal.value] == after.before;
      }
      failures[id + 1] = !ordered;
    }
  }
  for (std::size_t i = 1; i < failures.size(); ++i) {
    failures[i] += failures[i - 1];
  }
  for (std::size_t i = 0; i < ports.installations.size(); ++i) {
    if (!flow.object_installation_contexts[i]) continue;
    const auto& port = ports.installations[i];
    const auto first = ports.properties[port.first].value;
    const auto last = ports.properties[port.first + port.count - 1].value;
    RequireTree(first <= last && last < tree.properties.size(),
                TreeStructureError::kTarget);
    flow.object_installation_ordered[i] =
        failures[first] == failures[last] &&
        observations[first] == observations[last + 1];
  }
}
namespace {
FlowOriginalAction InstallationAction(const FunctionTree& tree, const RecoveryFlow& flow, std::size_t i) {
  const auto& ports = flow.original->object_installations;
  const auto& port = ports.installations[i];
  RequireTree(i < flow.object_installation_contexts.size() &&
                  flow.object_installation_contexts[i] && port.count &&
                  port.first <= ports.properties.size() &&
                  port.count <= ports.properties.size() - port.first,
              TreeStructureError::kOwnership);
  const auto first = ports.properties[port.first].value;
  const auto last = ports.properties[port.first + port.count - 1].value;
  RequireTree(first < flow.property_initializers.size() &&
                  last < flow.property_initializers.size() &&
                  first < tree.properties.size() &&
                  flow.property_initializers[first] &&
                  flow.property_initializers[last],
              TreeStructureError::kOwnership);
  const auto key = tree.properties[first].computed_key;
  RequireTree(!key || (key->value < flow.normal_exits.size() && flow.normal_exits[key->value]),
              TreeStructureError::kOwnership);
  const auto before = key ? *flow.normal_exits[key->value] : flow.property_initializers[first]->before;
  return {before,
          flow.property_initializers[last]->normal,
          *flow.object_installation_contexts[i]};
}
}  // namespace
void ProjectObjectInstallationActions(const FunctionTree& tree, RecoveryFlow& flow) {
  if (!flow.original) return;
  const auto& ports = flow.original->object_installations;
  for (std::size_t i = 0; i < ports.installations.size(); ++i) {
    const auto definition = ports.installations[i].definition.value;
    RequireTree(definition < flow.original_actions.size() &&
                    !flow.original_actions[definition],
                TreeStructureError::kOwnership);
    flow.original_actions[definition] = InstallationAction(tree, flow, i);
  }
}
void VerifyObjectInstallationActions(const FunctionTree& tree, const RecoveryFlow& flow) {
  if (!flow.original) return;
  const auto& ports = flow.original->object_installations;
  for (std::size_t i = 0; i < ports.installations.size(); ++i) {
    RequireTree(i < flow.object_installation_ordered.size() &&
                    flow.object_installation_ordered[i],
                TreeStructureError::kOwnership);
    const auto expected = InstallationAction(tree, flow, i);
    const auto definition = ports.installations[i].definition.value;
    RequireTree(definition < flow.original_actions.size() &&
                    flow.original_actions[definition],
                TreeStructureError::kOwnership);
    const auto& actual = *flow.original_actions[definition];
    RequireTree(actual.before == expected.before &&
                    actual.normal == expected.normal &&
                    actual.exceptions == expected.exceptions,
                TreeStructureError::kOwnership);
  }
}
}  // namespace abcd::source
