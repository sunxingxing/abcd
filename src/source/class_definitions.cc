// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_definitions.h"
#include "class_initializers.h"
#include "caller_exit.h"
#include <algorithm>
#include "effect_order.h"
#include "../analysis/value_edits.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
static std::variant<MemberDefinitionSites, MemberDefinitionError> DiscoverMemberDefinitions(
    const analysis::ValueProgram& graph, DefinitionReceiver receiver, analysis::SemanticBudget budget,
    const ClassInitializerCalls* checked_initializers, EffectOrder* retained_order) {
  using namespace analysis;
  using Error = ClassDefinitionError;
  const auto initial = budget;
  try {
    const auto require = [](bool ok, Error error = Error::kInput) { if (!ok) throw error; };
    const auto step = [&](std::size_t count = 1) {
      require(count <= budget.work, Error::kWorkLimit); budget.work -= count;
    };
    const auto admit = [&](std::size_t count, std::size_t width) {
      require(count <= budget.bytes / width, Error::kResourceLimit); budget.bytes -= count * width;
    };
    step(graph.ops.size()); step(graph.values.size()); step(graph.uses.size());
    admit(graph.uses.size(), sizeof(std::uint8_t));
    require(!VerifyValueUses(graph, graph.uses.size()));
    // es2abc may leave a member function in acc as a stored instance
    // initializer's home object: that one extra use is not an escape.
    std::vector<OpId> instance_methods;
    if (receiver == DefinitionReceiver::kClass && graph.phases.empty()) {
      std::optional<ClassInitializerCalls> owned;
      if (checked_initializers) {
        require(checked_initializers->Matches(graph));
      } else {
        auto found = FindClassInitializerCalls(graph, budget);
        if (const auto* error = std::get_if<ClassInitializerError>(&found))
          return *error == ClassInitializerError::kResourceLimit ? Error::kResourceLimit :
              *error == ClassInitializerError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
        owned.emplace(std::get<ClassInitializerCalls>(std::move(found)));
        admit(owned->allocated_bytes, 1); step(owned->work);
        checked_initializers = &*owned;
      }
      const auto& instances = checked_initializers->instances;
      admit(instances.size(), sizeof(OpId)); instance_methods.reserve(instances.size());
      for (const auto& instance : instances) { step(); instance_methods.push_back(instance.method); }
      std::sort(instance_methods.begin(), instance_methods.end(), [&](OpId a, OpId b) { step(); return a < b; });
    }
    const auto input = [&](OpId id, std::uint32_t ordinal, OperandRole role, ReadPurpose purpose = ReadPurpose::kOperand) -> const ValueOperand& {
      require(id.value < graph.ops.size()); const auto& op = graph.ops[id.value];
      require(ordinal < op.use_count);
      const auto& use = graph.uses[op.first_use.value + ordinal];
      require(use.role == role && use.purpose == purpose);
      return use.operand;
    };
    // Phased graphs keep pure register copies; producers are copy roots.
    const auto producer = [&](const ValueOperand& operand) -> std::optional<OpId> {
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value) return {};
      require(value->value < graph.values.size());
      std::uint64_t hops = 0;
      const auto root = CopyRoot(graph, *value, hops); step(hops);
      const auto* result = std::get_if<OpResult>(&graph.values[root.value].origin);
      if (!result) return {};
      require(result->op.value < graph.ops.size() && graph.ops[result->op.value].life == ValueLife::kLive);
      return result->op;
    };
    const auto computed_method = [&](const ValueOp& op) {
      const auto* own = std::get_if<ValueComputedOwnWrite>(&op.operation);
      // Keep the exact key occurrence now. Native publication applies the
      // contract for the object's fast-path numeric name separately.
      return own && own->kind == OwnWriteKind::kStore &&
          own->name_setting == PropertyNameSetting::kPropertyKey;
    };
    const auto definition = [&](const ValueOp& op) {
      const auto* own = std::get_if<ValueOwnWrite>(&op.operation);
      // RuntimeDefineField creates an enumerable data property on the
      // object-literal route. Class method installation has a different
      // descriptor and still requires its own store operation.
      return op.life == ValueLife::kLive && (std::holds_alternative<ValueDefineAccessor>(op.operation) ||
          (own && (own->kind == OwnWriteKind::kStore ||
                   (receiver == DefinitionReceiver::kObject && own->kind == OwnWriteKind::kDefineField))) ||
          computed_method(op));
    };
    CallerExits exits(graph);
    std::size_t count = 0;
    for (const auto& op : graph.ops) { step(); count += definition(op); }
    ClassDefinitionSites result{graph.revision};
    admit(count, sizeof(ClassDefinitionSite)); result.sites.reserve(count);
    admit(result.sites.capacity() - count, sizeof(ClassDefinitionSite));
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      step(); const auto& op = graph.ops[i];
      if (!definition(op)) continue;
      const bool accessor = std::holds_alternative<ValueDefineAccessor>(op.operation);
      const bool computed = computed_method(op);
      require(i <= UINT32_MAX && op.use_count == (accessor ? 5U : computed ? 3U : 2U) &&
          op.result.has_value() == accessor);
      const OpId id{static_cast<std::uint32_t>(i)};
      const auto& base = input(id, 0, OperandRole::kBase);
      const auto* home = std::get_if<ValueId>(&base);
      auto owner = producer(base);
      if (!home || !owner) continue;
      MemberDefinitionKey key;
      if (accessor) {
        const auto& key_operand = input(id, 1, OperandRole::kKey);
        const ValueOperand* flag_value = &input(id, 4, OperandRole::kNameFlag, ReadPurpose::kProtocol);
        // Protocol reads intentionally retain SSA identity during simplification.
        // Inspect a pure defining literal copy without rewriting that occurrence.
        if (const auto flag_op = producer(*flag_value); flag_op &&
            std::holds_alternative<ValueCopy>(graph.ops[flag_op->value].operation) &&
            graph.ops[flag_op->value].use_count == 1 && CanErasePureOp(graph.ops[flag_op->value]))
          flag_value = &input(*flag_op, 0, OperandRole::kInput);
        const auto* flag = std::get_if<SpecialValue>(flag_value);
        if (!flag) continue;
        if (*flag == SpecialValue::kTrue && receiver == DefinitionReceiver::kClass) {
          key = ComputedMemberKey{UseId{op.first_use.value + 1}};
        } else if (*flag == SpecialValue::kFalse) {
          const auto key_op = producer(key_operand);
          if (!key_op) continue;
          const auto* name = std::get_if<ValueString>(&graph.ops[key_op->value].operation);
          if (!name || name->kind != PoolTextKind::kString) continue;
          key = name->string;
        } else continue;
      } else if (computed) {
        input(id, 1, OperandRole::kKey);
        key = ComputedMemberKey{UseId{op.first_use.value + 1}};
      } else key = std::get<ValueOwnWrite>(op.operation).name;
      std::optional<OpId> prototype;
      if (const auto* read = std::get_if<ValueNamedRead>(&graph.ops[owner->value].operation);
          receiver == DefinitionReceiver::kClass && read && read->lookup == PropertyLookup::kObject) {
        prototype = owner;
        require(graph.ops[owner->value].use_count == 1);
        owner = producer(input(*owner, 0, OperandRole::kBase));
      }
      if (!owner) continue;
      bool matching_owner = false;
      switch (receiver) {
        case DefinitionReceiver::kClass:
          matching_owner = std::holds_alternative<ValueClassCreation>(graph.ops[owner->value].operation);
          break;
        case DefinitionReceiver::kObject:
          matching_owner = std::holds_alternative<ValueObjectAllocation>(graph.ops[owner->value].operation);
          break;
      }
      if (!matching_owner) continue;
      std::optional<OpId> methods[2]; bool valid = true;
      bool needs_local_handler = false;
      const auto can_project_exit = [&](OpId event) {
        if (graph.phases.empty() || exits(event, budget)) return true;
        if (receiver != DefinitionReceiver::kObject) return false;
        needs_local_handler = true;
        return true;
      };
      for (std::uint32_t n = 0; n < (accessor ? 2U : 1U); ++n) {
        step(); const auto ordinal = accessor ? 2 + n : computed ? 2U : 1U;
        const auto& value = input(id, ordinal, accessor ? (n ? OperandRole::kSetter : OperandRole::kGetter) : OperandRole::kStoredValue);
        if (accessor) {
          // A phased graph materializes the literal through a pure copy.
          const ValueOperand* literal = &value;
          if (const auto copy = producer(value); copy && std::holds_alternative<ValueCopy>(graph.ops[copy->value].operation) &&
              graph.ops[copy->value].use_count == 1 && CanErasePureOp(graph.ops[copy->value]))
            literal = &input(*copy, 0, OperandRole::kInput);
          if (const auto* absent = std::get_if<SpecialValue>(literal); absent && *absent == SpecialValue::kUndefined) continue;
        }
        const auto method_id = producer(value);
        if (!method_id) { valid = false; break; }
        const auto& method = graph.ops[method_id->value];
        const auto* creation = std::get_if<ValueFunctionCreation>(&method.operation);
        if (!creation || creation->kind != CreationKind::kMethod || creation->home_object != HomeObjectInput::kAccumulator ||
            (accessor && creation->length != n) || method.use_count != 1 ||
            producer(input(*method_id, 0, OperandRole::kHomeObject, ReadPurpose::kProtocol)) != producer(base)) { valid = false; break; }
        require(method.result.has_value());
        // The function object must be consumed exactly once by this definition,
        // not escape or be reused, apart from serving as a stored instance
        // initializer's home object. Pure register copies (kept by phased
        // graphs) are no use; their own uses count.
        std::size_t defining = 0;
        std::vector<ValueId> aliases{*method.result};
        admit(1, sizeof(ValueId));
        for (std::size_t next = 0; next < aliases.size() && defining < 2; ++next)
        for (auto use = graph.values[aliases[next].value].first_use; use; use = graph.uses[use->value].next) {
          step(); const auto& occurrence = graph.uses[use->value];
          const auto* consumer = std::get_if<OpId>(&occurrence.owner);
          if (use->value == op.first_use.value + ordinal) { ++defining; continue; }
          if (consumer && !graph.phases.empty() && std::holds_alternative<ValueCopy>(graph.ops[consumer->value].operation) &&
              CanErasePureOp(graph.ops[consumer->value]) && graph.ops[consumer->value].result) {
            admit(1, sizeof(ValueId)); aliases.push_back(*graph.ops[consumer->value].result); continue;
          }
          if (!consumer || occurrence.role != OperandRole::kHomeObject ||
              !std::binary_search(instance_methods.begin(), instance_methods.end(), *consumer)) { defining = 2; break; }
        }
        if (!can_project_exit(*method_id)) { valid = false; break; }
        if (defining != 1) { valid = false; break; }
        methods[n] = method_id;
      }
      if (!valid || (!methods[0] && !methods[1])) continue;
      if (!can_project_exit(id)) continue;
      if (needs_local_handler) {
        // The descriptor will execute as part of the allocation expression.
        // Match each original local port before proposing that projection.
        const auto* handler = exits.LocalHandler(*owner, budget);
        if (!handler) continue;
        const auto matches = [&](OpId event) {
          const auto* actual = exits.LocalHandler(event, budget);
          return actual && *actual == *handler;
        };
        if (!matches(id) || (methods[0] && !matches(*methods[0])) ||
            (methods[1] && !matches(*methods[1]))) continue;
      }
      ClassDefinitionSite site{*owner, id, *home, prototype, key, ClassAccessorDefinition{methods[0], methods[1]}};
      // Pinned OH7 RuntimeStOwnByName defines a writable, configurable,
      // non-enumerable own data property on fresh class/prototype objects.
      // Ordinary [[Set]], DefineField and name-setting variants are distinct.
      if (!accessor) site.members = ClassMethodDefinition{*methods[0]};
      result.sites.push_back(site);
    }
    if (!result.sites.empty() || retained_order) {
      auto built = BuildEffectOrder(graph, budget);
      if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
        if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      auto& order = std::get<EffectOrder>(built);
      admit(order.allocated_bytes, 1); step(order.work);
      for (auto& site : result.sites) { step(); site.order = {order->position[site.definition.value]}; }
      if (retained_order) *retained_order = std::move(order);
    }
    result.allocated_bytes = initial.bytes - budget.bytes; result.work = initial.work - budget.work;
    return result;
  } catch (const ForInFailure& failure) {
    return failure.kind == ForInError::kResourceLimit ? Error::kResourceLimit :
        failure.kind == ForInError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<MemberDefinitionSites, MemberDefinitionError> FindMemberDefinitions(
    const analysis::ValueProgram& graph, DefinitionReceiver receiver, analysis::SemanticBudget budget,
    EffectOrder* retained_order) {
  return DiscoverMemberDefinitions(graph, receiver, budget, nullptr, retained_order);
}
std::variant<ClassDefinitionSites, ClassDefinitionError> FindClassDefinitions(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget,
    const ClassInitializerCalls* checked_initializers, EffectOrder* retained_order) {
  return DiscoverMemberDefinitions(graph, DefinitionReceiver::kClass, budget, checked_initializers, retained_order);
}

}
