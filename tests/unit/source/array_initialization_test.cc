// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "abcd/source/tree_printer.h"
#include <sstream>
#include <algorithm>
#include <bit>
#include "../../../src/analysis/value_edits.h"
#include "../../../src/source/array_initialization.h"
#include "../../../src/source/array_allocation_motion.h"
#include "../../../src/analysis/value_flow.h"
#include "../../../src/source/effect_order.h"
#include "../../../src/source/evaluation_aliases.h"
#include "../../../src/source/literal_event_view.h"
#include "../../../src/source/method_performance.h"
#include <iostream>
#include <cstdlib>
#include <source_location>
using namespace abcd::analysis;
using namespace abcd::source;
void Check(bool ok, const std::source_location& site=std::source_location::current()) {
  if (!ok) { std::cerr << site.line() << "\n"; std::abort(); }
}
class Fixture {
 public:
  void Add(ValueOperation operation, bool result, std::initializer_list<std::pair<OperandRole, ValueOperand>> inputs) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<ValueId> output;
    if (result) {
      output = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{id}, ValueKinds::Language(), {}});
    }
    graph.origins.push_back({{id.value}, {id.value}, {}});
    graph.ops.push_back({operation, {0}, id.value, {static_cast<std::uint32_t>(graph.uses.size())},
        static_cast<std::uint32_t>(inputs.size()), output, LanguageEffect::kNone,
        LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {id.value}});
    for (const auto& [role, operand] : inputs) {
      const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
      OperandUse occurrence{id, role, ReadPurpose::kOperand, operand, {}, {}, {}, {}};
      if (const auto* value = std::get_if<ValueId>(&operand)) {
        auto& definition = graph.values[value->value];
        occurrence.next = definition.first_use;
        if (occurrence.next) graph.uses[occurrence.next->value].previous = use;
        definition.first_use = use;
      }
      graph.uses.push_back(occurrence);
    }
  }
  ValueId ReadLength(ValueId array) {
    Add(ValueNamedRead{{0}},true,{{OperandRole::kBase,array}});
    auto& read=graph.ops.back();
    read.normal=read.before_throw=LanguageEffect::kHeapRead|LanguageEffect::kUserCode;
    read.exceptional=ExceptionalCompletion::kMayThrow;
    return *read.result;
  }
  ValueProgram graph;
};

