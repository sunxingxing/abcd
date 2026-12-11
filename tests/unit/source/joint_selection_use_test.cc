// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/joint_selection_use.h"
#include "../../../src/source/evaluation_aliases.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/logical_regions.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/analysis/value_edits.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include <algorithm>
using namespace abcd;using namespace abcd::analysis;using namespace abcd::source;
namespace {
constexpr SemanticBudget kBudget{256ULL*1024*1024,100000000};
ValueProgram Graph(unsigned count=1,bool copies=false,bool split=false,unsigned shift=0,bool effect=false,bool width=false,bool nullish=false,bool nested=false,bool scoped=false,bool member=false) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift+(nested&&n>=3));};
  const auto emit=[&](abc::Opcode op){const auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto branch=[&](abc::Opcode op){const auto pos=bytes.size();emit(op);bytes.push_back(0);return pos;};
  const auto bind=[&](std::size_t pos){test::Check(bytes.size()-pos<INT8_MAX);bytes[pos+1]=static_cast<std::uint8_t>(bytes.size()-pos);};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  for(unsigned i=0;i<(width?1:count);++i) {
    if(nested) {
      load(3);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});
      emit(abc::Opcode::kSTA_V8);bytes.push_back(static_cast<std::uint8_t>(shift+3));
    }
    load(3);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(0);
    std::optional<std::size_t> skip;
    const auto branch16=[&](abc::Opcode op){const auto pos=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return pos;};
    const auto bind16=[&](std::size_t pos){const auto distance=bytes.size()-pos;test::Check(distance<INT16_MAX);bytes[pos+1]=distance;bytes[pos+2]=distance>>8;};
    if(scoped) {load(5);emit(abc::Opcode::kISTRUE);skip=branch16(abc::Opcode::kJEQZ_IMM16);}
    if(nullish) {
      load(4);save(1);
      emit(abc::Opcode::kLDNULL);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});
      const auto nil=branch(abc::Opcode::kJNEZ_IMM8);
      emit(abc::Opcode::kLDUNDEFINED);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});
      const auto undef=branch(abc::Opcode::kJNEZ_IMM8);
      if(member)corridor();
      load(1);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(2);
      load(2);emit(abc::Opcode::kCALLTHIS0_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});
      const auto join=branch(abc::Opcode::kJMP_IMM8);
      bind(nil);bind(undef);emit(abc::Opcode::kLDUNDEFINED);bind(join);save(1);
    } else {
      load(4);emit(abc::Opcode::kISTRUE);const auto no=branch(abc::Opcode::kJEQZ_IMM8);
      emit(abc::Opcode::kLDTRUE);const auto join=branch(abc::Opcode::kJMP_IMM8);
      bind(no);emit(abc::Opcode::kLDFALSE);bind(join);save(1);
    }
    if(copies){emit(abc::Opcode::kMOV_V8_V8);bytes.insert(bytes.end(),{reg(2),reg(1)});load(2);if(member)save(1);}
    for(unsigned j=0;j<(width?count:1);++j) {
    if(!member)corridor();
    if(member) {
      load(1);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(2);
      if(effect)emit(abc::Opcode::kDEBUGGER);
      load(2);emit(abc::Opcode::kCALLTHIS0_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});save(1);
    } else if(nullish) {
      load(1);emit(abc::Opcode::kLDNULL);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});
      const auto nonnull=branch(abc::Opcode::kJEQZ_IMM8);
      emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{7,0,0,0});const auto first=branch(abc::Opcode::kJMP_IMM8);
      bind(nonnull);corridor();emit(abc::Opcode::kLDUNDEFINED);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});
      const auto keep=branch(abc::Opcode::kJEQZ_IMM8);
      if(effect)emit(abc::Opcode::kDEBUGGER);
      emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{7,0,0,0});const auto second=branch(abc::Opcode::kJMP_IMM8);
      bind(keep);load(1);bind(first);bind(second);save(1);corridor();
    } else {
      load(1);emit(abc::Opcode::kISTRUE);const auto keep=branch(abc::Opcode::kJEQZ_IMM8);
      load(5);const auto end=branch(abc::Opcode::kJMP_IMM8);
      bind(keep);if(effect)emit(abc::Opcode::kDEBUGGER);load(1);bind(end);save(1);corridor();
    }
    }
    if(scoped) {
      const auto end=branch16(abc::Opcode::kJMP_IMM16);
      bind16(*skip);emit(abc::Opcode::kLDUNDEFINED);save(1);bind16(end);
    }
    load(1);save(2);load(0);emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(3),reg(2)});
    if(nested) {
      save(2);emit(abc::Opcode::kLDA_V8);bytes.push_back(static_cast<std::uint8_t>(shift+3));
      emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(3),reg(2)});
    }
  }
  emit(abc::Opcode::kRETURN);
  const auto body=test::Body(bytes);const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,shift+6+nested));
  const auto proof=VerifySemanticSource(body,semantic,shift+6+nested,shift+3+nested,{},CapturedValues::kReject,{},ClosureWrites::kUnknown,{},CallResultValues::kLanguage);
  test::Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(shift+3+nested,3,{false,false,false,false}));
  auto imported=ImportNormalValues(body,semantic,std::get<SemanticProof>(proof),frame);test::Check(std::holds_alternative<ValueProgram>(imported));
  auto graph=std::get<ValueProgram>(std::move(imported));test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));return graph;
}
EvaluationPlan Plan(const ValueProgram& graph,unsigned count) {
  auto result=BuildEvaluationPlan(graph,kBudget);
  if(const auto* e=std::get_if<EvaluationFailure>(&result))std::cerr<<"evaluation error "<<unsigned(e->kind)<<" obligation "<<unsigned(e->evaluation.obligation)<<'\n';
  test::Check(std::holds_alternative<EvaluationPlan>(result));auto plan=std::get<EvaluationPlan>(std::move(result));
  if(plan.joint_selection_uses.size()!=count) std::cerr<<"joint proofs "<<plan.joint_selection_uses.size()<<" expected "<<count<<'\n';
  test::Check(plan.joint_selection_uses.size()==count);
  TreeCheckBudget replay(kBudget);
  VerifyJointSelectionUses(graph, plan, plan.joint_selection_uses, replay);
  test::Check(replay.ActiveBytes() == 0);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan,kBudget)));
  test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget)));return plan;
}
void Tree(const ValueProgram& graph,const EvaluationPlan& plan, bool distinct_fallbacks = false) {
  FunctionSyntax syntax{};syntax.owner={0};syntax.callable=CallableKind::kFunction;syntax.strictness=Strictness::kStrict;
  syntax.names={u"object",u"first",u"second",u"invoke"};
  for(unsigned i=0;i<3;++i)syntax.parameters.push_back({NameId{i},NameEvidence::kDebugRange});
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for(std::size_t i=0;i<graph.ops.size();++i)if(std::holds_alternative<ValueNamedRead>(graph.ops[i].operation))constants[i]=NameId{3};
  ExpressionConstants resolved{constants,syntax.names.size(),0};
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph));
  const auto built=BuildFunctionTree(graph,control,plan,syntax,resolved);
  if(const auto* e=std::get_if<FunctionTreeFailure>(&built)) {
    std::cerr<<"tree error "<<unsigned(e->kind)<<" cause "<<e->cause.index()<<'\n';
    if(const auto* x=std::get_if<ExpressionFailure>(&e->cause))std::cerr<<"expr "<<unsigned(x->kind)<<'\n';
    if(const auto* x=std::get_if<TreeSemanticFailure>(&e->cause)){std::cerr<<"sem "<<unsigned(x->kind)<<" causeindex "<<x->cause.index();if(const auto* y=std::get_if<TreeFlowError>(&x->cause))std::cerr<<" flow "<<unsigned(*y);std::cerr<<'\n';}
  }
  test::Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree=std::get<ConstructedFunction>(built).tree;
  test::Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,plan,tree,resolved)));
  if (distinct_fallbacks) {
    bool seven = false, eight = false;
    for (const auto& node : tree.expressions) {
      if (const auto* logical = std::get_if<LogicalExpr>(&node.expression))
        test::Check(logical->operation != TreeLogical::kNullish);
      if (const auto* literal = std::get_if<TreeLiteral>(&node.expression))
        if (const auto* number = std::get_if<abcd::source::IntegerLiteral>(literal)) {
          seven |= number->value == 7;
          eight |= number->value == 8;
        }
    }
    test::Check(seven && eight);
    return;
  }
  bool changed=false;
  for(std::size_t i=0;i<tree.expressions.size();++i)if(std::holds_alternative<LogicalExpr>(tree.expressions[i].expression)) {
    auto wrong=tree;auto& logical=std::get<LogicalExpr>(wrong.expressions[i].expression);std::swap(logical.left,logical.right);
    test::Check(!std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,plan,wrong,resolved)));changed=true;
  }
  test::Check(changed);
}
void Mutations(bool nullish=false) {
  const auto graph=Graph(1,false,false,0,false,false,nullish);const auto plan=Plan(graph,1);
  const auto reject=[&](const EvaluationPlan& wrong){test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong,kBudget)));};
  auto wrong=plan;wrong.joint_selection_uses.clear();reject(wrong);
  const auto branch=*plan.logical_values[plan.joint_selection_uses.front().value.value];
  wrong=plan;wrong.operations[branch.value].logical_observations=LogicalObservations::kOrdinary;reject(wrong);
  wrong=plan;wrong.joint_selection_uses.push_back(wrong.joint_selection_uses.front());reject(wrong);
  wrong=plan;++wrong.joint_selection_uses.front().keep.value;reject(wrong);
  wrong=plan;wrong.joint_selection_uses.front().keep={UINT32_MAX};reject(wrong);
  wrong=plan;wrong.joint_selection_uses.front().value={UINT32_MAX};reject(wrong);
  wrong=plan;wrong.joint_selection_uses.front().predicates.clear();reject(wrong);
  wrong=plan;wrong.joint_selection_uses.front().owner=JointReferenceOwner{OpId{UINT32_MAX}};reject(wrong);
  wrong=plan;++wrong.joint_selection_uses.front().predicates.front().value;reject(wrong);
  auto different=graph;const auto& proof=plan.joint_selection_uses.front();
  test::Check(!ReplaceUse(different,proof.keep,ValueId{0}));
  auto observed=graph;
  const auto invoke=std::find_if(graph.ops.rbegin(), graph.ops.rend(), [](const auto& operation) {
    return std::holds_alternative<ValueInvoke>(operation.operation);
  });
  test::Check(invoke!=graph.ops.rend());
  const OpId call{static_cast<std::uint32_t>(invoke.base()-graph.ops.begin()-1)};
  test::Check(!ReplaceUse(observed,UseId{graph.ops[call.value].first_use.value+1},proof.value));
  TreeCheckBudget observed_budget(kBudget);bool observed_rejected=false;
  try{VerifyJointSelectionUses(observed,plan,plan.joint_selection_uses,observed_budget);}catch(TreeStructureError){observed_rejected=true;}test::Check(observed_rejected);
  TreeCheckBudget budget(kBudget);bool rejected=false;
  try{VerifyJointSelectionUses(different,plan,plan.joint_selection_uses,budget);}catch(TreeStructureError){rejected=true;}test::Check(rejected);
  if(nullish) {
    for (const bool change_domain : {false,true}) {
      auto changed=graph; bool mutated=false;
      for (const auto& op:graph.ops) for(std::uint32_t u=op.first_use.value;u<op.first_use.value+op.use_count;++u) {
        if(mutated)continue;
        const auto& input=graph.uses[u].operand;
        bool joint_input=false;
        for(std::uint32_t other=op.first_use.value;other<op.first_use.value+op.use_count;++other) {
          const auto resolved=ResolveEvaluationOperand(plan,graph.uses[other].operand);
          if(const auto* v=std::get_if<ValueId>(&resolved);v && *v==proof.value)joint_input=true;
        }
        if(change_domain && joint_input && std::holds_alternative<ValueBinary>(op.operation) &&
            std::get_if<SpecialValue>(&input) && std::get<SpecialValue>(input)==SpecialValue::kNull) {
          test::Check(!ReplaceLiteralUse(changed,UseId{u},SpecialValue::kTrue));mutated=true;
        } else if(!change_domain && std::get_if<analysis::IntegerLiteral>(&input) &&
            std::get<analysis::IntegerLiteral>(input).value==7) {
          test::Check(!ReplaceLiteralUse(changed,UseId{u},analysis::IntegerLiteral{8}));mutated=true;
        }
      }
      test::Check(mutated);const auto replanned=std::get<EvaluationPlan>(BuildEvaluationPlan(changed,kBudget));
      const auto calls = BuildCallPlan(changed,replanned,kBudget);
      if (change_domain) test::Check(std::holds_alternative<CallPlanFailure>(calls));
      else {
        // The unchanged input still needs a save, but distinct null and
        // undefined fallbacks cannot be represented by one coalesce.
        test::Check(std::holds_alternative<CallPlan>(calls));
        test::Check(replanned.saved_selections == std::vector<ValueId>{proof.value});
        auto without_save = replanned;
        without_save.saved_selections.clear();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(changed,without_save,kBudget)));
        Tree(changed,replanned,true);
      }
    }
  }
  const auto interrupted=Graph(1,false,false,0,true,false,nullish);const auto blocked=std::get<EvaluationPlan>(BuildEvaluationPlan(interrupted,kBudget));
  test::Check(blocked.joint_selection_uses.empty());test::Check(std::holds_alternative<CallPlanFailure>(BuildCallPlan(interrupted,blocked,kBudget)));
}
void Scale(bool nullish=false) {
  for(const bool width:{false,true}) {
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,false,false,0,false,width,nullish,nullish);const auto plan=Plan(graph,count);
    test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work})));
    test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work-1}))==EvaluationError::kWorkLimit);
    std::size_t lo=0,hi=kBudget.bytes;
    while(lo+1<hi){const auto mid=lo+(hi-lo)/2;const auto p=BuildEvaluationPlan(graph,{mid,kBudget.work});if(std::holds_alternative<EvaluationPlan>(p))hi=mid;else{test::Check(std::get<EvaluationFailure>(p)==EvaluationError::kResourceLimit);lo=mid;}}
    test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,{hi,kBudget.work})));
    test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,{hi-1,kBudget.work}))==EvaluationError::kResourceLimit);
    if(previous)test::Check(plan.work<previous*3);previous=plan.work;
    std::cout<<(nullish?"nullish ":"boolean ")<<(width?"width ":"calls ")<<count<<" bytes="<<hi<<" work="<<plan.work<<'\n';
  }
  }
}
}
void Scoped() {
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,false,true,0,false,false,true,false,true);
    const auto plan=Plan(graph,count);
    if(previous)test::Check(plan.work<previous*3);previous=plan.work;
    std::cout<<"scoped calls "<<count<<" work="<<plan.work<<'\n';
  }
  for(bool nullish:{false,true}) {
    const auto graph=Graph(1,false,true,0,true,false,nullish,false,true);
    const auto plan=std::get<EvaluationPlan>(BuildEvaluationPlan(graph,kBudget));
    test::Check(std::holds_alternative<CallPlanFailure>(BuildCallPlan(graph,plan,kBudget)));
  }
  for(bool nullish:{false,true}) for(bool copies:{false,true}) for(bool split:{false,true}) {
    const auto graph=Graph(1,copies,split,7,false,false,nullish,false,true);
    const auto plan=Plan(graph,1);Tree(graph,plan);
    const auto reject=[&](const EvaluationPlan& wrong){test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong,kBudget)));};
    const auto& proof = plan.joint_selection_uses.front();
    if (std::holds_alternative<JointLocalOwner>(proof.owner)) {
      auto wrong=plan;wrong.joint_selection_uses.front().owner=JointReferenceOwner{OpId{UINT32_MAX}};reject(wrong);
      wrong=plan;const auto value=proof.value;
      wrong.operations[wrong.logical_values[value.value]->value]={EvaluationKind::kRoot,{},{}};reject(wrong);
    } else {
      auto false_local=plan;false_local.joint_selection_uses.front().owner=JointLocalOwner{};reject(false_local);
      test::Check(plan.logical_reference_routes.size()==1 && !plan.logical_reference_routes.front().prefixes.empty());
      auto wrong=plan;wrong.logical_reference_routes.front().prefixes.clear();reject(wrong);
      wrong=plan;wrong.logical_reference_routes.front().prefixes.front()={UINT32_MAX};reject(wrong);
      wrong=plan;wrong.logical_reference_routes.front().prefixes.push_back(wrong.logical_reference_routes.front().prefixes.front());reject(wrong);
    }
  }
}
void MemberObservations() {
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned shift:{0,7}) {
    const auto graph=Graph(1,copies,split,shift,false,false,true,false,false,true);
    const auto plan=Plan(graph,1);
    test::Check(plan.joint_selection_uses.front().snapshot && plan.joint_selection_uses.front().predicates.empty());
    bool changed=false;
    for(const auto& op:graph.ops) {
      const auto* call=std::get_if<ValueInvoke>(&op.operation);if(!call || call->receiver!=InvokeReceiver::kExplicit)continue;
      const UseId receiver{op.first_use.value+1};
      const auto input=ResolveEvaluationOperand(plan,graph.uses[receiver.value].operand);
      const auto* value=std::get_if<ValueId>(&input);
      if(!value || *value!=plan.joint_selection_uses.front().value)continue;
      auto wrong=graph;test::Check(!ReplaceLiteralUse(wrong,receiver,SpecialValue::kNull));
      TreeCheckBudget budget(kBudget);bool rejected=false;
      try{VerifyJointSelectionUses(wrong,plan,plan.joint_selection_uses,budget);}catch(TreeStructureError){rejected=true;}
      test::Check(rejected);changed=true;
    }
    test::Check(changed);
  }
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,true,true,0,false,false,true,false,false,true);
    const auto plan=Plan(graph,count);
    std::cerr<<"member calls "<<count<<" work="<<plan.work<<'\n';
    if(previous)test::Check(plan.work<previous*3);previous=plan.work;
  }
}

