// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_plan.h"
#include "object_property_constants.h"

#include <algorithm>
#include <type_traits>

#include "object_descriptor_file.h"
namespace abcd::source {
namespace {
using Error = TreeSemanticError;
void Require(bool ok) {
  if (!ok) throw Error::kConstant;
}
void Literal(const TreeLiteral& expected, const TreeExpression& expression,
             std::size_t texts) {
  const auto* actual = std::get_if<TreeLiteral>(&expression);
  Require(actual && actual->index() == expected.index());
  std::visit(
      [&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        const auto& found = std::get<T>(*actual);
        if constexpr (std::is_same_v<T, UndefinedLiteral>)
          Require(false);
        else if constexpr (std::is_same_v<T, NullLiteral>)
          return;
        else if constexpr (std::is_same_v<T, NumberLiteral>)
          Require(found.bits == value.bits);
        else if constexpr (std::is_same_v<T, TextId>)
          Require(value.value < texts && found == value);
        else
          Require(found.value == value.value);
      },
      expected);
}
}  // namespace
void VerifyObjectPropertyConstants(const analysis::ValueProgram& graph,
                                   const EvaluationPlan& evaluation,
                                   const FunctionTree& tree,
                                   const TreeFlow& flow,
                                   ExpressionConstants constants) {
  if (evaluation.object_definitions.empty()) return;
  const auto* plan = constants.object_descriptors;
  Require(plan && plan->MatchesConstants(graph) &&
          plan->sites.size() == evaluation.object_definitions.size() &&
          constants.object_keys.size() == plan->state.properties.size() &&
          constants.operations.size() == graph.ops.size() &&
          flow.expressions.size() == graph.ops.size());
  for (std::size_t i = 0; i < plan->sites.size(); ++i) {
    Require(plan->sites[i] == evaluation.object_definitions[i]);
  }
  const auto verified = VerifyObjectPropertyOrder(
      plan->state, plan->property_order.events);
  if (const auto* error = std::get_if<ObjectDescriptorError>(&verified)) {
    if (*error == ObjectDescriptorError::kResourceLimit)
      throw Error::kResourceLimit;
    if (*error == ObjectDescriptorError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kConstant;
  }
  // One cursor per allocation, not a per-property scan of objects or methods.
  std::vector<std::uint32_t> cursors;
  cursors.resize(graph.ops.size());
  std::vector<std::uint8_t> seen;
  seen.resize(graph.ops.size());
  for (const auto id : plan->property_order.events) {
    const auto& event = plan->state.events[id.value];
    const auto& descriptor = plan->state.properties[event.property.value];
    const auto allocation = descriptor.allocation;
    Require(allocation.value < graph.ops.size() &&
            flow.expressions[allocation.value]);
    const auto expression = *flow.expressions[allocation.value];
    Require(expression.value < tree.expressions.size());
    const auto* object =
        std::get_if<ObjectExpr>(&tree.expressions[expression.value].expression);
    Require(object && object->kind == AggregateKind::kObject &&
            !object->buffered &&
            object->properties.first <= tree.properties.size() &&
            object->properties.count <=
                tree.properties.size() - object->properties.first);
    seen[allocation.value] = 1;
    const auto* computed = std::get_if<ComputedObjectMethod>(&event.value);
    const auto* data = std::get_if<ObjectDataWrite>(&event.value);
    const bool dynamic_key = computed || (data && data->computed);
    const auto* mutation = std::get_if<ObjectMutationDefinition>(&event.value);
    const auto property = [&](ObjectPropertyKind kind,
        analysis::PropertyNameSetting naming = analysis::PropertyNameSetting::kNone,
        ObjectPropertyEffect effect = ObjectPropertyEffect::kDefine) -> const DataProperty& {
      auto& cursor = cursors[allocation.value];
      Require(cursor < object->properties.count);
      const auto& actual = tree.properties[object->properties.first + cursor++];
      Require(actual.kind == kind &&
              actual.effect == effect &&
              actual.name_setting == naming &&
              actual.value.value < tree.expressions.size());
      if (dynamic_key || mutation) {
        Require(!actual.key && actual.computed_key.has_value() == dynamic_key);
        return actual;
      }
      Require(actual.key && !actual.computed_key && actual.key->value < tree.names.size());
      const auto name = constants.object_keys[event.property.value];
      Require(name.value < constants.name_count &&
              name.value < tree.names.size());
      Require(tree.names[actual.key->value] == descriptor.key &&
              tree.names[name.value] == descriptor.key);
      return actual;
    };
    const auto method = [&](analysis::OpId op, ObjectPropertyKind kind) {
      const auto& actual = property(kind, computed ? analysis::PropertyNameSetting::kPropertyKey :
          analysis::PropertyNameSetting::kNone);
      Require(op.value < flow.expressions.size() &&
              flow.expressions[op.value] == actual.value);
      Require(std::holds_alternative<FunctionExpr>(
          tree.expressions[actual.value.value].expression));
    };
    if (const auto* ordinal = std::get_if<BufferPropertyIndex>(&event.value)) {
      const auto* aggregate = std::get_if<AggregateConstant>(
          &constants.operations[allocation.value]);
      Require(aggregate && aggregate->kind == AggregateKind::kObject &&
              aggregate->first <= constants.properties.size() &&
              aggregate->count <=
                  constants.properties.size() - aggregate->first &&
              ordinal->value < aggregate->count);
      const auto& expected =
          constants.properties[aggregate->first + ordinal->value];
      Require(expected.key.value < constants.name_count &&
              expected.key.value < tree.names.size());
      Require(tree.names[expected.key.value] == descriptor.key);
      if (std::holds_alternative<BufferedAccessorConstant>(expected.value)) {
        Require(!ordinal->value && !cursors[allocation.value]);
        const auto& slot = property(ObjectPropertyKind::kData, analysis::PropertyNameSetting::kNone,
            ObjectPropertyEffect::kEmptyAccessor);
        const auto& value = tree.expressions[slot.value.value];
        Require(slot.origin.value == graph.ops[allocation.value].origin.value && value.origin == slot.origin);
        const auto* absent = std::get_if<TreeLiteral>(&value.expression);
        Require(absent && std::holds_alternative<UndefinedLiteral>(*absent));
        continue;
      }
      if (const auto* value = std::get_if<TreeLiteral>(&expected.value)) {
        const auto& actual = property(ObjectPropertyKind::kData);
        Require(actual.origin.value ==
                    graph.ops[allocation.value].origin.value &&
                tree.expressions[actual.value.value].origin == actual.origin);
        Literal(*value, tree.expressions[actual.value.value].expression,
                constants.text_count);
      } else {
        Require(std::holds_alternative<BufferedMethodConstant>(expected.value));
        const auto& actual = property(ObjectPropertyKind::kMethod);
        const auto key = std::pair(allocation, ordinal->value);
        const auto binding = std::lower_bound(
            evaluation.functions.begin(), evaluation.functions.end(), key,
            [&](const auto& item, auto sought) {
              return item.Key() < sought;
            });
        const auto* function = std::get_if<FunctionExpr>(
            &tree.expressions[actual.value.value].expression);
        Require(binding != evaluation.functions.end() &&
                binding->Key() == key && function &&
                function->child == binding->child &&
                function->captures.count == binding->captures.size() &&
                function->captures.first <= tree.closure_captures.size() &&
                function->captures.count <=
                    tree.closure_captures.size() - function->captures.first);
        for (std::size_t c = 0; c < binding->captures.size(); ++c) {
          const auto cell = binding->captures[c];
          Require(cell.value < flow.cells.size() && flow.cells[cell.value] &&
                  tree.closure_captures[function->captures.first + c] ==
                      *flow.cells[cell.value]);
        }
      }
    } else if (const auto* value =
                   std::get_if<MethodDefinition>(&event.value)) {
      method(value->method, ObjectPropertyKind::kMethod);
    } else if (computed) {
      if (const auto* ordinary = std::get_if<MethodDefinition>(&computed->members)) {
        method(ordinary->method, ObjectPropertyKind::kMethod);
      } else {
        const auto& accessor = std::get<AccessorDefinition>(computed->members);
        Require(bool(accessor.getter) != bool(accessor.setter));
        if (accessor.getter) method(*accessor.getter, ObjectPropertyKind::kGetter);
        if (accessor.setter) method(*accessor.setter, ObjectPropertyKind::kSetter);
      }
    } else if (data || mutation) {
      const auto id = data ? data->operation : mutation->operation;
      Require(id.value < graph.ops.size());
      const auto& operation = graph.ops[id.value];
      const auto* write = std::get_if<analysis::ValueOwnWrite>(&operation.operation);
      const auto* copy = std::get_if<analysis::ValueCopyProperties>(&operation.operation);
      if (data && data->computed) {
        Require(IsComputedDataDefinition(operation.operation) && operation.use_count == 3 &&
                data->computed->use.value == operation.first_use.value + 1);
      } else {
        Require(data ? write != nullptr : copy && copy->kind == mutation->kind);
      }
      const auto effect = copy && copy->kind == analysis::ObjectMutationKind::kSetPrototype
          ? ObjectPropertyEffect::kSetPrototype : ObjectPropertyEffect::kDefine;
      const auto index = object->properties.first + cursors[allocation.value];
      const auto& actual = property(ObjectPropertyKind::kData,
          write ? write->name_setting : analysis::PropertyNameSetting::kNone, effect);
      Require(flow.Initializer(id) == PropertyId{index} && actual.origin.value == operation.origin.value);
    } else {
      const auto& accessor = std::get<AccessorDefinition>(event.value);
      if (accessor.getter)
        method(*accessor.getter, ObjectPropertyKind::kGetter);
      if (accessor.setter)
        method(*accessor.setter, ObjectPropertyKind::kSetter);
    }
  }
  for (std::size_t i = 0; i < seen.size(); ++i) {
    if (!seen[i]) continue;
    const auto& object = std::get<ObjectExpr>(
        tree.expressions[flow.expressions[i]->value].expression);
    // The exact descriptor event prefix was consumed above. Every trailing
    // property must have an independently mapped ordinary definition.
    for (auto j = cursors[i]; j < object.properties.count; ++j) {
      const auto property = object.properties.first + j;
      Require(property < flow.defined_properties.size() &&
          flow.defined_properties[property] &&
          tree.properties[property].kind == ObjectPropertyKind::kData);
    }
  }
}
}  // namespace abcd::source
