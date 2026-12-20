// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../support/source/numbered_name.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/selection_predicate.h"
#include "../../../src/source/function_values.h"
#include "../../support/analysis/pure_control_oracle.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/source_variables.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/function_abi.h"
#include "../../../src/source/tree_globals.h"
#include "abcd/source/tree_printer.h"
#include <sstream>

#include <cstdlib>
#include <type_traits>
#include <utility>
#include <iostream>
#include <source_location>
#include <nlohmann/json.hpp>
#include <algorithm>
#include "../../../src/source/recovery_flow.h"
#include "../../../src/source/recovery_projection.h"
#include "../../../src/source/flow_kinds.h"
#include "../../../src/source/live_bindings.h"
#include "../../../src/source/point_binding_index.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/value_rewrite.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "abcd/analysis/exception_locals.h"
#include "../../support/analysis/ssa_fixture.h"
#include "../../support/source/preserved_completions.h"

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool condition, const std::source_location& at = std::source_location::current()) {
  if (!condition) { std::cerr << "function tree check " << at.line() << '\n'; std::abort(); }
}
void ForestAndFlowStorage() {
  ExpressionForest forest;
  forest.operations.resize(64);
  Check(!forest.Initialization({63}) && !forest.Initializer({63}));
  Check(!forest.initializers.capacity() && !forest.initializations.capacity());
  forest.SetInitializer({63}, PropertyId{0});
  Check(forest.Initializer({63}) == PropertyId{0} && !forest.Initializer({0}));
  Check(!forest.initializations.capacity());
  forest.SetInitialization({62}, SymbolId{0});
  forest.SetInitialization({0}, SymbolId{7});
  Check(forest.Initialization({0}) == SymbolId{7} &&
        forest.Initialization({62}) == SymbolId{0} && !forest.Initialization({63}));

  TreeFlow flow;
  PackColumns(ColumnSize{flow.statements, 3}, ColumnSize{flow.snapshots, 4},
              ColumnSize{flow.controls, 0});
  flow.statements[2] = StmtId{0};
  flow.snapshots[3] = SymbolId{6};
  auto copy = flow;
  auto retained = std::move(flow.statements);
  flow = {};
  retained[2] = StmtId{2};
  Check(copy.statements[2] == StmtId{0} && copy.snapshots[3] == SymbolId{6});
  copy = {};
  Check(retained[2] == StmtId{2} && !retained[0]);
}
class Fixture {
 public:
  Fixture() {
    graph.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},
                            analysis::ValueKinds::Language(), {}});
    graph.values.push_back({analysis::EntryDefinition{analysis::ReceiverEntry{}},
                            analysis::ValueKinds::Language(), {}});
  }
  analysis::OpId Add(std::uint32_t block, std::uint32_t order, std::uint32_t pc,
      analysis::ValueOperation operation, bool result,
      std::initializer_list<std::pair<analysis::OperandRole, analysis::ValueOperand>> operands,
      analysis::LanguageEffect effects = analysis::LanguageEffect::kNone) {
    return Add(block, order, pc, operation, result, std::span(operands.begin(), operands.size()), effects);
  }
  analysis::OpId Add(std::uint32_t block, std::uint32_t order, std::uint32_t pc,
      analysis::ValueOperation operation, bool result,
      std::span<const std::pair<analysis::OperandRole, analysis::ValueOperand>> operands,
      analysis::LanguageEffect effects = analysis::LanguageEffect::kNone) {
    const analysis::OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<analysis::ValueId> value;
    if (result) {
      value = analysis::ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({analysis::OpResult{id}, analysis::ValueKinds::Language(), {}});
    }
    graph.origins.push_back({{id.value}, {pc}, {}});
    graph.ops.push_back({operation, {block}, order,
        {static_cast<std::uint32_t>(graph.uses.size())}, static_cast<std::uint32_t>(operands.size()),
        value, effects, effects, effects == analysis::LanguageEffect::kNone
            ? analysis::ExceptionalCompletion::kImpossible : analysis::ExceptionalCompletion::kMayThrow,
        {id.value}});
    for (const auto& [role, operand] : operands) {
      const analysis::UseId use{static_cast<std::uint32_t>(graph.uses.size())};
      analysis::OperandUse occurrence{id, role, analysis::ReadPurpose::kOperand, operand, {}, {}, {}, {}};
      if (const auto* input = std::get_if<analysis::ValueId>(&operand)) {
        auto& definition = graph.values[input->value];
        occurrence.next = definition.first_use;
        if (occurrence.next) graph.uses[occurrence.next->value].previous = use;
        definition.first_use = use;
      }
      graph.uses.push_back(occurrence);
    }
    if (std::holds_alternative<analysis::ValueNamedRead>(operation) ||
        std::holds_alternative<analysis::ValueGlobalRead>(operation) ||
        std::holds_alternative<analysis::ValueNamedWrite>(operation))
      constants.emplace_back(NameId{1});
    else constants.emplace_back(std::monostate{});
    return id;
  }
  FunctionSyntax Syntax() const {
    FunctionSyntax syntax{};
    syntax.owner = {3};
    syntax.identity = identity;
    syntax.callable = callable;
    syntax.strictness = Strictness::kStrict;
    syntax.names = {u"params", u"pathStack"};
    syntax.parameters.push_back({NameId{0}, NameEvidence::kDebugRange});
    syntax.modules = modules;
    return syntax;
  }
  std::variant<ConstructedFunction, FunctionTreeFailure> Build(
      ) const {
    auto control = BuildControlPlan(graph);
    auto evaluation = BuildEvaluationPlan(graph);
    Check(std::holds_alternative<ControlPlan>(control));
    Check(std::holds_alternative<EvaluationPlan>(evaluation));
    auto built = BuildFunctionTree(graph, std::get<ControlPlan>(control),
        std::get<EvaluationPlan>(evaluation), Syntax(), {constants, 2, 0, {}});
    if (const auto* result = std::get_if<ConstructedFunction>(&built)) {
      Check(result->flow.has_value());
      Check(result->flow->value_revision == result->tree.value_revision);
      Check(result->flow->cfg_revision == result->tree.cfg_revision);
      Check(result->flow->expressions.size() == graph.ops.size());
      // Retention must preserve the actual correspondence, not just revisions.
      // Fresh recomputation is a test oracle only; production reuses the proof.
      const auto fresh = std::get<TreeFlow>(VerifyTreeFlow(graph,
          std::get<ControlPlan>(control), std::get<EvaluationPlan>(evaluation), result->tree));
      Check(result->flow->expressions == fresh.expressions);
      Check(result->flow->statements == fresh.statements);
      Check(result->flow->snapshots == fresh.snapshots);
      Check(result->flow->phis == fresh.phis);
      Check(result->flow->cells == fresh.cells);
    }
    return built;
  }
  std::variant<TreeSemantics, TreeSemanticError> Verify(
      const FunctionTree& tree) const {
    auto control = BuildControlPlan(graph);
    auto evaluation = BuildEvaluationPlan(graph);
    Check(std::holds_alternative<ControlPlan>(control));
    Check(std::holds_alternative<EvaluationPlan>(evaluation));
    return VerifyTreeSemantics(graph, std::get<ControlPlan>(control),
        std::get<EvaluationPlan>(evaluation), tree, {constants, 2, 0, {}});
  }
  static void ReverseSyntax(FunctionTree& tree) {
    const auto expression=[&](ExprId id){return ExprId{static_cast<unsigned>(tree.expressions.size()-1-id.value)};};
    const auto statement=[&](StmtId id){return StmtId{static_cast<unsigned>(tree.statements.size()-1-id.value)};};
    for(auto& node:tree.expressions)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,UnaryExpr>)value.operand=expression(value.operand);
      else if constexpr(std::is_same_v<T,BinaryExpr>||std::is_same_v<T,SequenceExpr>||std::is_same_v<T,LogicalExpr>) {
        value.left=expression(value.left);value.right=expression(value.right);
      } else if constexpr(std::is_same_v<T,AssignmentExpr>)value.value=expression(value.value);
      else if constexpr(std::is_same_v<T,CallExpr>)value.callee=expression(value.callee);
      else if constexpr(std::is_same_v<T,ConditionalExpr>) {
        value.condition=expression(value.condition);value.consequent=expression(value.consequent);value.alternate=expression(value.alternate);
      } else Check((std::is_same_v<T,TreeLiteral>||std::is_same_v<T,SymbolExpr>||std::is_same_v<T,EmptyArrayExpr>||std::is_same_v<T,UpdateExpr>));
    },node.expression);
    for(auto& node:tree.statements)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,DeclarationStmt>) {if(value.initializer)value.initializer=expression(*value.initializer);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)value.expression=expression(value.expression);
      else if constexpr(std::is_same_v<T,ReturnStmt>) {if(value.value)value.value=expression(*value.value);}
      else if constexpr(std::is_same_v<T,IfStmt>) {
        value.condition=expression(value.condition);value.consequent=statement(value.consequent);
        if(value.alternate)value.alternate=statement(*value.alternate);
      } else if constexpr(std::is_same_v<T,TryStmt>) {
        value.body=statement(value.body);
        if(value.handler)value.handler->body=statement(value.handler->body);
        if(value.finalizer)value.finalizer=statement(*value.finalizer);
      } else if constexpr(std::is_same_v<T,LoopStmt>)value.body=statement(value.body);
      else if constexpr(std::is_same_v<T,BreakStmt>||std::is_same_v<T,ContinueStmt>)value.target=statement(value.target);
      else Check((std::is_same_v<T,BlockStmt>||std::is_same_v<T,DebuggerStmt>));
    },node.statement);
    for(auto& op:tree.operations)std::visit([&](auto& id) {
      using T=std::decay_t<decltype(id)>;
      if constexpr(std::is_same_v<T,ExprId>)id=expression(id);
      else if constexpr(std::is_same_v<T,StmtId>)id=statement(id);
    },op.node);
    for(auto& child:tree.children)child=statement(child);
    for(auto& argument:tree.arguments)argument=expression(argument);
    for(auto& anchor:tree.anchors)if(auto* boundary=std::get_if<BlockBoundary>(&anchor.position))boundary->block=statement(boundary->block);
    tree.body=statement(tree.body);
    std::reverse(tree.expressions.begin(),tree.expressions.end());std::reverse(tree.statements.begin(),tree.statements.end());
  }
  void ReverseArenas(ConstructedFunction& built) const {
    auto& tree=built.tree;ReverseSyntax(tree);
    // Any canonical AST mutation replaces correspondence at the real boundary;
    // the old annotation is never reused by a layout-variation fixture.
    auto checked=Verify(tree);Check(std::holds_alternative<TreeSemantics>(checked));
    auto semantics=std::get<TreeSemantics>(std::move(checked));
    built.flow=std::move(semantics.flow);
  }
  CallableKind callable=CallableKind::kMethod;
  RouteInputIdentity identity;
  std::vector<ModuleSyntax> modules;
  analysis::ValueProgram graph;
  std::vector<ExpressionConstant> constants;
};
// Cause evidence must survive both importers and the independent rewrite
// checker. Dead input slots retain no executable resource-failure assertion.
void ResourceCauseImports(abc::ProfileId profile,bool unreachable,std::initializer_list<std::uint8_t> allocation) {
  using namespace analysis;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  std::vector<std::uint8_t> bytes;
  if(unreachable)bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
  bytes.insert(bytes.end(),allocation);
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDTRUE),
      op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0,op(abc::Opcode::kPOPLEXENV),op(abc::Opcode::kRETURNUNDEFINED)});
  const auto body=test::Body(bytes);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,1,{}));
  const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,profile,frame.registers));
  const auto proof=std::get<SemanticProof>(VerifySemanticSource(body,semantic,frame.registers,frame.first_parameter.value));
  const auto graph=std::get<ValueProgram>(ImportNormalValues(body,semantic,proof,frame));
  Check(!VerifyImportedValues(graph,semantic,proof,frame));
  const auto cells=std::get<CellEvaluation>(BuildCellEvaluation(graph));
  Check(cells.environments!=nullptr);
  const auto& environment=*cells.environments;
  Check(environment.normal_after.size()==graph.ops.size());
  std::vector<ValueId> identities;for(unsigned i=0;i<graph.values.size();++i)identities.push_back({i});
  Check(std::holds_alternative<ValueRewriteProof>(VerifyValueRewrite(graph,graph,identities)));
  unsigned allocations=0;
  for(unsigned i=0;i<semantic.instructions.size();++i) {
    const auto& instruction=semantic.instructions[i];
    if(!std::holds_alternative<PushEnvironment>(instruction.operation))continue;
    ++allocations;Check(instruction.effects.exception_cause==ExceptionCause::kResourceExhaustion);
    const auto site=*graph.input.sites[i];
    const auto expected=unreachable?ExceptionCause::kUnclassified:ExceptionCause::kResourceExhaustion;
    Check(graph.ops[site.value].exception_cause==expected);
    auto changed=graph;changed.ops[site.value].exception_cause=unreachable?ExceptionCause::kResourceExhaustion:ExceptionCause::kUnclassified;
    Check(VerifyImportedValues(changed,semantic,proof,frame).has_value());
    Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph,changed,identities))==ValueRewriteError::kEffect);
    Check(environment.normal_after[site.value].has_value()!=unreachable);
    if(!unreachable) {
      Check(environment.normal_after[site.value]!=environment.flow.before[site.value]);
      const auto allocated=std::get<EnvironmentId>(*environment.normal_after[site.value]);
      Check(environment.flow.environments.Find(allocated)->parent==*environment.flow.before[site.value]);
      auto wrong=std::get<ValueEnvironments>(BuildValueEnvironments(graph));
      wrong.normal_after[site.value]=wrong.flow.before[site.value];
      auto stale=cells;stale.environments=std::make_shared<ValueEnvironments>(std::move(wrong));
      Check(std::holds_alternative<CellEvaluationError>(VerifyCellEvaluation(graph,stale)));
    }
  }
  for(unsigned i=0;i<graph.ops.size();++i)if(std::holds_alternative<ValueEnvironmentPop>(graph.ops[i].operation)) {
    Check(environment.normal_after[i]==std::optional<EnvironmentRef>{CapturedDepth{0}});
    Check(environment.normal_after[i]!=environment.flow.before[i]);
    auto wrong=std::get<ValueEnvironments>(BuildValueEnvironments(graph));
    wrong.normal_after[i]=wrong.flow.before[i];
    auto stale=cells;stale.environments=std::make_shared<ValueEnvironments>(std::move(wrong));
    Check(std::holds_alternative<CellEvaluationError>(VerifyCellEvaluation(graph,stale)));
  }
  auto missing=cells;missing.environments.reset();
  Check(std::get<CellEvaluationError>(VerifyCellEvaluation(graph,missing))==CellEvaluationError::kEnvironment);
  Check(allocations==1);
}
// Decoded stores verify the declaration/assignment publication boundary. Their
// source commit identity must survive register copies and independent arenas.
void OriginalBindingStores(abc::ProfileId profile,unsigned count,unsigned copies,bool reverse,bool lexical) {
  using namespace analysis;
  const auto opcode=[](abc::Opcode op){return static_cast<std::uint8_t>(op);};
  std::vector<std::uint8_t> bytes;
  for(unsigned i=0;i<count;++i) {
    if(lexical)bytes.insert(bytes.end(),{opcode(abc::Opcode::kNEWLEXENV_IMM8),1});
    bytes.push_back(opcode(i%2?abc::Opcode::kLDFALSE:abc::Opcode::kLDTRUE));
    for(unsigned copy=0;copy<copies;++copy)
      bytes.insert(bytes.end(),{opcode(abc::Opcode::kSTA_V8),0,opcode(abc::Opcode::kLDA_V8),0});
    bytes.insert(bytes.end(),{opcode(lexical?abc::Opcode::kSTLEXVAR_IMM4_IMM4:abc::Opcode::kSTMODULEVAR_IMM8),0});
    if(lexical)bytes.insert(bytes.end(),{opcode(abc::Opcode::kLDLEXVAR_IMM4_IMM4),0,opcode(abc::Opcode::kPOPLEXENV)});
  }
  bytes.push_back(opcode(abc::Opcode::kRETURNUNDEFINED));
  const auto body=test::Body(bytes);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,1,{false,false,false,false}));
  Fixture f;f.callable=CallableKind::kFunction;f.identity.profile=profile;
  const auto input=std::get<FunctionInput>(FunctionInput::Build(f.identity,{300},{100},body,frame,InputCaptureMode::kClosed));
  f.graph=std::get<FunctionValues>(BuildFunctionValues(input,body,frame)).graph;
  if(!lexical)f.modules={ModuleSyntax{{{7},{0}},{1},ModuleAccess::kMutable,NameEvidence::kMetadata,true}};
  f.constants.resize(f.graph.ops.size());std::vector<OpId> stores;
  for(unsigned i=0;i<f.graph.ops.size();++i)
    if(const auto* store=std::get_if<ValueModuleWrite>(&f.graph.ops[i].operation)) {
      f.constants[i]=ModuleStoreConstant{store->slot,{{7},{0}},stores.empty()};stores.push_back({i});
    } else if(std::holds_alternative<ValueLexicalStore>(f.graph.ops[i].operation))stores.push_back({i});
  auto built=std::get<ConstructedFunction>(f.Build());if(reverse)f.ReverseArenas(built);
  const auto& tree=built.tree;const auto& original=*built.flow->original;
  Check(stores.size()==count&&original.declarations.size()==tree.statements.size());
  unsigned ordinal=0;
  for(const auto store:stores) {
    const OriginalSourceDefinition* definition=nullptr;
    if(ordinal++==0&&!lexical) {
      const auto site=*built.flow->statements[store.value];
      definition=original.declarations.Find(site);Check(definition);
      const auto& declaration=std::get<DeclarationStmt>(tree.statements[site.value].statement);
      Check(definition->binding==declaration.symbol&&definition->input==declaration.initializer);
    } else {
      const auto site=*built.flow->expressions[store.value];
      definition=original.definitions.Find(site);Check(definition);
      const auto& assignment=std::get<AssignmentExpr>(tree.expressions[site.value].expression);
      Check(definition->binding==std::get<SymbolTarget>(assignment.target).symbol&&definition->input==assignment.value);
    }
    const auto& saved=std::get<OriginalSavedDefinition>(definition->origin);
    Check(std::get<OpId>(saved.placement)==store);
    const auto& expected=f.graph.uses[f.graph.ops[store.value].first_use.value].operand;
    std::visit([&](const auto& value) {
      using T=std::decay_t<decltype(value)>;
      const auto* actual=std::get_if<T>(&expected);Check(actual!=nullptr);
      if constexpr(std::is_same_v<T,SpecialValue>)Check(value==*actual);
      else Check(value.value==actual->value);
    },saved.operand);
    Check(OriginalDefinitionKinds(original,*definition).IsBoolean());
  }
  auto wrong=original;wrong.declarations=OriginalDefinitions<StmtId>(tree.statements.size()-1);
  Check(std::get<TreeStructureError>(PrepareSourceVariables(tree,&wrong))==TreeStructureError::kOwnership);
  const auto recovered=PrepareSourceVariables(tree,&original);
  Check(std::holds_alternative<SourceVariables>(recovered));
  if(count>=200)std::cout<<"raw stores lexical="<<lexical<<" count="<<count<<" reverse="<<reverse
      <<" operations="<<f.graph.ops.size()<<" values="<<f.graph.values.size()<<" definitions="<<stores.size()
      <<" expressions="<<tree.expressions.size()<<" statements="<<tree.statements.size()<<'\n';
}
struct FlowConstructionCost {std::uint64_t work,bytes;auto operator<=>(const FlowConstructionCost&) const = default;};
FlowConstructionCost OriginalStorePhases(abc::ProfileId profile,bool lexical,unsigned copies,unsigned count=3,bool reverse=false,bool split=false,unsigned slots=1) {
  using namespace analysis;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  std::vector<std::uint8_t> bytes;
  if(lexical)bytes.insert(bytes.end(),{op(abc::Opcode::kNEWLEXENV_IMM8),static_cast<std::uint8_t>(slots)});
  for(unsigned i=0;i<count;++i) {
    bytes.push_back(op(i%2?abc::Opcode::kLDFALSE:abc::Opcode::kLDTRUE));
    for(unsigned n=0;n<copies;++n)bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kLDA_V8),0});
    if(split) {
      constexpr std::uint8_t kJumpWidth=2; // Pinned JMP_IMM8 opcode and displacement.
      bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),kJumpWidth});
    }
    // IMM4 pair stores level in the low nibble and slot in the high nibble.
    bytes.insert(bytes.end(),{op(lexical?abc::Opcode::kSTLEXVAR_IMM4_IMM4:abc::Opcode::kSTMODULEVAR_IMM8),
        static_cast<std::uint8_t>(lexical?(i%slots)<<4:0)});
  }
  if(lexical)bytes.push_back(op(abc::Opcode::kPOPLEXENV));
  bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
  const auto body=test::Body(bytes);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,1,{}));
  const auto raw=std::get<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers));
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(raw,frame.registers));
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(raw));
  std::vector<EntryValueFact> entries;
  for(unsigned i=0;i<ssa.Values().size();++i)if(std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))entries.push_back({{i},ValueKinds::Language()});

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw,ssa,entries,PendingExceptionValues::kLanguage));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(raw,ssa,env,values));
  const PhasedValueInput input{raw,ssa,env,values,proof,frame};
  const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));
  const ExceptionTreeInput context{body,input,regions,control};
  FunctionSyntax syntax{};syntax.identity.profile=profile;syntax.owner={3};syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.parameters.resize(1);syntax.names={u"stored"};
  if(!lexical)syntax.modules={ModuleSyntax{{{7},{0}},{0},ModuleAccess::kMutable,NameEvidence::kMetadata,true}};
  std::vector<ExpressionConstant> constants(graph.ops.size());std::vector<OpId> stores;
  for(unsigned i=0;i<graph.ops.size();++i)
    if(const auto* store=std::get_if<ValueModuleWrite>(&graph.ops[i].operation)) {
      constants[i]=ModuleStoreConstant{store->slot,{{7},{0}},stores.empty()};stores.push_back({i});
    } else if(std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation))stores.push_back({i});
  auto draft=std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,context,evaluation,syntax,{constants,1}));
  if(reverse) {
    Fixture::ReverseSyntax(draft.tree);
    auto checked=VerifyExceptionTreeSemantics(graph,context,evaluation,draft.tree,{constants,1});
    Check(std::holds_alternative<TreeSemantics>(checked));draft.flow=std::get<TreeSemantics>(std::move(checked)).flow;
  }
  const auto& tree=draft.tree;const auto& original=*draft.flow->original;
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(tree,&original));const auto& p=recovered.bindings;
  LegacyFlowProjection projection{p.aliases,p.literals,p.replacements,p.omitted,p.evaluations,p.normal_stores,p.statements,{},p.storage,p.undefined_stores,p.declaration_values,p.declaration_completions};
  projection.original=&original;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  Check(stores.size()==count&&flow.original_actions.size()==original.operations.size());
  if(lexical) {
    Check(original.cells&&original.cells->bindings.size()==slots);
    const auto activation=original.cells->bindings.front().activation;Check(activation.has_value());
    std::vector<StmtId> declarations;
    for(const auto& cell:original.cells->bindings) {
      Check(cell.activation==activation&&cell.declaration.has_value());
      Check(std::find(declarations.begin(),declarations.end(),*cell.declaration)==declarations.end());
      declarations.push_back(*cell.declaration);
    }
  }
  const auto normal=[&](FlowPoint from,FlowPoint to) {
    for(auto edge=flow.events[from.value].outgoing;edge;edge=flow.edges[*edge].outgoing)
      if(flow.edges[*edge].completion==FlowCompletion::kNormal&&flow.edges[*edge].to==to)return true;
    return false;
  };
  for(const auto store:stores) {
    Check(original.operations[store.value].write.has_value());
    if(lexical) {
      Check(original.cells.has_value());
      const auto& raw=original.cells->references[store.value];Check(raw.has_value());
      Check(raw->kind==CellAccessKind::kStore);
      const auto& cell=original.cells->bindings[raw->cell.value];
      Check(std::holds_alternative<EnvironmentId>(cell.storage.environment)&&cell.declaration.has_value());
      Check(std::get<DeclarationStmt>(tree.statements[cell.declaration->value].statement).symbol==cell.binding);
      Check(tree.symbols[cell.binding.value].scope==cell.scope);
      const auto* reference=FindFlowOriginalCellReference(flow,store);Check(reference);
      Check(reference->binding==cell.binding&&reference->kind==FlowReferenceKind::kWrite);
    } else Check(!original.cells);
    const auto& action=flow.original_actions[store.value];Check(action.has_value());
    const auto before=FindOriginalPhase(flow,graph.ops[store.value].block,ExceptionPhase::kBefore,store);Check(before.has_value());
    Check(before==action->before);
    bool native=false;
    for(const auto& definition:flow.definitions)if(definition.original&&definition.WriteSite()==original.operations[store.value].write) {
      native=true;Check(action->normal&&normal(definition.point,*action->normal));
      Check(action->before!=flow.expressions[definition.value->value]);
      if(!lexical&&definition.kind==FlowDefinitionKind::kInitializer)Check(action->before==definition.point);
      else Check(action->before!=definition.point&&normal(action->before,definition.point));
    }
    Check(native);
    bool committed=false;
    for(unsigned i=0;i<original.phases.size();++i)if(original.phases[i].operation==store&&original.phases[i].phase==ExceptionPhase::kCommit) {
      Check(FindOriginalPhase(flow,WorkBlockId{i},ExceptionPhase::kCommit,store)==action->normal);committed=true;
    }
    Check(committed);
  }
  if(count==3) {
    auto missing=original;missing.operations[stores.front().value].write.reset();
    auto incomplete=projection;incomplete.original=&missing;
    const auto gap=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,incomplete));
    Check(!gap.original_actions[stores.front().value]);
    Check(!FindOriginalPhase(gap,graph.ops[stores.front().value].block,ExceptionPhase::kBefore,stores.front()));
    Check(std::holds_alternative<RecoveryFlow>(BuildRecoveryFlow(tree,projection)));
    auto plain=projection;plain.original=nullptr;
    const auto reused=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,plain,flow));
    Check(reused.original_actions.empty()&&reused.original_actions.capacity()==0);
    Check(reused.original_cell_references.empty()&&reused.original_cell_references.capacity()==0);
  }
  if(count>=200)std::cout<<"store phases count="<<count<<" lexical="<<lexical<<" reverse="<<reverse
      <<" operations="<<graph.ops.size()<<" phases="<<original.phases.size()<<" events="<<flow.events.size()
      <<" definitions="<<flow.definitions.size()<<" work="<<(flow.events.size() + flow.edges.size())<<" bytes="<<(flow.events.capacity()*sizeof(flow.events[0]) + flow.edges.capacity()*sizeof(flow.edges[0]))<<'\n';
  return {(flow.events.size() + flow.edges.size()),(flow.events.capacity()*sizeof(flow.events[0]) + flow.edges.capacity()*sizeof(flow.edges[0]))};
}
// Trusted value-IR fixtures exercise staging publication, not decoded VM
// arithmetic equivalence. A staging save cannot publish the conversion write.
void OriginalNumericStages() {
  using namespace analysis;
  for(auto operation:{UnaryOperator::kToNumeric,UnaryOperator::kIncrement,UnaryOperator::kDecrement})for(bool reverse:{false,true}) {
    Fixture fixture;fixture.callable=CallableKind::kFunction;fixture.identity.contract=SourceContract::kLanguageSourceV5;
    const auto number=fixture.Add(0,0,0,ValueUnary{operation},true,{{OperandRole::kInput,ValueId{0}}},LanguageEffect::kUserCode);
    fixture.Add(0,1,1,ValueReturn{},false,{{OperandRole::kReturnValue,*fixture.graph.ops[number.value].result}});
    fixture.graph.blocks={{{0},2,{0},0}};
    auto constructed=fixture.Build();Check(std::holds_alternative<ConstructedFunction>(constructed));
    auto built=std::get<ConstructedFunction>(std::move(constructed));if(reverse)fixture.ReverseArenas(built);
    const auto& original=*built.flow->original;Check(!original.operations[number.value].write);
    bool staged=false;
    for(std::uint32_t i=0;i<original.definitions.size();++i)
    if(const auto* definition=original.definitions.Find(ExprId{i}))
      if(const auto* saved=std::get_if<OriginalSavedDefinition>(&definition->origin);saved)
        if(const auto* placement=std::get_if<OpId>(&saved->placement);placement&&*placement==number)staged=true;
    Check(staged);
  }
}
void OriginalStoreCalls(abc::ProfileId profile,bool reverse,bool split,bool reallocated,bool emit) {
  using namespace analysis;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  const std::uint8_t locals=reallocated?2:1;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kNEWLEXENV_IMM8),1,op(abc::Opcode::kLDTRUE),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0};
  const auto start=static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),locals,op(abc::Opcode::kCALLARG0_IMM8),0});
  if(split) {
    constexpr std::uint8_t kJumpWidth=2;
    bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),kJumpWidth});
  }
  bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
  const auto end=static_cast<unsigned>(bytes.size());
  const std::initializer_list<std::uint8_t> returned{op(abc::Opcode::kLDLEXVAR_IMM4_IMM4),0,op(abc::Opcode::kPOPLEXENV),op(abc::Opcode::kRETURN)};
  bytes.insert(bytes.end(),returned);const auto handler=static_cast<unsigned>(bytes.size());bytes.insert(bytes.end(),returned);
  auto body=test::Body(bytes);abc::TryRegion region;region.offset={start};region.length=end-start;region.handler_count=1;
  body.tries.push_back(region);abc::CatchHandler caught;caught.offset={handler};caught.length=bytes.size()-handler;body.handlers.push_back(caught);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals,1,{}));
  const auto raw=std::get<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers));
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(raw,frame.registers));
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(raw));
  const auto lexical=std::get<ExceptionLocals>(ProveExceptionLocals(raw,env));
  std::vector<EntryValueFact> entries;
  for(unsigned i=0;i<ssa.Values().size();++i)if(std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))entries.push_back({{i},ValueKinds::Language()});

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw,ssa,entries,
      PendingExceptionValues::kLanguage,lexical.loads,{},CallResultValues::kLanguage));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(raw,ssa,env,values));
  const PhasedValueInput input{raw,ssa,env,values,proof,frame};const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));const ExceptionTreeInput context{body,input,regions,control};
  FunctionSyntax syntax{};syntax.identity.profile=profile;syntax.owner={3};syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.parameters.resize(1);std::vector<ExpressionConstant> constants(graph.ops.size());
  auto draft=std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,context,evaluation,syntax,{constants,0}));
  if(reverse) {
    Fixture::ReverseSyntax(draft.tree);auto checked=VerifyExceptionTreeSemantics(graph,context,evaluation,draft.tree,{constants,0});
    Check(std::holds_alternative<TreeSemantics>(checked));draft.flow=std::get<TreeSemantics>(std::move(checked)).flow;
  }
  const auto& tree=draft.tree;const auto& original=*draft.flow->original;
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(tree,&original));const auto& p=recovered.bindings;
  LegacyFlowProjection projection{p.aliases,p.literals,p.replacements,p.omitted,p.evaluations,p.normal_stores,p.statements,{},p.storage,p.undefined_stores,p.declaration_values,p.declaration_completions};
  projection.original=&original;const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  unsigned calls=0;
  for(unsigned i=0;i<original.exceptional_exits.size();++i) {
    const auto& exit=original.exceptional_exits[i];const auto& action=flow.original_actions[exit.op.value];
    // Scope allocation is still an explicit raw-action gap. This independent
    // call/store test certifies the call route, not allocation correspondence.
    if(!std::holds_alternative<ValueInvoke>(graph.ops[exit.op.value].operation))continue;
    ++calls;
    Check(action&&flow.original_exceptions[i]);
    const auto& route=std::get<FlowOriginalException>(*flow.original_exceptions[i]);
    Check(route.before==action->before);
    Check(route.thrown==action->exceptions.thrown);
  }
  Check(calls==1);
  Check(original.cells.has_value());
  unsigned loads=0,physical_loads=0;
  for(unsigned i=0;i<original.cells->references.size();++i) {
    const auto& raw=original.cells->references[i];if(!raw||raw->kind!=CellAccessKind::kLoad)continue;
    ++loads;const OpId operation{i};
    Check(original.operations[i].intrinsic_expression==raw->expression);
    const auto* reference=FindFlowOriginalCellReference(flow,operation);
    if(!reference){Check(!flow.original_actions[i]);continue;}
    ++physical_loads;const auto& action=flow.original_actions[i];Check(action.has_value());
    Check(action->before==reference->point);
    Check(FindOriginalPhase(flow,graph.ops[i].block,ExceptionPhase::kBefore,operation)==action->before);
    bool committed=false;
    for(unsigned j=0;j<original.phases.size();++j)if(original.phases[j].operation==operation&&original.phases[j].phase==ExceptionPhase::kCommit) {
      Check(FindOriginalPhase(flow,WorkBlockId{j},ExceptionPhase::kCommit,operation)==action->normal);committed=true;
    }
    Check(committed);
    auto missing=flow;missing.original_cell_references[i].reset();Check(!FindFlowOriginalCellReference(missing,operation));
    missing=flow;missing.bindings[reference->binding.value].lifetime=UnmodeledBindingLifetime{};
    Check(!FindFlowOriginalCellReference(missing,operation));
    missing=flow;missing.references[missing.original_cell_references[i]->value].kind=FlowReferenceKind::kWrite;
    Check(!FindFlowOriginalCellReference(missing,operation));
  }
  Check(loads==2&&physical_loads>0);
  std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"profile",static_cast<unsigned>(profile)},{"reverse",reverse},{"split",split},{"reallocated",reallocated}}<<'\n';
}
// Decoded loop and repeated handler entry exercise successful environment
// activation independently of source scope and catch initialization.
void OriginalUnitLoops(abc::ProfileId profile,bool reverse,bool split,bool reallocated,bool emit) {
  using namespace analysis;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  const std::uint8_t locals=reallocated?4:2,error=reallocated?2:0,scratch=error+1;
  const std::uint8_t next=locals,input=locals+1,report=locals+2;
  std::vector<std::uint8_t> bytes;
  const auto jump=[&](abc::Opcode code) {const auto at=bytes.size();bytes.insert(bytes.end(),{op(code),0});return at;};
  const auto patch=[&](std::size_t from,std::size_t to) {
    const auto displacement=static_cast<std::ptrdiff_t>(to)-static_cast<std::ptrdiff_t>(from);
    Check(displacement>=std::numeric_limits<std::int8_t>::min()&&displacement<=std::numeric_limits<std::int8_t>::max());
    bytes[from+1]=static_cast<std::uint8_t>(displacement);
  };
  const auto gap=[&] {if(split){const auto at=jump(abc::Opcode::kJMP_IMM8);patch(at,bytes.size());}};
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),next,op(abc::Opcode::kCALLARG0_IMM8),0});
  const auto exit=jump(abc::Opcode::kJEQZ_IMM8);
  bytes.insert(bytes.end(),{op(abc::Opcode::kNEWLEXENV_IMM8),1,op(abc::Opcode::kLDTRUE),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
  gap();const auto start=bytes.size();
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),input,op(abc::Opcode::kCALLARG0_IMM8),0});gap();
  bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
  const auto end=bytes.size(),skip=jump(abc::Opcode::kJMP_IMM8),handler=bytes.size();
  bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),error,op(abc::Opcode::kLDA_V8),report,
      op(abc::Opcode::kCALLARG1_IMM8_V8),0,error});gap();
  const auto handler_end=bytes.size();patch(skip,handler_end);
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDLEXVAR_IMM4_IMM4),0,op(abc::Opcode::kSTA_V8),scratch,
      op(abc::Opcode::kLDA_V8),report,op(abc::Opcode::kCALLARG1_IMM8_V8),0,scratch,op(abc::Opcode::kPOPLEXENV)});
  const auto again=jump(abc::Opcode::kJMP_IMM8);patch(again,0);patch(exit,bytes.size());
  bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
  auto body=test::Body(bytes);abc::TryRegion region;region.offset={static_cast<std::uint32_t>(start)};
  region.length=end-start;region.handler_count=1;body.tries.push_back(region);
  abc::CatchHandler caught;caught.offset={static_cast<std::uint32_t>(handler)};caught.length=handler_end-handler;body.handlers.push_back(caught);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals,3,{}));
  const auto raw=std::get<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers));
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(raw,frame.registers));
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(raw));
  const auto lexical=std::get<ExceptionLocals>(ProveExceptionLocals(raw,env));
  std::vector<EntryValueFact> entries;
  for(unsigned i=0;i<ssa.Values().size();++i)if(std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))entries.push_back({{i},ValueKinds::Language()});

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw,ssa,entries,
      PendingExceptionValues::kLanguage,lexical.loads,{},CallResultValues::kLanguage));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(raw,ssa,env,values));
  const PhasedValueInput input_graph{raw,ssa,env,values,proof,frame};const auto graph=std::get<ValueProgram>(ImportPhasedValues(input_graph));
  const auto evaluation=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input_graph));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input_graph,regions));
  const ExceptionTreeInput context{body,input_graph,regions,control};
  FunctionSyntax syntax{};syntax.identity.profile=profile;syntax.owner={3};syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.parameters.resize(3);std::vector<ExpressionConstant> constants(graph.ops.size());
  auto draft=std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,context,evaluation,syntax,{constants,0}));
  if(reverse) {
    Fixture::ReverseSyntax(draft.tree);auto checked=VerifyExceptionTreeSemantics(graph,context,evaluation,draft.tree,{constants,0});
    Check(std::holds_alternative<TreeSemantics>(checked));draft.flow=std::get<TreeSemantics>(std::move(checked)).flow;
  }
  const auto& tree=draft.tree;const auto& original=*draft.flow->original;
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(tree,&original));const auto& p=recovered.bindings;
  LegacyFlowProjection projection{p.aliases,p.literals,p.replacements,p.omitted,p.evaluations,p.normal_stores,p.statements,{},
      p.storage,p.undefined_stores,p.declaration_values,p.declaration_completions};
  projection.original=&original;const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  unsigned cells=0,handlers=0;
  for(unsigned i=0;i<original.cells->references.size();++i)if(original.cells->references[i]) {
    Check(FindFlowOriginalCellReference(flow,OpId{i}));++cells;
  }
  for(const auto& definition:flow.definitions)if(definition.kind==FlowDefinitionKind::kCatch) {
    Check(definition.original_catch&&definition.catch_entry);++handlers;
  }
  Check(cells==3&&handlers==1);
  // Candidate scope publication must recompute catch-unit correspondence.
  // Keeping each handler entry succeeds; sharing one function unit across
  // repeated handlers withdraws every original catch-domain/phase certificate.
  const auto caught_definition=std::find_if(flow.definitions.begin(),flow.definitions.end(),
      [](const auto& definition){return definition.kind==FlowDefinitionKind::kCatch;});
  const auto& original_catch=*caught_definition->original_catch;
  const auto caught_scope=tree.symbols[caught_definition->binding.value].scope;
  const auto body_scope=std::get<BlockStmt>(tree.statements[tree.body.value].statement).scope;
  const std::array<SourceRegion,1> regions_candidate{{{{0},{1}}}};
  std::vector<std::optional<SourcePosition>> occurrences(tree.statements.size(),SourcePosition{0});
  std::vector<SourceBindingScope> bindings(tree.symbols.size(),OriginalBindingScope{});
  bindings[caught_definition->binding.value]=ProjectedBindingScope{{0}};
  for(const auto allocation:std::array<SourceAllocation,3>{caught_scope,body_scope,UnmodeledSourceAllocation{}}) {
    const std::array<SourceAllocation,1> allocations{allocation};auto candidate=projection;
    candidate.source_scopes={regions_candidate,occurrences,bindings,{},{},{},{},allocations};
    const auto trial=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,candidate));
    const auto* projected_scope=std::get_if<ScopeId>(&allocation);
    const bool same=projected_scope&&*projected_scope==caught_scope;
    bool caught_seen=false;
    for(const auto& definition:trial.definitions)if(definition.kind==FlowDefinitionKind::kCatch) {
      caught_seen=true;Check((definition.original_catch!=nullptr)==same);
    }
    Check(caught_seen);
    Check(FindOriginalPhase(trial,original_catch.handler,ExceptionPhase::kCatch).has_value()==same);
    if(!same)Check(OriginalCatchKinds(trial,original_catch).IsEmpty());
  }
  std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"profile",static_cast<unsigned>(profile)},
      {"reverse",reverse},{"split",split},{"reallocated",reallocated}}<<'\n';
}
// The raw allocation can fail only outside the excluded-resource contract.
// Its source scope/initialization is not asserted to be the VM allocation site.
void OriginalEnvironmentFailures(abc::ProfileId profile,bool reverse,bool split,bool reallocated,bool emit) {
  using namespace analysis;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  const std::uint8_t locals=reallocated?2:1;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kNEWLEXENV_IMM8),1,op(abc::Opcode::kLDTRUE),
      op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0,op(abc::Opcode::kPOPLEXENV)};
  if(split) {constexpr std::uint8_t kJumpWidth=2;bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),kJumpWidth});}
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),locals,op(abc::Opcode::kCALLARG0_IMM8),0});
  const auto end=static_cast<unsigned>(bytes.size());bytes.push_back(op(abc::Opcode::kRETURN));
  const auto handler=static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDAI_IMM32),7,0,0,0,op(abc::Opcode::kRETURN)});
  auto body=test::Body(bytes);abc::TryRegion region;region.offset={0};region.length=end;region.handler_count=1;
  body.tries.push_back(region);abc::CatchHandler caught;caught.offset={handler};caught.length=bytes.size()-handler;body.handlers.push_back(caught);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals,1,{}));
  const auto raw=std::get<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers));
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(raw,frame.registers));
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(raw));
  const auto lexical=std::get<ExceptionLocals>(ProveExceptionLocals(raw,env));
  std::vector<EntryValueFact> entries;
  for(unsigned i=0;i<ssa.Values().size();++i)if(std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))entries.push_back({{i},ValueKinds::Language()});

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw,ssa,entries,
      PendingExceptionValues::kLanguage,lexical.loads,{},CallResultValues::kLanguage));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(raw,ssa,env,values));
  const PhasedValueInput input{raw,ssa,env,values,proof,frame};const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));const ExceptionTreeInput context{body,input,regions,control};
  FunctionSyntax syntax{};syntax.identity.profile=profile;syntax.owner={3};syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.parameters.resize(1);std::vector<ExpressionConstant> constants(graph.ops.size());
  auto draft=std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,context,evaluation,syntax,{constants,0}));
  if(reverse) {
    Fixture::ReverseSyntax(draft.tree);auto checked=VerifyExceptionTreeSemantics(graph,context,evaluation,draft.tree,{constants,0});
    Check(std::holds_alternative<TreeSemantics>(checked));draft.flow=std::get<TreeSemantics>(std::move(checked)).flow;
  }
  const auto& tree=draft.tree;const auto& original=*draft.flow->original;
  Check(original.environments==evaluation.cells->environments);
  const auto& environment=*original.environments;
  Check(std::holds_alternative<std::monostate>(VerifyPhasedCellEvaluation(graph,*evaluation.cells)));
  for(unsigned i=0;i<graph.ops.size();++i) {
    const auto& operation=graph.ops[i];
    if(std::holds_alternative<ValueEnvironmentPop>(operation.operation)) {
      Check(environment.normal_after[i]==std::optional<EnvironmentRef>{CapturedDepth{0}});
      Check(environment.flow.before[i]!=environment.normal_after[i]);
    }
    if(!std::holds_alternative<ValueEnvironmentPush>(operation.operation))continue;
    Check(environment.flow.before[i]!=environment.normal_after[i]);
    auto wrong=std::get<ValueEnvironments>(BuildPhasedValueEnvironments(graph));
    wrong.normal_after[i]=wrong.flow.before[i];
    auto stale=*evaluation.cells;stale.environments=std::make_shared<ValueEnvironments>(std::move(wrong));
    Check(std::holds_alternative<CellEvaluationError>(VerifyPhasedCellEvaluation(graph,stale)));
    wrong=std::get<ValueEnvironments>(BuildPhasedValueEnvironments(graph));
    wrong.flow.before[i]=wrong.normal_after[i];
    stale.environments=std::make_shared<ValueEnvironments>(std::move(wrong));
    Check(std::holds_alternative<CellEvaluationError>(VerifyPhasedCellEvaluation(graph,stale)));
    for(unsigned p=0;p<graph.phases.size();++p)if(graph.phases[p].operation==OpId{i})
      Check(environment.phase_entries[p]==environment.flow.before[i]);
  }
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(tree,&original));const auto& p=recovered.bindings;
  LegacyFlowProjection projection{p.aliases,p.literals,p.replacements,p.omitted,p.evaluations,p.normal_stores,p.statements,{},p.storage,p.undefined_stores,p.declaration_values,p.declaration_completions};
  projection.original=&original;const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  unsigned resources=0,language=0;
  Check(original.exception_causes.size()==original.exceptional_exits.size());
  for(unsigned i=0;i<original.exceptional_exits.size();++i) {
    const auto& exit=original.exceptional_exits[i];const auto& operation=graph.ops[exit.op.value];
    Check(original.exception_causes[i]==operation.exception_cause);
    Check(exit.handler&&flow.original_handlers[exit.handler->entry.value]==FlowOriginalRouteCoverage::kComplete);
    if(std::holds_alternative<ValueEnvironmentPush>(operation.operation)) {
      ++resources;Check(operation.exception_cause==ExceptionCause::kResourceExhaustion);
      Check(flow.original_exceptions[i]&&std::holds_alternative<FlowExcludedResourceFailure>(*flow.original_exceptions[i]));
      Check(!flow.original_actions[exit.op.value]);
      Check(!FindOriginalPhase(flow,operation.block,ExceptionPhase::kBefore,exit.op));
      auto wrong=graph;wrong.ops[exit.op.value].exception_cause=ExceptionCause::kUnclassified;
      Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(wrong,input)));
      auto absent=original;absent.exception_causes.clear();auto candidate=projection;candidate.original=&absent;
      const auto gap=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,candidate));
      Check(!gap.original_exceptions[i]);
      Check(gap.original_handlers[exit.handler->entry.value]==FlowOriginalRouteCoverage::kUnmodeled);
    } else {
      ++language;Check(operation.exception_cause==ExceptionCause::kUnclassified);
      Check(flow.original_exceptions[i]&&std::holds_alternative<FlowOriginalException>(*flow.original_exceptions[i]));
      auto wrong=graph;wrong.ops[exit.op.value].exception_cause=ExceptionCause::kResourceExhaustion;
      Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(wrong,input)));
    }
  }
  Check(resources==1&&language==1);
  Check(std::holds_alternative<RecoveryFlow>(BuildRecoveryFlow(tree,projection)));
  std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"profile",static_cast<unsigned>(profile)},{"reverse",reverse},{"split",split},{"reallocated",reallocated}}<<'\n';
}
// A shared source anchor is not the value of every operation it covers.
// ToBoolean controls selection; its Boolean result is not the selected object.
void OriginalSelectionResults(bool emit=false) {
  using namespace analysis;
  for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
  for(bool conjunction:{false,true})for(bool reverse:{false,true}) {
    const auto body=test::Body({0x60,2,0x61,1,0xfb,0x13,0,
        static_cast<std::uint8_t>(conjunction?0x4f:0x51),6,
        0x05,0,0x4d,4,0x60,1,0x61,2,0x60,2,
        static_cast<std::uint8_t>(abc::Opcode::kTONUMBER_IMM8),0,0x62,7,0,0,0,0x64});
    const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,profile,3));
    const auto proof=std::get<SemanticProof>(VerifySemanticSource(body,semantic,2,1));
    const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,1,{false,false,false,false}));
    Fixture fixture;fixture.callable=CallableKind::kFunction;
    fixture.graph=std::get<ValueProgram>(ImportNormalValues(body,semantic,proof,frame));
    Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(fixture.graph,fixture.graph.revision)));
    fixture.constants.resize(fixture.graph.ops.size());
    auto built=std::get<ConstructedFunction>(fixture.Build());
    // Construction may over-reserve for selection expansion. Finished trees
    // keep expression IDs and origins without retaining the unused slots.
    Check(built.tree.expressions.capacity() - built.tree.expressions.size() <=
        built.tree.expressions.size());
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(built.tree)));
    Check(built.flow && built.flow->original);
    if(reverse)fixture.ReverseArenas(built);
    const auto& tree=built.tree;const auto& original=*built.flow->original;
    BindingInitializers plan;const auto b=tree.symbols.size(),x=tree.expressions.size(),st=tree.statements.size();
    plan.aliases.resize(b);plan.literals.resize(b);plan.storage.resize(b);plan.read_bindings.resize(b);
    plan.read_sources.resize(x);plan.read_literals.resize(x);plan.replacements.resize(x);plan.transports.resize(x);
    plan.omitted.resize(st);plan.statements.resize(st);
    std::vector<FlowValueEquation> equations(x);std::vector<ExprId> order;
    for(unsigned i=0;i<x;++i){order.push_back({i});if(const auto* read=std::get_if<SymbolExpr>(&tree.expressions[i].expression))equations[i]=FlowBindingValue{read->symbol};}
    std::vector<std::uint8_t> private_bindings(b),stable(b,1);
    LegacyFlowProjection projection{plan.aliases,plan.literals,plan.replacements,plan.omitted,{},{},plan.statements,private_bindings};
    projection.stable_entries=stable;
    const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,{plan,equations,order,&original}));
    test::CheckPureControls(fixture.graph,model.flow);
    bool selected=false;
    bool controlled=false;
    for(unsigned i=0;i<original.operations.size();++i)if(original.operations[i].control) {
      const auto occurrence=FindFlowOriginalControl(model.flow,OpId{i});Check(occurrence.has_value());controlled=true;
      Check(occurrence->expression==original.operations[i].control->expression);
      Check(occurrence->entry==model.flow.expressions[occurrence->expression.value]);
      Check(occurrence->normal==model.flow.normal_exits[occurrence->expression.value]);
      auto missing=model.flow;missing.original_controls.clear();Check(!FindFlowOriginalControl(missing,OpId{i}));
      missing=model.flow;missing.normal_exits[occurrence->expression.value].reset();Check(!FindFlowOriginalControl(missing,OpId{i}));
      missing=model.flow;missing.original_controls[i]->entry=missing.terminal;Check(!FindFlowOriginalControl(missing,OpId{i}));
      if(occurrence->test) {
        missing=model.flow;missing.original_controls[i]->test->true_values^=TruthDomains::All();
        Check(!FindFlowOriginalControl(missing,OpId{i}));Check(!OriginalControlDomains(missing,OpId{i}));
      }
    }
    Check(controlled&&original.edge_controls.size()==original.edges.size());
    for(const auto owner:original.edge_controls)if(owner)Check(original.operations[owner->value].control.has_value());
    for(unsigned i=0;i<built.flow->logical_operations.size();++i)if(built.flow->logical_operations[i]&&original.operations[i].result) {
      selected=true;
      Check(!model.flow.original_results[i]);
      Check(!original.operations[i].result_expression);
      Check(!original.operations[i].intrinsic_expression);
    }
    Check(selected);
    if(emit) {
      std::ostringstream output;
      Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
      std::cout<<nlohmann::json{{"conjunction",conjunction},{"reverse",reverse},{"source",output.str()}}<<'\n';
    }
  }
}