struct Sample {
  ValueProgram graph;
  std::vector<ExpressionConstant> constants;
  std::vector<std::u16string> names{u"length"};
  ExpressionConstants Constants() const { return {constants, names.size()}; }
};
void SparseLength() {
  constexpr auto contract = SourceContract::kLanguageSourceV1;
  for (const bool split : {false, true}) for (const bool copy : {false, true}) {
    for (const auto length : {0U, 3U, 5U, UINT32_MAX}) {
      Fixture f;
      f.Add(ValueArrayAllocation{}, true, {});
      f.graph.ops.back().normal = LanguageEffect::kAllocation;
      const auto array = *f.graph.ops.back().result;
      auto receiver = array;
      if (copy) {
        f.Add(ValueCopy{}, true, {{OperandRole::kInput, array}});
        receiver = *f.graph.ops.back().result;
      }
      f.Add(ValueIndexedWrite{2}, false, {{OperandRole::kBase, receiver},
          {OperandRole::kStoredValue, abcd::analysis::IntegerLiteral{9}}});
      f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
      const auto setter = f.graph.ops.size();
      f.Add(ValueOwnWrite{OwnWriteKind::kStore, {0}, 0}, false,
          {{OperandRole::kBase, receiver}, {OperandRole::kStoredValue,
              Float64Bits{std::bit_cast<std::uint64_t>(static_cast<double>(length))}}});
      auto& write = f.graph.ops.back();
      write.normal = write.before_throw = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
      write.exceptional = ExceptionalCompletion::kMayThrow;
      f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
      if (split) {
        for (std::uint32_t i = 0; i < f.graph.ops.size(); ++i) {
          const bool last = i + 1 == f.graph.ops.size();
          f.graph.ops[i].block = {i}; f.graph.ops[i].order = 0;
          f.graph.blocks.push_back({{i}, 1, {i}, static_cast<std::uint8_t>(!last)});
          if (!last) f.graph.edges.push_back({{i}, {i + 1}, FlowEdgeKind::kFallthrough, 0});
        }
      } else {
        f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};
      }
      Sample sample{std::move(f.graph)};
      sample.constants.resize(sample.graph.ops.size()); sample.constants[setter] = NameId{0};
      const auto build = [&] {
        return BuildArrayInitializations(sample.graph, contract, sample.Constants(), sample.names);
      };
      const auto result = build();
      if (length == 0) { Check(std::get<ArrayInitializationError>(result) == ArrayInitializationError::kCursor); continue; }
      auto plan = std::get<ArrayInitializationPlan>(result);
      Check(plan.arrays.size() == 1 && plan.steps.size() == 2 && !plan.arrays.front().has_spread);
      Check(plan.steps.front().elisions_before == 2 && plan.steps.back().kind == ArrayStepKind::kExtend);
      Check(plan.arrays.front().trailing_elisions == length - 3);
      const auto verified = [&] {
        return VerifyArrayInitializations(sample.graph, plan, contract, sample.Constants(), sample.names);
      };
      Check(std::holds_alternative<std::uint64_t>(verified()));
      ++plan.arrays.front().trailing_elisions;
      Check(std::get<ArrayInitializationError>(verified()) == ArrayInitializationError::kCorrespondence);
      --plan.arrays.front().trailing_elisions;
      --plan.steps.front().elisions_before;
      Check(std::get<ArrayInitializationError>(verified()) == ArrayInitializationError::kCorrespondence);
      ++plan.steps.front().elisions_before;
      sample.names[0] = u"other";
      Check(std::get<ArrayInitializationError>(verified()) == ArrayInitializationError::kCorrespondence);
    }
  }
}
enum class LengthObservation { kNone, kFinished, kIncremented, kDuringConstruction };
enum class ElementUpdate { kNone, kPostfix, kDifferentKey, kForeignUse };
Sample Make(unsigned count, bool copies=false, bool split=false, bool expose=false, bool late=false,
    LengthObservation observation=LengthObservation::kNone, ElementUpdate update=ElementUpdate::kNone) {
  Fixture f;
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}});
  f.Add(ValueArrayAllocation{},true,{}); const auto array=*f.graph.ops.back().result;
  f.graph.ops.back().normal=LanguageEffect::kAllocation;
  ValueOperand cursor=abcd::analysis::IntegerLiteral{0};
  ValueOperand returned=array;
  for (unsigned i=0;i<count;++i) {
    auto destination=array;
    if(copies) { f.Add(ValueCopy{},true,{{OperandRole::kInput,array}});destination=*f.graph.ops.back().result; }
    ValueOperand source = ValueId{0};
    if (late) {
      f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
      f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite;
      f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
      source = *f.graph.ops.back().result;
    }
    f.Add(ValueArraySpread{},true,{{OperandRole::kDestination,destination},{OperandRole::kIndex,cursor},{OperandRole::kSource,source}});
    auto& spread=f.graph.ops.back();spread.normal=spread.before_throw=LanguageEffect::kHeapRead|LanguageEffect::kHeapWrite|LanguageEffect::kUserCode|LanguageEffect::kAllocation;
    spread.exceptional=ExceptionalCompletion::kMayThrow;
    cursor=*spread.result;
    if(copies) { f.Add(ValueCopy{},true,{{OperandRole::kInput,cursor}});cursor=*f.graph.ops.back().result; }
    // Reconstruct current cursor via the same private destination's length.
    cursor=f.ReadLength(destination);
    if (i == 0 && observation == LengthObservation::kDuringConstruction)
      returned=f.ReadLength(destination);
    ValueOperand element = abcd::analysis::IntegerLiteral{7};
    if (late) {
      f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
      f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite;
      f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
      element = *f.graph.ops.back().result;
    }
    if (update != ElementUpdate::kNone) {
      const auto read = f.ReadLength(ValueId{0});
      f.Add(ValueUnary{UnaryOperator::kToNumeric}, true, {{OperandRole::kInput, read}});
      element = *f.graph.ops.back().result;
      if (copies) {
        f.Add(ValueCopy{}, true, {{OperandRole::kInput, element}});
        element = *f.graph.ops.back().result;
      }
      f.Add(ValueUnary{UnaryOperator::kIncrement}, true, {{OperandRole::kInput, element}});
      const auto next = *f.graph.ops.back().result;
      const std::uint16_t key = update == ElementUpdate::kDifferentKey ? 1 : 0;
      f.Add(ValueNamedWrite{{key}}, false, {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, next}});
      f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
      if (update == ElementUpdate::kForeignUse) returned = next;
    }
    f.Add(ValueComputedOwnWrite{},false,{{OperandRole::kBase,destination},{OperandRole::kKey,cursor},{OperandRole::kStoredValue,element}});
    f.graph.ops.back().normal=LanguageEffect::kHeapWrite;
    f.Add(ValueUnary{UnaryOperator::kIncrement},true,{{OperandRole::kInput,cursor}});
    cursor=*f.graph.ops.back().result;
  }
  if (observation == LengthObservation::kFinished || observation == LengthObservation::kIncremented) {
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
    auto& call=f.graph.ops.back();
    call.normal=call.before_throw=LanguageEffect::kUserCode;
    call.exceptional=ExceptionalCompletion::kMayThrow;
    returned=f.ReadLength(array);
    if (copies) {
      f.Add(ValueCopy{},true,{{OperandRole::kInput,returned}});
      returned=*f.graph.ops.back().result;
    }
    if (observation == LengthObservation::kIncremented) {
      f.Add(ValueUnary{UnaryOperator::kIncrement},true,{{OperandRole::kInput,returned}});
      returned=*f.graph.ops.back().result;
    }
  }
  f.Add(ValueReturn{},false,{{OperandRole::kReturnValue,expose?cursor:returned}});
  f.graph.blocks={{{0},static_cast<unsigned>(f.graph.ops.size()),{0},0}};
  if(split) {
    // Every operation gets its own fallthrough block: no pattern or same-block proof.
    f.graph.blocks.clear();
    for(unsigned i=0;i<f.graph.ops.size();++i) {
      const bool last=i+1==f.graph.ops.size();
      f.graph.ops[i].block={i};f.graph.ops[i].order=0;
      f.graph.blocks.push_back({{i},1,{i},static_cast<std::uint8_t>(last?0:1)});
      if(!last) f.graph.edges.push_back({{i},{i+1},FlowEdgeKind::kFallthrough,0});
    }
  }
  Sample sample{std::move(f.graph)};sample.constants.resize(sample.graph.ops.size());
  for(unsigned i=0;i<sample.graph.ops.size();++i)
    if(std::holds_alternative<ValueNamedRead>(sample.graph.ops[i].operation)) sample.constants[i]=NameId{0};
  return sample;
}
void LengthObservations() {
  constexpr auto contract=SourceContract::kLanguageSourceV1;
  for (const bool split : {false,true}) for (const bool copies : {false,true}) {
    for (const auto observation : {LengthObservation::kFinished, LengthObservation::kIncremented}) {
      auto sample=Make(2,copies,split,false,false,observation);
      auto proof=std::get<ArrayInitializationPlan>(BuildArrayInitializations(
          sample.graph,contract,sample.Constants(),sample.names));
      unsigned length_reads=0;
      std::optional<OpId> observation_read;
      for (std::uint32_t i=0;i<sample.graph.ops.size();++i) {
        if (std::holds_alternative<ValueNamedRead>(sample.graph.ops[i].operation)) {
          if (++length_reads < 3) Check(proof.owners[i]==OpId{0});
          else { Check(!proof.owners[i]); observation_read=OpId{i}; }
        }
      }
      Check(length_reads==3 && observation_read.has_value());
      const auto tail=sample.graph.ops.size()-2;
      if (observation==LengthObservation::kIncremented) Check(!proof.owners[tail]);
      Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializations(
          sample.graph,proof,contract,sample.Constants(),sample.names)));
      proof.owners[observation_read->value]=OpId{0};
      Check(std::holds_alternative<ArrayInitializationError>(VerifyArrayInitializations(
          sample.graph,proof,contract,sample.Constants(),sample.names)));
    }
    for (const bool mixed : {false,true}) {
      const auto sample=Make(2,copies,split,mixed,false,mixed?LengthObservation::kNone:
          LengthObservation::kDuringConstruction);
      const auto error=std::get<ArrayInitializationError>(BuildArrayInitializations(
          sample.graph,contract,sample.Constants(),sample.names));
      Check(error==(mixed?ArrayInitializationError::kCursor:ArrayInitializationError::kOrder));
    }
  }
}
void Counterexamples() {
  constexpr auto contract = SourceContract::kLanguageSourceV1;
  auto original = Make(2);
  const auto expect = [&](const Sample& sample, ArrayInitializationError error) {
    const auto result = BuildArrayInitializations(sample.graph, contract, sample.Constants(), sample.names);
    Check(std::holds_alternative<ArrayInitializationError>(result));
    if (std::get<ArrayInitializationError>(result) != error) std::cerr << "expected " << unsigned(error) << " actual " << unsigned(std::get<ArrayInitializationError>(result)) << "\n";
    Check(std::get<ArrayInitializationError>(result) == error);
  };
  auto direct = original;
  const auto cursor = *direct.graph.ops[1].result;
  Check(!ReplaceUse(direct.graph, {direct.graph.ops[3].first_use.value + 1}, cursor));
  Check(!ReplaceUse(direct.graph, direct.graph.ops[4].first_use, cursor));
  Check(std::holds_alternative<ArrayInitializationPlan>(BuildArrayInitializations(direct.graph, contract, direct.Constants(), direct.names)));
  auto changed = original;
  Check(!ReplaceUse(changed.graph, {changed.graph.ops[1].first_use.value}, ValueId{0}));
  expect(changed, ArrayInitializationError::kDestination);
  changed = original;
  Check(!ReplaceLiteralUse(changed.graph, {changed.graph.ops[5].first_use.value + 1}, abcd::analysis::IntegerLiteral{0}));
  expect(changed, ArrayInitializationError::kCursor);
  // A source operand cannot also expose the private destination to an iterator.
  changed = original;
  Check(!ReplaceUse(changed.graph, {changed.graph.ops[1].first_use.value + 2}, *changed.graph.ops[0].result));
  expect(changed, ArrayInitializationError::kOperand);
  changed = original; changed.constants[2] = std::monostate{};
  // Cursor equations now fail before effect ordering: an unproved property
  // read cannot supply the certified array length.
  expect(changed, ArrayInitializationError::kCursor);
  auto built = std::get<ArrayInitializationPlan>(BuildArrayInitializations(original.graph, contract, original.Constants(), original.names));
  const auto reject = [&](const ArrayInitializationPlan& plan) {
    Check(std::holds_alternative<ArrayInitializationError>(VerifyArrayInitializations(original.graph, plan, contract, original.Constants(), original.names)));
  };
  auto forged = built; forged.steps[0].value = UseId{original.graph.ops[1].first_use.value}; reject(forged);
  forged = built; std::swap(forged.steps[0], forged.steps[1]); reject(forged);
  forged = built; forged.steps[1] = forged.steps[0]; reject(forged);
  forged = built; forged.arrays[0].allocation = {1}; reject(forged);
  Check(built.arrays[0].has_spread);
  forged = built; forged.arrays[0].has_spread = false; reject(forged);
  forged = built; forged.metadata.lengths[2] = ArrayLengthAccess::kNone; reject(forged);
  forged = built; forged.contract = SourceContract::kLanguageSourceV5; reject(forged);

  const auto metadata = [&](const ArrayInitializationPlan& plan) {
    return VerifyArrayInitializationMetadata(original.graph, plan, contract,
        original.Constants(), original.names);
  };
  Check(std::holds_alternative<std::uint64_t>(metadata(built)));
  forged = built; forged.metadata.lengths[2] = ArrayLengthAccess::kNone;
  Check(std::get<ArrayInitializationError>(metadata(forged)) == ArrayInitializationError::kCorrespondence);
  forged = built; forged.metadata.buffers[0] = 1;
  Check(std::get<ArrayInitializationError>(metadata(forged)) == ArrayInitializationError::kCorrespondence);
  forged = built; forged.steps.pop_back();
  Check(std::holds_alternative<std::uint64_t>(metadata(forged)));
  Check(std::get<ArrayInitializationError>(VerifyArrayInitializationStructure(original.graph, forged)) ==
        ArrayInitializationError::kCorrespondence);
}
void DynamicSpreadStart() {
  for (const bool retained : {false, true}) for (const bool second : {false, true}) {
    Fixture f;
    f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
    auto& call = f.graph.ops.back();
    call.normal = call.before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite;
    call.exceptional = ExceptionalCompletion::kMayThrow;
    const auto cursor = *call.result;
    f.ReadLength(cursor);
    if (retained) f.ReadLength(cursor);
    f.Add(ValueArrayAllocation{}, true, {});
    f.graph.ops.back().normal = LanguageEffect::kAllocation;
    const auto array = *f.graph.ops.back().result;
    for (unsigned n = 0; n < (second ? 2U : 1U); ++n) {
      f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
          {OperandRole::kIndex, cursor}, {OperandRole::kSource, ValueId{0}}});
      auto& spread = f.graph.ops.back();
      spread.normal = spread.before_throw = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
          LanguageEffect::kUserCode | LanguageEffect::kAllocation;
      spread.exceptional = ExceptionalCompletion::kMayThrow;
    }
    f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
    f.graph.blocks = {{{0}, static_cast<unsigned>(f.graph.ops.size()), {0}, 0}};
    Sample sample{std::move(f.graph)};
    sample.constants.resize(sample.graph.ops.size());
    sample.constants[1] = NameId{0};
    if (retained) sample.constants[2] = NameId{0};
    sample.names.push_back(u"input");
    const auto& graph = sample.graph;
    constexpr auto contract = SourceContract::kLanguageSourceV10;
    const auto plan = [&](SourceContract version) {
      return BuildArrayInitializations(graph, version, sample.Constants(), sample.names);
    };
    Check(std::get<ArrayInitializationError>(plan(SourceContract::kLanguageSourceV9)) ==
        ArrayInitializationError::kCursor);
    if (second) {
      Check(std::get<ArrayInitializationError>(plan(contract)) == ArrayInitializationError::kCursor);
      continue;
    }
    const auto proof = std::get<ArrayInitializationPlan>(plan(contract));
    Check(proof.steps.front().kind == ArrayStepKind::kOffsetSpread);
    auto forged = proof;
    forged.steps.front().kind = ArrayStepKind::kSpread;
    Check(std::get<ArrayInitializationError>(VerifyArrayInitializations(graph, forged, contract,
        sample.Constants(), sample.names)) == ArrayInitializationError::kCorrespondence);
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph, IncomingCells::kReject,
        {}, {}, {}, {}, ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {contract, sample.Constants(), sample.names}));
    const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    FunctionSyntax syntax{};
    syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict;
    syntax.identity.contract = contract;
    syntax.names = sample.names;
    syntax.parameters = {{NameId{1}, NameEvidence::kDebugRange}};
    const auto built = BuildFunctionTree(graph, control, evaluation, syntax, sample.Constants());
    if (!retained) {
      const auto* failure = std::get_if<FunctionTreeFailure>(&built);
      Check(failure && std::get<ExpressionFailure>(failure->cause).kind == ExpressionError::kUnavailableValue);
      continue;
    }
    Check(std::holds_alternative<ConstructedFunction>(built));
    auto tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(
        VerifyTreeSemantics(graph, control, evaluation, tree, sample.Constants())));
    std::ostringstream text;
    Check(std::get<PrintedFunction>(PrintFunctionTree(tree, text)).approximate);
    Check(text.str().find("APPROXIMATE") != std::string::npos && text.str().find("a.length = n") != std::string::npos);
    for (auto& node : tree.expressions) {
      auto* element = std::get_if<ArrayElement>(&node.expression);
      if (element && element->spread_start) element->spread_start.reset();
    }
    Check(std::holds_alternative<TreeSemanticError>(
        VerifyTreeSemantics(graph, control, evaluation, tree, sample.Constants())));
  }
}
void Trees() {
  for (unsigned count : {1U, 200U, 201U, 400U, 800U}) for (bool split : {false, true}) for (bool late : {false, true}) {
    auto sample = Make(count, true, split, false, late);
    sample.names.push_back(u"input");
    constexpr auto contract = SourceContract::kLanguageSourceV1;
    const auto planned = BuildEvaluationPlan(sample.graph, IncomingCells::kReject, {}, {}, {}, {},
        ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {contract, sample.Constants(), sample.names});
    if (const auto* error = std::get_if<EvaluationFailure>(&planned)) {
      const auto* cause = std::get_if<ArrayInitializationError>(&error->evaluation.plan_cause);
      std::cerr << "evaluation " << unsigned(error->kind) << " count=" << count << " split=" << split << " late=" << late << " array=" << (cause ? unsigned(*cause) : 999) << "\n";
    }
    Check(std::holds_alternative<EvaluationPlan>(planned));
    const auto& evaluation = std::get<EvaluationPlan>(planned);
    const auto control = std::get<ControlPlan>(BuildControlPlan(sample.graph));
    FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict; syntax.identity.contract = contract;
    syntax.names = sample.names; syntax.parameters = {{NameId{1}, NameEvidence::kDebugRange}};
    const auto built = BuildFunctionTree(sample.graph, control, evaluation, syntax, sample.Constants());
    if (const auto* error = std::get_if<FunctionTreeFailure>(&built)) std::cerr << "tree " << unsigned(error->kind) << "\n";
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(sample.graph, control, evaluation, tree, sample.Constants())));
    if (count == 1 && !split && !late) {
      const auto effect_solves = [&](const auto& verify) {
        unsigned solves = 0;
        MethodPerformanceSession measure({}, [](void* state, const MethodPerformanceSample& sample) noexcept {
          if (sample.phase == MethodPhase::kEffectOrder) ++*static_cast<unsigned*>(state);
        }, &solves);
        MethodPerformanceFrame frame(tree.method);
        Check(verify());
        return solves;
      };
      const auto structure = effect_solves([&] {
        return std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(sample.graph, evaluation));
      });
      const auto semantics = effect_solves([&] {
        return std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(sample.graph, control, evaluation, tree, sample.Constants()));
      });
      Check(structure > 0 && semantics == structure);
      auto constants = sample.constants;
      const auto& reads = evaluation.literals->arrays->metadata.lengths;
      const auto length = std::find(reads.begin(), reads.end(), ArrayLengthAccess::kRead);
      Check(length != reads.end());
      constants[length - reads.begin()] = std::monostate{};
      auto view = sample.Constants();
      view.operations = constants;
      const auto pool = VerifyTreeSemantics(sample.graph, control, evaluation, tree, view);
      Check(std::get_if<TreeSemanticError>(&pool) && std::get<TreeSemanticError>(pool) == TreeSemanticError::kOperand);
      auto invalid = evaluation;
      invalid.literals->arrays->steps.pop_back();
      const auto schedule = VerifyTreeSemantics(sample.graph, control, invalid, tree, sample.Constants());
      Check(std::get_if<TreeSemanticError>(&schedule) && std::get<TreeSemanticError>(schedule) == TreeSemanticError::kFlow);
    }
    std::ostringstream text; Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, text)));
    Check(text.str().find("...") != std::string::npos);
    Check(text.str().find("input") != std::string::npos);

    const auto rejected = [&](const FunctionTree& changed) {
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(sample.graph, control, evaluation, changed, sample.Constants())));
    };
    auto changed = tree; bool changed_spread = false;
    for (auto& node : changed.expressions) if (auto* element = std::get_if<ArrayElement>(&node.expression))
      if (const auto* spread = std::get_if<ArraySpreadElement>(&element->element)) {
        element->element = ArrayValueElement{spread->iterable}; changed_spread = true; break;
      }
    Check(changed_spread); rejected(changed);
    changed = tree;
    for (auto& node : changed.expressions) if (auto* array = std::get_if<ArrayExpr>(&node.expression)) {
      std::swap(changed.arguments[array->elements.first], changed.arguments[array->elements.first + 1]); break;
    }
    rejected(changed);
    changed = tree;
    std::optional<ExprId> literal;
    for (const auto& node : tree.expressions) if (const auto* element = std::get_if<ArrayElement>(&node.expression))
      if (const auto* value = std::get_if<ArrayValueElement>(&element->element)) { literal = value->value; break; }
    Check(literal.has_value());
    for (auto& node : changed.expressions) if (auto* element = std::get_if<ArrayElement>(&node.expression))
      if (auto* spread = std::get_if<ArraySpreadElement>(&element->element)) { spread->iterable = *literal; break; }
    rejected(changed);
    changed = tree; changed.identity.contract = SourceContract::kLanguageSourceV5; rejected(changed);
  }
}
void LateCounterexamples() {
  constexpr auto contract = SourceContract::kLanguageSourceV1;
  auto original = Make(2, true, true, false, true);
  const auto build = [&](const Sample& s) { return BuildArrayInitializations(s.graph, contract, s.Constants(), s.names); };
  const auto proof = std::get<ArrayInitializationPlan>(build(original));
  std::vector<UseId> rhs;
  for (const auto& step : proof.steps) if (step.value) rhs.push_back(*step.value);
  Check(rhs.size() == 4);
  const auto rejected = [&](const Sample& s, ArrayInitializationError error) {
    auto result = build(s); Check(std::holds_alternative<ArrayInitializationError>(result));
    if (std::get<ArrayInitializationError>(result) != error) std::cerr << "expected " << unsigned(error) << " actual " << unsigned(std::get<ArrayInitializationError>(result)) << "\n";
    Check(std::get<ArrayInitializationError>(result) == error);
  };
  auto changed = original;
  const auto first = std::get<ValueId>(changed.graph.uses[rhs[0].value].operand);
  const auto second = std::get<ValueId>(changed.graph.uses[rhs[1].value].operand);
  Check(!ReplaceUse(changed.graph, rhs[0], second)); Check(!ReplaceUse(changed.graph, rhs[1], first));
  rejected(changed, ArrayInitializationError::kCorrespondence); // future SSA definition
  changed = original; Check(!ReplaceUse(changed.graph, rhs[1], first));
  rejected(changed, ArrayInitializationError::kSharedOperand);
  EvaluationInputSite conflict;
  const auto shared = BuildArrayInitializations(changed.graph, contract, changed.Constants(), changed.names, nullptr, &conflict);
  Check(std::get<ArrayInitializationError>(shared) == ArrayInitializationError::kSharedOperand);
  Check(conflict == EvaluationInputSite{EvaluationInputCheck::kArrayOperandNesting,
      std::get<OpId>(changed.graph.uses[rhs[1].value].owner), rhs[1], first});
  Check(std::holds_alternative<ArrayInitializationPlan>(BuildArrayInitializations(original.graph,
      contract, original.Constants(), original.names, nullptr, &conflict)));
  Check(conflict == EvaluationInputSite{});
  changed = original; Check(!ReplaceUse(changed.graph, rhs[0], ValueId{0}));
  rejected(changed, ArrayInitializationError::kOrder); // unowned call is still observable
  auto forged = proof;
  auto nested = std::find_if(forged.nested.begin(), forged.nested.end(), [](const auto& use) { return use.has_value(); });
  Check(nested != forged.nested.end()); nested->reset();
  Check(std::get<ArrayInitializationError>(VerifyArrayInitializations(original.graph, forged, contract,
      original.Constants(), original.names)) == ArrayInitializationError::kCorrespondence);
  // Valid SSA with reversed sibling call results: availability alone is not order.
  Fixture f; f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  f.Add(ValueArrayAllocation{}, true, {}); const auto array = *f.graph.ops.back().result;
  f.graph.ops.back().normal = LanguageEffect::kAllocation;
  const auto call = [&](std::initializer_list<std::pair<OperandRole, ValueOperand>> args, unsigned count) {
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, count}, true, args);
    f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode;
    f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
    return *f.graph.ops.back().result;
  };
  const auto left = call({{OperandRole::kCallee, ValueId{0}}}, 0);
  const auto right = call({{OperandRole::kCallee, ValueId{0}}}, 0);
  const auto source = call({{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, right}, {OperandRole::kArgument, left}}, 2);
  f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array}, {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, source}});
  f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapWrite;
  f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
  f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};
  Sample siblings{std::move(f.graph)}; siblings.constants.resize(siblings.graph.ops.size());
  rejected(siblings, ArrayInitializationError::kOrder);
  const auto& parent = siblings.graph.ops[3];
  Check(!ReplaceUse(siblings.graph, {parent.first_use.value + 1}, left));
  Check(!ReplaceUse(siblings.graph, {parent.first_use.value + 2}, right));
  Check(std::holds_alternative<ArrayInitializationPlan>(build(siblings)));
  Check(std::holds_alternative<ArrayInitializationPlan>(BuildArrayInitializations(original.graph, contract, original.Constants(), original.names)));
}
void AnchorBranches() {
  Fixture f;
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  f.Add(ValueArrayAllocation{}, true, {});
  const auto array = *f.graph.ops.back().result;
  f.graph.ops.back().normal = LanguageEffect::kAllocation;
  f.Add(ValueBranch{UnaryOperator::kToBoolean}, false, {{OperandRole::kCondition, ValueId{0}}});
  for (unsigned arm = 0; arm < 2; ++arm) {
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
    f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode;
    f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
    f.Add(ValueJump{}, false, {});
  }
  f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
      {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, ValueId{0}}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
  f.graph.blocks = {{{0}, 2, {0}, 2}, {{2}, 2, {2}, 1}, {{4}, 2, {3}, 1},
      {{6}, 1, {4}, 1}, {{7}, 1, {5}, 0}};
  f.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0},
      {{0}, {2}, FlowEdgeKind::kFallthrough, 1},
      {{1}, {3}, FlowEdgeKind::kTaken, 0}, {{2}, {3}, FlowEdgeKind::kTaken, 0},
      {{3}, {4}, FlowEdgeKind::kFallthrough, 0}};
  for (std::uint32_t b = 0; b < f.graph.blocks.size(); ++b) {
    const auto& block = f.graph.blocks[b];
    for (std::uint32_t i = 0; i < block.op_count; ++i) {
      auto& op = f.graph.ops[block.first_op.value + i]; op.block = {b}; op.order = i;
    }
  }
  Sample sample{std::move(f.graph)}; sample.constants.resize(sample.graph.ops.size());
  std::vector<ExecutionAnchor> anchors(sample.graph.ops.size());
  anchors[0] = anchors[6] = ExecutionAnchor::kRequired;
  Check(std::get<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors)).next[0] == OpId{6});
  Check(!std::get<EffectOrder>(BuildEffectOrder(sample.graph, {}, anchors))->after[0]);
  {
    const auto baseline = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
    const ScopedEffectOrder cache(sample.graph);
    const auto first = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
    const auto reuse = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
    Check(&first->Dominators() == &reuse->Dominators());
    Check(reuse->first == baseline->first && reuse->before == baseline->before &&
          reuse->after == baseline->after && reuse->normal_return == baseline->normal_return &&
          reuse->position == baseline->position && reuse->completions == baseline->completions);
    const auto copy = sample.graph;
    std::vector<OpId> owners(sample.graph.ops.size());
    for (std::uint32_t i = 0; i < owners.size(); ++i) owners[i] = OpId{i};
    owners[2] = owners[4] = OpId{6};
    const auto different = std::get<EffectOrder>(BuildEffectOrder(sample.graph, owners));
    Check(different->after[0] == OpId{6} && different->after != reuse->after);
    Check(&first->Dominators() == &reuse->Dominators() && reuse->after == baseline->after);
    owners[2] = OpId{static_cast<std::uint32_t>(sample.graph.ops.size())};
    Check(std::get<ValueAvailabilityError>(BuildEffectOrder(sample.graph, owners)) ==
          ValueAvailabilityError::kInvalidGraph);
    owners[2] = OpId{6};
    const auto anchored = std::get<EffectOrder>(BuildEffectOrder(sample.graph, {}, anchors));
    // Raw, anchored and operand-projected order are independent premises.
    // Interleaving the queries must keep each exact result and owner.
    const auto raw_again = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
    const auto projected_again = std::get<EffectOrder>(BuildEffectOrder(sample.graph, owners));
    const auto anchored_again = std::get<EffectOrder>(BuildEffectOrder(sample.graph, {}, anchors));
    Check(raw_again.operator->() == first.operator->());
    Check(projected_again.operator->() == different.operator->());
    Check(anchored_again.operator->() == anchored.operator->());
    // Anchor-only queries and changed language-effect anchors have different
    // semantics. An old result may not hide either change.
    anchors[2] = ExecutionAnchor::kRequired;
    Check(std::get<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors)).next[0] != OpId{6});
    anchors[2] = ExecutionAnchor::kNone;
    ++sample.graph.cfg_revision.value;
  }
  // A structural join never discharges either callback's source effects.
  Check(std::get<ArrayInitializationError>(BuildArrayInitializations(sample.graph,
      kSourceContract, sample.Constants(), sample.names)) == ArrayInitializationError::kOrder);
  sample.graph.edges[3].target = {4};
  Check(!std::get<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors)).next[0]);
  sample.graph.edges[3].target = {2};
  Check(!std::get<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors)).next[0]);
}
void EffectCacheScaling() {
  for (bool split : {false, true}) {
    std::uint64_t previous = 0;
    for (auto count : {200U, 201U, 400U, 800U}) {
      auto sample = Make(count, true, split);
      const auto baseline = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
      const ScopedEffectOrder cache(sample.graph);
      Check(std::holds_alternative<EffectOrder>(BuildEffectOrder(sample.graph)));
      std::vector<ExecutionAnchor> anchors(sample.graph.ops.size(), ExecutionAnchor::kNone);
      anchors[0] = ExecutionAnchor::kRequired;
      Check(std::holds_alternative<EffectOrder>(BuildEffectOrder(sample.graph, {}, anchors)));
      const auto reused = std::get<EffectOrder>(BuildEffectOrder(sample.graph));
      Check(reused->before == baseline->before && reused->after == baseline->after);
    }
  }
}
void NestedArrays() {
  const auto make = [](std::uint32_t depth, bool split, bool observe, bool mixed) {
    Fixture f;
    f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
    std::vector<ValueId> arrays;
    for (std::uint32_t i = 0; i < depth; ++i) {
      f.Add(ValueArrayAllocation{}, true, {});
      f.graph.ops.back().normal = LanguageEffect::kAllocation;
      arrays.push_back(*f.graph.ops.back().result);
    }
    for (std::uint32_t i = depth; i-- > 0;) {
      const bool has_child = i + 1 < depth;
      const bool spread = !mixed || i % 2 == 0;
      if (has_child || !spread) {
        f.Add(ValueIndexedWrite{0, std::nullopt}, false,
            {{OperandRole::kBase, arrays[i]}, {OperandRole::kStoredValue, has_child ? arrays[i + 1] : ValueId{0}}});
        f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
      }
      if (!spread) continue;
      f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, arrays[i]},
          {OperandRole::kIndex, abcd::analysis::IntegerLiteral{has_child ? 1 : 0}},
          {OperandRole::kSource, ValueId{0}}});
      f.graph.ops.back().normal = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
    }
    f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, arrays[observe ? 1 : 0]}});
    f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};
    if (split) {
      f.graph.blocks.clear();
      for (std::uint32_t i = 0; i < f.graph.ops.size(); ++i) {
        const bool has_next = i + 1 < f.graph.ops.size();
        f.graph.blocks.push_back({{i}, 1, {i}, static_cast<std::uint8_t>(has_next)});
        f.graph.ops[i].block = {i};
        f.graph.ops[i].order = 0;
        if (has_next) f.graph.edges.push_back({{i}, {i + 1}, FlowEdgeKind::kFallthrough, 0});
      }
    }
    Sample sample{std::move(f.graph)};
    sample.constants.resize(sample.graph.ops.size());
    return sample;
  };
  for (bool mixed : {false, true}) for (bool split : {false, true}) {
    for (std::uint32_t depth : {2U, 3U, 200U, 201U, 400U, 800U}) {
      const auto sample = make(depth, split, false, mixed);
      auto result = BuildArrayInitializations(sample.graph, kSourceContract, sample.Constants(), sample.names);
      Check(std::holds_alternative<ArrayInitializationPlan>(result));
      const auto& proof = std::get<ArrayInitializationPlan>(result);
      const auto spread_count = mixed ? (depth + 1) / 2 : depth;
      const auto writes = depth - 1 + (mixed && depth % 2 == 0);
      Check(proof.arrays.size() == depth && proof.steps.size() == spread_count + writes);
      Check(!proof.nested.front());
      for (std::uint32_t i = 1; i < depth; ++i) {
        const auto& store = proof.steps[proof.arrays[i - 1].first];
        Check(store.value && proof.nested[i] == store.value);
      }
      for (std::uint32_t i = 0; i < depth; ++i)
        Check(proof.arrays[i].has_spread == (!mixed || i % 2 == 0));
      Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializations(sample.graph, proof,
          kSourceContract, sample.Constants(), sample.names)));
      std::cout << depth << " split=" << split << " mixed=" << mixed
                << " nested_array_work=" << proof.work << '\n';
    }
  }
  for (bool mixed : {false, true}) {
    const auto observed = make(2, false, true, mixed);
    EvaluationInputSite conflict;
    const auto result = BuildArrayInitializations(observed.graph, kSourceContract,
        observed.Constants(), observed.names, nullptr, &conflict);
    Check(std::get<ArrayInitializationError>(result) == ArrayInitializationError::kSharedOperand);
    Check(conflict.check == EvaluationInputCheck::kArrayOperandUse && conflict.use && conflict.value);
    Check(conflict.operation == std::get<OpId>(observed.graph.uses[conflict.use->value].owner));
  }
}

