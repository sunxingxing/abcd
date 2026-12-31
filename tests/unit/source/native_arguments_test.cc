// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/native_arguments.h"
#include "../../../src/source/generator_invocation_syntax.h"
#include "../../../src/source/cell_plan.h"
#include <cstdlib>
#include <iostream>
using namespace abcd;
using namespace abcd::source;
using namespace abcd::analysis;
namespace {
void Check(bool value){if(!value)std::abort();}
ValueProgram Make(std::uint32_t count) {
 ValueProgram g;g.arguments=ArgumentFrameFact{};g.arguments->frame.parameters=count;
 g.blocks.push_back({OpId{0},1,EdgeId{0},0});
 for(std::uint32_t i=0;i<count;++i){g.input.values.push_back(ValueId{i});g.values.push_back({EntryDefinition{ParameterEntry{i}},ValueKinds{},UseId{i}});g.uses.push_back({OpId{0},OperandRole::kArgument,ReadPurpose::kProtocol,ValueId{i}});}
 g.ops.push_back({ValueArgumentSnapshot{count},WorkBlockId{0},0,UseId{0},count,{},LanguageEffect::kAllocation,LanguageEffect::kNone,ExceptionalCompletion::kMayThrow,OriginId{0}});
 return g;
}
bool Proves(const ValueProgram& g){return std::holds_alternative<NativeArgumentsProof>(ProveNativeArguments(g,CallableKind::kFunction));}
void CheckGeneratorEntry(FunctionTree tree) {
  tree.callable = CallableKind::kGenerator;
  tree.generator_invocation_end = abc::CodeOffset{1};
  OriginalFlow flow{};
  flow.origins.push_back({});
  auto& op = flow.operations.emplace_back();
  op.life = ValueLife::kLive;
  op.intrinsic_expression = ExprId{0};
  op.normal = op.before_throw = LanguageEffect::kArgumentsRead | LanguageEffect::kAllocation;
  op.exceptional = ExceptionalCompletion::kMayThrow;
  const auto events = [&] {
    unsigned count = 0;
    VisitGeneratorEvents(tree, flow, [&](bool, bool effect, const auto&) {
      Check(effect);
      ++count;
    });
    return count;
  };
  Check(events() == 0);
  flow.origins[0].pc = abc::CodeOffset{1};
  Check(events() == 1);
  flow.origins[0].pc = abc::CodeOffset{0};
  auto& snapshot = std::get<ArgumentSnapshotExpr>(tree.expressions[0].expression);
  snapshot.form = ArgumentSnapshotForm::kExactFactory;
  Check(events() == 1);
  snapshot.form = ArgumentSnapshotForm::kNativeEntry;
  snapshot.owner.value = tree.owner.value + 1;
  Check(events() == 1);
  snapshot.owner = tree.owner;
  tree.strictness = Strictness::kSloppy;
  Check(events() == 1);
  tree.strictness = Strictness::kStrict;
  op.control.emplace();
  Check(events() == 1);
  op.control.reset();
  op.statement_kind = OriginalStatementKind::kReturn;
  Check(events() == 1);
  op.statement_kind.reset();
  op.exceptional = ExceptionalCompletion::kAlwaysThrow;
  Check(events() == 1);
  op.exceptional = ExceptionalCompletion::kMayThrow;
  op.normal = op.normal | LanguageEffect::kUserCode;
  Check(events() == 1);
  op.normal = op.before_throw;
  Check(events() == 0);
  op.intrinsic_expression = ExprId{1};
  Check(events() == 1);
}
void CheckReadPrefix() {
  auto g = Make(1);
  const auto read = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
  g.ops.insert(g.ops.begin(), {
      {ValueModuleRead{}, {0}, 0, {}, 0, ValueId{1}, LanguageEffect::kModuleRead,
       LanguageEffect::kModuleRead, ExceptionalCompletion::kMayThrow, {}},
      {ValueGuard{}, {0}, 1, {1}, 1, {}, LanguageEffect::kGuard, LanguageEffect::kGuard,
       ExceptionalCompletion::kMayThrow, {}},
      {ValueNamedRead{}, {0}, 2, {2}, 1, ValueId{2}, read, read, ExceptionalCompletion::kMayThrow, {}}});
  g.blocks[0].op_count = 4;
  g.ops.back().order = 3;
  g.uses[0].owner = OpId{3};
  g.uses.push_back({OpId{1}, OperandRole::kArgument, ReadPurpose::kOperand, ValueId{1}});
  g.uses.push_back({OpId{2}, OperandRole::kBase, ReadPurpose::kOperand, ValueId{1}});
  g.values.push_back({OpResult{OpId{0}, {}}, ValueKinds::Language(), {}});
  g.values.push_back({OpResult{OpId{2}, {}}, ValueKinds::Language(), {}});
  const auto prove = [&](const ValueProgram& graph) {
    return ProveNativeArguments(graph, CallableKind::kFunction, nullptr, SourceContract::kLanguageSourceV10);
  };
  Check(!Proves(g));
  Check(std::get<NativeArgumentsProof>(prove(g)).snapshot == OpId{3});
  auto wrong = g;
  wrong.ops[2].normal = read | LanguageEffect::kHeapWrite;
  wrong.ops[2].before_throw = wrong.ops[2].normal;
  Check(std::get<NativeArgumentsError>(prove(wrong)) == NativeArgumentsError::kEntry);
  wrong = g;
  std::get<ValueNamedRead>(wrong.ops[2].operation).lookup = PropertyLookup::kSuper;
  Check(std::get<NativeArgumentsError>(prove(wrong)) == NativeArgumentsError::kEntry);
  g.uses[0].operand = ValueId{2};
  Check(std::get<NativeArgumentsError>(prove(g)) == NativeArgumentsError::kParameter);
}
void CheckPrivatePrefix() {
 const auto environment=LanguageEffect::kEnvironmentRead;
 const auto store=environment|LanguageEffect::kLexicalWrite;
 const auto load=environment|LanguageEffect::kLexicalRead;
 auto graph=Make(1);
 graph.ops.insert(graph.ops.begin(), {
     {ValueEnvironmentPush{1,{}},{0},0,{},0,{},LanguageEffect::kAllocation,LanguageEffect::kAllocation,ExceptionalCompletion::kMayThrow,{}},
     {ValueLexicalStore{{{0},{0}}},{0},1,{1},1,{},store,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{}},
     {ValueLexicalLoad{{{0},{0}}},{0},2,{},0,ValueId{1},load,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{}}});
 graph.ops.back().order=3;
 graph.blocks[0].op_count=4;
 graph.uses[0].owner=OpId{3};
 graph.uses.push_back({OpId{1},OperandRole::kStoredValue,ReadPurpose::kOperand,ValueId{0}});
 graph.values.push_back({OpResult{OpId{2},{}},ValueKinds::Language(),{}});
 CellPlan cells;
 cells.allocations={{0}};
 cells.cells={{AllocatedCell{{0},{0}},0,2}};
 cells.operations={{},CellId{0},CellId{0},{}};
 cells.accesses={{{1},CellAccessKind::kStore},{{2},CellAccessKind::kLoad}};
 const auto prove=[](const ValueProgram& values,const CellPlan& storage){
  return ProveNativeArguments(values,CallableKind::kFunction,&storage);
 };
 Check(!Proves(graph));
 const auto proof=std::get<NativeArgumentsProof>(prove(graph,cells));
 Check(proof.snapshot==OpId{3} && proof.revision==graph.revision && proof.frame==*graph.arguments);
 auto split=graph;
 split.blocks[0].op_count=1;split.blocks[0].edge_count=1;
 split.blocks.push_back({OpId{1},3,EdgeId{1},0});
 split.edges.push_back({WorkBlockId{0},WorkBlockId{1},FlowEdgeKind::kFallthrough,0});
 for(std::size_t i=1;i<split.ops.size();++i){split.ops[i].block={1};--split.ops[i].order;}
 Check(std::holds_alternative<NativeArgumentsProof>(prove(split,cells)));
 auto wrong=cells;
 wrong.cells[0].storage=IncomingCell{{0},{0}};
 Check(std::get<NativeArgumentsError>(prove(graph,wrong))==NativeArgumentsError::kEntry);
 wrong=cells;wrong.operations[1].reset();
 Check(std::get<NativeArgumentsError>(prove(graph,wrong))==NativeArgumentsError::kEntry);
 auto changed=graph;
 changed.ops[1].normal=store|LanguageEffect::kUserCode;
 Check(std::get<NativeArgumentsError>(prove(changed,cells))==NativeArgumentsError::kEntry);
 changed=graph;changed.ops[2].exceptional=ExceptionalCompletion::kMayThrow;
 Check(std::get<NativeArgumentsError>(prove(changed,cells))==NativeArgumentsError::kEntry);
 changed=graph;changed.uses[0].operand=ValueId{1};
 Check(std::get<NativeArgumentsError>(prove(changed,cells))==NativeArgumentsError::kParameter);
}
}
int main(){
 CheckReadPrefix();
 CheckPrivatePrefix();
 {
  FunctionTree tree{};tree.identity.contract=SourceContract::kLanguageSourceV6;
  tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  tree.origins={OriginalSite{{0},{0}}};
  tree.expressions={{{ArgumentSnapshotExpr{tree.owner,{0,0},ArgumentSnapshotForm::kNativeEntry}},{0}}};
  tree.statements={{{BlockStmt{{1},0,1}},{0}},{{ReturnStmt{ExprId{0}}},{0}}};tree.children={{1}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  CheckGeneratorEntry(tree);
  auto wrong=tree;wrong.strictness=Strictness::kSloppy;Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(wrong)));
  wrong=tree;wrong.callable=CallableKind::kArrow;Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(wrong)));
  wrong=tree;wrong.identity.contract=SourceContract::kLanguageSourceV5;Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(wrong)));
  wrong=tree;std::get<ArgumentSnapshotExpr>(wrong.expressions[0].expression).owner.value=1;Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(wrong)));
 }

 {
  auto copy=Make(1);copy.uses.push_back({OpId{0},OperandRole::kInput,ReadPurpose::kOperand,ValueId{0}});
  copy.ops.insert(copy.ops.begin(),ValueOp{ValueCopy{},WorkBlockId{0},0,UseId{1},1,ValueId{1},LanguageEffect::kNone,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,OriginId{0}});
  copy.values.push_back({OpResult{OpId{0},{}},ValueKinds{},UseId{0}});copy.uses[0].owner=OpId{1};copy.uses[0].operand=ValueId{1};copy.blocks[0].op_count=2;
  Check(Proves(copy));
  auto split=copy;split.blocks[0].op_count=1;split.blocks[0].edge_count=1;split.blocks.push_back({OpId{1},1,EdgeId{1},0});split.edges.push_back({WorkBlockId{0},WorkBlockId{1},FlowEdgeKind::kFallthrough,0});split.ops[1].block=WorkBlockId{1};Check(Proves(split));
  split.edges.push_back({WorkBlockId{1},WorkBlockId{0},FlowEdgeKind::kFallthrough,0});split.blocks[1].edge_count=1;Check(!Proves(split));
  auto wrong=copy;wrong.arguments.reset();Check(!Proves(wrong));
 }
 {
  FunctionTree shadow{};shadow.names={u"arguments"};shadow.symbols={{{0},{0},BindingKind::kCapture,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  bool refused=false;try{VerifyNativeArgumentsNames(shadow);}catch(TreeStructureError error){refused=error==TreeStructureError::kBinding;}Check(refused);
 }
 Check(NativeArguments(SourceContract::kLanguageSourceV6));Check(!NativeArguments(SourceContract::kLanguageSourceV5));
 for(auto count:{0U,200U,201U,400U,800U}){
  auto g=Make(count);auto p=ProveNativeArguments(g,CallableKind::kFunction);Check(std::holds_alternative<NativeArgumentsProof>(p));
  const auto& proof=std::get<NativeArgumentsProof>(p);Check(proof.snapshot==OpId{0} && proof.revision==g.revision && proof.frame==*g.arguments);
  Check(std::get<NativeArgumentsError>(ProveNativeArguments(g,CallableKind::kArrow))==NativeArgumentsError::kOwner);
  if(count){auto wrong=g;wrong.uses[0].operand=analysis::IntegerLiteral{1};Check(!Proves(wrong));wrong=g;std::get<ParameterEntry>(std::get<EntryDefinition>(wrong.values[0].origin)).index=count;Check(!Proves(wrong));}
  auto late=g;late.ops.insert(late.ops.begin(),ValueOp{ValueGlobalRead{},WorkBlockId{0},0,UseId{0},0,{},LanguageEffect::kGlobalAccess,LanguageEffect::kGlobalAccess,ExceptionalCompletion::kMayThrow,OriginId{0}});++late.blocks[0].op_count;Check(!Proves(late));
  if(count){auto projected=g;projected.input.values.clear();Check(!Proves(projected));}
  auto twice=g;twice.ops.push_back(g.ops[0]);++twice.blocks[0].op_count;Check(!Proves(twice));
  // Exact work and storage frontiers, not a guessed minimum grant.
 }
 std::cout<<"native arguments: mutations, 200/201/400/800 passed\n";
}