// Both checked SSA and source ToNumber establish Number through the common
// provider. A plain copy establishes neither; layout cannot choose the result.
void OriginalNumericSnapshots(bool emit=false,unsigned copies=0,bool reverse=false,bool split=false,bool numeric=true,bool arena=false) {
  using namespace analysis;
  Fixture fixture;fixture.callable=CallableKind::kFunction;
  const auto number=fixture.Add(0,0,0,numeric?ValueOperation{ValueUnary{UnaryOperator::kToNumber}}:ValueOperation{ValueCopy{}},true,
      {{OperandRole::kInput,ValueId{0}}},numeric?LanguageEffect::kUserCode:LanguageEffect::kNone);
  fixture.graph.values[fixture.graph.ops[number.value].result->value].domain=numeric?ValueKinds::Number():ValueKinds::Language();
  auto value=*fixture.graph.ops[number.value].result;
  for(unsigned i=0;i<copies;++i) {
    const auto copy=fixture.Add(0,i+1,i+1,ValueCopy{},true,{{OperandRole::kInput,value}});
    value=*fixture.graph.ops[copy.value].result;
    fixture.graph.values[value.value].domain=numeric?ValueKinds::Number():ValueKinds::Language();
  }
  if(split)fixture.Add(0,copies+1,copies+1,ValueJump{},false,{});
  const unsigned branch_block=split?1:0,branch_start=split?copies+2:0;
  const auto comparison=fixture.Add(branch_block,split?0:copies+1,copies+2,ValueBinary{BinaryOperator::kStrictEqual},true,
      {{OperandRole::kLeft,value},{OperandRole::kRight,analysis::IntegerLiteral{0}}});
  fixture.graph.values[fixture.graph.ops[comparison.value].result->value].domain=ValueKinds::Boolean();
  fixture.Add(branch_block,split?1:copies+2,copies+3,ValueBranch{UnaryOperator::kTrueOrNonzeroNumber},false,
      {{OperandRole::kCondition,*fixture.graph.ops[comparison.value].result}});
  const auto unused=fixture.Add(branch_block+1,0,copies+4,ValueBinary{BinaryOperator::kAdd},true,
      {{OperandRole::kLeft,value},{OperandRole::kRight,analysis::IntegerLiteral{1}}},numeric?LanguageEffect::kNone:LanguageEffect::kUserCode);
  fixture.Add(branch_block+1,1,copies+5,ValueReturn{},false,{{OperandRole::kReturnValue,value}});
  fixture.Add(branch_block+2,0,copies+6,ValueReturn{},false,{{OperandRole::kReturnValue,value}});
  if(split) {
    fixture.graph.blocks.push_back({{0},copies+2,{0},1});
    fixture.graph.edges.push_back({{0},{1},FlowEdgeKind::kTaken,0});
  }
  fixture.graph.blocks.push_back({{branch_start},split?2:copies+3,{split?1U:0U},2});
  fixture.graph.blocks.push_back({{unused.value},2,{split?3U:2U},0});
  fixture.graph.blocks.push_back({{unused.value+2},1,{split?3U:2U},0});
  fixture.graph.edges.push_back({{branch_block},{branch_block+2},FlowEdgeKind::kTaken,0});
  fixture.graph.edges.push_back({{branch_block},{branch_block+1},FlowEdgeKind::kFallthrough,1});
  if(reverse) {
    const auto map=[&](ValueId id){return ValueId{static_cast<unsigned>(fixture.graph.values.size()-1-id.value)};};
    for(auto& op:fixture.graph.ops)if(op.result)op.result=map(*op.result);
    for(auto& use:fixture.graph.uses) {
      if(auto* id=std::get_if<ValueId>(&use.operand))*id=map(*id);
      if(auto* id=std::get_if<ValueId>(&use.owner))*id=map(*id);
    }
    std::reverse(fixture.graph.values.begin(),fixture.graph.values.end());
  }
  auto constructed=fixture.Build();Check(std::holds_alternative<ConstructedFunction>(constructed));
  auto built=std::get<ConstructedFunction>(std::move(constructed));
  if(arena)fixture.ReverseArenas(built);
  Check(built.flow->original != nullptr);
  const auto& original=*built.flow->original;
  Check(original.values.size()==fixture.graph.values.size());Check(original.uses.size()==fixture.graph.uses.size());
  Check(original.definitions.size()==built.tree.expressions.size());
  bool successful=false;
  for(std::uint32_t i=0;i<original.definitions.size();++i)
    if(const auto* definition=original.definitions.Find(ExprId{i})) {
    Check(definition->input.value<built.tree.expressions.size());
    successful=true;
  }
  if(numeric)Check(successful);
  Check(original.operations[number.value].normal==(numeric?LanguageEffect::kUserCode:LanguageEffect::kNone));
  Check(original.operations[number.value].exceptional==(numeric?ExceptionalCompletion::kMayThrow:ExceptionalCompletion::kImpossible));
  Check(original.values[fixture.graph.ops[number.value].result->value].domain.IsNumber()==numeric);
  Check(!original.operations[number.value].write);
  std::size_t occurrences=0;
  for(std::size_t i=0;i<original.input_ranges.size();++i) {
    const auto range=original.input_ranges[i];Check(range.first==occurrences);occurrences+=range.count;
    for(std::size_t j=range.first;j<occurrences;++j) {
      const auto& input=original.inputs[j];Check(input.expression.value==i);
      if(input.occurrence)std::visit([&](const auto& value) {
        using T=std::decay_t<decltype(value)>;
        const auto* expected=std::get_if<T>(&fixture.graph.uses[input.occurrence->value].operand);Check(expected!=nullptr);
        if constexpr(std::is_same_v<T,SpecialValue>)Check(value==*expected);
        else Check(value.value==expected->value);
      },input.operand);
    }
  }
  Check(occurrences==original.inputs.size());
  const auto raw=std::get<SourceVariables>(PrepareSourceVariables(built.tree));
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(built.tree,&original));
  Check(recovered.original==&original);
  Check(std::holds_alternative<SourceVariables>(PrepareSourceVariables(built.tree,&original)));
  const auto statement=*built.flow->statements[unused.value];
  Check(bool(raw.bindings.omitted[statement.value])==numeric);
  Check(bool(recovered.bindings.omitted[statement.value])==numeric);
  if(numeric)Check(recovered.bindings.evaluations[built.flow->expressions[number.value]->value]==ExpressionEvaluation::kRequired);
  for(unsigned dimension=0;dimension<4;++dimension) {
    auto wrong=original;
    if(dimension==0)++wrong.value_revision.value;
    if(dimension==1)++wrong.cfg_revision.value;
    if(dimension==2)++wrong.method.value;
    if(dimension==3)wrong.input_ranges.pop_back();
    Check(std::get<TreeStructureError>(PrepareSourceVariables(built.tree,&wrong))==TreeStructureError::kOwnership);
  }
  // Check a fresh shared model, not printer-only annotations. Read ranges keep
  // raw use identity; values become available at successful completion only.
  const auto& bindings=raw.bindings;
  LegacyFlowProjection projection{bindings.aliases,bindings.literals,bindings.replacements,
      bindings.omitted,bindings.evaluations,bindings.normal_stores,bindings.statements,{},
      bindings.storage,bindings.undefined_stores,bindings.declaration_values,bindings.declaration_completions};
  projection.original=&original;
  auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(built.tree,projection));
  Check(flow.original==&original);
  bool retained=false;
  for(const auto& reference:flow.references)if(reference.original) {
    retained=true;const auto id=std::get<ExprId>(reference.site);Check(flow.normal_exits[id.value].has_value());
    for(std::size_t j=0;j<reference.original->count;++j)Check(original.inputs[reference.original->first+j].expression==id);
  }
  Check(retained);
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(built.tree,output,nullptr,&original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"numeric",numeric},{"copies",copies},{"reverse",reverse},{"split",split},{"arena",arena},
      {"work",flow.events.size() + flow.edges.size()},
      {"bytes",flow.events.capacity()*sizeof(flow.events[0]) + flow.edges.capacity()*sizeof(flow.edges[0])},
      {"operations",fixture.graph.ops.size()},{"values",fixture.graph.values.size()},{"uses",fixture.graph.uses.size()},{"edges",fixture.graph.edges.size()}}<<'\n';
}
void OriginalSuccessfulDomains(unsigned copies=0,bool reverse=false,bool split=false,bool conditional=false,bool emit=false,bool arena=false,bool action=false) {
  using namespace analysis;
  Fixture f;f.callable=CallableKind::kFunction;
  const unsigned prefix=action?1:0;
  if(action)f.Add(0,0,0,ValueDebugger{},false,{});
  const auto add=[&](unsigned block,unsigned order,unsigned pc,ValueOperation operation,bool result,
      std::initializer_list<std::pair<OperandRole,ValueOperand>> operands,LanguageEffect effects=LanguageEffect::kNone) {
    return f.Add(block,order+(block?0:prefix),pc+prefix,operation,result,operands,effects);
  };
  const auto comparison=add(0,0,0,ValueBinary{BinaryOperator::kStrictEqual},true,
      {{OperandRole::kLeft,ValueId{0}},{OperandRole::kRight,analysis::IntegerLiteral{0}}});
  auto boolean=*f.graph.ops[comparison.value].result;
  f.graph.values[boolean.value].domain=ValueKinds::Boolean();
  for(unsigned i=0;i<copies;++i) {
    const auto copy=add(0,i+1,i+1,ValueCopy{},true,{{OperandRole::kInput,boolean}});
    boolean=*f.graph.ops[copy.value].result;f.graph.values[boolean.value].domain=ValueKinds::Boolean();
  }
  std::optional<OpId> branch;
  if(conditional)branch=add(0,copies+1,copies+1,ValueBranch{UnaryOperator::kTrueOrNonzeroNumber},false,{{OperandRole::kCondition,boolean}});
  else if(split)add(0,copies+1,copies+1,ValueJump{},false,{});
  const auto conversion=add(split||conditional?1:0,split||conditional?0:copies+1,copies+2,ValueUnary{UnaryOperator::kToNumber},true,
      {{OperandRole::kInput,conditional?ValueId{0}:boolean}},LanguageEffect::kUserCode);
  const auto number=*f.graph.ops[conversion.value].result;
  f.graph.values[number.value].domain=ValueKinds::FiniteNumber();
  add(split||conditional?1:0,split||conditional?1:copies+2,copies+3,ValueBinary{BinaryOperator::kAdd},true,
      {{OperandRole::kLeft,number},{OperandRole::kRight,analysis::IntegerLiteral{1}}});
  add(split||conditional?1:0,split||conditional?2:copies+3,copies+4,ValueReturn{},false,{{OperandRole::kReturnValue,number}});
  if(conditional) {
    const auto alternate=add(2,0,copies+5,ValueReturn{},false,{{OperandRole::kReturnValue,ValueId{0}}});
    f.graph.blocks={{{0},copies+2+prefix,{0},2},{{copies+2+prefix},3,{2},0},{{alternate.value},1,{2},0}};
    f.graph.edges={{{0},{1},FlowEdgeKind::kTaken,0},{{0},{2},FlowEdgeKind::kFallthrough,1}};
  } else if(split) {
    f.graph.blocks={{{0},copies+2+prefix,{0},1},{{copies+2+prefix},3,{1},0}};
    f.graph.edges={{{0},{1},FlowEdgeKind::kTaken,0}};
  } else f.graph.blocks={{{0},copies+4+prefix,{0},0}};
  if(reverse) {
    const auto map=[&](ValueId id){return ValueId{static_cast<unsigned>(f.graph.values.size()-1-id.value)};};
    for(auto& op:f.graph.ops)if(op.result)op.result=map(*op.result);
    for(auto& use:f.graph.uses) {
      if(auto* id=std::get_if<ValueId>(&use.operand))*id=map(*id);
      if(auto* id=std::get_if<ValueId>(&use.owner))*id=map(*id);
    }
    std::reverse(f.graph.values.begin(),f.graph.values.end());
  }
  const auto construction=f.Build();Check(std::holds_alternative<ConstructedFunction>(construction));
  auto built=std::get<ConstructedFunction>(construction);
  if(arena)f.ReverseArenas(built);
  const auto& tree=built.tree;
  const auto x=tree.expressions.size(),s=tree.statements.size(),b=tree.symbols.size();
  BindingInitializers plan;
  plan.aliases.resize(b);plan.storage.resize(b);plan.read_bindings.resize(b);plan.literals.resize(b);
  plan.read_sources.resize(x);plan.read_literals.resize(x);plan.replacements.resize(x);plan.transports.resize(x);
  plan.omitted.resize(s);plan.statements.resize(s);plan.primitives.push_back(TreeLiteral{BooleanLiteral{true}});
  std::vector<FlowValueEquation> equations(x);std::vector<ExprId> order;
  for(unsigned i=0;i<x;++i) {
    order.push_back({i});if(const auto* read=std::get_if<SymbolExpr>(&tree.expressions[i].expression))equations[i]=FlowBindingValue{read->symbol};
  }
  std::vector<std::uint8_t> private_bindings(b),stable(b);
  for(unsigned i=0;i<b;++i){private_bindings[i]=tree.symbols[i].kind==BindingKind::kCompilerTemporary;stable[i]=tree.symbols[i].kind==BindingKind::kParameter;}
  const auto* original=built.flow->original.get();
  RecoveryExpressionInput input{plan,equations,order,original};
  LegacyFlowProjection projection{plan.aliases,plan.literals,plan.replacements,plan.omitted,{},{},plan.statements,private_bindings};
  projection.stable_entries=stable;
  const auto model_result=PrepareRecoveryProjection(tree,projection,input);
  Check(std::holds_alternative<RecoveryProjection>(model_result));
  const auto model=std::get<RecoveryProjection>(model_result);
  if(branch) {
    Check(original->operations[branch->value].control.has_value());
    const auto occurrence=FindFlowOriginalControl(model.flow,*branch);Check(occurrence.has_value());
    for(const auto owner:original->edge_controls)Check(owner==branch);
  }
  std::vector<ExprId> observed;
  for(const auto& reference:model.flow.references)if(reference.kind==FlowReferenceKind::kRead)
    if(const auto* site=std::get_if<ExprId>(&reference.site);site&&reference.original) {
      const auto range=*reference.original;
      bool finite=false;
      for(std::size_t i=range.first;i<range.first+range.count;++i) {
        const auto& operand=original->inputs[i];Check(operand.expression==*site);
        if(const auto* value=std::get_if<ValueId>(&operand.resolved))
          finite|=original->values[value->value].domain.IsFiniteNumber();
      }
      if(finite){observed.push_back(*site);Check(model.flow.normal_kinds[site->value].IsFiniteNumber());}
    }
  Check(!observed.empty());
  // Value-only flow clients can lack source boundary correspondence. Keep
  // solving their current values; only the conditional raw range proof is lost.
  auto value_only=model.flow;value_only.statements.clear();
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(value_only));
  const auto value_only_result=AnalyzeFlowNormalKinds(tree,value_only,live,input);
  Check(std::holds_alternative<FlowNormalKinds>(value_only_result));
  const auto& unknown_path=std::get<FlowNormalKinds>(value_only_result);
  for(const auto site:observed) {
    Check(unknown_path.expressions[site.value].IsNumber());
    Check(!unknown_path.expressions[site.value].IsFiniteNumber());
  }
  if(action) {
    const auto statement=*original->operations[0].statement;
    Check(!original->operations[0].result&&!original->operations[0].expression);
    auto omitted=plan.omitted;omitted[statement.value]=1;
    auto candidate_plan=BindingPlanView{plan};candidate_plan.omitted=omitted;
    const auto candidate_model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,{candidate_plan,equations,order,original}));
    const auto boundary=candidate_model.flow.statements[statement.value];
    Check(candidate_model.flow.events[boundary.value].provenance==FlowProvenance::kChanged);
    Check(model.flow.events[model.flow.statements[statement.value].value].provenance==FlowProvenance::kPreserved);
    const RecoveryExpressionInput candidate_input{candidate_plan,equations,order,original};
    Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,candidate_input)));
    const auto candidate_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(candidate_model.flow));
    const auto types=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(tree,candidate_model.flow,candidate_live,input));
    for(const auto site:observed) {
      Check(types.expressions[site.value].IsNumber());
      Check(!types.expressions[site.value].IsFiniteNumber());
    }
    auto unmodeled=candidate_model.flow;unmodeled.events[boundary.value].provenance=FlowProvenance::kUnmodeled;
    const auto missing_provenance=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(tree,unmodeled,candidate_live,input));
    for(const auto site:observed)Check(!missing_provenance.expressions[site.value].IsFiniteNumber());
  }
  ExprId producer{};bool mapped=false;
  for(std::uint32_t i=0;i<original->definitions.size();++i)
    if(const auto* definition=original->definitions.Find(ExprId{i}))
    if(const auto* result=std::get_if<OriginalResultDefinition>(&definition->origin);result&&result->operation==conversion) {
      producer=definition->input;mapped=true;
      Check(OriginalDefinitionKinds(*original,*definition).IsFiniteNumber());
      const auto verified=FindOriginalResult(*original,conversion);
      Check(verified&&verified->value==result->value&&verified->expression==producer&&verified->kinds.IsFiniteNumber());
      // A different source input or raw result cannot borrow this certificate.
      auto changed=*definition;
      changed.input=ExprId{static_cast<std::uint32_t>(tree.expressions.size())};
      Check(OriginalDefinitionKinds(*original,changed).IsEmpty());
      changed=*definition;
      std::get<OriginalResultDefinition>(changed.origin).value=ValueId{static_cast<std::uint32_t>(original->values.size())};
      Check(OriginalDefinitionKinds(*original,changed).IsEmpty());
      for(bool removed_value:{false,true}) {
        auto retired=*original;
        if(removed_value)retired.values[result->value.value].life=ValueLife::kRemoved;
        else retired.operations[conversion.value].life=ValueLife::kRemoved;
        Check(!FindOriginalResult(retired,conversion));
        Check(OriginalDefinitionKinds(retired,*definition).IsEmpty());
      }
    }
  Check(mapped);
  Check(original->operations[conversion.value].intrinsic_expression==producer);
  // The native conversion action carries a proof independent of its result.
  // Extra GetValue/commit phases must not inherit that action certificate.
  Check(model.flow.original_effects[producer.value].has_value());
  for(const auto& event:model.flow.events)if(event.expression==producer&&event.kind==FlowEventKind::kEvaluation)
    Check(event.effects.has_value());
  // Both inline evaluation and a later source commit require the SAME checked
  // result identity. Retaining a source assignment cannot revive a withdrawn
  // result certificate; current language Number precision still survives.
  auto missing_result=*original;
  missing_result.operations[conversion.value].result_expression.reset();
  for(std::uint32_t i=0;i<missing_result.definitions.size();++i)
    if(const auto* definition=missing_result.definitions.Find(ExprId{i}))
    if(const auto* result=std::get_if<OriginalResultDefinition>(&definition->origin);result&&result->operation==conversion)
      Check(!OriginalDefinitionKinds(missing_result,*definition).IsFiniteNumber());
  const auto missing_model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,{plan,equations,order,&missing_result}));
  for(const auto site:observed) {
    Check(missing_model.flow.normal_kinds[site.value].IsNumber());
    Check(!missing_model.flow.normal_kinds[site.value].IsFiniteNumber());
  }
  // The verified result belongs to the expression's normal completion, even
  // before a compiler temporary stores it. Recovery must consume this proof
  // for inline computations through the same current completion graph.
  Check(model.flow.normal_kinds[producer.value].IsFiniteNumber());
  const auto& interval=model.flow.original_results[conversion.value];
  Check(interval&&interval->expression==producer&&interval->entry==model.flow.expressions[producer.value]&&
      interval->normal==model.flow.normal_exits[producer.value]);
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,input)));
  auto gap=model.flow;gap.original_results.clear();
  const auto gap_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(gap));
  const auto gap_types=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(tree,gap,gap_live,input));
  Check(gap_types.expressions[producer.value].IsNumber()&&!gap_types.expressions[producer.value].IsFiniteNumber());
  // Stored and inline consumers lose the same certificate. A store cannot
  // bypass the current correspondence table to revive an old raw domain.
  for(const auto site:observed)Check(gap_types.expressions[site.value].IsNumber()&&!gap_types.expressions[site.value].IsFiniteNumber());
  auto no_expression_boundaries=model.flow;no_expression_boundaries.expressions.clear();
  const auto no_boundaries_result=AnalyzeFlowNormalKinds(tree,no_expression_boundaries,gap_live,input);
  Check(std::holds_alternative<FlowNormalKinds>(no_boundaries_result));
  Check(!std::get<FlowNormalKinds>(no_boundaries_result).expressions[producer.value].IsFiniteNumber());
  // An actual producer edit invalidates the checked successful-definition
  // domain, even though the write, consumer and original correspondence remain present.
  auto changed_value=plan.transports;
  changed_value[producer.value]=ExpressionTransport{producer,PrimitiveId{0}};
  auto changed_plan=BindingPlanView{plan};changed_plan.transports=changed_value;
  RecoveryExpressionInput candidate{changed_plan,equations,order,original};
  const auto changed_result=PrepareRecoveryProjection(tree,projection,candidate);
  Check(std::holds_alternative<RecoveryProjection>(changed_result));
  const auto changed=std::get<RecoveryProjection>(changed_result);
  for(const auto site:observed)Check(changed.flow.normal_kinds[site.value]==ValueKinds::Boolean());
  auto transported_gap=changed.flow;transported_gap.expressions.clear();
  const auto transported_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(transported_gap));
  const auto transported_types=AnalyzeFlowNormalKinds(tree,transported_gap,transported_live,candidate);
  Check(std::holds_alternative<FlowNormalKinds>(transported_types));
  for(const auto site:observed)Check(std::get<FlowNormalKinds>(transported_types).expressions[site.value]==ValueKinds::Boolean());
  if(branch) {
    auto transports=plan.transports;
    const auto condition=*original->operations[branch->value].expression;
    transports[condition.value]=ExpressionTransport{condition,PrimitiveId{0}};
    auto path_plan=BindingPlanView{plan};path_plan.transports=transports;
    RecoveryExpressionInput changed_path{path_plan,equations,order,original};
    const auto widened_result=PrepareRecoveryProjection(tree,projection,changed_path);
    Check(std::holds_alternative<RecoveryProjection>(widened_result));
    const auto widened=std::get<RecoveryProjection>(widened_result);
    for(const auto site:observed) {
      Check(widened.flow.normal_kinds[site.value].IsNumber());
      Check(!widened.flow.normal_kinds[site.value].IsFiniteNumber());
    }
    // Completion provenance belongs to the adapted graph. A consumer that
    // retains canonical value equations must not revive a path certificate
    // by failing to repeat the candidate's predicate-edit classification.
    const auto current_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(widened.flow));
    const auto current_path=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(tree,widened.flow,current_live,input));
    for(const auto site:observed) {
      Check(current_path.expressions[site.value].IsNumber());
      Check(!current_path.expressions[site.value].IsFiniteNumber());
    }
  }
  if(emit) {
    std::ostringstream output;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,original)));
    std::cout<<nlohmann::json{{"source",output.str()},{"conditional",conditional},{"copies",copies},{"reverse",reverse},{"split",split},
      {"work",(model.flow.events.size() + model.flow.edges.size())},{"allocated_bytes",(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))},{"arena",arena},{"action",action}}<<'\n';
  }
  auto without_definitions=*original;
  without_definitions.definitions=OriginalDefinitions<ExprId>(original->definitions.size());
  for(std::uint32_t i=0;i<original->definitions.size();++i) {
    const auto* definition=original->definitions.Find(ExprId{i});
    if(!definition)continue;
    const auto* result=std::get_if<OriginalResultDefinition>(&definition->origin);
    if(!result||result->operation!=conversion)
      without_definitions.definitions.Store(ExprId{i},*definition);
  }
  RecoveryExpressionInput missing{plan,equations,order,&without_definitions};
  const auto inline_result=PrepareRecoveryProjection(tree,projection,missing);
  Check(std::holds_alternative<RecoveryProjection>(inline_result));
  // Losing a source-store certificate does not erase an independently checked
  // inline result. Losing both leaves only the current language semantics.
  for(const auto site:observed)Check(std::get<RecoveryProjection>(inline_result).flow.normal_kinds[site.value].IsFiniteNumber());
  for(auto& operation:without_definitions.operations)operation.result.reset();
  const auto conservative_result=PrepareRecoveryProjection(tree,projection,missing);
  Check(std::holds_alternative<RecoveryProjection>(conservative_result));
  const auto conservative=std::get<RecoveryProjection>(conservative_result);
  for(const auto site:observed) {
    Check(conservative.flow.normal_kinds[site.value].IsNumber());
    Check(!conservative.flow.normal_kinds[site.value].IsFiniteNumber());
  }
}

