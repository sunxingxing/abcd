// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/reference_arguments.h"
#include "../../../src/source/reference_schedule.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {
using namespace abcd::analysis;
using namespace abcd::source;
void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) { std::cerr << "check failed at " << where.line() << '\n'; std::abort(); }
}
// Test the discovery index alone. These placements deliberately retain the
// constructions; an argument owner is never a certificate to move their effects.
struct Fixture {
  ValueProgram graph;
  EvaluationPlan plan;
  OpId call, leaf;
  std::vector<OpId> allocations;
  UseId Append(OperandUse use) {
    const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
    if (const auto* value = std::get_if<ValueId>(&use.operand)) {
      auto& definition = graph.values[value->value];
      use.next = definition.first_use;
      if (use.next) graph.uses[use.next->value].previous = id;
      definition.first_use = id;
    }
    graph.uses.push_back(use); return id;
  }
  OpId Add(ValueOperation operation, bool output,
      std::initializer_list<std::pair<OperandRole, ValueOperand>> inputs) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<ValueId> value;
    if (output) {
      value = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{id}, ValueKinds::Language(), {}});
    }
    auto& block = graph.blocks.back();
    graph.origins.push_back({{id.value}, {id.value}, {}});
    graph.ops.push_back({operation, {static_cast<std::uint32_t>(graph.blocks.size()-1)},
        block.op_count++, {static_cast<std::uint32_t>(graph.uses.size())},
        static_cast<std::uint32_t>(inputs.size()), value, LanguageEffect::kNone,
        LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {id.value}});
    for (const auto& [role, operand] : inputs)
      Append({id, role, ReadPurpose::kOperand, operand, {}, {}, {}, {}});
    plan.operations.push_back({EvaluationKind::kRoot, {}, {}}); return id;
  }
  explicit Fixture(unsigned depth, bool copies) {
    graph.blocks.push_back({{0}, 0, {0}, 0});
    graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
    const auto property = Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
    plan.operations[property.value].temporary = TemporaryReason::kCrossRegionValue;
    leaf = Add(ValueNamedRead{{1}}, true, {{OperandRole::kBase, ValueId{0}}});
    plan.operations[leaf.value].temporary = TemporaryReason::kCrossRegionValue;
    ValueId operand = *graph.ops[leaf.value].result;
    plan.literals.emplace();
    for (unsigned i=0; i<depth; ++i) {
      const auto allocation = Add(ValueObjectAllocation{}, true, {});
      allocations.push_back(allocation);
      if (copies) {
        const auto copy = Add(ValueCopy{}, true, {{OperandRole::kInput, operand}});
        operand = *graph.ops[copy.value].result;
        plan.operations[copy.value].kind = EvaluationKind::kAlias;
      }
      const auto field = Add(ValueOwnWrite{OwnWriteKind::kDefineField, {0}, 0}, false,
          {{OperandRole::kBase, *graph.ops[allocation.value].result}, {OperandRole::kStoredValue, operand}});
      const auto first = static_cast<std::uint32_t>(plan.literals->definitions.size());
      plan.literals->objects.push_back({allocation, first, 1, LiteralForm::kStatements});
      plan.literals->definitions.push_back(field);
      Add(ValueBranch{UnaryOperator::kToBoolean}, false, {{OperandRole::kCondition, ValueId{0}}});
      const WorkBlockId previous{static_cast<std::uint32_t>(graph.blocks.size()-1)};
      const WorkBlockId join{previous.value+1};
      const EdgeId taken{static_cast<std::uint32_t>(graph.edges.size())}, other{taken.value+1};
      graph.blocks.back().first_edge = taken; graph.blocks.back().edge_count = 2;
      graph.edges.push_back({previous, join, FlowEdgeKind::kTaken, 0});
      graph.edges.push_back({previous, join, FlowEdgeKind::kFallthrough, 1});
      graph.blocks.push_back({{static_cast<std::uint32_t>(graph.ops.size())},0,{other.value+1},0});
      operand = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({PhiDefinition{join}, ValueKinds::Language(), {}});
      Append({operand, OperandRole::kPhiInput, ReadPurpose::kOperand,
          *graph.ops[allocation.value].result, taken, {}, {}, {}});
      Append({operand, OperandRole::kPhiInput, ReadPurpose::kOperand,
          SpecialValue::kUndefined, other, {}, {}, {}});
    }
    call = Add(ValueInvoke{InvokeReceiver::kExplicit, 1}, true,
        {{OperandRole::kCallee, *graph.ops[property.value].result},
         {OperandRole::kReceiver, ValueId{0}}, {OperandRole::kArgument, operand}});
    Add(ValueReturn{}, false, {{OperandRole::kReturnValue, *graph.ops[call.value].result}});
    if (copies) {
      plan.aliases.resize(graph.values.size());
      for (std::size_t i=0; i<graph.values.size(); ++i) {
        plan.aliases[i] = ValueId{static_cast<std::uint32_t>(i)};
        const auto* origin = std::get_if<OpResult>(&graph.values[i].origin);
        if (origin && plan.operations[origin->op.value].kind == EvaluationKind::kAlias)
          plan.aliases[i] = plan.aliases[std::get<ValueId>(graph.uses[graph.ops[origin->op.value].first_use.value].operand).value];
      }
    }
  }
};
void Scale(bool copies) {
  std::uint64_t previous = 0;
  for (unsigned depth : {1, 200, 201, 400, 800}) {
    Fixture f(depth, copies);
    const ReferenceArguments index(f.graph, f.plan);
    Check(index.arguments[f.leaf.value] == f.call.value+1);
    for (const auto allocation : f.allocations) Check(index.arguments[allocation.value] == f.call.value+1);
    for (const auto field : f.plan.literals->definitions)
      Check(index.ArgumentCall(f.graph.uses[f.graph.ops[field.value].first_use.value+1]) == f.call);
    // Parent links, indexed allocations and raw observations determine the
    // peak. The traversal takes over the parent and unpublished output slots
    // after the raw observation census has been released.
    using Parent = std::optional<std::variant<OpId, ValueId>>;
    constexpr auto op_scratch = sizeof(Parent) + sizeof(std::optional<OpId>) + 2 * sizeof(std::uint8_t);
    constexpr auto value_scratch = sizeof(Parent) + sizeof(std::optional<UseId>) +
        sizeof(std::optional<ValueId>) + 2 * sizeof(std::uint8_t);

    // Candidate ownership must not depend on literal-plan storage order.
    std::reverse(f.plan.literals->objects.begin(),f.plan.literals->objects.end());
    const ReferenceArguments reordered(f.graph,f.plan);
    Check(reordered.arguments==index.arguments);
  }
}
void Escape() {
  Fixture f(8, false);
  // A second observation severs the exclusive ancestry below that value.
  const auto allocation=f.allocations.front();
  auto& use=f.graph.uses[f.graph.ops.back().first_use.value];
  f.graph.values[std::get<ValueId>(use.operand).value].first_use.reset();
  const auto value=*f.graph.ops[allocation.value].result;
  use.operand=value; use.next=f.graph.values[value.value].first_use;
  if(use.next) f.graph.uses[use.next->value].previous=f.graph.ops.back().first_use;
  f.graph.values[value.value].first_use=f.graph.ops.back().first_use;
  const ReferenceArguments index(f.graph,f.plan);
  Check(!index.arguments[allocation.value] && !index.arguments[f.leaf.value]);
  Check(index.arguments[f.allocations.back().value] == f.call.value+1);
}
void NoArgumentRoots() {
  Fixture f(0, false);
  f.plan.literals.reset();
  std::vector<std::uint8_t> calls(f.graph.ops.size());
  const ReferenceArguments empty(f.graph, f.plan, calls);
  Check(empty.arguments.size() == f.graph.ops.size());
  Check(empty.value_roots.size() == f.graph.values.size());
  for (const auto& use : f.graph.uses) Check(!empty.Contains(use));
  auto& placement = f.plan.operations[f.leaf.value];
  placement.kind = EvaluationKind::kPhiInput;
  placement.consumer = UseId{static_cast<std::uint32_t>(f.graph.uses.size())};
  bool rejected = false;
  try {
    const ReferenceArguments invalid(f.graph, f.plan, calls);
  } catch (TreeStructureError error) {
    rejected = error == TreeStructureError::kOwnership;
  }
  Check(rejected);
}
void EffectSnapshot() {
  Fixture f(3, true);
  const auto callee = std::get<ValueId>(f.graph.uses[f.graph.ops[f.call.value].first_use.value].operand);
  const auto property = std::get<OpResult>(f.graph.values[callee.value].origin).op;
  f.plan.operations[property.value].temporary = TemporaryReason::kEffectSnapshot;
  const ReferenceArguments ordinary(f.graph, f.plan);
  Check(!ordinary.arguments[f.leaf.value]);
  std::vector<std::uint8_t> member_calls(f.graph.ops.size());
  member_calls[f.call.value] = 1;
  const ReferenceArguments seeded(f.graph, f.plan, member_calls);
  Check(seeded.arguments[f.leaf.value] == f.call.value + 1);
  abcd::PhaseArena rows;
  const ReferenceArguments scoped(rows, f.graph, f.plan, member_calls);
  Check(scoped.calls.get_allocator().resource() == &rows);
  Check(scoped.calls == seeded.calls && scoped.arguments == seeded.arguments &&
        scoped.value_roots == seeded.value_roots);
}
void ComposedLiteralArgument() {
  Fixture f(0, false);
  const auto getter = f.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  const auto allocation = f.Add(ValueObjectAllocation{}, true, {});
  const auto value = *f.graph.ops[allocation.value].result;
  const auto field = f.Add(ValueOwnWrite{OwnWriteKind::kDefineField, {0}, 0}, false,
      {{OperandRole::kBase, value}, {OperandRole::kStoredValue, ValueId{0}}});
  const auto call = f.Add(ValueInvoke{InvokeReceiver::kExplicit, 2}, true,
      {{OperandRole::kCallee, *f.graph.ops[getter.value].result},
       {OperandRole::kReceiver, ValueId{0}},
       {OperandRole::kArgument, value}, {OperandRole::kArgument, ValueId{0}}});
  const auto callee = f.graph.ops[call.value].first_use;
  const UseId argument{callee.value + 2}, extra{callee.value + 3};
  const UseId stored_value{f.graph.ops[field.value].first_use.value + 1};
  f.plan.operations[getter.value] = {EvaluationKind::kInline, callee, {}};
  f.plan.operations[allocation.value] = {EvaluationKind::kInline, argument, {}};
  f.plan.literals->objects.push_back({allocation, 0, 1, LiteralForm::kStatements});
  f.plan.literals->definitions.push_back(field);
  const auto owner = [&](UseId use) {
    return ReferenceArguments(f.graph, f.plan).ArgumentCall(f.graph.uses[use.value]);
  };
  Check(!owner(stored_value));
  f.plan.literal_fields.objects.push_back({allocation, field, call, getter, argument});
  Check(owner(stored_value) == call);
  Check(!owner(extra));
  f.plan.literal_fields.objects.front().argument = extra;
  Check(!owner(stored_value));
  f.plan.literal_fields.objects.front().argument = argument;
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, value}});
  Check(!owner(stored_value));
}
void ArrayArgument(bool spread, bool escape) {
  Fixture f(0, false);
  const auto getter = f.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  f.plan.operations[getter.value].temporary = TemporaryReason::kCrossRegionValue;
  const auto leaf = f.Add(ValueNamedRead{{1}}, true, {{OperandRole::kBase, ValueId{0}}});
  f.plan.operations[leaf.value].temporary = TemporaryReason::kCrossRegionValue;
  const auto allocation = f.Add(ValueArrayAllocation{}, true, {});
  const auto array = *f.graph.ops[allocation.value].result;
  const auto value = *f.graph.ops[leaf.value].result;
  const auto step = spread
      ? f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
            {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, value}})
      : f.Add(ValueIndexedWrite{0, {}}, false, {{OperandRole::kBase, array}, {OperandRole::kStoredValue, value}});
  const auto& op = f.graph.ops[step.value];
  const UseId input{op.first_use.value + op.use_count - 1};
  const auto call = f.Add(ValueInvoke{InvokeReceiver::kExplicit, 1,
      spread ? CallArgumentForm::kApplyArray : CallArgumentForm::kRegisters}, true,
      {{OperandRole::kCallee, *f.graph.ops[getter.value].result},
       {OperandRole::kReceiver, ValueId{0}}, {OperandRole::kArgument, array}});
  f.plan.operations[allocation.value] = {EvaluationKind::kInline, UseId{f.graph.ops[call.value].first_use.value + 2}, {}};
  if (escape) f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});

  const auto check = [&](std::optional<OpId> expected) {
    const ReferenceArguments index(f.graph, f.plan);
    Check(index.ArgumentCall(f.graph.uses[input.value]) == expected);
    Check(index.arguments[leaf.value] == (expected ? expected->value + 1 : 0));
  };
  check({});
  auto& proof = f.plan.literals->arrays.emplace();
  proof.arrays.push_back({allocation, 0, 1, 0, spread});
  proof.steps.push_back({step, spread ? ArrayStepKind::kSpread : ArrayStepKind::kElement, {}, {}, input});
  const auto expected = escape ? std::nullopt : std::optional{call};
  check(expected);

  proof.nested.resize(f.graph.ops.size());
  proof.nested[leaf.value] = input;
  f.plan.operations[leaf.value] = {EvaluationKind::kNestedLiteral, input, {}};
  check(expected);
}
void IndexedArrayCall(bool member, bool enclosing) {
  Fixture f(0, false);
  const auto outer_property = f.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  f.plan.operations[outer_property.value].temporary = TemporaryReason::kCrossRegionValue;
  const auto allocation = f.Add(ValueArrayAllocation{}, true, {});
  const auto array = *f.graph.ops[allocation.value].result;
  const auto property = f.Add(ValueNamedRead{{1}}, true, {{OperandRole::kBase, ValueId{0}}});
  if (member) f.plan.operations[property.value].temporary = TemporaryReason::kCrossRegionValue;
  const auto leaf = f.Add(ValueNamedRead{{2}}, true, {{OperandRole::kBase, ValueId{0}}});
  f.plan.operations[leaf.value].temporary = TemporaryReason::kCrossRegionValue;
  const auto inner = f.Add(ValueInvoke{InvokeReceiver::kExplicit, 1}, true,
      {{OperandRole::kCallee, *f.graph.ops[property.value].result},
       {OperandRole::kReceiver, ValueId{0}}, {OperandRole::kArgument, *f.graph.ops[leaf.value].result}});
  const auto step = f.Add(ValueIndexedWrite{0, {}}, false,
      {{OperandRole::kBase, array}, {OperandRole::kStoredValue, *f.graph.ops[inner.value].result}});
  f.plan.operations[inner.value].temporary = TemporaryReason::kCrossRegionValue;
  f.plan.literals->objects.push_back({.allocation = allocation, .first = 0, .count = 1,
    .form = LiteralForm::kStatements, .requires_native = true, .indexed_first = 0});
  f.plan.literals->definitions.push_back(step);
  std::optional<OpId> outer;
  if (enclosing) {
    outer = f.Add(ValueInvoke{InvokeReceiver::kExplicit, 1}, true,
        {{OperandRole::kCallee, *f.graph.ops[outer_property.value].result},
         {OperandRole::kReceiver, ValueId{0}}, {OperandRole::kArgument, array}});
  } else {
    f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
  }

  const auto expected = outer ? outer : member ? std::optional{inner} : std::nullopt;
  const ReferenceArguments index(f.graph, f.plan);
  const auto first = f.graph.ops[inner.value].first_use.value;
  Check(index.ArgumentCall(f.graph.uses[first + 2]) == expected);
  Check(index.arguments[leaf.value] == (expected ? expected->value + 1 : ReferenceArguments::kUnowned));
  Check(index.ArgumentCall(f.graph.uses[first + 1]) == outer);
  Check(index.arguments[inner.value] == (outer ? outer->value + 1 : ReferenceArguments::kUnowned));
}