void MixedEventOwnership() {
  Fixture f;
  const ValueId input{0};
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  f.Add(ValueArrayAllocation{}, true, {});
  auto& array_allocation = f.graph.ops.back();
  array_allocation.normal = LanguageEffect::kAllocation;
  const auto array = *array_allocation.result;
  f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
      {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, input}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
  const auto cursor = *f.graph.ops.back().result;
  f.Add(ValueObjectAllocation{}, true, {});
  f.graph.ops.back().normal = LanguageEffect::kAllocation;
  const auto object = *f.graph.ops.back().result;
  const auto field = f.ReadLength(input);
  f.graph.ops.back().exceptional = ExceptionalCompletion::kImpossible;
  f.graph.ops.back().before_throw = LanguageEffect::kNone;
  f.Add(ValueOwnWrite{OwnWriteKind::kDefineField, {0}, 0}, false,
      {{OperandRole::kBase, object}, {OperandRole::kStoredValue, field}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
  const auto base_use = f.graph.ops.back().first_use;
  const UseId field_use{base_use.value + 1};
  f.Add(ValueComputedOwnWrite{}, false, {{OperandRole::kBase, array},
      {OperandRole::kKey, cursor}, {OperandRole::kStoredValue, object}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
  f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};

  const auto read = std::get<OpResult>(f.graph.values[field.value].origin).op;
  Sample sample{std::move(f.graph)};
  sample.constants.resize(sample.graph.ops.size());
  sample.constants[read.value] = NameId{0};
  auto built = BuildEvaluationPlan(sample.graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {kSourceContract, sample.Constants(), sample.names});
  Check(std::holds_alternative<EvaluationPlan>(built));
  auto& literals = *std::get<EvaluationPlan>(built).literals;
  Check(literals.arrays && literals.arrays->nested[read.value] == field_use && literals.nested[read.value] == field_use);
  const auto events = BuildLiteralEventView(sample.graph, literals);
  Check(events.events[read.value] && events.events[read.value]->allocation == OpId{0} &&
      events.events[read.value]->consumer == field_use);

  literals.arrays->nested[read.value] = base_use;
  try {
    static_cast<void>(BuildLiteralEventView(sample.graph, literals));
    Check(false);
  } catch (LiteralEventError error) {
    Check(error == LiteralEventError::kOwnership);
  }
}

void AnchorOrder() {
  for (unsigned count : {1U, 200U, 201U, 400U, 800U}) {
    const auto sample = Make(count, false, true, false, true);
    std::vector<ExecutionAnchor> anchors(sample.graph.ops.size(), ExecutionAnchor::kNone);
    std::vector<OpId> selected;
    for (std::uint32_t i = 0; i < sample.graph.ops.size(); ++i) {
      const auto& op = sample.graph.ops[i];
      if (std::holds_alternative<ValueInvoke>(op.operation) ||
          std::holds_alternative<ValueReturn>(op.operation)) continue;
      anchors[i] = ExecutionAnchor::kRequired;
      selected.push_back({i});
    }
    const auto proof = std::get<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors));
    for (std::size_t i = 1; i < selected.size(); ++i)
      Check(proof.next[selected[i - 1].value] == selected[i]);
    const auto effects = std::get<EffectOrder>(BuildEffectOrder(sample.graph, {}, anchors));
    Check(effects->after[0] == OpId{1} && proof.next[0] == OpId{2});
    Check(std::holds_alternative<ExecutionAnchorOrder>(BuildExecutionAnchorOrder(sample.graph, anchors)));
    anchors.pop_back();
    Check(std::get<ValueAvailabilityError>(BuildExecutionAnchorOrder(sample.graph, anchors)) ==
        ValueAvailabilityError::kInvalidGraph);

    Check(proof.next.size() == sample.graph.ops.size());
    Check(!proof.next[selected.back().value]);
  }
}
std::uint64_t AllocationMotion(unsigned count, bool split) {
  Fixture f;
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}});
  ValueId last{};
  for (unsigned i=0;i<count;++i) {
    f.Add(ValueArrayAllocation{},true,{});last=*f.graph.ops.back().result;
    f.graph.ops.back().normal=LanguageEffect::kAllocation;
    f.Add(ValueInvoke{InvokeReceiver::kUndefined,0},true,{{OperandRole::kCallee,ValueId{0}}});
    f.graph.ops.back().normal=f.graph.ops.back().before_throw=LanguageEffect::kUserCode;
    f.graph.ops.back().exceptional=ExceptionalCompletion::kMayThrow;
    const auto source=*f.graph.ops.back().result;
    f.Add(ValueArraySpread{},true,{{OperandRole::kDestination,last},{OperandRole::kIndex,abcd::analysis::IntegerLiteral{0}},{OperandRole::kSource,source}});
    f.graph.ops.back().normal=f.graph.ops.back().before_throw=LanguageEffect::kUserCode|LanguageEffect::kHeapWrite;
    f.graph.ops.back().exceptional=ExceptionalCompletion::kMayThrow;
  }
  f.Add(ValueReturn{},false,{{OperandRole::kReturnValue,last}});
  f.graph.blocks={{{0},static_cast<std::uint32_t>(f.graph.ops.size()),{0},0}};
  for(std::uint32_t i=0;i<f.graph.ops.size();++i){
    f.graph.input.sites.push_back(OpId{i});
    const auto& op=f.graph.ops[i];
    if(op.exceptional==ExceptionalCompletion::kMayThrow)f.graph.exceptional_exits.push_back({{i},op.origin,op.before_throw,{}});
  }
  if(split){
    f.graph.blocks.clear();
    for(std::uint32_t i=0;i<f.graph.ops.size();++i){
      const bool end=i+1==f.graph.ops.size();f.graph.ops[i].block={i};f.graph.ops[i].order=0;
      f.graph.blocks.push_back({{i},1,{i},static_cast<std::uint8_t>(end?0:1)});
      if(!end)f.graph.edges.push_back({{i},{i+1},FlowEdgeKind::kFallthrough,0});
    }
  }
  const auto original=f.graph;
  const auto* edges = f.graph.edges.data();
  const auto* values = f.graph.values.data();
  const auto* uses = f.graph.uses.data();
  const auto motion=SinkArrayAllocations(f.graph,kSourceContract);
  Check(std::holds_alternative<ArrayAllocationMotion>(motion));
  const auto cost=std::get<ArrayAllocationMotion>(motion);Check(cost.moved==(split?count:0));
  Check(edges == f.graph.edges.data() && values == f.graph.values.data() &&
        uses == f.graph.uses.data());
  Check(!VerifyValueUses(f.graph));
  Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(f.graph)));
  for(std::size_t i=0;i<original.ops.size();++i){
    Check(f.graph.input.sites[i].has_value());
    const auto& after=f.graph.ops[f.graph.input.sites[i]->value];const auto& before=original.ops[i];
    Check(after.origin==before.origin&&after.operation==before.operation&&after.normal==before.normal&&after.exceptional==before.exceptional&&after.result==before.result);
  }
  auto exact=original;
  Check(std::holds_alternative<ArrayAllocationMotion>(SinkArrayAllocations(exact,kSourceContract)));
  return original.ops.size();
}