void DecisionResultJoin() {
  for (const bool split : {false, true}) {
    const auto graph = Graph(1, true, split);
    auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    const auto branch = std::ranges::find_if(graph.ops, [](const auto& op) {
      return std::holds_alternative<ValueBranch>(op.operation);
    });
    test::Check(branch != graph.ops.end());
    const OpId predicate{static_cast<std::uint32_t>(branch - graph.ops.begin())};
    const auto edge = graph.blocks[branch->block.value].first_edge;
    const auto owner = control.edges[edge.value].owner;
    auto& node = control.nodes[owner.value];
    const auto result = SelectionDecisionJoin(graph, control, predicate);
    test::Check(result && result != branch->block);

    // Reuse a shared decision boundary as an ancestry candidate. The same
    // forward result remains valid when the test lacks a local continuation.
    node.next.reset();
    node.decision.reset();
    std::vector<std::optional<WorkBlockId>> inherited(control.nodes.size());
    inherited[owner.value] = result;
    test::Check(SelectionDecisionJoin(graph, control, predicate, inherited) == result);
    // A shared decision can enter a test at a merge that already produced
    // the test's input. Its entry phi cannot also be its result.
    inherited[owner.value] = branch->block;
    test::Check(!SelectionDecisionJoin(graph, control, predicate, inherited));
  }
}
int main() {
  DecisionResultJoin();
  MemberObservations();
  Scoped();
  for (bool nullish : {false, true}) {
    for (bool nested : {false, true})
      for (bool copies : {false, true})
        for (bool split : {false, true})
          for (unsigned shift : {0, 7}) {
            const auto graph = Graph(1, copies, split, shift, false, false, nullish, nested);
            const auto plan = Plan(graph, 1);
            if (!shift) Tree(graph, plan);
          }
    Mutations(nullish);
    Scale(nullish);
  }
}
