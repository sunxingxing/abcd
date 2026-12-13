// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/call_plan.h"
#include "../../../src/source/logical_regions.h"
#include "../../../src/source/logical_evaluation.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/source_variables.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "../../../src/analysis/value_edits.h"
#include <iostream>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
using test::Check;
namespace {
ValueProgram Import(std::span<const std::uint8_t> bytes, unsigned locals, unsigned parameters) {
  const auto body = test::Body(bytes);
  const auto semantic = BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, locals + parameters);
  Check(std::holds_alternative<SemanticMethod>(semantic));
  const auto& method = std::get<SemanticMethod>(semantic);
  const auto proof = VerifySemanticSource(body, method, locals + parameters, locals,
      CapturedValues::kReject, {}, ClosureWrites::kUnknown, {}, CallResultValues::kLanguage);
  Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals, parameters, {false, false, false, false}));
  auto imported = ImportNormalValues(body, method, std::get<SemanticProof>(proof), frame);
  Check(std::holds_alternative<ValueProgram>(imported));
  auto graph = std::get<ValueProgram>(std::move(imported));
  Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  return graph;
}

// o.f(g() || saved): the fallback is an invocation value, not a replayable
// producer in the selected arm. Copies and jump corridors change no proof.
ValueProgram Graph(unsigned count=1, bool copy=false, bool split=false,
    unsigned shift=0, bool member=true) {
  std::vector<std::uint8_t> bytes;
  const auto r=[&](unsigned i){return static_cast<std::uint8_t>(i+shift);};
  for(unsigned n=0;n<count;++n) {
    bytes.insert(bytes.end(),{0x60,r(3),0x42,0,0,0,0x61,r(0)});
    if(split) bytes.insert(bytes.end(),{0x4d,2});
    bytes.insert(bytes.end(),{0x60,r(4),0x29,0});
    if(copy) bytes.insert(bytes.end(),{0x61,r(2),0x60,r(2)});
    bytes.insert(bytes.end(),{0x61,r(1),0xfb,0x13,0,0x51,6,0x60,r(5),0x4d,4,0x60,r(1),0x61,r(2)});
    bytes.insert(bytes.end(),{0x60,r(0)});
    if(member) bytes.insert(bytes.end(),{0x2e,0,r(3),r(2)});
    else bytes.insert(bytes.end(),{0x2a,0,r(2)});
  }
  bytes.push_back(0x64);
  return Import(bytes, shift + 3, 3);
}
EvaluationPlan Plan(const ValueProgram& graph) {
  auto built=BuildEvaluationPlan(graph);Check(std::holds_alternative<EvaluationPlan>(built));
  auto plan=std::get<EvaluationPlan>(std::move(built));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan)));
  const auto calls=BuildCallPlan(graph,plan);
  Check(std::holds_alternative<CallPlan>(calls));
  return plan;
}
void Variants() {
  for(bool copy:{false,true})for(bool split:{false,true})for(unsigned shift:{0U,7U}) {
    const auto graph=Graph(1,copy,split,shift);const auto plan=Plan(graph);
    unsigned selections=0;
    for(const auto& p:plan.operations) selections+=p.kind==EvaluationKind::kLogicalValue;
    Check(selections==1);
    const auto control=std::get<ControlPlan>(BuildControlPlan(graph));
    const auto regions=FindSelectionExpressions(graph,control,plan);Check(regions.size()==1);
    Check(regions[0].consequent.has_value());
    Check(std::holds_alternative<SelectionSnapshot>(regions[0].right));
    Check(std::holds_alternative<SelectionSnapshot>(*regions[0].consequent));
    // Keep the existing eager assignment proof, not a new joint-use rule.
    unsigned snapshots=0;for(const auto&p:plan.operations)snapshots+=p.kind==EvaluationKind::kPredicateSnapshot;
    Check(snapshots==1);
  }
  const auto graph=Graph(1,false,false,0,false);const auto plan=Plan(graph);
  for(const auto&p:plan.operations)Check(p.kind!=EvaluationKind::kLogicalValue);
}
void Mutations() {
  auto graph=Graph();const auto plan=Plan(graph);
  OpId branch{},call{},property{},snapshot{};
  for(unsigned i=0;i<graph.ops.size();++i) {
    if(plan.operations[i].kind==EvaluationKind::kLogicalValue)branch={i};
    if(plan.operations[i].kind==EvaluationKind::kPredicateSnapshot)snapshot={i};
    if(auto p=MemberProperty(graph,plan,{i})){call={i};property=*p;}
  }
  auto wrong=plan;wrong.operations[property.value].consumer=graph.ops[call.value].first_use;
  ++wrong.operations[property.value].consumer->value;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong)));
  wrong=plan;wrong.operations[branch.value].consumer.reset();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong)));
  wrong=plan;wrong.logical_values.clear();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong)));
  wrong=plan;wrong.operations[snapshot.value].kind=EvaluationKind::kInline;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong)));
  // Forged phi value / keep edge cannot be hidden behind a valid placement.
  auto changed=graph;
  for(unsigned i=0;i<changed.uses.size();++i)if(changed.uses[i].life==ValueLife::kLive&&changed.uses[i].role==OperandRole::kPhiInput) {
    Check(!ReplaceUse(changed,{i},*graph.ops[property.value].result));break;
  }
  const auto rejected=VerifyEvaluationPlan(changed,plan);
  Check(std::holds_alternative<EvaluationFailure>(rejected));
  Check(std::get<EvaluationFailure>(rejected).kind!=EvaluationError::kInvalidGraph);
}
void Tree(const ValueProgram& graph,const EvaluationPlan& plan,bool mutations) {
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph));
  FunctionSyntax syntax{};syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.owner={0};
  syntax.names={u"object",u"child",u"fallback",u"call"};
  for(unsigned i=0;i<3;++i)syntax.parameters.push_back({NameId{i},NameEvidence::kDebugRange});
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for(unsigned i=0;i<graph.ops.size();++i)
    if(std::holds_alternative<ValueNamedRead>(graph.ops[i].operation))constants[i]=NameId{3};
  const ExpressionConstants resolved{constants,syntax.names.size(),0};
  const auto built=BuildFunctionTree(graph,control,plan,syntax,resolved);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& function=std::get<ConstructedFunction>(built);
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,plan,function.tree,resolved)));
  Check(function.flow&&function.flow->original);
  Check(std::holds_alternative<SourceVariables>(PrepareSourceVariables(function.tree,&*function.flow->original)));
  if(!mutations)return;
  const auto refused=[&](const FunctionTree& tree) {
    Check(!std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,plan,tree,resolved)));
  };
  auto missing=function.tree;missing.operations.pop_back();refused(missing);
  auto duplicate=function.tree;duplicate.operations.push_back(duplicate.operations.back());refused(duplicate);
  bool truth=false;
  for(unsigned i=0;i<function.tree.expressions.size();++i)
    if(std::holds_alternative<LogicalExpr>(function.tree.expressions[i].expression)) {
      auto bad=function.tree;auto& logical=std::get<LogicalExpr>(bad.expressions[i].expression);
      logical.operation=logical.operation==TreeLogical::kOr?TreeLogical::kAnd:TreeLogical::kOr;
      refused(bad);truth=true;
      bad=function.tree;
      const auto rhs=std::get<LogicalExpr>(bad.expressions[i].expression).right;
      auto& symbol=std::get<SymbolExpr>(bad.expressions[rhs.value].expression).symbol;
      symbol=SymbolId{symbol.value==0?1U:0U};refused(bad);
    }
  Check(truth);
  auto stale=*function.flow->original;++stale.cfg_revision.value;
  Check(std::get<TreeStructureError>(PrepareSourceVariables(function.tree,&stale))==TreeStructureError::kOwnership);
}
void Scale() {
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,true,true);const auto plan=Plan(graph);
    Tree(graph,plan,false);
  }
}