void SharedOperandMotion(std::uint32_t count, bool split) {
  Fixture f;
  const ValueId input{0};
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  std::vector<OpId> allocations, producers;
  ValueId last{};
  for (std::uint32_t i = 0; i < count; ++i) {
    allocations.push_back(OpId{static_cast<std::uint32_t>(f.graph.ops.size())});
    f.Add(ValueArrayAllocation{}, true, {});
    f.graph.ops.back().normal = LanguageEffect::kAllocation;
    last = *f.graph.ops.back().result;
    producers.push_back(OpId{static_cast<std::uint32_t>(f.graph.ops.size())});
    f.Add(ValueUnary{UnaryOperator::kIncrement}, true,
        {{OperandRole::kInput, abcd::analysis::IntegerLiteral{1}}});
    const auto value = *f.graph.ops.back().result;
    f.Add(ValueCopy{}, true, {{OperandRole::kInput, value}});
    const auto alias = *f.graph.ops.back().result;
    f.Add(ValueIndexedWrite{0}, false, {{OperandRole::kBase, last}, {OperandRole::kStoredValue, alias}});
    f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
    f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, last},
        {OperandRole::kIndex, abcd::analysis::IntegerLiteral{1}}, {OperandRole::kSource, input}});
    f.graph.ops.back().normal = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
        {{OperandRole::kCallee, input}, {OperandRole::kArgument, value}});
    f.graph.ops.back().normal = LanguageEffect::kUserCode;
  }
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, last}});
  for (std::uint32_t i = 0; i < f.graph.ops.size(); ++i) {
    f.graph.input.sites.push_back(OpId{i});
    if (!split) continue;
    const bool next = i + 1 < f.graph.ops.size();
    f.graph.ops[i].block = WorkBlockId{i};
    f.graph.ops[i].order = 0;
    f.graph.blocks.push_back({{i}, 1, {i}, static_cast<std::uint8_t>(next)});
    if (next) f.graph.edges.push_back({{i}, {i + 1}, FlowEdgeKind::kFallthrough, 0});
  }
  if (!split) f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};
  Sample sample{std::move(f.graph)};
  auto& graph = sample.graph;
  sample.constants.resize(graph.ops.size());
  const auto build = [&] { return BuildArrayInitializations(graph, kSourceContract, sample.Constants(), sample.names); };
  Check(std::get<ArrayInitializationError>(build()) == ArrayInitializationError::kSharedOperand);
  const auto motion = SinkArrayAllocations(graph, kSourceContract);
  Check(std::holds_alternative<ArrayAllocationMotion>(motion));
  Check(std::get<ArrayAllocationMotion>(motion).moved == count);
  const auto checked = build();
  Check(std::holds_alternative<ArrayInitializationPlan>(checked));
  const auto& plan = std::get<ArrayInitializationPlan>(checked);
  Check(plan.arrays.size() == count);
  // The same canonical producers are now available. A second pass must
  // leave the existing plan valid, including across split blocks.
  const auto settled = SinkArrayAllocations(graph, kSourceContract);
  Check(std::holds_alternative<ArrayAllocationMotion>(settled));
  Check(std::get<ArrayAllocationMotion>(settled).moved == 0);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto allocation = *graph.input.sites[allocations[i].value];
    const auto producer = *graph.input.sites[producers[i].value];
    Check(plan.arrays[i].allocation == allocation && producer.value < allocation.value);
    Check(graph.ops[producer.value].origin.value == producers[i].value && !plan.nested[producer.value]);
  }
  Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializations(graph, plan,
      kSourceContract, sample.Constants(), sample.names)));
}

