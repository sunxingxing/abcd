#include "../../../src/source/reference_arguments.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {
using namespace abcd::analysis;
using namespace abcd::source;
constexpr SemanticBudget kBudget{100'000'000, 100'000'000};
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
    Fixture f(depth, copies); TreeCheckBudget budget(kBudget);
    const ReferenceArguments index(f.graph, f.plan, budget);
    Check(index.arguments[f.leaf.value] == f.call.value+1);
    for (const auto allocation : f.allocations) Check(index.arguments[allocation.value] == f.call.value+1);
    for (const auto field : f.plan.literals->definitions)
      Check(index.ArgumentCall(f.graph.uses[f.graph.ops[field.value].first_use.value+1]) == f.call);
    Check(budget.ActiveBytes() == index.calls.capacity()*sizeof(std::uint8_t) +
        (index.arguments.capacity()+index.value_roots.capacity())*sizeof(std::uint32_t));
    if (depth>200) Check(budget.Work()<previous*3);
    // Candidate ownership must not depend on literal-plan storage order.
    std::reverse(f.plan.literals->objects.begin(),f.plan.literals->objects.end());
    TreeCheckBudget reordered_budget(kBudget);
    const ReferenceArguments reordered(f.graph,f.plan,reordered_budget);
    Check(reordered.arguments==index.arguments);
    for (bool bytes : {false,true}) {
      TreeCheckBudget limited(bytes ? SemanticBudget{budget.Bytes()-1,kBudget.work}
                                    : SemanticBudget{kBudget.bytes,budget.Work()-1});
      bool failed=false;
      try { ReferenceArguments rejected(f.graph,f.plan,limited); }
      catch(TreeStructureError error) {
        Check(error==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit)); failed=true;
      }
      Check(failed);
    }
    previous=budget.Work();
    std::cout << "depth=" << depth << " copies=" << copies << " work=" << budget.Work() << " bytes=" << budget.Bytes() << '\n';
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
  TreeCheckBudget budget(kBudget); const ReferenceArguments index(f.graph,f.plan,budget);
  Check(!index.arguments[allocation.value] && !index.arguments[f.leaf.value]);
  Check(index.arguments[f.allocations.back().value] == f.call.value+1);
}
void EffectSnapshot() {
  Fixture f(3, true);
  const auto callee = std::get<ValueId>(f.graph.uses[f.graph.ops[f.call.value].first_use.value].operand);
  const auto property = std::get<OpResult>(f.graph.values[callee.value].origin).op;
  f.plan.operations[property.value].temporary = TemporaryReason::kEffectSnapshot;
  TreeCheckBudget ordinary_budget(kBudget);
  const ReferenceArguments ordinary(f.graph, f.plan, ordinary_budget);
  Check(!ordinary.arguments[f.leaf.value]);
  std::vector<std::uint8_t> member_calls(f.graph.ops.size());
  member_calls[f.call.value] = 1;
  TreeCheckBudget seeded_budget(kBudget);
  const ReferenceArguments seeded(f.graph, f.plan, seeded_budget, member_calls);
  Check(seeded.arguments[f.leaf.value] == f.call.value + 1);
}
}
int main() { Scale(false); Scale(true); Escape(); EffectSnapshot(); }