void ArrayArgumentTail() {
  // invoke(check() || fallback, ...input) with an optional visible effect
  // between the array's last construction step and the consuming APPLY.
  using abc::Opcode;
  for (const bool gap : {false, true}) for (const bool split : {false, true})
    for (const std::uint8_t shift : {0, 9}) {
      const auto reg = [shift](unsigned value) { return static_cast<std::uint8_t>(shift + value); };
      const auto array = reg(0), selected = reg(1), cursor = reg(2), receiver = reg(3);
      const auto invoke = reg(4), check = reg(5), fallback = reg(6), input = reg(7);
      std::vector<std::uint8_t> code;
      const auto emit = [&](Opcode opcode, std::initializer_list<std::uint8_t> operands = {}) {
        const auto wire = static_cast<std::uint16_t>(opcode);
        code.push_back(static_cast<std::uint8_t>(wire));
        if (wire > UINT8_MAX) code.push_back(static_cast<std::uint8_t>(wire >> 8));
        code.insert(code.end(), operands.begin(), operands.end());
      };
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
      emit(Opcode::kSTA_V8, {array});
      emit(Opcode::kLDA_V8, {check});
      emit(Opcode::kCALLARG0_IMM8, {1});
      emit(Opcode::kSTA_V8, {selected});
      emit(Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8, {0});
      emit(Opcode::kJNEZ_IMM8, {6});
      emit(Opcode::kLDA_V8, {fallback});
      emit(Opcode::kJMP_IMM8, {4});
      emit(Opcode::kLDA_V8, {selected});
      emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {2, array, 0, 0});
      emit(Opcode::kLDAI_IMM32, {1, 0, 0, 0});
      emit(Opcode::kSTA_V8, {cursor});
      emit(Opcode::kLDA_V8, {input});
      emit(Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
      if (split) emit(Opcode::kJMP_IMM8, {2});
      if (gap) {
        emit(Opcode::kLDA_V8, {check});
        emit(Opcode::kCALLARG0_IMM8, {3});
      }
      emit(Opcode::kLDUNDEFINED);
      emit(Opcode::kSTA_V8, {receiver});
      emit(Opcode::kLDA_V8, {invoke});
      emit(Opcode::kAPPLY_IMM8_V8_V8, {4, receiver, array});
      emit(Opcode::kRETURN);

      const auto graph = Import(code, shift + 4, 4);
      const std::vector<ExpressionConstant> constants(graph.ops.size());
      const auto built = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
          ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {kSourceContract, {constants, 0}, {}});
      Check(std::holds_alternative<EvaluationPlan>(built));
      const auto& plan = std::get<EvaluationPlan>(built);
      const auto calls = BuildCallPlan(graph, plan);
      if (gap) {
        const auto* refusal = std::get_if<CallPlanFailure>(&calls);
        Check(refusal && std::get_if<CallSpreadError>(&refusal->cause) &&
            std::get<CallSpreadError>(refusal->cause) == CallSpreadError::kOrder);
        auto forged = plan;
        const auto allocation = ArrayInitializations(plan)->arrays.front().allocation;
        const auto call = std::ranges::find_if(graph.ops, [](const ValueOp& op) {
          const auto* invoke = std::get_if<ValueInvoke>(&op.operation);
          return invoke && invoke->form == CallArgumentForm::kApplyArray;
        });
        Check(call != graph.ops.end());
        forged.operations[allocation.value] = {EvaluationKind::kInline, UseId{call->first_use.value + 2}, {}};
        Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
      } else {
        const auto* call_plan = std::get_if<CallPlan>(&calls);
        Check(call_plan && std::holds_alternative<std::uint64_t>(VerifyCallPlan(graph, plan, *call_plan)));
      }
    }
}
}
int main(){Variants();Mutations();const auto graph=Graph();Tree(graph,Plan(graph),true);Scale();ArrayArgumentTail();std::cout<<"retained_call_selection_test: passed\n";}