enum class ArrayBufferEffects { kEmpty, kAllocation, kUserCode };
std::uint64_t AllocationJoin(bool loop, bool copy, std::uint32_t prefix = 0, bool observed = false,
                             bool late_call = false, ArrayBufferEffects buffer = ArrayBufferEffects::kEmpty,
                             bool nested = false) {
  Fixture f;
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}});
  f.graph.values.push_back({EntryDefinition{ParameterEntry{1}},ValueKinds::Language(),{}});
  std::optional<ValueId> outer, constructor;
  if (nested) {
    // [...new receiver.C([...(condition ? condition : receiver)])]
    // Resolving the constructor precedes the inner array and its branch.
    f.Add(ValueArrayAllocation{}, true, {});
    outer = f.graph.ops.back().result;
    f.graph.ops.back().normal = LanguageEffect::kAllocation;
    f.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{1}}});
    auto& read = f.graph.ops.back();
    read.normal = read.before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapRead;
    read.exceptional = ExceptionalCompletion::kMayThrow;
    constructor = read.result;
  }
  const auto descriptor = buffer == ArrayBufferEffects::kEmpty ? std::nullopt
      : std::optional{abcd::abc::PoolIndex{0}};
  f.Add(ValueArrayAllocation{descriptor}, true, {});
  auto& initial_allocation = f.graph.ops.back();
  const auto array = *initial_allocation.result;
  initial_allocation.normal = LanguageEffect::kAllocation;
  if (buffer != ArrayBufferEffects::kEmpty) {
    initial_allocation.before_throw = LanguageEffect::kAllocation;
    initial_allocation.exceptional = ExceptionalCompletion::kMayThrow;
    if (buffer == ArrayBufferEffects::kUserCode)
      initial_allocation.before_throw = initial_allocation.before_throw | LanguageEffect::kUserCode;
  }
  auto destination=array;
  if(copy){f.Add(ValueCopy{},true,{{OperandRole::kInput,array}});destination=*f.graph.ops.back().result;}
  const OpId first_write{static_cast<std::uint32_t>(f.graph.ops.size())};
  for (std::uint32_t i = 0; i < prefix; ++i) {
    f.Add(ValueIndexedWrite{i, {}, IndexedDefinition::kOwnStore}, false,
        {{OperandRole::kBase, destination}, {OperandRole::kStoredValue, ValueId{1}}});
    auto& write = f.graph.ops.back();
    write.normal = write.before_throw = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
        LanguageEffect::kUserCode | LanguageEffect::kAllocation;
    write.exceptional = ExceptionalCompletion::kMayThrow;
  }
  if (observed) {
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
        {{OperandRole::kCallee, ValueId{1}}, {OperandRole::kArgument, destination}});
    auto& invoke = f.graph.ops.back();
    invoke.normal = invoke.before_throw = LanguageEffect::kUserCode;
    invoke.exceptional = ExceptionalCompletion::kMayThrow;
  }
  std::optional<ValueId> callee;
  if (late_call) {
    f.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{1}}});
    auto& read = f.graph.ops.back();
    read.normal = read.before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapRead;
    read.exceptional = ExceptionalCompletion::kMayThrow;
    callee = read.result;
  }
  f.Add(ValueBranch{UnaryOperator::kToBoolean},false,{{OperandRole::kCondition,ValueId{0}}});
  const auto head=static_cast<std::uint32_t>(f.graph.ops.size());
  f.Add(ValueJump{},false,{});f.Add(ValueJump{},false,{});
  const ValueId phi{static_cast<std::uint32_t>(f.graph.values.size())};
  f.graph.values.push_back({PhiDefinition{{3}},ValueKinds::Language(),{}});
  auto source = phi;
  if (callee) {
    f.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
        {{OperandRole::kCallee, *callee}, {OperandRole::kArgument, phi}});
    auto& invoke = f.graph.ops.back();
    invoke.normal = invoke.before_throw = LanguageEffect::kUserCode;
    invoke.exceptional = ExceptionalCompletion::kMayThrow;
    source = *invoke.result;
  }
  f.Add(ValueArraySpread{},true,{{OperandRole::kDestination,destination},
    {OperandRole::kIndex,abcd::analysis::IntegerLiteral{static_cast<std::int32_t>(prefix)}},{OperandRole::kSource,source}});
  f.graph.ops.back().normal=f.graph.ops.back().before_throw=LanguageEffect::kUserCode|LanguageEffect::kHeapWrite;
  f.graph.ops.back().exceptional=ExceptionalCompletion::kMayThrow;
  if (nested) {
    f.Add(ValueConstruct{1}, true, {{OperandRole::kConstructor, *constructor}, {OperandRole::kArgument, array}});
    auto& call = f.graph.ops.back();
    for (std::uint32_t n = 0; n < call.use_count; ++n)
      f.graph.uses[call.first_use.value + n].input = InputRead{f.graph.origins[call.origin.value].site, n};
    call.operand_provenance = OperandProvenance::kImported;
    call.normal = call.before_throw = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
    call.exceptional = ExceptionalCompletion::kMayThrow;
    f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, *outer},
        {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, *call.result}});
    auto& spread = f.graph.ops.back();
    spread.normal = spread.before_throw = LanguageEffect::kUserCode | LanguageEffect::kHeapWrite;
    spread.exceptional = ExceptionalCompletion::kMayThrow;
  }
  if(loop)f.Add(ValueBranch{UnaryOperator::kToBoolean},false,{{OperandRole::kCondition,ValueId{0}}});
  f.Add(ValueReturn{},false,{{OperandRole::kReturnValue,outer.value_or(array)}});
  const auto end = static_cast<std::uint32_t>(f.graph.ops.size() - 1);
  f.graph.blocks={{{0},head,{0},2},{{head},1,{2},1},{{head+1},1,{3},1},
    {{head+2},end - (head+2),{4},static_cast<std::uint8_t>(loop?2:1)},
    {{end},1,{static_cast<std::uint32_t>(loop?6:5)},0}};
  f.graph.edges={{{0},{1},FlowEdgeKind::kTaken,0},{{0},{2},FlowEdgeKind::kFallthrough,1},
    {{1},{3},FlowEdgeKind::kTaken,0},{{2},{3},FlowEdgeKind::kTaken,0},
    {{3},{4},FlowEdgeKind::kFallthrough,static_cast<std::uint8_t>(loop?1:0)}};
  if(loop){f.graph.edges[4]={{3},{1},FlowEdgeKind::kTaken,0};f.graph.edges.push_back({{3},{4},FlowEdgeKind::kFallthrough,1});}
  for(std::uint32_t e=2;e<4;++e){
    const UseId id{static_cast<std::uint32_t>(f.graph.uses.size())};
    auto& value=f.graph.values[e-2];
    OperandUse use{phi,OperandRole::kPhiInput,ReadPurpose::kOperand,ValueId{e-2},EdgeId{e},{},{},value.first_use};
    if(use.next)f.graph.uses[use.next->value].previous=id;
    value.first_use=id;f.graph.uses.push_back(use);
  }
  for(std::uint32_t b=0;b<f.graph.blocks.size();++b){const auto& block=f.graph.blocks[b];
    for(std::uint32_t i=0;i<block.op_count;++i){auto& op=f.graph.ops[block.first_op.value+i];op.block={b};op.order=i;}
  }
  for(std::uint32_t i=0;i<f.graph.ops.size();++i){f.graph.input.sites.push_back(OpId{i});const auto& op=f.graph.ops[i];
    if(op.exceptional==ExceptionalCompletion::kMayThrow)f.graph.exceptional_exits.push_back({{i},op.origin,op.before_throw,{}});
  }
  const auto initial=VerifyValueFlow(f.graph);
  if(auto* error=std::get_if<ValueAvailabilityError>(&initial))std::cerr << "join " << loop << copy << " error " << unsigned(*error) << " uses " << (VerifyValueUses(f.graph).has_value()) << "\n";
  Check(std::holds_alternative<ValueFlowProof>(initial));
  const auto original=f.graph;
  const auto built=SinkArrayAllocations(f.graph,kSourceContract);
  Check(std::holds_alternative<ArrayAllocationMotion>(built));
  if (nested) {
    Check(std::get<ArrayAllocationMotion>(built).moved == 0);
    Check(f.graph.ops[2].block == WorkBlockId{0});
    Sample sample{std::move(f.graph)};
    sample.constants.resize(sample.graph.ops.size());
    sample.names[0] = u"C";
    sample.constants[1] = NameId{0};
    EvaluationPlan evaluation;
    evaluation.operations.resize(sample.graph.ops.size());
    Check(std::holds_alternative<EvaluationAliasesBuilt>(BuildEvaluationAliases(sample.graph, evaluation)));
    const auto plan = BuildArrayInitializations(sample.graph, kSourceContract, sample.Constants(), sample.names, &evaluation);
    if (observed) {
      Check(std::holds_alternative<ArrayInitializationError>(plan));
    } else {
      Check(std::holds_alternative<ArrayInitializationPlan>(plan));
      const auto& arrays = std::get<ArrayInitializationPlan>(plan);
      Check(arrays.arrays.size() == 2 && arrays.nested[2] && arrays.arrays.front().selected_inputs == 1);
    }
    return sample.graph.ops.size();
  }
  // Copies, early observations and repeated targets constrain placement.
  const bool moves = !loop && !copy && !observed && buffer != ArrayBufferEffects::kUserCode;
  Check(std::get<ArrayAllocationMotion>(built).moved == (moves ? 1 : 0));
  Check(f.graph.revision.value == original.revision.value + moves);
  const auto& allocation = f.graph.ops[f.graph.input.sites.front()->value];
  Check(allocation.block == WorkBlockId{moves ? 3U : 0U});
  if (late_call) {
    const auto& invoke = f.graph.ops[f.graph.input.sites[head + 2]->value];
    const auto& read = f.graph.ops[f.graph.input.sites[head - 2]->value];
    Check(invoke.block == WorkBlockId{3} && read.block == WorkBlockId{0});
    if (moves) Check(invoke.order < allocation.order);
  }
  for (std::uint32_t i = 0; i < prefix; ++i) {
    const auto old = first_write.value + i;
    const auto& write = f.graph.ops[f.graph.input.sites[old]->value];
    Check(write.operation == original.ops[old].operation && write.origin == original.ops[old].origin);
    Check(write.block == WorkBlockId{moves ? 3U : 0U});
    if (moves) Check(write.order == allocation.order + i + 1);
  }
  Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(f.graph)));
  return f.graph.ops.size();
}