void OriginalCatchValues(bool emit=false,unsigned form=0,unsigned copies=0,bool split=false,bool reallocated=false) {
  using namespace analysis;
  const auto op=[](abc::Opcode value){return static_cast<std::uint8_t>(value);};
  std::vector<std::uint8_t> bytes;
  const auto saved=static_cast<std::uint8_t>(reallocated?2:0);
  const auto scratch=static_cast<std::uint8_t>(saved+1);
  const auto caught_slot=static_cast<std::uint8_t>(form==4?saved+2:saved);
  const unsigned locals=caught_slot+2;
  if(form==4)bytes={op(abc::Opcode::kLDAI_IMM32),7,0,0,0,op(abc::Opcode::kSTA_V8),saved};
  const auto protected_start=static_cast<unsigned>(bytes.size());
  if(form==0)bytes={op(abc::Opcode::kLDAI_IMM32),7,0,0,0};
  else if(form==1)bytes={op(abc::Opcode::kLDTRUE)};
  else if(form==2)bytes={op(abc::Opcode::kLDA_V8),static_cast<std::uint8_t>(locals)};
  else {
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),static_cast<std::uint8_t>(locals),op(abc::Opcode::kTONUMBER_IMM8),0});
    if(form==4)bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),saved,op(abc::Opcode::kLDA_V8),saved});
    else bytes.insert(bytes.end(),{op(abc::Opcode::kLDAI_IMM32),7,0,0,0});
  }
  for(unsigned i=0;i<copies;++i)
    bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),scratch,op(abc::Opcode::kLDA_V8),scratch});
  if(split) {
    constexpr std::uint8_t kJumpWidth=2; // Pinned JMP_IMM8 opcode plus displacement.
    bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),kJumpWidth});
  }
  constexpr unsigned kByteBits=8; // Pinned ISA prefix/subopcode byte encoding.
  const auto throwing=static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  bytes.push_back(static_cast<std::uint8_t>(throwing));
  bytes.push_back(static_cast<std::uint8_t>(throwing>>kByteBits));
  const auto handler=static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),caught_slot,op(abc::Opcode::kNEG_IMM8),0,
      op(abc::Opcode::kLDA_V8),saved,op(abc::Opcode::kRETURN)});
  auto body=test::Body(bytes);
  abc::TryRegion region;region.offset={protected_start};region.length=handler-protected_start;region.handler_count=1;body.tries.push_back(region);
  abc::CatchHandler caught;caught.offset={handler};caught.length=bytes.size()-handler;body.handlers.push_back(caught);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals,1,{}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,abc::ProfileId::kDynamic1206,frame.registers));

  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  std::vector<EntryValueFact> entries;
  for(unsigned i=0;i<ssa.Values().size();++i)
    if(std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))entries.push_back({{i},ValueKinds::Language()});

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,
      PendingExceptionValues::kLanguage,{},{},CallResultValues::kLanguage,FrameReceiver::kUnknown,
      kSourceArithmetic));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values));
  const PhasedValueInput input{flow,ssa,env,values,proof,frame};
  const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));
  const ExceptionTreeInput context{body,input,regions,control};
  FunctionSyntax syntax{};syntax.callable=CallableKind::kFunction;syntax.strictness=Strictness::kStrict;
  syntax.identity.contract=SourceContract::kLanguageSourceV5;syntax.parameters.resize(1);
  std::vector<ExpressionConstant> constants(graph.ops.size());
  const auto draft=std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,context,evaluation,syntax,{constants,0}));
  const auto& tree=draft.tree;const auto& original=*draft.flow->original;
  const auto recovered=std::get<SourceVariables>(PrepareSourceVariables(tree,&original));
  const auto& p=recovered.bindings;
  std::vector<FlowValueEquation> eq(tree.expressions.size());std::vector<ExprId> ids;
  for(unsigned i=0;i<eq.size();++i) {ids.push_back({i});if(const auto* r=std::get_if<SymbolExpr>(&tree.expressions[i].expression))eq[i]=FlowBindingValue{r->symbol};}
  std::vector<std::uint8_t> priv(tree.symbols.size());for(unsigned i=0;i<priv.size();++i)priv[i]=tree.symbols[i].kind==BindingKind::kCompilerTemporary;
  LegacyFlowProjection lp{p.aliases,p.literals,p.replacements,p.omitted,{},{},p.statements,priv,p.storage,p.undefined_stores,p.declaration_values,p.declaration_completions};
  RecoveryExpressionInput ri{p,eq,ids,&original};
  const auto m=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,lp,ri));
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,lp,ri)));
  Check(m.flow.original_exceptions.size()==original.exceptional_exits.size());
  bool explicit_throw=false,explicit_return=false;
  for(unsigned i=0;i<original.operations.size();++i) {
    const auto& operation=original.operations[i];
    if(!operation.statement_kind)continue;
    const auto endpoint=FindOriginalPhase(m.flow,operation.block,ExceptionPhase::kBefore,OpId{i});
    Check(endpoint.has_value());
    if(operation.statement_kind==OriginalStatementKind::kThrow) {
      explicit_throw=true;Check(m.flow.events[endpoint->value].thrown_value==operation.expression);
      Check(endpoint!=m.flow.expressions[operation.expression->value]);
    } else explicit_return=true;
  }
  Check(explicit_throw&&explicit_return);
  for(unsigned i=0;i<original.exceptional_exits.size();++i) {
    const auto& exit=original.exceptional_exits[i];const auto& operation=original.operations[exit.op.value];
    if(operation.life!=ValueLife::kLive||(!operation.intrinsic_expression&&!operation.statement_kind))continue;
    const auto before=FindOriginalPhase(m.flow,operation.block,ExceptionPhase::kBefore,exit.op);
    // A proved-inert source action can already be absent from this plan;
    // coverage of its raw expression does not manufacture a current action.
    if(!before) {Check(!m.flow.original_exceptions[i]);continue;}
    const auto& route=m.flow.original_exceptions[i];Check(route.has_value());
    const auto& mapped=std::get<FlowOriginalException>(*route);
    Check(mapped.before==before);
    Check(mapped.thrown==(exit.handler?FindOriginalPhase(m.flow,exit.handler->entry,ExceptionPhase::kCatch):std::optional{m.flow.terminal}));
  }
  bool original_catch=false;
  for(const auto& d:m.flow.definitions)if(d.kind==FlowDefinitionKind::kCatch) {
    Check(d.original_catch&&d.catch_entry);original_catch=true;
    Check(m.flow.bindings[d.binding.value].exposure==FlowBindingExposure::kObservable);
    Check(FindOriginalPhase(m.flow,d.original_catch->handler,ExceptionPhase::kCatch)==d.catch_entry);
    Check(!OriginalCatchKinds(m.flow,*d.original_catch).IsEmpty());
    auto missing=m.flow;missing.original_phases.clear();
    Check(OriginalCatchKinds(missing,*d.original_catch).IsEmpty());
    Check(!FindOriginalPhase(m.flow,d.original_catch->handler,ExceptionPhase::kCommit));
    missing=m.flow;missing.original_handlers.clear();
    Check(OriginalCatchKinds(missing,*d.original_catch).IsEmpty());
    // Preserve the Catch phase, but remove the throwing action's independent
    // correspondence. Pending-value caps must consume exit closure as well.
    auto gap=original;
    for(auto& operation:gap.operations)if(operation.statement_kind==OriginalStatementKind::kThrow)operation.statement_kind.reset();
    const RecoveryExpressionInput gap_input{p,eq,ids,&gap};
    const auto uncovered=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,lp,gap_input));
    Check(FindOriginalPhase(uncovered.flow,d.original_catch->handler,ExceptionPhase::kCatch).has_value());
    Check(OriginalCatchKinds(uncovered.flow,*d.original_catch).IsEmpty());
  }
  Check(original_catch);
  if(form==0) {
    // A full candidate changes the pending value. Reusing the raw numeric
    // Catch/result domain would silently override this current Boolean input.
    std::optional<ExprId> thrown;
    for(const auto& event:m.flow.events)if(event.thrown_value)thrown=event.thrown_value;
    Check(thrown.has_value());
    auto primitives=p.primitives;const PrimitiveId boolean{static_cast<unsigned>(primitives.size())};
    primitives.push_back(BooleanLiteral{true});
    auto transports=p.transports;transports[thrown->value]=ExpressionTransport{*thrown,boolean};
    auto candidate=BindingPlanView{p};candidate.primitives=primitives;candidate.transports=transports;
    const RecoveryExpressionInput changed_input{candidate,eq,ids,&original};
    const auto changed=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,lp,changed_input));
    bool read_seen=false;
    for(const auto& reference:changed.flow.references)if(reference.kind==FlowReferenceKind::kRead) {
      const auto* expression=std::get_if<ExprId>(&reference.site);
      if(expression&&tree.symbols[reference.binding.value].kind==BindingKind::kCatchParameter) {
        Check(changed.flow.normal_kinds[expression->value]==ValueKinds::Boolean());read_seen=true;
      }
    }
    Check(read_seen);
    auto without_catch=original;without_catch.catches.clear();
    const RecoveryExpressionInput source_input{p,eq,ids,&without_catch};
    const auto source_only=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,lp,source_input));
    for(const auto& reference:source_only.flow.references)if(reference.kind==FlowReferenceKind::kRead) {
      const auto* expression=std::get_if<ExprId>(&reference.site);
      if(expression&&tree.symbols[reference.binding.value].kind==BindingKind::kCatchParameter)
        Check(source_only.flow.normal_kinds[expression->value].IsNumber());
    }
  }
  bool observed=false;
  for(unsigned i=0;i<tree.expressions.size();++i)if(const auto* unary=std::get_if<UnaryExpr>(&tree.expressions[i].expression);unary&&unary->operation==TreeUnary::kNegate) {
    observed=true;
    if(form>=2)Check(m.flow.ExpressionOwner(ExprId{static_cast<std::uint32_t>(i)})&&m.expressions.evaluations[i]==ExpressionEvaluation::kRequired);
    else Check(!m.flow.ExpressionOwner(ExprId{static_cast<std::uint32_t>(i)}));
  }
  Check(observed);
  if(emit) {
    std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
    std::cout<<nlohmann::json{{"source",output.str()},{"form",form},{"copies",copies},{"split",split},
      {"reallocated",reallocated},{"operations",graph.ops.size()},{"values",graph.values.size()},
      {"work",(m.flow.events.size() + m.flow.edges.size())},{"bytes",(m.flow.events.capacity()*sizeof(m.flow.events[0]) + m.flow.edges.capacity()*sizeof(m.flow.edges[0]))}}<<'\n';
  }
}

