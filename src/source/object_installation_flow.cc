#include "object_installation_flow.h"
namespace abcd::source {
void ResolveObjectInstallationActions(const FunctionTree& tree,
                                      RecoveryFlow& flow,
                                      TreeCheckBudget& budget) {
  flow.object_installation_contexts.clear();
  if (!flow.original ||
      flow.original->object_installations.installations.empty())
    return;
  const auto& ports = flow.original->object_installations;
  budget.Array(flow.object_installation_contexts, ports.installations.size());
  std::vector<const FlowAggregate*> aggregates;
  budget.Array(aggregates, tree.expressions.size());
  for (const auto& aggregate : flow.aggregates) {
    budget.Step();
    RequireTree(aggregate.expression.value < aggregates.size() &&
                    !aggregates[aggregate.expression.value],
                TreeStructureError::kOwnership);
    aggregates[aggregate.expression.value] = &aggregate;
  }
  for (std::size_t i = 0; i < ports.installations.size(); ++i) {
    budget.Step();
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
      budget.Step();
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
      if (property.computed_key || !property.key ||
          property.kind == ObjectPropertyKind::kData ||
          property.effect != ObjectPropertyEffect::kDefine ||
          action.exceptions != aggregate.exceptions ||
          action.before.value >= flow.events.size() ||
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
}
}  // namespace abcd::source