void ArrayUpdateOwnership() {
  constexpr auto contract = SourceContract::kLanguageSourceV1;
  for (bool split : {false, true}) for (bool copies : {false, true}) {
    for (auto mutation : {ElementUpdate::kPostfix, ElementUpdate::kDifferentKey, ElementUpdate::kForeignUse}) {
      auto sample = Make(1, copies, split, false, false, LengthObservation::kNone, mutation);
      EvaluationPlan evaluation;
      evaluation.operations.resize(sample.graph.ops.size());
      Check(std::holds_alternative<EvaluationAliasesBuilt>(BuildEvaluationAliases(sample.graph, evaluation)));
      auto result = BuildArrayInitializations(sample.graph, contract, sample.Constants(), sample.names, &evaluation);
      if (mutation != ElementUpdate::kPostfix) {
        Check(std::holds_alternative<ArrayInitializationError>(result));
        continue;
      }
      Check(std::holds_alternative<ArrayInitializationPlan>(result));
      auto proof = std::get<ArrayInitializationPlan>(std::move(result));
      Check(proof.mutations.size() == 1);
      Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializationStructure(sample.graph, proof, &evaluation)));
      proof.mutations.front().ports.pop_back();
      Check(std::get<ArrayInitializationError>(VerifyArrayInitializationStructure(sample.graph, proof, &evaluation)) ==
          ArrayInitializationError::kCorrespondence);
    }
  }
}
// A source equivalent is [counter++, ...items] with a captured counter.
// Load/convert/write is a single expression, while every other observation
// of either old or new numeric value must remain visible.
void CapturedArrayUpdates(std::uint32_t count) {
  enum class Variant { kValid, kWrongCell, kExtraNew, kExtraOld, kInterveningCall };
  for (const auto direction : {UnaryOperator::kIncrement, UnaryOperator::kDecrement})
    for (const auto variant : {Variant::kValid, Variant::kWrongCell, Variant::kExtraNew,
                               Variant::kExtraOld, Variant::kInterveningCall}) {
      if (count > 1 && variant != Variant::kValid) continue;
      Fixture f;
      f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language()});
      f.Add(ValueArrayAllocation{}, true, {});
      f.graph.ops.back().normal = LanguageEffect::kAllocation;
      const auto array = *f.graph.ops.back().result;
      auto returned = array;
      std::vector<OpId> conversions;
      for (std::uint32_t index = 0; index < count; ++index) {
        f.Add(ValueLexicalLoad{{{0}, {0}}}, true, {});
        f.graph.ops.back().normal = LanguageEffect::kLexicalRead | LanguageEffect::kEnvironmentRead;
        const auto read = *f.graph.ops.back().result;
        f.Add(ValueGuard{abcd::abc::PoolIndex{0}}, false, {{OperandRole::kGuardValue, read}});
        f.graph.ops.back().normal = LanguageEffect::kGuard;
        conversions.push_back(OpId{static_cast<std::uint32_t>(f.graph.ops.size())});
        f.Add(ValueUnary{UnaryOperator::kToNumeric}, true, {{OperandRole::kInput, read}});
        f.graph.ops.back().normal = f.graph.ops.back().before_throw = LanguageEffect::kUserCode;
        f.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
        const auto old = *f.graph.ops.back().result;
        f.Add(ValueUnary{direction}, true, {{OperandRole::kInput, old}});
        const auto changed = *f.graph.ops.back().result;
        if (variant == Variant::kInterveningCall) {
          f.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, ValueId{0}}});
          f.graph.ops.back().normal = LanguageEffect::kUserCode;
        }
        f.Add(ValueLexicalStore{{{0}, {static_cast<std::uint16_t>(variant == Variant::kWrongCell)}}},
            false, {{OperandRole::kStoredValue, changed}});
        f.graph.ops.back().normal = LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
        f.Add(ValueIndexedWrite{index}, false, {{OperandRole::kBase, array}, {OperandRole::kStoredValue, old}});
        f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
        if (variant == Variant::kExtraOld) returned = old;
        if (variant == Variant::kExtraNew) returned = changed;
      }
      f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
          {OperandRole::kIndex, abcd::analysis::IntegerLiteral{static_cast<std::int32_t>(count)}},
          {OperandRole::kSource, ValueId{0}}});
      f.graph.ops.back().normal = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
      f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, returned}});
      f.graph.blocks = {{{0}, static_cast<std::uint32_t>(f.graph.ops.size()), {0}, 0}};
      Sample sample{std::move(f.graph)};
      sample.constants.resize(sample.graph.ops.size());
      const auto built = BuildEvaluationPlan(sample.graph, IncomingCells::kConditional, {}, {}, {}, {},
          ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {kSourceContract, sample.Constants(), sample.names});
      if (variant != Variant::kValid) {
        Check(std::holds_alternative<EvaluationFailure>(built));
        continue;
      }
      Check(std::holds_alternative<EvaluationPlan>(built));
      auto plan = std::get<EvaluationPlan>(built);
      for (const auto conversion : conversions) {
        Check(AbsorbedCellPostfix(sample.graph, plan, conversion) &&
            plan.operations[conversion.value].kind == EvaluationKind::kNestedLiteral);
      }
      const auto cell = AbsorbedCellPostfix(sample.graph, plan, conversions.back());
      Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(sample.graph, plan)));
      plan.operations[cell->store.value].kind = EvaluationKind::kRoot;
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(sample.graph, plan)));
    }
}