void UnprovedTryRefusal() {
  Fixture fixture;
  fixture.Add(0, 0, 0, analysis::ValueReturn{}, false,
      {{analysis::OperandRole::kReturnValue, analysis::ValueId{0}}});
  fixture.graph.blocks = {{{0}, 1, {0}, 0}};
  auto tree = std::get<ConstructedFunction>(fixture.Build()).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto original = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  const auto origin = tree.statements[tree.body.value].origin;
  const auto scope = static_cast<std::uint32_t>(tree.scopes.size());
  const auto statement = static_cast<std::uint32_t>(tree.statements.size());
  const auto child = static_cast<std::uint32_t>(tree.children.size());
  tree.scopes.push_back({ScopeKind::kBlock, tree.body_scope});
  tree.scopes.push_back({ScopeKind::kBlock, tree.body_scope});
  tree.statements.push_back({TryStmt{{statement + 1}, {}, StmtId{statement + 2}}, origin});
  tree.statements.push_back({BlockStmt{{scope}, original.first_child, original.child_count}, origin});
  tree.statements.push_back({BlockStmt{{scope + 1}, child, 0}, origin});
  tree.children.push_back({statement});
  tree.statements[tree.body.value].statement = BlockStmt{tree.body_scope, child, 1};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  // Legal syntax is not authorization to add a handler/completion region to
  // normal IR. The common semantic publication gate must still reject it.
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
}
constexpr auto kRead = analysis::LanguageEffect::kHeapRead | analysis::LanguageEffect::kUserCode;
constexpr auto kWrite = analysis::LanguageEffect::kHeapWrite | analysis::LanguageEffect::kUserCode;

void ThrowTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 2, ValueThrow{}, false, {{OperandRole::kThrownValue, ValueId{0}}});
  fixture.graph.ops[0].exceptional = ExceptionalCompletion::kAlwaysThrow;
  fixture.graph.blocks = {{{0}, 1, {0}, 0}};
  auto built = fixture.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  auto tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto statement = std::get<StmtId>(tree.operations.front().node);
  const auto expression = std::get<ThrowStmt>(tree.statements[statement.value].statement).value;
  Check(std::get<OriginalSite>(tree.origins[tree.statements[statement.value].origin.value]).pc ==
      abc::CodeOffset{2});
  tree.statements[statement.value].statement = ReturnStmt{expression};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  tree.statements[statement.value].statement = ExpressionStmt{expression};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  tree.statements[statement.value].statement = ThrowStmt{ExprId{UINT32_MAX}};
  Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(tree)));
}

Fixture BranchFixture() {
  using namespace analysis;
  Fixture f;
  f.Add(0, 0, 14, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
  f.Add(0, 1, 21, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, ValueId{2}}, {OperandRole::kRight, SpecialValue::kUndefined}});
  f.Add(0, 2, 24, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
        {{OperandRole::kCondition, ValueId{3}}});
  f.Add(1, 0, 36, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
  f.Add(1, 1, 40, ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, ValueId{1}}, {OperandRole::kStoredValue, ValueId{4}}}, kWrite);
  f.Add(1, 2, 44, ValueJump{}, false, {});
  f.Add(2, 0, 46, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  f.graph.blocks = {{{0}, 3, {0}, 2}, {{3}, 3, {2}, 1}, {{6}, 1, {3}, 0}};
  f.graph.edges = {{{0}, {2}, FlowEdgeKind::kTaken, 0},
                   {{0}, {1}, FlowEdgeKind::kFallthrough, 1},
                   {{1}, {2}, FlowEdgeKind::kTaken, 0}};
  return f;
}
void EmptyTakenBranch() {
  auto fixture = BranchFixture();
  const auto built = std::get<ConstructedFunction>(fixture.Build());
  const auto& tree = built.tree;
  const auto& body = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  const auto& branch = std::get<IfStmt>(tree.statements[tree.children[body.first_child].value].statement);
  Check(!branch.alternate);
  Check(std::get<BlockStmt>(tree.statements[branch.consequent.value].statement).child_count == 1);
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  auto wrong = tree;
  std::get<UnaryExpr>(wrong.expressions[branch.condition.value].expression).operation = TreeUnary::kPlus;
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(wrong)));
}
void PredicateEvidence() {
  using namespace analysis;
  for (auto constant : {SpecialValue::kNull, SpecialValue::kUndefined}) {
    Fixture f;
    const auto load = f.Add(0, 0, 0, ValueCopy{}, true, {{OperandRole::kInput, constant}});
    const auto cmp = f.Add(0, 1, 1, ValueBinary{BinaryOperator::kStrictNotEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[load.value].result}, {OperandRole::kRight, ValueId{0}}});
    const EvaluationPlan plan{};
    auto& test = f.graph.ops[cmp.value];
    const auto* subject = &f.graph.uses[test.first_use.value + 1];
    const auto direct = ConstantEvidence::kResolvedOperand;
    const auto copied = ConstantEvidence::kAllowSelectionCopy;
    Check(!InspectNullishTest(f.graph, plan, test, direct, subject));
    const auto proof = InspectNullishTest(f.graph, plan, test, copied, subject);
    Check(proof && proof->constant == constant && !proof->true_on_equal &&
        proof->input.value == test.first_use.value + 1);
    Check(!InspectNullishTest(f.graph, plan, test, copied, &f.graph.uses[test.first_use.value]));
    f.graph.ops[load.value].normal = LanguageEffect::kUserCode;
    Check(!InspectNullishTest(f.graph, plan, test, copied, subject));
    f.graph.uses[test.first_use.value].operand = constant;
    test.operation = ValueBinary{BinaryOperator::kStrictEqual};
    const auto positive = InspectNullishTest(f.graph, plan, test, direct);
    Check(positive && positive->true_on_equal && positive->constant == constant);
    test.operation = ValueBinary{BinaryOperator::kEqual};
    Check(!InspectNullishTest(f.graph, plan, test, copied));
  }
}

// (A || B) && (C || D). The right-hand pair is entered by two
// distinct edges. Each property read is a separate observable event.
void MixedConditionTree() {
  using namespace analysis;
  Fixture f;
  for (std::uint32_t b = 0; b < 4; ++b) {
    const auto read = f.Add(b, 0, b * 10, ValueNamedRead{{0}}, true,
        {{OperandRole::kBase, ValueId{0}}}, kRead);
    const auto compare = f.Add(b, 1, b * 10 + 1, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[read.value].result}, {OperandRole::kRight, SpecialValue::kUndefined}});
    f.Add(b, 2, b * 10 + 2, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
        {{OperandRole::kCondition, *f.graph.ops[compare.value].result}});
  }
  f.Add(4, 0, 40, ValueNamedWrite{{0}}, false,
      {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{7}}}, kWrite);
  f.Add(4, 1, 41, ValueJump{}, false, {});
  f.Add(5, 0, 50, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  f.graph.blocks = {{{0}, 3, {0}, 2}, {{3}, 3, {2}, 2}, {{6}, 3, {4}, 2},
      {{9}, 3, {6}, 2}, {{12}, 2, {8}, 1}, {{14}, 1, {9}, 0}};
  f.graph.edges = {{{0}, {2}, FlowEdgeKind::kTaken, 0}, {{0}, {1}, FlowEdgeKind::kFallthrough, 1},
      {{1}, {2}, FlowEdgeKind::kTaken, 0}, {{1}, {5}, FlowEdgeKind::kFallthrough, 1},
      {{2}, {4}, FlowEdgeKind::kTaken, 0}, {{2}, {3}, FlowEdgeKind::kFallthrough, 1},
      {{3}, {4}, FlowEdgeKind::kTaken, 0}, {{3}, {5}, FlowEdgeKind::kFallthrough, 1},
      {{4}, {5}, FlowEdgeKind::kFallthrough, 0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    auto oriented = f;
    for (unsigned b = 0; b < 4; ++b)
      if (mask & (1u << b)) std::swap(oriented.graph.edges[2*b].target, oriented.graph.edges[2*b+1].target);
    auto tree = std::get<ConstructedFunction>(oriented.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(oriented.Verify(tree)));
    const auto& body = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    const auto& branch = std::get<IfStmt>(tree.statements[tree.children[body.first_child].value].statement);
    auto& both = std::get<LogicalExpr>(tree.expressions[branch.condition.value].expression);
    Check(both.operation == TreeLogical::kAnd && !branch.alternate);
    for (const auto id : {both.left, both.right}) {
      auto& either = std::get<LogicalExpr>(tree.expressions[id.value].expression);
      Check(either.operation == TreeLogical::kOr);
      either.operation = TreeLogical::kAnd;
      Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(tree)));
      either.operation = TreeLogical::kOr;
    }
    std::swap(both.left, both.right);
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(tree)));
  }
}

void PreserveReferenceGuards() {
  using namespace analysis;
  // The second predicate starts a nullable receiver check. Folding it
  // into the unrelated outer predicate would hide the optional chain.
  for (auto constant : {SpecialValue::kNull, SpecialValue::kUndefined}) {
    Fixture f;
    const auto read = f.Add(0, 0, 0, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
    const auto test = f.Add(0, 1, 1, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[read.value].result}, {OperandRole::kRight, SpecialValue::kUndefined}});
    f.Add(0, 2, 2, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
          {{OperandRole::kCondition, *f.graph.ops[test.value].result}});
    const auto compare = f.Add(1, 0, 10, ValueBinary{BinaryOperator::kStrictNotEqual}, true,
        {{OperandRole::kLeft, ValueId{0}}, {OperandRole::kRight, constant}});
    f.Add(1, 1, 11, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
          {{OperandRole::kCondition, *f.graph.ops[compare.value].result}});
    f.Add(2, 0, 20, ValueNamedWrite{{0}}, false,
          {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{7}}}, kWrite);
    f.Add(2, 1, 21, ValueJump{}, false, {});
    f.Add(3, 0, 30, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
    f.graph.blocks = {{{0}, 3, {0}, 2}, {{3}, 2, {2}, 2}, {{5}, 2, {4}, 1}, {{7}, 1, {5}, 0}};
    f.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}, {{0}, {3}, FlowEdgeKind::kFallthrough, 1},
        {{1}, {2}, FlowEdgeKind::kTaken, 0}, {{1}, {3}, FlowEdgeKind::kFallthrough, 1},
        {{2}, {3}, FlowEdgeKind::kFallthrough, 0}};
    auto built = f.Build();
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(f.Verify(tree)));
    const auto& block = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    const auto& outer = std::get<IfStmt>(tree.statements[tree.children[block.first_child].value].statement);
    const auto& body = std::get<BlockStmt>(tree.statements[outer.consequent.value].statement);
    Check(body.child_count == 1 &&
          std::holds_alternative<IfStmt>(tree.statements[tree.children[body.first_child].value].statement));
  }
}

void BoundedNestedGuard() {
  using namespace analysis;
  // The outer condition has two effectful arms. Both inner misses
  // converge on write 4, which must stay outside the conjunction.
  Fixture f;
  for (std::uint32_t b = 0; b < 3; ++b) {
    const auto read = f.Add(b, 0, b*10, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
    const auto test = f.Add(b, 1, b*10+1, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[read.value].result}, {OperandRole::kRight, SpecialValue::kUndefined}});
    f.Add(b, 2, b*10+2, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
          {{OperandRole::kCondition, *f.graph.ops[test.value].result}});
  }
  for (std::uint32_t b = 3; b < 6; ++b) {
    f.Add(b, 0, b*10, ValueNamedWrite{{0}}, false,
          {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{static_cast<int>(b)}}}, kWrite);
    f.Add(b, 1, b*10+1, ValueJump{}, false, {});
  }
  f.Add(6, 0, 60, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  f.graph.blocks = {{{0},3,{0},2}, {{3},3,{2},2}, {{6},3,{4},2}, {{9},2,{6},1},
                    {{11},2,{7},1}, {{13},2,{8},1}, {{15},1,{9},0}};
  f.graph.edges = {{{0},{1},FlowEdgeKind::kTaken,0}, {{0},{5},FlowEdgeKind::kFallthrough,1},
      {{1},{2},FlowEdgeKind::kTaken,0}, {{1},{4},FlowEdgeKind::kFallthrough,1},
      {{2},{3},FlowEdgeKind::kTaken,0}, {{2},{4},FlowEdgeKind::kFallthrough,1},
      {{3},{4},FlowEdgeKind::kFallthrough,0}, {{4},{6},FlowEdgeKind::kFallthrough,0},
      {{5},{6},FlowEdgeKind::kFallthrough,0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    auto oriented = f;
    for (unsigned b = 0; b < 3; ++b)
      if (mask & (1U << b)) std::swap(oriented.graph.edges[2*b].target, oriented.graph.edges[2*b+1].target);
    auto tree = std::get<ConstructedFunction>(oriented.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(oriented.Verify(tree)));
    const auto& body = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    const auto& outer = std::get<IfStmt>(tree.statements[tree.children[body.first_child].value].statement);
    Check(outer.alternate.has_value());
    const auto arm = mask & 1U ? *outer.alternate : outer.consequent;
    const auto& block = std::get<BlockStmt>(tree.statements[arm.value].statement);
    Check(block.child_count == 2);
    const auto& guard = std::get<IfStmt>(tree.statements[tree.children[block.first_child].value].statement);
    const auto& both = std::get<LogicalExpr>(tree.expressions[guard.condition.value].expression);
    Check(!guard.alternate && guard.folded_guards == 1 && both.operation == TreeLogical::kAnd);
    std::swap(tree.children[block.first_child], tree.children[block.first_child+1]);
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(tree)));
  }
}

void SequencedGuard() {
  using namespace analysis;
  // An effect in an earlier basic block precedes both receiver reads.
  // The short-circuit guard is in the same body but not at CFG entry.
  Fixture f;
  f.Add(0, 0, 0, ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{1}}}, kWrite);
  f.Add(0, 1, 1, ValueJump{}, false, {});
  for (std::uint32_t b = 1; b <= 2; ++b) {
    const auto read = f.Add(b, 0, b*10, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
    const auto compare = f.Add(b, 1, b*10+1, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[read.value].result}, {OperandRole::kRight, SpecialValue::kUndefined}});
    f.Add(b, 2, b*10+2, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
          {{OperandRole::kCondition, *f.graph.ops[compare.value].result}});
  }
  f.Add(3, 0, 30, ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{7}}}, kWrite);
  f.Add(3, 1, 31, ValueJump{}, false, {});
  f.Add(4, 0, 40, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  f.graph.blocks = {{{0},2,{0},1}, {{2},3,{1},2}, {{5},3,{3},2}, {{8},2,{5},1}, {{10},1,{6},0}};
  f.graph.edges = {{{0},{1},FlowEdgeKind::kFallthrough,0},
      {{1},{2},FlowEdgeKind::kTaken,0}, {{1},{4},FlowEdgeKind::kFallthrough,1},
      {{2},{3},FlowEdgeKind::kTaken,0}, {{2},{4},FlowEdgeKind::kFallthrough,1},
      {{3},{4},FlowEdgeKind::kFallthrough,0}};
  for (unsigned mask = 0; mask < 4; ++mask) {
    auto oriented = f;
    for (unsigned i = 0; i < 2; ++i)
      if (mask & (1U << i)) std::swap(oriented.graph.edges[2*i+1].target, oriented.graph.edges[2*i+2].target);
    auto tree = std::get<ConstructedFunction>(oriented.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(oriented.Verify(tree)));
    const auto& body = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    Check(body.child_count >= 2);
    const auto first = body.first_child;
    Check(std::holds_alternative<ExpressionStmt>(tree.statements[tree.children[first].value].statement));
    const auto& guard = std::get<IfStmt>(tree.statements[tree.children[first+1].value].statement);
    const auto& both = std::get<LogicalExpr>(tree.expressions[guard.condition.value].expression);
    Check(!guard.alternate && both.operation == TreeLogical::kAnd);
    std::swap(tree.children[first], tree.children[first+1]);
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(tree)));
  }
}