void ScheduleScopedReferences() {
  constexpr OpId first{0}, unrelated{1}, middle{2}, nested{3};
  const std::array<std::uint8_t, 4> enclosing{1, 1, 1, 0};
  const auto without_prefix = OrderReferenceCandidates(enclosing.size(), enclosing, false, [](auto) {});
  Check(without_prefix == std::vector{first, unrelated, middle, nested});
  // The outer reference can reuse the middle Reference's prefix only after
  // both nested attempts. An unrelated enclosing argument stays preferred.
  const std::array prerequisites{
      ReferencePrerequisite{first, middle}, ReferencePrerequisite{middle, nested},
      ReferencePrerequisite{first, middle}};
  const auto order = OrderReferenceCandidates(enclosing.size(), enclosing, true, [&](auto visit) {
    for (const auto prerequisite : prerequisites) visit(prerequisite);
  });
  Check(order == std::vector{unrelated, nested, middle, first});

  for (const std::uint32_t count : {200u, 201u, 400u}) {
    const std::vector<std::uint8_t> preferred(count, 1);
    const auto nested_order = OrderReferenceCandidates(count, preferred, true, [&](auto visit) {
      for (std::uint32_t i = 1; i < count; ++i) visit(ReferencePrerequisite{{i - 1}, {i}});
    });
    Check(nested_order.size() == count);
    for (std::uint32_t i = 0; i < count; ++i) Check(nested_order[i] == OpId{count - i - 1});
  }
}
}
int main() {
  ScheduleScopedReferences();
  Scale(false); Scale(true); Escape(); NoArgumentRoots(); EffectSnapshot(); ComposedLiteralArgument();
  IndexedArrayCall(true, false); IndexedArrayCall(false, false); IndexedArrayCall(true, true);
  for (const bool spread : {false, true}) {
    ArrayArgument(spread, false);
    ArrayArgument(spread, true);
  }
}