// [...items, { 7: items.length }] with the getter evaluated after the
// inner allocation. Its block boundary forces staged literal planning.
void NativeFieldInArray(OwnWriteKind kind) {
  Fixture f;
  const ValueId input{0};
  f.graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  f.Add(ValueArrayAllocation{}, true, {});
  f.graph.ops.back().normal = LanguageEffect::kAllocation;
  const auto array = *f.graph.ops.back().result;
  f.Add(ValueArraySpread{}, true, {{OperandRole::kDestination, array},
      {OperandRole::kIndex, abcd::analysis::IntegerLiteral{0}}, {OperandRole::kSource, input}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
  const auto cursor = *f.graph.ops.back().result;
  f.Add(ValueObjectAllocation{}, true, {});
  f.graph.ops.back().normal = LanguageEffect::kAllocation;
  const auto object = *f.graph.ops.back().result;
  const auto read = f.ReadLength(input);
  f.Add(ValueComputedOwnWrite{PropertyNameSetting::kNone, kind}, false,
      {{OperandRole::kBase, object}, {OperandRole::kKey, abcd::analysis::IntegerLiteral{7}},
       {OperandRole::kStoredValue, read}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
  f.Add(ValueComputedOwnWrite{}, false, {{OperandRole::kBase, array},
      {OperandRole::kKey, cursor}, {OperandRole::kStoredValue, object}});
  f.graph.ops.back().normal = LanguageEffect::kHeapWrite;
  f.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, array}});
  f.graph.blocks = {{{0}, 3, {0}, 1}, {{3}, 4, {1}, 0}};
  f.graph.edges = {{{0}, {1}, FlowEdgeKind::kFallthrough, 0}};
  for (std::uint32_t i = 3; i < f.graph.ops.size(); ++i) {
    f.graph.ops[i].block = {1};
    f.graph.ops[i].order = i - 3;
  }
  Sample sample{std::move(f.graph)};
  sample.constants.resize(sample.graph.ops.size());
  sample.constants[3] = NameId{0};
  auto built = BuildEvaluationPlan(sample.graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {kSourceContract, sample.Constants(), sample.names});
  Check(std::holds_alternative<EvaluationPlan>(built));
  auto plan = std::get<EvaluationPlan>(std::move(built));
  const auto& literal = plan.literals->objects.front();
  Check(literal.requires_native && ArrayOwnsStagedObject(*plan.literals, literal));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(sample.graph, plan)));
  const auto field = plan.literals->definitions[literal.first];
  plan.operations[field.value].kind = EvaluationKind::kRoot;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(sample.graph, plan)));
  plan.operations[field.value].kind = EvaluationKind::kInitializer;
  plan.literals->arrays->nested[literal.allocation.value].reset();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(sample.graph, plan)));
}