void SharedConditionTree() {
  using namespace analysis;
  Fixture f;
  for (std::uint32_t b = 0; b < 2; ++b) {
    const auto read = f.Add(b, 0, b * 10, ValueNamedRead{{0}}, true,
        {{OperandRole::kBase, ValueId{0}}}, kRead);
    const auto compare = f.Add(b, 1, b * 10 + 1, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, *f.graph.ops[read.value].result}, {OperandRole::kRight, SpecialValue::kUndefined}});
    f.Add(b, 2, b * 10 + 2, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
        {{OperandRole::kCondition, *f.graph.ops[compare.value].result}});
  }
  f.Add(2, 0, 30, ValueNamedWrite{{0}}, false,
      {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{7}}}, kWrite);
  f.Add(2, 1, 31, ValueJump{}, false, {});
  f.Add(3, 0, 40, ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  f.graph.blocks = {{{0}, 3, {0}, 2}, {{3}, 3, {2}, 2}, {{6}, 2, {4}, 1}, {{8}, 1, {5}, 0}};
  f.graph.edges = {{{0}, {2}, FlowEdgeKind::kTaken, 0}, {{0}, {1}, FlowEdgeKind::kFallthrough, 1},
      {{1}, {3}, FlowEdgeKind::kTaken, 0}, {{1}, {2}, FlowEdgeKind::kFallthrough, 1},
      {{2}, {3}, FlowEdgeKind::kFallthrough, 0}};
  for (bool head_taken : {false, true}) for (bool child_taken : {false, true}) {
    auto oriented = f;
    if (head_taken) std::swap(oriented.graph.edges[0].target, oriented.graph.edges[1].target);
    if (child_taken) std::swap(oriented.graph.edges[2].target, oriented.graph.edges[3].target);
    auto tree = std::get<ConstructedFunction>(oriented.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(oriented.Verify(tree)));
    const auto& body = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    const auto& branch = std::get<IfStmt>(tree.statements[tree.children[body.first_child].value].statement);
    const auto logical = std::get<LogicalExpr>(tree.expressions[branch.condition.value].expression);
    Check(logical.operation == TreeLogical::kOr && !branch.alternate);
    tree.expressions[branch.condition.value].expression = LogicalExpr{TreeLogical::kAnd, logical.left, logical.right};
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(tree)));

    // Bypass the write on the first short-circuit edge. Both reads still
    // observe the original receiver, and the second is now an AND operand.
    oriented.graph.edges[head_taken ? 1 : 0].target = {3};
    auto guarded = std::get<ConstructedFunction>(oriented.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(oriented.Verify(guarded)));
    const auto& block = std::get<BlockStmt>(guarded.statements[guarded.body.value].statement);
    const auto& test = std::get<IfStmt>(guarded.statements[guarded.children[block.first_child].value].statement);
    auto& conjunction = std::get<LogicalExpr>(guarded.expressions[test.condition.value].expression);
    Check(conjunction.operation == TreeLogical::kAnd && !test.alternate);
    conjunction.operation = TreeLogical::kOr;
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(guarded)));
    conjunction.operation = TreeLogical::kAnd;
    std::swap(conjunction.left, conjunction.right);
    Check(std::holds_alternative<TreeSemanticError>(oriented.Verify(guarded)));
  }
}
void BranchTree() {
  auto f = BranchFixture();
  auto built = f.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  Check(tree.symbols.size() == 1 && tree.parameters.size() == 1);
  Check(tree.names[tree.symbols[0].name.value] == u"params");
  std::size_t reads = 0;
  for (const auto& node : tree.expressions)
    if (std::holds_alternative<MemberExpr>(node.expression)) ++reads;
  Check(reads == 2);
  const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  Check(root.child_count == 2);
  const auto& branch = std::get<IfStmt>(tree.statements[tree.children[root.first_child].value].statement);
  Check(!branch.alternate);
  const auto& body = std::get<BlockStmt>(tree.statements[branch.consequent.value].statement);
  Check(body.child_count == 1);
  const auto& write = std::get<ExpressionStmt>(tree.statements[tree.children[body.first_child].value].statement);
  Check(std::holds_alternative<AssignmentExpr>(tree.expressions[write.expression.value].expression));
  Check(std::get<OriginalSite>(tree.origins[tree.expressions[write.expression.value].origin.value]).pc.value == 40);
  Check(tree.anchors.size() == 1);
  const auto& anchor = std::get<BlockBoundary>(tree.anchors[0].position);
  Check(anchor.block == branch.consequent && anchor.index == body.child_count);
  Check(tree.operations.size() == f.graph.ops.size());
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 4, abc::DecodeCallFlags({})));
  const auto census = BuildFunctionAbi(f.graph, tree, frame, 1);
  Check(std::holds_alternative<ConstructedAbi>(census));
  const auto& abi = std::get<ConstructedAbi>(census);
  Check(abi.abi.parameters.size() == 1 && abi.abi.length == 1);
  Check(abi.abi.parameters[0].reads.operands == 2);
  Check(abi.abi.parameters[0].reads.references == 2);
  Check(abi.abi.parameters[0].writes == 0);
  Check(abi.abi.receiver.operands == 1 && abi.abi.receiver.references == 1);
  auto callable_tree = tree;
  callable_tree.callable = CallableKind::kFunction;
  Check(std::holds_alternative<ConstructedAbi>(BuildFunctionAbi(f.graph, callable_tree, frame, 1)));
  callable_tree.callable = CallableKind::kArrow;
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, callable_tree, frame, 1)) == FunctionAbiError::kReceiver);
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, tree, frame, 2)) == FunctionAbiError::kLength);
  // Census is not a source-publication proof: these mutations exercise only
  // signature shape/length. Default body correspondence is verified separately.
  auto default_tree = tree;
  const ExprId initializer{static_cast<std::uint32_t>(default_tree.expressions.size())};
  default_tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
  default_tree.parameters[0].initializer = initializer;
  const auto default_census = BuildFunctionAbi(f.graph, default_tree, frame, 0);
  Check(std::holds_alternative<ConstructedAbi>(default_census));
  Check(std::get<ConstructedAbi>(default_census).abi.layout == ParameterLayout::kLiteralDefaults);
  Check(std::get<ConstructedAbi>(default_census).abi.length == 0);
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, default_tree, frame, 1)) == FunctionAbiError::kLength);
  default_tree.expressions.back().expression = SymbolExpr{default_tree.parameters[0].symbol};
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, default_tree, frame, 0)) == FunctionAbiError::kParameter);
  default_tree.expressions.back().expression = TreeLiteral{UndefinedLiteral{}};
  default_tree.parameters[0].rest = true;
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, default_tree, frame, 0)) == FunctionAbiError::kParameter);
  auto changed_graph = f.graph;
  ++changed_graph.revision.value;
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(changed_graph, tree, frame, 1)) == FunctionAbiError::kRevision);
  changed_graph = f.graph;
  changed_graph.values[0].origin = analysis::EntryDefinition{analysis::CallableEntry{}};
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(changed_graph, tree, frame, 1)) == FunctionAbiError::kEntry);
  auto absent_receiver = frame;
  absent_receiver.this_value.reset();
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(f.graph, tree, absent_receiver, 1)) == FunctionAbiError::kReceiver);
  Check(abi.work == 0 && abi.allocated_bytes == 0);
}
void SnapshotTree() {
  using namespace analysis;
  Fixture f;
  f.Add(0, 0, 0, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
  f.Add(0, 1, 4, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, ValueId{2}}, {OperandRole::kRight, ValueId{2}}});
  f.Add(0, 2, 8, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{3}}});
  f.graph.blocks = {{{0}, 3, {0}, 0}};
  const auto built = f.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  Check(tree.symbols.size() == 2);
  Check(tree.symbols[1].temporary == TemporaryReason::kMultipleUses);
  const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  Check(root.child_count == 2);
  const auto& declaration = std::get<DeclarationStmt>(tree.statements[tree.children[root.first_child].value].statement);
  Check(declaration.symbol == SymbolId{1} && !declaration.initializer);
  const auto& returned = std::get<ReturnStmt>(tree.statements[tree.children[root.first_child + 1].value].statement);
  const auto& comparison = std::get<BinaryExpr>(tree.expressions[returned.value->value].expression);
  const auto& assignment = std::get<AssignmentExpr>(tree.expressions[comparison.left.value].expression);
  Check(std::get<SymbolTarget>(assignment.target).symbol == SymbolId{1});
  Check(std::get<SymbolExpr>(tree.expressions[comparison.right.value].expression).symbol == SymbolId{1});
  Check(std::holds_alternative<TreeSemantics>(f.Verify(tree)));
}
void NameAndConstantRefusals() {
  auto f = BranchFixture();
  f.constants[0] = NameId{2};
  Check(std::get<FunctionTreeFailure>(f.Build()) == FunctionTreeError::kExpression);
  f.constants[0] = NameId{1};
  auto control = BuildControlPlan(f.graph);
  auto evaluation = BuildEvaluationPlan(f.graph);
  auto syntax = f.Syntax();
  syntax.names[0] = u"$value0";
  auto built = BuildFunctionTree(f.graph, std::get<ControlPlan>(control),
      std::get<EvaluationPlan>(evaluation), std::move(syntax), {f.constants, 2, 0, {}});
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(f.Verify(tree)));
  Check(tree.names[tree.symbols[tree.parameters[0].symbol.value].name.value] == u"$value0");
  std::vector<std::u16string_view> bindings;
  for (const auto& symbol : tree.symbols) bindings.push_back(tree.names[symbol.name.value]);
  std::sort(bindings.begin(), bindings.end());
  Check(std::adjacent_find(bindings.begin(), bindings.end()) == bindings.end());
  syntax = f.Syntax(); syntax.names[0] = u"eval";
  built = BuildFunctionTree(f.graph, std::get<ControlPlan>(control),
      std::get<EvaluationPlan>(evaluation), std::move(syntax), {f.constants, 2, 0, {}});
  Check(std::get<FunctionTreeFailure>(built) == FunctionTreeError::kName);
}
void PredicateSnapshot() {
  using namespace analysis;
  for (const auto predicate : {UnaryOperator::kFalseOrZero, UnaryOperator::kTrueOrNonzeroNumber}) {
    Fixture f;
    f.Add(0, 0, 0, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}}, kRead);
    f.Add(0, 1, 4, ValueUnary{predicate}, true, {{OperandRole::kInput, ValueId{2}}});
    f.Add(0, 2, 8, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{3}}});
    f.graph.blocks = {{{0}, 3, {0}, 0}};
    f.graph.origins[0].original = abc::CodeOffset{91};
    auto control = BuildControlPlan(f.graph);
    auto evaluation = BuildEvaluationPlan(f.graph);
    auto syntax = f.Syntax();
    syntax.texts.push_back(u"number");
    const auto built = BuildFunctionTree(f.graph, std::get<ControlPlan>(control),
        std::get<EvaluationPlan>(evaluation), std::move(syntax), {f.constants, 2, 1, TextId{0}});
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    Check(tree.symbols.size() == 2 && tree.symbols[1].temporary == TemporaryReason::kPredicateSnapshot);
    std::size_t reads = 0;
    std::size_t references = 0;
    for (const auto& node : tree.expressions) {
      if (std::holds_alternative<MemberExpr>(node.expression)) ++reads;
      if (const auto* symbol = std::get_if<SymbolExpr>(&node.expression))
        if (symbol->symbol == SymbolId{1}) ++references;
    }
    Check(reads == 1);
    Check(references == (predicate == UnaryOperator::kFalseOrZero ? 2U : 3U));
    Check(std::get<OriginalSite>(tree.origins[0]).original == abc::CodeOffset{91});
  }
}
void SemanticMutations() {
  auto fixture = BranchFixture();
  const auto built = fixture.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto original = std::get<ConstructedFunction>(built).tree;
  const auto checked = fixture.Verify(original);
  Check(std::holds_alternative<TreeSemantics>(checked));
  const auto& root = std::get<BlockStmt>(original.statements[original.body.value].statement);
  const auto branch_id = original.children[root.first_child];
  const auto& branch = std::get<IfStmt>(original.statements[branch_id.value].statement);
  const auto& alternative = std::get<BlockStmt>(original.statements[branch.consequent.value].statement);
  const auto write_id = original.children[alternative.first_child];
  const auto assignment_id = std::get<ExpressionStmt>(original.statements[write_id.value].statement).expression;
  const auto return_id = original.children[root.first_child + 1];
  const auto return_value = *std::get<ReturnStmt>(original.statements[return_id.value].statement).value;

  auto tree = original;
  auto& reversed = std::get<IfStmt>(tree.statements[branch_id.value].statement);
  reversed.alternate = reversed.consequent;
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));

  tree = original;
  std::get<BinaryExpr>(tree.expressions[std::get<UnaryExpr>(tree.expressions[branch.condition.value].expression).operand.value].expression).operation = analysis::BinaryOperator::kStrictNotEqual;
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kOperator);

  tree = original;
  auto& assigned = std::get<AssignmentExpr>(tree.expressions[assignment_id.value].expression);
  std::swap(std::get<MemberTarget>(assigned.target).base, assigned.value);
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));

  tree = original;
  std::get<MemberTarget>(std::get<AssignmentExpr>(tree.expressions[assignment_id.value].expression).target).key = NameId{0};
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kConstant);

  tree = original;
  tree.expressions[return_value.value].expression = TreeLiteral{BooleanLiteral{false}};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));

  tree = original;
  std::get<OriginalSite>(tree.origins[4]).pc.value = 41;
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kOrigin);

  tree = original;
  tree.expressions[branch.condition.value].origin = {4};
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kOrigin);

  tree = original;
  ++tree.value_revision.value;
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kFlow);

  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(original)));
}

enum class CallCase { kValue, kMember, kConstruct };
void GlobalTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 31, ValueGlobalRead{GlobalLookup::kName, {0}}, true, {}, LanguageEffect::kGlobalAccess);
  fixture.Add(0, 1, 35, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
  fixture.graph.blocks = {{{0}, 2, {0}, 0}};
  auto built = fixture.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  auto tree = std::get<ConstructedFunction>(std::move(built)).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const GlobalScope scope{};
  Check(std::holds_alternative<TreeGlobals>(VerifyTreeGlobals(tree, &scope)));
  Check(std::get<TreeGlobalError>(VerifyTreeGlobals(tree, nullptr)) == TreeGlobalError::kMissingContext);
  bool changed = false;
  for (auto& node : tree.expressions) {
    if (auto* global = std::get_if<GlobalNameExpr>(&node.expression)) {
      global->name = {0}; changed = true;
    }
  }
  Check(changed);
  Check(std::get<TreeGlobalError>(VerifyTreeGlobals(tree, &scope)) == TreeGlobalError::kShadowed);
  Check(std::get<TreeSemanticError>(fixture.Verify(tree)) == TreeSemanticError::kConstant);
  std::get<ValueGlobalRead>(fixture.graph.ops[0].operation).lookup = GlobalLookup::kVar;
  // V10 constructs this lookup; the independent semantic verifier still
  // rejects the mutated reference/constant correspondence.
  Check(std::get<FunctionTreeFailure>(fixture.Build()) == FunctionTreeError::kSemantics);
}
void ConstructorGuardAnchors() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueSuperCall{0, {}}, true, {}, LanguageEffect::kUserCode);
  fixture.Add(0, 1, 4, ValueSuperCheck{SuperCheckKind::kRequireUninitialized}, false,
      {{OperandRole::kGuardValue, ValueId{1}}}, LanguageEffect::kGuard);
  fixture.Add(0, 2, 8, ValueSuperCheck{SuperCheckKind::kRequireInitialized}, false,
      {{OperandRole::kGuardValue, ValueId{2}}}, LanguageEffect::kGuard);
  for (auto& use : fixture.graph.uses) use.purpose = ReadPurpose::kProtocol;
  fixture.Add(0, 3, 12, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
  fixture.graph.blocks = {{{0}, 4, {0}, 0}};
  const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
  const std::array<OpId, 2> guards{{{1}, {2}}};
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph, IncomingCells::kReject, {}, {}, {}, {}, ClosureWrites::kUnknown, {}, guards));
  auto missing = evaluation; missing.receiver_guards.pop_back();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, missing)));
  auto unprojected = evaluation; unprojected.operations[guards.front().value].kind = EvaluationKind::kRoot;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, unprojected)));
  auto syntax = fixture.Syntax(); syntax.callable = CallableKind::kDerivedConstructor;
  ExpressionConstants constants{fixture.constants, 2, 0, {}}; constants.receiver_guards = guards;
  const auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, constants);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(tree.receiver_guards.size() == guards.size());
  Check(test::CheckPreservedCompletions(tree,*std::get<ConstructedFunction>(built).flow->original)==1);
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(fixture.graph, control, evaluation, tree, constants)));
  for (const auto& expression : tree.expressions) Check(!std::holds_alternative<ThisExpr>(expression.expression));
  constants.receiver_guards = {};
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(fixture.graph, control, evaluation, tree, constants)));
  Check(std::holds_alternative<FunctionTreeFailure>(BuildFunctionTree(fixture.graph, control, evaluation, syntax, constants)));
}
void DerivedEntryValue() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, ValueId{1}}}, LanguageEffect::kUserCode);
  fixture.Add(0, 1, 4, ValueSuperCall{0, {}}, true, {}, LanguageEffect::kUserCode);
  fixture.Add(0, 2, 8, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{3}}});
  fixture.graph.blocks = {{{0}, 3, {0}, 0}};
  const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
  auto syntax = fixture.Syntax(); syntax.callable = CallableKind::kDerivedConstructor;
  auto tree = std::get<ConstructedFunction>(BuildFunctionTree(fixture.graph, control, evaluation,
      syntax, {fixture.constants, 2, 0, {}})).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 4, abc::DecodeCallFlags({})));
  Check(std::holds_alternative<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)));
  bool changed = false;
  for (auto& node : tree.expressions) if (const auto* literal = std::get_if<TreeLiteral>(&node.expression))
    if (std::holds_alternative<UndefinedLiteral>(*literal)) { node.expression = ThisExpr{tree.owner}; changed = true; break; }
  Check(changed && std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  // ABI requires that correspondence check. Its census cannot distinguish an
  // illegal entry read from a legal initialized-super result by read counts.
  auto wrong_owner = tree;
  for (auto& node : wrong_owner.expressions)
    if (auto* receiver = std::get_if<ThisExpr>(&node.expression)) receiver->owner.value += 1;
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(fixture.graph, wrong_owner, frame, 1)) == FunctionAbiError::kReceiver);
}
void SuperTree() {
  using namespace analysis;
  for (const unsigned count : {0U, 1U, 200U, 201U, 402U}) {
    Fixture fixture;
    std::vector<std::pair<OperandRole, ValueOperand>> inputs;
    for (unsigned i = 0; i < count; ++i)
      inputs.emplace_back(OperandRole::kArgument, analysis::IntegerLiteral{static_cast<std::int32_t>(i)});
    fixture.Add(0, 0, 0, ValueSuperCall{static_cast<std::uint16_t>(count), {}}, true, inputs, LanguageEffect::kUserCode);
    fixture.Add(0, 1, 4, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
    fixture.graph.blocks = {{{0}, 2, {0}, 0}};
    auto syntax = fixture.Syntax(); syntax.callable = CallableKind::kDerivedConstructor;
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    const auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, 2, 0, {}});
    Check(std::holds_alternative<ConstructedFunction>(built));
    auto tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    Check(tree.arguments.size() == count);
    const auto& original=*std::get<ConstructedFunction>(built).flow->original;
    Check(test::CheckPreservedCompletions(tree,original)==1);
    if (count > 1) {
      std::swap(tree.arguments.front(), tree.arguments.back());
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
      Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
      std::swap(tree.arguments.front(), tree.arguments.back());
    }
    bool found = false;
    for (auto& node : tree.expressions) {
      if (auto* call = std::get_if<SuperCallExpr>(&node.expression)) {
        Check(std::get<ArgumentRange>(call->arguments).count == count); found = true;
        ++std::get<ArgumentRange>(call->arguments).count;
      }
    }
    Check(found && std::holds_alternative<TreeStructureError>(VerifyTreeStructure(tree)));
  }
}
void CallTree(CallCase kind, std::uint32_t count, bool computed) {
  using namespace analysis;
  Fixture fixture;
  if (computed)
    fixture.Add(0, 0, 0, ValuePropertyRead{}, true,
        {{OperandRole::kBase, ValueId{1}}, {OperandRole::kKey, ValueId{0}}}, kRead);
  else fixture.Add(0, 0, 0, ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{1}}}, kRead);
  std::vector<std::pair<OperandRole, ValueOperand>> inputs;
  inputs.emplace_back(kind == CallCase::kConstruct ? OperandRole::kConstructor : OperandRole::kCallee, ValueId{2});
  if (kind == CallCase::kMember) inputs.emplace_back(OperandRole::kReceiver, ValueId{1});
  for (std::uint32_t i = 0; i < count; ++i)
    inputs.emplace_back(OperandRole::kArgument, analysis::IntegerLiteral{static_cast<std::int32_t>(i)});
  const ValueOperation operation = kind == CallCase::kConstruct ? ValueOperation{ValueConstruct{count}} :
      ValueOperation{ValueInvoke{kind == CallCase::kMember ? InvokeReceiver::kExplicit : InvokeReceiver::kUndefined, count}};
  fixture.Add(0, 1, 4, operation, true, inputs, LanguageEffect::kUserCode);
  fixture.Add(0, 2, 8, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{3}}});
  fixture.graph.blocks = {{{0}, 3, {0}, 0}};
  const auto built = fixture.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(tree.arguments.size() == count);
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  std::optional<ExprId> call;
  for (std::uint32_t i = 0; i < tree.expressions.size(); ++i)
    if (std::holds_alternative<CallExpr>(tree.expressions[i].expression) ||
        std::holds_alternative<ConstructExpr>(tree.expressions[i].expression)) call = ExprId{i};
  Check(call.has_value());
  if (kind != CallCase::kConstruct) {
    auto forged = tree;
    auto& node = std::get<CallExpr>(forged.expressions[call->value].expression);
    node.reference = kind == CallCase::kMember ? CallReference::kValue : CallReference::kMember;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(forged)));
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(forged)));
  }
  if (count >= 2) {
    auto forged = tree;
    std::swap(forged.arguments[0], forged.arguments[1]);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(forged)));
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(forged)));
    forged = tree;
    forged.arguments[1] = forged.arguments[0];
    Check(std::get<TreeStructureError>(VerifyTreeStructure(forged)) == TreeStructureError::kOwnership);
  }
  auto orphan = tree;
  orphan.arguments.push_back(*call);
  Check(std::get<TreeStructureError>(VerifyTreeStructure(orphan)) == TreeStructureError::kOwnership);
  auto invalid = tree;
  std::visit([&](auto& node) {
    using T = std::decay_t<decltype(node)>;
    if constexpr (std::is_same_v<T, CallExpr>) ++node.arguments.count;
    else if constexpr (std::is_same_v<T, ConstructExpr>) ++std::get<ArgumentRange>(node.arguments).count;
  }, invalid.expressions[call->value].expression);
  Check(std::get<TreeStructureError>(VerifyTreeStructure(invalid)) == TreeStructureError::kRange);
}
void ComputedStoreTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueNamedRead{{0}}, true,
      {{OperandRole::kBase, ValueId{0}}}, kRead);
  fixture.Add(0, 1, 4, ValuePropertyWrite{}, false,
      {{OperandRole::kBase, ValueId{1}}, {OperandRole::kKey, ValueId{0}},
       {OperandRole::kStoredValue, ValueId{2}}}, kWrite);
  fixture.Add(0, 2, 8, ValueReturn{}, false,
      {{OperandRole::kReturnValue, ValueId{1}}});
  fixture.graph.blocks = {{{0}, 3, {0}, 0}};
  const auto built = fixture.Build();
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto& original=*std::get<ConstructedFunction>(built).flow->original;
  const auto prepared=std::get<SourceVariables>(PrepareSourceVariables(tree));
  const auto& bindings=prepared.bindings;
  LegacyFlowProjection projection{bindings.aliases,bindings.literals,bindings.replacements,
      bindings.omitted,bindings.evaluations,bindings.normal_stores,bindings.statements,{},
      bindings.storage,bindings.undefined_stores,bindings.declaration_values,bindings.declaration_completions};
  projection.original=&original;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  bool original_write=false;
  for(const auto& property:flow.properties)if(property.kind==FlowReferenceKind::kWrite) {
    Check(property.original_base&&property.original_key);
    Check(flow.normal_exits[property.site.value]==property.normal);
    for(const auto pair:{std::pair{*property.original_base,OperandRole::kBase},std::pair{*property.original_key,OperandRole::kKey}}) {
      bool found=false;
      for(std::size_t i=0;i<pair.first.count;++i) {
        const auto& input=original.inputs[pair.first.first+i];
        if(input.occurrence) {const auto& use=original.uses[input.occurrence->value];found|=use.owner==std::variant<OpId,ValueId>{OpId{1}}&&use.role==pair.second;}
      }
      Check(found);
    }
    original_write=true;
  }
  Check(original_write);
  bool checked = false;
  auto sloppy = tree;
  sloppy.strictness = Strictness::kSloppy;
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(sloppy)));
  for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[i].expression);
    if (!assignment) continue;
    const auto* member = std::get_if<MemberTarget>(&assignment->target);
    if (!member) continue;
    Check(std::holds_alternative<ComputedKey>(member->key));
    auto forged = tree;
    auto& target = std::get<MemberTarget>(std::get<AssignmentExpr>(forged.expressions[i].expression).target);
    std::swap(target.base, std::get<ComputedKey>(target.key).expression);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(forged)));
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(forged)));
    checked = true;
  }
  Check(checked);
}
void LoopTree() {
  auto fixture = BranchFixture();
  // The body retains the two effectful property operations, then takes the
  // original edge back to the header. The header read is evaluated each time.
  fixture.graph.edges[2].target = {0};
  const auto built = fixture.Build();
  const auto* constructed = std::get_if<ConstructedFunction>(&built);
  Check(constructed != nullptr);
  const auto& tree = constructed->tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  std::size_t loops = 0, breaks = 0, continues = 0;
  for (std::size_t i = 0; i < tree.statements.size(); ++i) {
    const auto& statement = tree.statements[i];
    loops += std::holds_alternative<LoopStmt>(statement.statement);
    breaks += std::holds_alternative<BreakStmt>(statement.statement);
    continues += std::holds_alternative<ContinueStmt>(statement.statement);
    if (const auto* transfer = std::get_if<ContinueStmt>(&statement.statement)) {
      auto changed = tree;
      changed.statements[i].statement = BreakStmt{transfer->target};
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(changed)));
      Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
      changed = tree;
      changed.origins[statement.origin.value] = EdgeOrigin{{0}};
      Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    }
  }
  Check(loops == 1 && breaks == 1 && continues == 1);
  auto changed = tree;
  for (auto& origin : changed.origins)
    if (auto* loop = std::get_if<LoopOrigin>(&origin)) loop->header = {1};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
}
void FreshAggregates() {
  using namespace analysis;
  for (const bool array : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 0, array ? ValueOperation{ValueArrayAllocation{}} :
        ValueOperation{ValueObjectAllocation{}}, true, {}, LanguageEffect::kAllocation);
    if (array) {
      fixture.graph.ops[0].before_throw = LanguageEffect::kNone;
      fixture.graph.ops[0].exceptional = ExceptionalCompletion::kImpossible;
    }
    // Two references must observe the very same allocation, not two literals.
    fixture.Add(0, 1, 2, ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, ValueId{2}}}, kWrite);
    fixture.Add(0, 2, 5, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
    fixture.graph.blocks = {{{0}, 3, {0}, 0}};
    const auto built = fixture.Build();
    const auto* result = std::get_if<ConstructedFunction>(&built);
    Check(result && std::holds_alternative<TreeSemantics>(fixture.Verify(result->tree)));
    std::size_t allocations = 0;
    for (std::size_t i = 0; i < result->tree.expressions.size(); ++i) {
      const auto& expression = result->tree.expressions[i].expression;
      if (!std::holds_alternative<EmptyArrayExpr>(expression) &&
          !std::holds_alternative<EmptyObjectExpr>(expression)) continue;
      ++allocations;
      auto changed = result->tree;
      changed.expressions[i].expression = array ? TreeExpression{EmptyObjectExpr{}} : TreeExpression{EmptyArrayExpr{}};
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(changed)));
      Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    }
    Check(allocations == 1);
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    const auto flow = std::get<TreeFlow>(VerifyTreeFlow(fixture.graph, control, evaluation, result->tree));
    // One allocation can be retained in a temporary or returned through the
    // store's value. Both preserve identity; never require a storage layout.
    const auto return_use = fixture.graph.ops[2].first_use;
    const bool assignment = return_use.value < evaluation.assignment_values.size() &&
        evaluation.assignment_values[return_use.value] == OpId{1};
    Check(flow.snapshots[0].has_value() ||
        (assignment && evaluation.operations[0].kind == EvaluationKind::kInline));
  }
}
void OwnDefinitionRefusal() {
  using namespace analysis;
  for (const auto kind : {OwnWriteKind::kStore, OwnWriteKind::kDefineField}) {
    Fixture fixture;
    constexpr std::uint16_t kCacheSlot = 0;
    fixture.Add(0, 0, 0, ValueOwnWrite{kind, {0}, kCacheSlot}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, ValueId{1}}}, kWrite);
    fixture.Add(0, 1, 5, ValueReturn{}, false,
        {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
    fixture.graph.blocks = {{{0}, 2, {0}, 0}};
    // A typed imported definition cannot acquire assignment semantics through
    // the ordinary property writer without a separate descriptor/identity proof.
    Check(std::get<EvaluationFailure>(BuildEvaluationPlan(fixture.graph)) ==
        EvaluationError::kUnsupportedOperation);
  }
}
void ReceiverFields() {
  using namespace analysis;
  for (const bool split : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 0, ValueFrameThis{}, true, {});
    if (split) fixture.Add(0, 1, 1, ValueJump{}, false, {});
    const auto field = fixture.Add(split ? 1 : 0, split ? 0 : 1, 2,
        ValueOwnWrite{OwnWriteKind::kDefineField, {0}, 0}, false,
        {{OperandRole::kBase, ValueId{2}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{42}}}, kWrite);
    fixture.constants[field.value] = NameId{1};
    fixture.Add(split ? 1 : 0, split ? 1 : 2, 3, ValueReturn{}, false,
        {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
    fixture.graph.blocks = split ? std::vector<WorkBlock>{{{0}, 2, {0}, 1}, {{2}, 2, {1}, 0}} :
        std::vector<WorkBlock>{{{0}, 3, {0}, 0}};
    if (split) fixture.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}};
    auto built = fixture.Build();
    Check(std::holds_alternative<ConstructedFunction>(built));
    auto tree = std::get<ConstructedFunction>(std::move(built)).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto expression = std::get<ExprId>(tree.operations[field.value].node);
    Check(std::holds_alternative<FieldDefinitionExpr>(tree.expressions[expression.value].expression));
    auto changed = tree;
    const auto receiver = std::get<FieldDefinitionExpr>(changed.expressions[expression.value].expression).receiver;
    const auto read = std::get<ExprId>(tree.operations[0].node);
    changed.expressions[read.value].expression = ThisExpr{{tree.owner.value + 1}};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    changed = tree;
    changed.expressions[receiver.value].expression = SymbolExpr{tree.parameters[0].symbol};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    changed = tree;
    changed.expressions[expression.value].expression = AssignmentExpr{
        MemberTarget{receiver, NameId{1}}, std::get<FieldDefinitionExpr>(tree.expressions[expression.value].expression).value};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
  }
}
void PrivateReceiverFields() {
  using namespace analysis;
  constexpr PrivateFieldId id{{7}, {11}, 2};
  for (const bool split : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 0, ValueFrameThis{}, true, {});
    if (split) fixture.Add(0, 1, 1, ValueJump{}, false, {});
    const auto field = fixture.Add(split ? 1 : 0, split ? 0 : 1, 2, ValuePrivateField{id, PrivateFieldAction::kDefine}, false,
        {{OperandRole::kBase, ValueId{2}}, {OperandRole::kStoredValue, analysis::IntegerLiteral{42}}}, kWrite);
    fixture.Add(split ? 1 : 0, split ? 1 : 2, 3, ValueReturn{}, false,
        {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
    fixture.graph.blocks = split ? std::vector<WorkBlock>{{{0}, 2, {0}, 1}, {{2}, 2, {1}, 0}} :
        std::vector<WorkBlock>{{{0}, 3, {0}, 0}};
    if (split) fixture.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}};
    auto built = fixture.Build();
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto expression = std::get<ExprId>(tree.operations[field.value].node);
    const auto* definition = std::get_if<FieldDefinitionExpr>(&tree.expressions[expression.value].expression);
    Check(definition && std::get<PrivateFieldId>(definition->key) == id);
    auto changed = tree;
    changed.expressions[expression.value].expression = PrivateFieldExpr{
        id, PrivateFieldAction::kWrite, definition->receiver, definition->value};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    changed = tree;
    auto wrong_key = *definition;
    wrong_key.key = PrivateFieldId{id.creator, id.creation, 3};
    changed.expressions[expression.value].expression = wrong_key;
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    changed = tree;
    changed.expressions[definition->receiver.value].expression = SymbolExpr{tree.parameters[0].symbol};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(changed)));
    std::ostringstream standalone;
    Check(std::get<TreePrintFailure>(PrintFunctionTree(tree, standalone)) == TreePrintError::kUnsupportedContext);
  }
}
void DebuggerTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueDebugger{}, false, {});
  fixture.graph.ops[0].normal = LanguageEffect::kDebugger;
  fixture.Add(0, 1, 1, ValueReturn{}, false,
      {{OperandRole::kReturnValue, SpecialValue::kTrue}});
  fixture.graph.blocks = {{{0}, 2, {0}, 0}};
  auto built = fixture.Build();
  auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto statement = std::get<StmtId>(tree.operations[0].node);
  Check(std::holds_alternative<DebuggerStmt>(tree.statements[statement.value].statement));
  tree.statements[statement.value].statement = ReturnStmt{};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
}
void CreationSelfTree() {
  using namespace analysis;
  for (const auto kind : {CallableKind::kFunction, CallableKind::kArrow, CallableKind::kAsyncFunction,
                          CallableKind::kAsyncArrow, CallableKind::kGenerator}) {
    Fixture fixture;
    fixture.Add(0, 0, 0, ValueFrameFunction{}, true, {});
    fixture.Add(0, 1, 1, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
    fixture.graph.blocks = {{{0}, 2, {0}, 0}};
    auto syntax = fixture.Syntax();
    syntax.callable = kind;
    syntax.inferred_name = NameId{0}; // Runtime name equals the recovered parameter name.
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    const auto build = [&] {
      return BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, 2, 0, {}});
    };
    const auto built = build();
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(tree.self && tree.self_form == SelfForm::kCreationBinding);
    const auto& self = tree.symbols[tree.self->value];
    Check(self.evidence == NameEvidence::kSynthesized && self.name != tree.inferred_name);
    Check(tree.symbols[tree.parameters[0].symbol.value].name == tree.inferred_name);
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
    Check(std::get<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)).abi.frame_function_reads == 1);
    const auto reject = [&](auto change) {
      auto copy = tree; change(copy);
      Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(copy)));
    };
    reject([](auto& copy) { copy.self_form = SelfForm::kNamedFunction; });
    reject([](auto& copy) { copy.symbols[copy.self->value].name = *copy.inferred_name; });
    reject([](auto& copy) { copy.symbols[copy.self->value].evidence = NameEvidence::kMetadata; });
    reject([](auto& copy) { copy.symbols[copy.self->value].declaration = DeclarationKind::kLet; });
    reject([](auto& copy) { copy.identity.contract = static_cast<SourceContract>(0); });
    reject([](auto& copy) { copy.inferred_name.reset(); });
    syntax.identity.contract = SourceContract::kLanguageSourceV5;
    Check(std::holds_alternative<ConstructedFunction>(build()));
  }
}
void CallableEntryTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.graph.values.push_back({EntryDefinition{CallableEntry{}}, ValueKinds::Language(), {}});
  fixture.Add(0, 0, 0, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
  fixture.graph.blocks = {{{0}, 1, {0}, 0}};
  auto syntax = fixture.Syntax();
  syntax.callable = CallableKind::kFunction;
  syntax.inferred_name = NameId{1};
  const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
  const auto result = BuildFunctionTree(fixture.graph, control, evaluation, syntax,
                                       {fixture.constants, 2, 0, {}});
  const auto& tree = std::get<ConstructedFunction>(result).tree;
  const auto returned = std::get<StmtId>(tree.operations.front().node);
  const auto value = *std::get<ReturnStmt>(tree.statements[returned.value].statement).value;
  Check(tree.self && std::get<SymbolExpr>(tree.expressions[value.value].expression).symbol == *tree.self);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 2, {.function_slot = true}));
  const auto abi = std::get<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)).abi;
  Check(abi.frame_function_reads == 0 && abi.self_references == 1 && abi.callable == AbiObservation::kFrameIdentity);
  const auto without_slot = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(fixture.graph, tree, without_slot, 1)) == FunctionAbiError::kEntry);
  auto forged = tree;
  forged.expressions[value.value].expression = SymbolExpr{tree.parameters.front().symbol};
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(forged)));
}
void FrameFunctionTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueFrameFunction{}, true, {});
  fixture.Add(0, 1, 1, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
  fixture.graph.blocks = {{{0}, 2, {0}, 0}};
  auto syntax = fixture.Syntax();
  syntax.callable = CallableKind::kFunction;
  syntax.inferred_name = NameId{1};
  const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
  auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, 2, 0, {}});
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto tree = std::get<ConstructedFunction>(std::move(built)).tree;
  Check(tree.self.has_value());
  const auto& self = tree.symbols[tree.self->value];
  Check(self.kind == BindingKind::kFunctionSelf && self.declaration == DeclarationKind::kConst);
  Check(tree.scopes[tree.parameter_scope.value].parent == self.scope);
  Check(tree.scopes[self.scope.value].kind == ScopeKind::kFunctionSelf);
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  Check(!frame.function);
  const auto abi = std::get<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)).abi;
  Check(abi.frame_function_reads == 1 && abi.self_references == 1 &&
      abi.callable == AbiObservation::kFrameIdentity);
  const auto expression = std::get<ExprId>(tree.operations.front().node);
  Check(std::get<SymbolExpr>(tree.expressions[expression.value].expression).symbol == tree.self);
  const auto reject = [&](auto change) {
    auto copy = tree;
    change(copy);
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(copy)));
  };
  reject([](auto& copy) { copy.self.reset(); });
  reject([](auto& copy) { copy.symbols[copy.self->value].declaration = DeclarationKind::kLet; });
  reject([](auto& copy) { copy.scopes[copy.symbols[copy.self->value].scope.value].parent = copy.body_scope; });
  reject([](auto& copy) { copy.symbols[copy.parameters[0].symbol.value].name = *copy.inferred_name; });
  reject([](auto& copy) { copy.names[copy.inferred_name->value] = u"eval"; });
  reject([&](auto& copy) { copy.expressions[expression.value].expression = SymbolExpr{copy.parameters[0].symbol}; });
  for (const auto kind : {CallableKind::kArrow, CallableKind::kMethod, CallableKind::kDerivedConstructor,
                         CallableKind::kAsyncMethod, CallableKind::kAsyncArrow})
    reject([&](auto& copy) { copy.callable = kind; });
  auto async = tree;
  async.callable = CallableKind::kAsyncFunction;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(async)));
  Check(std::get<ConstructedAbi>(BuildFunctionAbi(fixture.graph, async, frame, 1)).abi.frame_function_reads == 1);
  auto global = tree;
  global.expressions[expression.value].expression = GlobalNameExpr{*tree.inferred_name};
  const GlobalScope scope{};
  Check(std::get<TreeGlobalError>(VerifyTreeGlobals(global, &scope)) == TreeGlobalError::kShadowed);
  syntax.inferred_name.reset();
  Check(std::holds_alternative<FunctionTreeFailure>(BuildFunctionTree(fixture.graph, control, evaluation,
      syntax, {fixture.constants, 2, 0, {}})));
}
// A source-native entry value needs no private save, whether the shared
// evaluator places it at an eager occurrence or across a split block/effect.
// Getter snapshots and mutable cells must remain independent (SnapshotTree,
// capture_tree_test). These tests inspect fresh correspondence, not just text.
void InvocationBindingTrees() {
  using namespace analysis;
  for (const bool rest : {false, true}) for (const bool split : {false, true})
      for (const bool getter : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 10, rest ? ValueOperation{ValueRestArguments{0}}
        : ValueOperation{ValueFrameFunction{}}, true, {});
    if (split) fixture.Add(0, 1, 19, ValueJump{}, false, {});
    const auto block = split ? 1u : 0u;
    auto order = split ? 0u : 1u;
    if (getter) fixture.Add(block, order++, 32, ValueNamedRead{{0}}, true,
        {{OperandRole::kBase, ValueId{rest ? 2u : 0u}}}, kRead);
    const auto comparison = fixture.Add(block, order++, 47, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, ValueId{2}}, {OperandRole::kRight, ValueId{2}}});
    fixture.Add(block, order, 58, ValueReturn{}, false,
        {{OperandRole::kReturnValue, *fixture.graph.ops[comparison.value].result}});
    if (split) {
      fixture.graph.blocks = {{{0}, 2, {0}, 1}, {{2}, order + 1, {1}, 0}};
      fixture.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}};
    } else fixture.graph.blocks = {{{0}, order + 1, {0}, 0}};
    auto syntax = fixture.Syntax();
    syntax.callable = CallableKind::kFunction;
    if (rest) syntax.parameters[0].rest = true;
    else syntax.inferred_name = NameId{1};
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    Check(evaluation.operations[0].temporary.has_value());
    auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, 2, 0, {}});
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(tree.symbols.size() == (rest ? 1 : 2));
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto source = std::get<ExprId>(tree.operations[0].node);
    const auto expected = rest ? tree.parameters[0].symbol : *tree.self;
    Check(std::get<SymbolExpr>(tree.expressions[source.value].expression).symbol == expected);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
    const auto abi = BuildFunctionAbi(fixture.graph, tree, frame, rest ? 0 : 1);
    Check(std::holds_alternative<ConstructedAbi>(abi));
    if (rest) {
      const auto& formal = std::get<ConstructedAbi>(abi).abi.parameters[0];
      Check(formal.reads.operands == 0 && formal.reads.references >= 2 && formal.writes == 0);
    }
    std::ostringstream text;
    const auto printed = PrintFunctionTree(tree, text);
    Check(std::holds_alternative<PrintedFunction>(printed));
    Check(!abcd::test::HasNumberedName(text.str(), "value"));
    if (evaluation.operations[0].kind == EvaluationKind::kRoot) {
      const auto range = std::get<PrintedFunction>(printed).expressions[source.value];
      Check(range.begin == range.end);
    }
    auto wrong = tree;
    if (rest) wrong.parameters[0].rest = false;
    else wrong.expressions[source.value].expression = SymbolExpr{tree.parameters[0].symbol};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(wrong)));
    if (rest) {
      wrong = tree;
      const auto binary = std::get<ExprId>(tree.operations[comparison.value].node);
      const auto right = std::get<BinaryExpr>(tree.expressions[binary.value].expression).right;
      const ExprId value{static_cast<std::uint32_t>(wrong.expressions.size())};
      wrong.expressions.push_back({TreeLiteral{BooleanLiteral{false}}, wrong.expressions[right.value].origin});
      wrong.expressions[right.value].expression = AssignmentExpr{SymbolTarget{expected}, value};
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(wrong)));
      Check(std::get<TreeSemanticError>(fixture.Verify(wrong)) == TreeSemanticError::kFlow);
    }
  }
}
void InvocationBranchBindings() {
  using namespace analysis;
  for (const bool rest : {false, true}) for (const bool copy : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 8, rest ? ValueOperation{ValueRestArguments{1}}
        : ValueOperation{ValueFrameFunction{}}, true, {});
    ValueId value{2}; auto order = 1u;
    if (copy) {
      const auto copied = fixture.Add(0, order++, 13, ValueCopy{}, true, {{OperandRole::kInput, value}});
      value = *fixture.graph.ops[copied.value].result;
    }
    const auto test = fixture.Add(0, order++, 29, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, ValueId{0}}, {OperandRole::kRight, SpecialValue::kNull}});
    fixture.Add(0, order++, 37, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
        {{OperandRole::kCondition, *fixture.graph.ops[test.value].result}});
    const auto comparison = fixture.Add(1, 0, 54, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, value}, {OperandRole::kRight, value}});
    fixture.Add(1, 1, 61, ValueReturn{}, false,
        {{OperandRole::kReturnValue, *fixture.graph.ops[comparison.value].result}});
    fixture.Add(2, 0, 89, ValueReturn{}, false, {{OperandRole::kReturnValue, value}});
    fixture.graph.blocks = {{{0}, order, {0}, 2}, {{order}, 2, {2}, 0}, {{order + 2}, 1, {2}, 0}};
    fixture.graph.edges = {{{0}, {2}, FlowEdgeKind::kTaken, 0}, {{0}, {1}, FlowEdgeKind::kFallthrough, 1}};
    auto syntax = fixture.Syntax(); syntax.callable = CallableKind::kFunction;
    if (rest) {
      syntax.names.push_back(u"args");
      syntax.parameters.push_back({NameId{2}, NameEvidence::kDebugRange});
      syntax.parameters.back().rest = true;
    } else syntax.inferred_name = NameId{1};
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, static_cast<std::uint32_t>(syntax.names.size()), 0, {}});
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto native = rest ? tree.parameters[1].symbol : *tree.self;
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, rest ? 2 : 1, {}));
    Check(std::holds_alternative<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)));
    const auto expression = std::get<ExprId>(tree.operations[0].node);
    Check(std::get<SymbolExpr>(tree.expressions[expression.value].expression).symbol == native);
    Check(tree.symbols[native.value].kind == (rest ? BindingKind::kParameter : BindingKind::kFunctionSelf));
  }
}
void RetainedReceiverBranches() {
  using namespace analysis;
  for (const bool initialized : {false, true}) for (const bool copy : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 8, initialized ? ValueOperation{ValueSuperCall{0, {}}}
        : ValueOperation{ValueFrameThis{}}, true, {}, initialized ? LanguageEffect::kUserCode : LanguageEffect::kNone);
    ValueId value{2}; auto order = 1u;
    if (copy) {
      const auto copied = fixture.Add(0, order++, 13, ValueCopy{}, true, {{OperandRole::kInput, value}});
      value = *fixture.graph.ops[copied.value].result;
    }
    const auto test = fixture.Add(0, order++, 29, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, ValueId{0}}, {OperandRole::kRight, SpecialValue::kNull}});
    fixture.Add(0, order++, 37, ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, false,
        {{OperandRole::kCondition, *fixture.graph.ops[test.value].result}});
    const auto comparison = fixture.Add(1, 0, 54, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, value}, {OperandRole::kRight, value}});
    fixture.Add(1, 1, 61, ValueReturn{}, false,
        {{OperandRole::kReturnValue, *fixture.graph.ops[comparison.value].result}});
    fixture.Add(2, 0, 89, ValueReturn{}, false, {{OperandRole::kReturnValue, value}});
    fixture.graph.blocks = {{{0}, order, {0}, 2}, {{order}, 2, {2}, 0}, {{order + 2}, 1, {2}, 0}};
    fixture.graph.edges = {{{0}, {2}, FlowEdgeKind::kTaken, 0}, {{0}, {1}, FlowEdgeKind::kFallthrough, 1}};
    auto syntax = fixture.Syntax();
    syntax.callable = initialized ? CallableKind::kDerivedConstructor : CallableKind::kFunction;
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, static_cast<std::uint32_t>(syntax.names.size()), 0, {}});
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    Check(tree.symbols.size() == 1);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
    Check(std::holds_alternative<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1)));
    const auto comparison_expr = std::get<ExprId>(tree.operations[comparison.value].node);
    const auto right = std::get<BinaryExpr>(tree.expressions[comparison_expr.value].expression).right;
    Check(std::get<ThisExpr>(tree.expressions[right.value].expression).owner == tree.owner);
    auto wrong = tree;
    wrong.expressions[right.value].expression = SymbolExpr{tree.parameters[0].symbol};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(wrong)));
  }
}
void FrameReceiverTree() {
  using namespace analysis;
  Fixture fixture;
  fixture.Add(0, 0, 0, ValueFrameThis{}, true, {});
  fixture.Add(0, 1, 1, ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
  fixture.graph.blocks = {{{0}, 2, {0}, 0}};
  auto built = fixture.Build();
  auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  Check(!frame.this_value);
  const auto abi = std::get<ConstructedAbi>(BuildFunctionAbi(fixture.graph, tree, frame, 1));
  Check(abi.abi.receiver.operands == 0 && abi.abi.frame_receiver_reads == 1 &&
      abi.abi.receiver.references == 1);
  const auto expression = std::get<ExprId>(tree.operations[0].node);
  auto& receiver = std::get<ThisExpr>(tree.expressions[expression.value].expression);
  ++receiver.owner.value;
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  --receiver.owner.value;
  fixture.graph.values[2].domain = ValueKinds::Unknown();
  Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  fixture.graph.values[2].domain = ValueKinds::Language();
  for (const auto kind : {CallableKind::kArrow, CallableKind::kAsyncArrow, CallableKind::kDerivedConstructor}) {
    tree.callable = kind;
    Check(std::get<FunctionAbiError>(BuildFunctionAbi(fixture.graph, tree, frame, 1)) ==
        FunctionAbiError::kReceiver);
  }
}
void RetainedReceiverTrees() {
  using namespace analysis;
  for (const bool initialized : {false, true}) for (const bool split : {false, true})
      for (const bool copy : {false, true}) for (const bool getter : {false, true}) {
    Fixture fixture;
    fixture.Add(0, 0, 8, initialized ? ValueOperation{ValueSuperCall{0, {}}} :
        ValueOperation{ValueFrameThis{}}, true, {}, initialized ? LanguageEffect::kUserCode : LanguageEffect::kNone);
    ValueId receiver{2}; auto order = 1u;
    if (copy) {
      const auto copied = fixture.Add(0, order++, 13, ValueCopy{}, true, {{OperandRole::kInput, receiver}});
      receiver = *fixture.graph.ops[copied.value].result;
    }
    if (split) fixture.Add(0, order++, 21, ValueJump{}, false, {});
    const auto prefix = order; const auto block = split ? 1u : 0u;
    if (split) order = 0;
    if (getter) {
      const auto callee = fixture.Add(block, order++, 34, ValueNamedRead{{0}}, true,
          {{OperandRole::kBase, receiver}}, kRead);
      fixture.Add(block, order++, 41, ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
          {{OperandRole::kCallee, *fixture.graph.ops[callee.value].result}, {OperandRole::kReceiver, receiver}},
          LanguageEffect::kUserCode);
    }
    const auto comparison = fixture.Add(block, order++, 49, ValueBinary{BinaryOperator::kStrictEqual}, true,
        {{OperandRole::kLeft, receiver}, {OperandRole::kRight, receiver}});
    fixture.Add(block, order++, 61, ValueReturn{}, false,
        {{OperandRole::kReturnValue, *fixture.graph.ops[comparison.value].result}});
    if (split) {
      fixture.graph.blocks = {{{0}, prefix, {0}, 1}, {{prefix}, order, {1}, 0}};
      fixture.graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}};
    } else fixture.graph.blocks = {{{0}, order, {0}, 0}};
    auto syntax = fixture.Syntax();
    syntax.callable = initialized ? CallableKind::kDerivedConstructor : CallableKind::kFunction;
    const auto control = std::get<ControlPlan>(BuildControlPlan(fixture.graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(fixture.graph));
    Check(evaluation.operations[0].temporary.has_value());
    const auto built = BuildFunctionTree(fixture.graph, control, evaluation, syntax, {fixture.constants, 2});
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(tree.symbols.size() == 1 && std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto binary = std::get<ExprId>(tree.operations[comparison.value].node);
    const auto right = std::get<BinaryExpr>(tree.expressions[binary.value].expression).right;
    Check(std::get<ThisExpr>(tree.expressions[right.value].expression).owner == tree.owner);
    auto wrong = tree; wrong.expressions[right.value].expression = SymbolExpr{tree.parameters[0].symbol};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(wrong)));
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(wrong)));
    wrong = tree;
    const auto original = std::get<ExprId>(tree.operations[0].node);
    wrong.expressions[original.value].expression = ThisExpr{tree.owner};
    if (initialized) Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(wrong)));
    if (!initialized) {
      std::ostringstream text;
      Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, text)));
      Check(!abcd::test::HasNumberedName(text.str(), "value"));
    }
  }
}
void PointOrderedBindingFacts() {
  const std::array<LiveBinding, 2> sparse{{{{2}, {5}}, {{6}, {3}}}};
  const PointBindingIndex index(std::span<const LiveBinding>(sparse), 10, 7, std::identity{});
  Check(index.Find({{2}, {5}}) == 0 && index.Find({{6}, {3}}) == 1);
  for (unsigned point : {0U, 1U, 3U, 5U, 7U, 9U, 10U})
    Check(!index.Find({{point}, {5}}));
  Check(!index.Find({{6}, {2}}) && !index.Find({{2}, {6}}));

  PointBindingOffsets storage(std::pmr::new_delete_resource());
  const auto rebind = [&](std::initializer_list<LiveBinding> input) {
    const std::span<const LiveBinding> rows{input.begin(), input.size()};
    const PointBindingIndex current(rows, 10, 7, std::identity{}, storage);
    for (unsigned p = 0; p <= 10; ++p) {
      for (unsigned b = 0; b <= 7; ++b) {
        const LiveBinding key{{p}, {b}};
        const auto found = current.Find(key);
        const auto expected = std::find(rows.begin(), rows.end(), key);
        Check(found.has_value() == (expected != rows.end()));
        if (found) Check(*found == static_cast<std::size_t>(expected - rows.begin()));
      }
    }
  };
  rebind({{{2}, {1}}, {{2}, {3}}, {{6}, {2}}});
  rebind({{{2}, {0}}, {{2}, {6}}, {{6}, {4}}});  // New keys, same offsets.
  rebind({{{2}, {0}}, {{5}, {1}}, {{6}, {4}}});
  rebind({{{2}, {0}}, {{6}, {4}}});
  rebind({});
  rebind({{{0}, {1}}, {{9}, {2}}});
  bool rejected = false;
  try {
    rebind({{{1}, {2}}, {{4}, {3}}, {{4}, {3}}});
  } catch (TreeStructureError error) {
    rejected = error == TreeStructureError::kOwnership;
  }
  Check(rejected);
  rebind({{{1}, {2}}, {{4}, {3}}, {{8}, {1}}});
  rebind({{{1}, {2}}});
  for (const std::uint32_t points : {200U, 201U}) {
    for (const std::uint32_t bindings : {64U, 65U, 400U}) {
      LiveBindings facts(points, bindings);
      std::vector<LiveBinding> expected;
      for (auto point = points; point > 0; --point) {
        if (point % 3 == 0) continue;
        for (const auto binding : {bindings - 1, 0U, 1U}) {
          const LiveBinding fact{{point - 1}, {binding}};
          Check(facts.Insert(fact));
          Check(!facts.Insert(fact));
          expected.push_back(fact);
        }
      }
      std::sort(expected.begin(), expected.end());
      std::vector<LiveBinding> published;
      facts.Publish(published);
      Check(published == expected && facts.Size() == 0);
      const PointBindingIndex index(std::span<const LiveBinding>(published), points,
          bindings, std::identity{});
      for (std::size_t i = 0; i < published.size(); ++i)
        Check(index.Find(published[i]) == i);
      Check(!index.Find({{2}, {0}}));
      Check(!index.Find({{points}, {0}}));
      Check(!index.Find({{0}, {2}}));
    }
  }
}

}  // namespace
void RetainedOperandUses() {
  using namespace analysis;
  OperandUse raw{OpId{7}, OperandRole::kArgument, ReadPurpose::kProtocol,
                 Float64Bits{0x8000000000000000ULL}, {}, InputRead{{13}, 5}};
  const OriginalUse stored(raw);
  raw.input.reset();
  const auto expanded = stored.Expand();
  Check(expanded.owner == raw.owner && expanded.role == raw.role &&
        expanded.purpose == raw.purpose && expanded.operand == raw.operand &&
        expanded.input && expanded.input->site == InputSiteId{13} &&
        expanded.input->ordinal == 5 && !expanded.incoming);
  Check(!OriginalUse(raw).Input() && !OriginalUse(raw).Incoming());

  OperandUse phi{ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
                 ValueId{1}, EdgeId{9}, {}, UseId{0}, UseId{4}};
  const OriginalUse saved(phi);
  phi.incoming = MethodEntryKey{};
  auto restored = saved.Expand();
  Check(restored.previous == phi.previous && restored.next == phi.next &&
        restored.incoming && std::get<EdgeId>(*restored.incoming) == EdgeId{9});
  restored.incoming.reset();
  Check(std::get<EdgeId>(*saved.Incoming()) == EdgeId{9});
  phi.previous.reset();
  phi.next.reset();
  phi.life = ValueLife::kRemoved;
  const auto entry = OriginalUse(phi).Expand();
  Check(!entry.previous && !entry.next && entry.life == ValueLife::kRemoved &&
        entry.incoming && std::holds_alternative<MethodEntryKey>(*entry.incoming));
  phi.input = InputRead{{1}, 0};
  try {
    (void)OriginalUse(phi);
    Check(false);
  } catch (TreeStructureError error) {
    Check(error == TreeStructureError::kOwnership);
  }
}