int main() {
  DynamicSpreadStart();
  NativeFieldInArray(OwnWriteKind::kStore);
  NativeFieldInArray(OwnWriteKind::kDefineField);
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) CapturedArrayUpdates(count);
  ArrayUpdateOwnership();
  for(bool loop:{false,true})for(bool copy:{false,true})AllocationJoin(loop,copy);
  for (const bool observed : {false, true})
    AllocationJoin(false, false, 0, observed, false, ArrayBufferEffects::kEmpty, true);
  std::uint64_t previous_prefix_work = 0;
  for (const auto count : {2U, 200U, 201U, 400U, 800U}) {
    const auto work = AllocationJoin(false, false, count);
    if (count >= 201) Check(work < previous_prefix_work * 3);
    previous_prefix_work = work;
  }
  AllocationJoin(true, false, 2);
  AllocationJoin(false, true, 2);
  AllocationJoin(false, false, 2, true);
  AllocationJoin(false, false, 0, false, false, ArrayBufferEffects::kAllocation);
  AllocationJoin(false, false, 0, false, false, ArrayBufferEffects::kUserCode);
  for (const auto prefix : {0U, 2U}) {
    AllocationJoin(false, false, prefix, false, true);
    AllocationJoin(false, false, prefix, true, true);
    AllocationJoin(true, false, prefix, false, true);
  }
  for(bool split:{false,true}) {
    std::uint64_t previous=0;
    for(auto count:{1U,200U,201U,400U,800U}) {
      const auto work=AllocationMotion(count,split);
      if(count>=201)Check(work<previous*3);
      previous=work;
      SharedOperandMotion(count, split);
    }
  }

  AnchorBranches();
  AnchorOrder();
  EffectCacheScaling();
  NestedArrays();
  MixedEventOwnership();
  LateCounterexamples();
  Trees();
  Counterexamples();
  LengthObservations();
  SparseLength();
  constexpr auto contract=SourceContract::kLanguageSourceV1;
  for(unsigned n:{1U,200U,201U,400U,800U}) for(bool split:{false,true}) {
    auto sample=Make(n,true,split);
    auto built=BuildArrayInitializations(sample.graph,contract,sample.Constants(),sample.names);
    if(auto* error=std::get_if<ArrayInitializationError>(&built)) std::cerr<<"error "<<unsigned(*error)<<" n="<<n<<" split="<<split<<"\n";
    Check(std::holds_alternative<ArrayInitializationPlan>(built));
    auto plan=std::get<ArrayInitializationPlan>(built);
    Check(plan.arrays.size()==1 && plan.steps.size()==4*n);
    Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializations(sample.graph,plan,contract,sample.Constants(),sample.names)));
    auto changed=plan;changed.steps[0].after.offset++;
    Check(std::get<ArrayInitializationError>(VerifyArrayInitializations(sample.graph,changed,contract,sample.Constants(),sample.names))==ArrayInitializationError::kCorrespondence);
    changed=plan;changed.steps.pop_back();
    Check(std::holds_alternative<ArrayInitializationError>(VerifyArrayInitializations(sample.graph,changed,contract,sample.Constants(),sample.names)));
    changed=plan;changed.owners[plan.steps[0].operation.value].reset();
    Check(std::holds_alternative<ArrayInitializationError>(VerifyArrayInitializations(sample.graph,changed,contract,sample.Constants(),sample.names)));
    if(n==1 && !split) {
      Check(std::holds_alternative<ArrayInitializationPlan>(BuildArrayInitializations(sample.graph,contract,sample.Constants(),sample.names)));
    }
  }
  auto bad=Make(1,false,false,true);
  Check(std::get<ArrayInitializationError>(BuildArrayInitializations(bad.graph,contract,bad.Constants(),bad.names))==ArrayInitializationError::kCursor);
  Check(std::get<ArrayInitializationError>(BuildArrayInitializations(bad.graph,static_cast<SourceContract>(0),bad.Constants(),bad.names))==ArrayInitializationError::kContract);
}