int main(int argc,char** argv) {
  ForestAndFlowStorage();
  RetainedOperandUses();
  if (argc == 1) PointOrderedBindingFacts();
  for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
    // Four pinned lexical allocation encodings, including named metadata and
    // wide operands. The production classifier consumes their typed meaning.
    for(const auto allocation:{std::initializer_list<std::uint8_t>{0x09,1},
        {0xfd,2,1,0},{0xb6,1,0,0},{0xfd,3,1,0,0,0}})
      for(bool unreachable:{false,true})ResourceCauseImports(profile,unreachable,allocation);
  if(argc==1||(argc==2&&std::string_view(argv[1])=="--unit-loops")) {
    for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool reverse:{false,true})for(bool split:{false,true})for(bool reallocated:{false,true})
        OriginalUnitLoops(profile,reverse,split,reallocated,argc==2);
    if(argc==2)return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--environment-failures") {
    for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool reverse:{false,true})for(bool split:{false,true})for(bool reallocated:{false,true})OriginalEnvironmentFailures(profile,reverse,split,reallocated,true);
    return 0;
  }
  if(argc==1)for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
    for(bool reverse:{false,true})for(bool split:{false,true})for(bool reallocated:{false,true})OriginalEnvironmentFailures(profile,reverse,split,reallocated,false);
  if(argc==2&&std::string_view(argv[1])=="--store-calls") {
    for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool reverse:{false,true})for(bool split:{false,true})for(bool reallocated:{false,true})OriginalStoreCalls(profile,reverse,split,reallocated,true);
    return 0;
  }
  if(argc==1) {
    OriginalNumericStages();
    for(auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool reverse:{false,true})for(bool split:{false,true})for(bool reallocated:{false,true})OriginalStoreCalls(profile,reverse,split,reallocated,false);
    for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool lexical:{false,true})for(unsigned copies:{0U,4U})for(bool reverse:{false,true})for(bool split:{false,true})
        for(unsigned slots:lexical?std::initializer_list<unsigned>{1U,2U}:std::initializer_list<unsigned>{1U})
          OriginalStorePhases(profile,lexical,copies,3,reverse,split,slots);
    for(bool lexical:{false,true}) {
      std::vector<FlowConstructionCost> forward;
      for(bool reverse:{false,true}) {
        std::optional<FlowConstructionCost> previous;unsigned index=0;
        for(unsigned count:{200U,201U,400U,800U}) {
          const auto cost=OriginalStorePhases(abc::ProfileId::kDynamic1206,lexical,1,count,reverse);
          if(previous) {
            const double ratio=count==201?1.1:2.5;
            Check(cost.bytes<=ratio*previous->bytes);
          }
          if(reverse)Check(cost==forward[index]);else forward.push_back(cost);
          previous=cost;++index;
        }
      }
    }
    for(const auto profile:{abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for(bool reverse:{false,true})for(bool lexical:{false,true})for(unsigned copies:{0U,4U})OriginalBindingStores(profile,3,copies,reverse,lexical);
    for(bool reverse:{false,true})for(bool lexical:{false,true})for(unsigned count:{200U,201U,400U,800U})
      OriginalBindingStores(abc::ProfileId::kDynamic1206,count,1,reverse,lexical);
  }
  if(argc==2&&std::string_view(argv[1])=="--original-selection"){OriginalSelectionResults(true);return 0;}
  if(argc==2&&std::string_view(argv[1])=="--catch") {
    for(unsigned form=0;form<5;++form)for(bool split:{false,true})for(bool reallocated:{false,true})
      for(unsigned copies:{0U,1U})OriginalCatchValues(true,form,copies,split,reallocated);
    for(bool split:{false,true})for(bool reallocated:{false,true})
      for(unsigned copies:{200U,201U,400U,800U})OriginalCatchValues(true,0,copies,split,reallocated);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--definitions") {
    for(bool action:{false,true}) {
      for(const unsigned copies:{0U,1U,200U,201U,400U,800U})
        for(const bool reverse:{false,true})for(const bool split:{false,true})for(const bool arena:{false,true})OriginalSuccessfulDomains(copies,reverse,split,false,true,arena,action);
      for(const bool reverse:{false,true})for(const bool arena:{false,true})OriginalSuccessfulDomains(1,reverse,false,true,true,arena,action);
    }
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--original") {
    for(const unsigned copies:{0U,1U,200U,201U,400U,800U})
      for(const bool reverse:{false,true})for(const bool split:{false,true})for(const bool numeric:{false,true})for(const bool arena:{false,true})
        OriginalNumericSnapshots(true,copies,reverse,split,numeric,arena);
    return 0;
  }
  RetainedReceiverTrees();
  RetainedReceiverBranches();
  ReceiverFields();
  PrivateReceiverFields();
  SuperTree();
  ConstructorGuardAnchors();
  DerivedEntryValue();
  UnprovedTryRefusal();
  for (const analysis::ValueOperation operation : {
      analysis::ValueOperation{analysis::ValueGlobalObject{}},
      analysis::ValueOperation{analysis::ValueSymbolConstructor{}}}) {
    Fixture fixture;
    fixture.Add(0, 0, 0, operation, true, {});
    fixture.Add(0, 1, 1, analysis::ValueReturn{}, false,
        {{analysis::OperandRole::kReturnValue, analysis::ValueId{2}}});
    fixture.graph.blocks = {{{0}, 2, {0}, 0}};
    auto tree = std::get<ConstructedFunction>(fixture.Build()).tree;
    Check(std::holds_alternative<TreeSemantics>(fixture.Verify(tree)));
    const auto expression = std::get<ExprId>(tree.operations.front().node);
    const bool realm = std::holds_alternative<analysis::ValueGlobalObject>(operation);
    Check(realm ? std::holds_alternative<RealmObjectExpr>(tree.expressions[expression.value].expression) :
        std::holds_alternative<SymbolConstructorExpr>(tree.expressions[expression.value].expression));
    tree.expressions[expression.value].expression = realm ? TreeExpression{SymbolConstructorExpr{}} : TreeExpression{RealmObjectExpr{}};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
    tree.expressions[expression.value].expression = GlobalNameExpr{{1}};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
    tree.expressions[expression.value].expression = ThisExpr{tree.owner};
    Check(std::holds_alternative<TreeSemanticError>(fixture.Verify(tree)));
  }
  for(bool reverse:{false,true})for(bool split:{false,true})OriginalSuccessfulDomains(1,reverse,split,false,false,false,true);
  OriginalSelectionResults();
  OriginalNumericSnapshots();
  for(const unsigned copies:{0U,1U,200U,201U})
    for(const bool reverse:{false,true})for(const bool split:{false,true})OriginalSuccessfulDomains(copies,reverse,split);
  for(const bool reverse:{false,true})OriginalSuccessfulDomains(1,reverse,false,true);
  CreationSelfTree();
  FrameFunctionTree();
  CallableEntryTree();
  InvocationBindingTrees();
  InvocationBranchBindings();
  FrameReceiverTree();
  DebuggerTree();
  ThrowTree();
  ComputedStoreTree();
  EmptyTakenBranch();
  PreserveReferenceGuards();
  BoundedNestedGuard();
  SequencedGuard();
  SharedConditionTree();
  PredicateEvidence();
  MixedConditionTree();
  BranchTree();
  SnapshotTree();
  NameAndConstantRefusals();
  PredicateSnapshot();
  SemanticMutations();
  GlobalTree();
  LoopTree();
  FreshAggregates();
  OwnDefinitionRefusal();
  for (const auto kind : {CallCase::kValue, CallCase::kMember, CallCase::kConstruct})
    for (const std::uint32_t count : {0U, 1U, 3U, 200U, 201U, 4096U})
      for (const bool computed : {false, true}) CallTree(kind, count, computed);
}
