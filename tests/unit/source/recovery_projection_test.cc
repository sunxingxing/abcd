// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/phase_arena.h"
#include "../../../src/source/flow_units.h"
#include "../../../src/source/projection_analyses.h"
#include "../../../src/source/exception_stage_recovery.h"
#include "../../../src/source/binding_normalization.h"
#include "../../../src/source/expression_observation.h"
#include "../../../src/source/recovery_projection.h"
#include "../../../src/source/method_recovery.h"
#include "../../../src/source/snapshot_projection.h"
#include "../../../src/source/flow_kinds.h"
#include "../../../src/source/flow_kind_scratch.h"
#include "../../../src/source/flow_statements.h"
#include "../../../src/source/cell_access.h"
#include "../../../src/source/carried_slot.h"
#include "../../../src/source/class_tree.h"
#include "../../../src/source/loop_syntax.h"
#include "../../../src/source/nullish_syntax.h"
#include "../../../src/source/family_print.h"
#include "abcd/source/tree_printer.h"
#include <nlohmann/json.hpp>
#include <sstream>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <new>
#include <utility>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value,std::source_location at=std::source_location::current()) {
  if(!value){std::cerr<<"projection check "<<at.line()<<'\n';std::abort();}
}
void YieldRelayProjection() {
  OriginalYieldThrowRelay relay{};
  relay.flag = SymbolId{0};
  relay.caught = SymbolId{1};
  std::array<std::optional<SymbolId>, 3> bindings{};
  LegacyFlowProjection projection{};
  projection.read_bindings = bindings;
  // An unrelated symbol can share a numeric index with a relay expression.
  for (const auto index : {2U, 200U, 201U, 400U}) {
    relay.expressions.fill(ExprId{index});
    bindings[2] = relay.caught;
    std::vector<std::optional<SymbolId>> occurrences(index + 1);
    projection.read_sources = occurrences;
    Check(PreservesYieldThrowRelay(projection, relay));
    occurrences[index] = relay.flag;
    Check(!PreservesYieldThrowRelay(projection, relay));
    occurrences[index].reset();
    bindings[2].reset();
    for (const auto symbol : {relay.flag, relay.caught}) {
      bindings[symbol.value] = SymbolId{2};
      Check(!PreservesYieldThrowRelay(projection, relay));
      bindings[symbol.value].reset();
    }
  }
}
void PackedLiveness() {
  constexpr std::uint32_t bindings = 201;
  std::uint64_t previous_work = 0;
  for (const std::uint32_t length : {200U, 201U, 400U, 800U}) {
    RecoveryFlow flow;
    const auto read_begin = bindings + length;
    flow.events.resize(read_begin + bindings);
    flow.bindings.resize(bindings);
    flow.definitions.resize(bindings);
    for (std::uint32_t i = 0; i < flow.events.size(); ++i) {
      if (i != 0) flow.events[i].incoming = i - 1;
      if (i + 1 == flow.events.size()) continue;
      flow.events[i].outgoing = i;
      flow.edges.push_back({FlowPoint{i}, FlowPoint{i + 1}, FlowCompletion::kNormal});
    }
    for (std::uint32_t i = 0; i < bindings; ++i) {
      flow.definitions[i] = {FlowPoint{i}, SymbolId{i}, FlowDefinitionKind::kAssignment};
      flow.events[i].definition = FlowDefinitionId{i};
      flow.events[read_begin + i].read = SymbolId{i};
    }
    // Each read reaches its own definition through the shared transport
    // corridor. Check exact point/binding pairs over several word boundaries.
    const std::size_t fact_count = std::size_t{bindings} * read_begin;
    const auto solved = AnalyzeFlowLiveness(flow);
    Check(std::holds_alternative<FlowLiveness>(solved));
    const auto& live = std::get<FlowLiveness>(solved);
    Check(live.live_in.size() == fact_count && live.unavailable.empty());
    Check(std::ranges::all_of(live.live_definitions, [](auto found) { return found == 1; }));
    std::size_t fact = 0;
    for (std::uint32_t point = 0; point < flow.events.size(); ++point)
      for (std::uint32_t binding = 0; binding < bindings; ++binding)
        if (point > binding && point <= read_begin + binding)
          Check(live.live_in[fact++] == LiveBinding{FlowPoint{point}, SymbolId{binding}});
    Check(fact == fact_count);
    const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(flow));
    Check(demand.definitions == live.live_definitions && demand.retained.empty());
  }
}
// The complete per-event equations remain a small-graph oracle for sparse
// transport. Compare semantic products, never their allocation/layout details.
std::variant<FlowNormalKinds,TreeStructureError> CheckedFlowNormalKinds(
    const FunctionTree& tree,const RecoveryFlow& flow,const FlowLiveness& live,
    const RecoveryExpressionInput& input,
    const FlowEffectInput* completion=nullptr,const FlowInitializationProgram* initialization=nullptr) {
  auto dense=AnalyzeFlowNormalKinds(tree,flow,live,input,completion,initialization);
  if(const auto* expected=std::get_if<FlowNormalKinds>(&dense)) {
    auto prepared=BuildFlowValueStates(flow,nullptr,&tree,completion);Check(std::holds_alternative<FlowValueStates>(prepared));
    const auto& states = std::get<FlowValueStates>(prepared);
    const BindingActions actions(flow);
    const BindingPaths paths(flow, actions, states.reachable);
    Check(states.canonical.size() == states.states.size());
    for (std::size_t i = 0; i < states.states.size(); ++i)
      Check(states.canonical[i] == paths.Source(states.states[i], true).point);
    const auto sparse=AnalyzeFlowNormalKinds(tree,flow,states,input,completion,initialization);
    Check(std::holds_alternative<FlowNormalKinds>(sparse));const auto& actual=std::get<FlowNormalKinds>(sparse);
    Check(actual.expressions==expected->expressions);Check(actual.truths==expected->truths);Check(actual.executable==expected->executable);
    Check(actual.initialized_reads==expected->initialized_reads);Check(actual.read_completions==expected->read_completions);
    Check(actual.original_effects==expected->original_effects);
    Check(actual.captured_inputs==expected->captured_inputs);
  }
  return dense;
}
struct Fixture {
  FunctionTree tree{};
  BindingInitializers plan;
  OriginalFlow original{};
  std::vector<FlowValueEquation> equations;
  std::vector<ExprId> order;
  std::vector<std::uint8_t> private_bindings;
  std::vector<ExprId> reads,values,stores,results;
  std::vector<StmtId> declarations;
  Fixture(unsigned count,bool reverse) {
    tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
    tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
    tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
    tree.origins={OriginalSite{{0},{0}}};tree.names={u"input"};
    tree.symbols.push_back({{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}});
    tree.parameters.push_back({{0},{},false});tree.statements.push_back({BlockStmt{{1},0,0},{0}});
    plan.primitives={UndefinedLiteral{},IntegerLiteral{7}};
    const auto expr=[&](TreeExpression node,FlowValueEquation equation=UnknownFlowValue{}) {
      ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});
      equations.push_back(equation);order.push_back(id);return id;
    };
    const auto stmt=[&](TreeStatement node) {
      StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});tree.children.push_back(id);return id;
    };
    for(unsigned i=0;i<count;++i) {
      SymbolId binding{static_cast<unsigned>(tree.symbols.size())};NameId name{static_cast<unsigned>(tree.names.size())};
      tree.names.push_back(u"saved");tree.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
      declarations.push_back(stmt(DeclarationStmt{binding,expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})}));
      const auto callee=expr(SymbolExpr{{0}},FlowBindingValue{{0}});
      const auto call=expr(CallExpr{callee,{0,0},CallReference::kValue});
      values.push_back(expr(UnaryExpr{TreeUnary::kPlus,call}));
      stores.push_back(expr(AssignmentExpr{SymbolTarget{binding},values.back()},FlowExpressionValue{values.back()}));
      stmt(ExpressionStmt{stores.back()});
      reads.push_back(expr(SymbolExpr{binding},FlowBindingValue{binding}));
      results.push_back(expr(UnaryExpr{TreeUnary::kNegate,reads.back()}));
      stmt(ExpressionStmt{results.back()});
    }
    std::get<BlockStmt>(tree.statements[0].statement).child_count=tree.children.size();
    const auto bindings=tree.symbols.size(),expressions=tree.expressions.size(),statements=tree.statements.size();
    plan.aliases.resize(bindings);plan.storage.resize(bindings);plan.read_bindings.resize(bindings);plan.literals.resize(bindings);
    plan.read_sources.resize(expressions);plan.read_literals.resize(expressions);plan.replacements.resize(expressions);plan.transports.resize(expressions);
    plan.omitted.resize(statements);plan.statements.resize(statements);private_bindings.resize(bindings,1);private_bindings[0]=0;
    original.identity=tree.identity;original.method=tree.method;original.value_revision=tree.value_revision;original.cfg_revision=tree.cfg_revision;
    original.statements=statements;original.bindings=bindings;original.input_ranges.resize(expressions);
    // Synthetic analysis input: a trial is allowed to ask about an unproved
    // replacement. Its old operand correspondence is not proof for the new value.
    for(auto read:reads)InputEvidence(read);
    if(reverse) {
      const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(expressions-1-id.value)};};
      for(auto& item:tree.expressions)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
        if constexpr(std::is_same_v<T,CallExpr>)node.callee=map(node.callee);
        else if constexpr(std::is_same_v<T,AssignmentExpr>)node.value=map(node.value);
        else if constexpr(std::is_same_v<T,UnaryExpr>)node.operand=map(node.operand);
      },item.expression);
      for(auto& item:tree.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
        if constexpr(std::is_same_v<T,DeclarationStmt>){if(node.initializer)node.initializer=map(*node.initializer);}
        else if constexpr(std::is_same_v<T,ExpressionStmt>)node.expression=map(node.expression);
      },item.statement);
      for(auto& equation:equations)if(auto* value=std::get_if<FlowExpressionValue>(&equation))value->expression=map(value->expression);
      for(auto* ids:{&reads,&values,&stores,&results,&order})for(auto& id:*ids)id=map(id);
      std::reverse(tree.expressions.begin(),tree.expressions.end());std::reverse(equations.begin(),equations.end());
      for(auto& input:original.inputs)input.expression=map(input.expression);
      std::reverse(original.input_ranges.begin(),original.input_ranges.end());
    }
  }
  // Raw input correspondence carries no result or projected-value proof.
  // These synthetic finite inputs must not type the current source occurrence.
  void InputEvidence(ExprId expression) {
    original.input_ranges[expression.value]={original.inputs.size(),1};
    original.inputs.push_back({expression,analysis::IntegerLiteral{7},analysis::IntegerLiteral{7},{}});
  }
  RecoveryExpressionInput Input() const {return {plan,equations,order,&original};}
  LegacyFlowProjection Projection() const {
    LegacyFlowProjection result{plan.aliases,plan.literals,plan.replacements,plan.omitted,{},{},plan.statements,private_bindings};
    result.storage=plan.storage;result.read_literals=plan.read_literals;result.transports=plan.transports;
    result.read_bindings=plan.read_bindings;result.read_sources=plan.read_sources;result.original=&original;return result;
  }
};
void SharedSourceScopeLayout() {
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    Fixture fixture(count, false);
    const auto statements = fixture.tree.statements.size();
    auto layout = std::make_shared<SourceScopeLayout>();
    layout->regions.resize(statements, {{0}, {statements}});
    for (std::size_t i = 0; i < statements; ++i)
      layout->occurrences.emplace_back(SourcePosition{i});
    layout->spellings.resize(fixture.tree.symbols.size(), SourceSpellingId{0});
    layout->names.resize(fixture.tree.names.size(), SourceSpellingId{0});
    std::shared_ptr<const SourceScopeLayout> fixed = std::move(layout);
    auto projection = fixture.Projection();
    auto& scopes = projection.source_scopes;
    scopes.regions = fixed->regions;
    scopes.occurrences = fixed->occurrences;
    scopes.spellings = fixed->spellings;
    scopes.names = fixed->names;
    const auto direct = std::get<RecoveryProjection>(PrepareRecoveryProjection(fixture.tree, projection, fixture.Input()));
    scopes.fixed_layout = &fixed;
    const auto shared = std::get<RecoveryProjection>(PrepareRecoveryProjection(fixture.tree, projection, fixture.Input()));
    Check(shared.flow.SourceRegions().data() == fixed->regions.data());
    Check(shared.flow.SourceOccurrences().data() == fixed->occurrences.data());
    Check(shared.flow.SourceSpellings().data() == fixed->spellings.data());
    Check(shared.flow.SourceNameSpellings().data() == fixed->names.data());
    Check(shared.flow.binding_presence == direct.flow.binding_presence && shared.initialized_reads == direct.initialized_reads);

    scopes.names = direct.flow.SourceNameSpellings();
    Check(std::get<TreeStructureError>(PrepareRecoveryProjection(fixture.tree, projection, fixture.Input())) ==
          TreeStructureError::kOwnership);
    scopes.names = fixed->names;
    auto moved = fixed->occurrences;
    moved.front() = moved.back();
    scopes.occurrences = moved;
    const auto trial = std::get<RecoveryProjection>(PrepareRecoveryProjection(fixture.tree, projection, fixture.Input()));
    Check(trial.flow.SourceRegions().data() == fixed->regions.data());
    Check(trial.flow.SourceOccurrences().data() != moved.data());
    Check(trial.flow.SourceOccurrences()[0] == moved.back());
    fixed.reset();
    Check(shared.flow.SourceOccurrences()[0] == SourcePosition{0});
    Check(trial.flow.SourceNameSpellings()[0] == SourceSpellingId{0});
  }
}
void FixedRecoveryInputs() {
  Fixture fixture(4, false);
  const auto checked = RecoveryFlowInputs::Verify(fixture.tree, &fixture.original);
  auto projection = fixture.Projection();
  projection.checked_inputs = &checked;
  auto input = fixture.Input();
  const auto canonical = CanonicalRecoveryOrder::Verify(fixture.tree, input.postorder);
  Check(canonical.has_value());
  input.canonical_order = &*canonical;
  Check(canonical->For(fixture.tree, input).has_value());
  const auto reused = PrepareRecoveryProjection(fixture.tree, projection, input);
  fixture.plan.replacements[fixture.reads.front().value] = fixture.values.front();
  Check(canonical->For(fixture.tree, input).has_value());
  fixture.plan.replacements[fixture.reads.front().value].reset();
  // A forward replacement updates the order. A cycle must still be refused.
  const auto early = fixture.values.front();
  const auto later = fixture.reads.back();
  fixture.plan.replacements[early.value] = later;
  Check(!canonical->For(fixture.tree, input).has_value());
  const auto updated = canonical->Update(fixture.tree, input);
  Check(std::ranges::find(updated, later) < std::ranges::find(updated, early));
  fixture.plan.replacements[later.value] = early;
  bool rejected_cycle = false;
  try { (void)canonical->Update(fixture.tree, input); }
  catch (TreeStructureError error) { rejected_cycle = error == TreeStructureError::kOwnership; }
  Check(rejected_cycle);
  fixture.plan.replacements[later.value].reset();
  fixture.plan.replacements[early.value].reset();
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) for (const bool reversed : {false, true}) {
    Fixture edited(count, reversed);
    edited.plan.replacements[edited.values.front().value] = edited.results.back();
    auto edited_input = edited.Input();
    const auto expected = AnalyzeRecoveryExpressions(edited.tree, edited_input, {});
    const auto order = CanonicalRecoveryOrder::Verify(edited.tree, edited_input.postorder);
    Check(order.has_value());
    std::vector<ExprId> children;
    for (const auto expression : edited_input.postorder) {
      children.clear();
      VisitExpressionChildren(edited.tree, edited.tree.expressions[expression.value].expression,
          [&](ExprId child) { children.push_back(child); });
      const auto indexed = order->Children(expression);
      Check(indexed && std::ranges::equal(*indexed, children));
    }
    edited_input.canonical_order = &*order;
    const auto actual = AnalyzeRecoveryExpressions(edited.tree, edited_input, {});
    const auto identities = AnalyzeRecoveryValueIdentities(edited.tree, edited_input);
    Check(identities.bindings == expected.bindings && identities.literals == expected.literals);
    Check(actual.roots == expected.roots && actual.kinds == expected.kinds &&
          actual.bindings == expected.bindings && actual.literals == expected.literals &&
          actual.lexical == expected.lexical && actual.evaluations == expected.evaluations &&
          actual.normal_stores == expected.normal_stores);
  }
  std::vector<std::uint8_t> stable_entries(fixture.tree.symbols.size());
  stable_entries.front() = 1;
  auto edited_projection = projection;
  edited_projection.stable_entries = stable_entries;
  const auto edited = PrepareRecoveryProjection(fixture.tree, edited_projection, input);
  const auto direct = PrepareRecoveryProjection(fixture.tree, fixture.Projection(), fixture.Input());
  Check(std::holds_alternative<RecoveryProjection>(reused));
  Check(std::holds_alternative<RecoveryProjection>(direct));
  const auto& a = std::get<RecoveryProjection>(reused);
  const auto& b = std::get<RecoveryProjection>(direct);
  const auto& edit = std::get<RecoveryProjection>(edited);
  Check(a.flow.scopes->lexical == checked.LexicalIndex());
  Check(edit.flow.scopes != a.flow.scopes && edit.flow.scopes->lexical == a.flow.scopes->lexical);
  Check(!a.flow.bindings.front().stable_entry && edit.flow.bindings.front().stable_entry);
  Check(b.flow.scopes->lexical != a.flow.scopes->lexical);
  Check(a.initialized_reads == b.initialized_reads && a.expressions.kinds == b.expressions.kinds);
  auto mismatched = fixture.Projection();
  mismatched.canonical_order = &*canonical;
  auto foreign_tree = fixture.tree;
  Check(!canonical->MatchesTree(foreign_tree));
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(foreign_tree, mismatched)) == TreeStructureError::kOwnership);

  std::optional<FlowInitializationOrder> retained;
  auto initialization = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(a.flow, &retained));
  const auto fresh = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(a.flow));
  Check(retained && retained->order.Matches(a.flow));
  Check(retained->declarations == fresh.declarations);
  Check(retained->order.tree.nodes.size() == fresh.order.tree.nodes.size());
  for (std::size_t i = 0; i < fresh.order.tree.nodes.size(); ++i) {
    Check(retained->order.tree.nodes[i].begin == fresh.order.tree.nodes[i].begin);
    Check(retained->order.tree.nodes[i].end == fresh.order.tree.nodes[i].end);
  }
  const RecoveryFlow other_flow = a.flow;
  Check(std::get<TreeStructureError>(BuildFlowValueStates(other_flow, &initialization.reachability)) ==
      TreeStructureError::kOwnership);
  const auto shared = std::get<FlowValueStates>(BuildFlowValueStates(a.flow, &initialization.reachability));
  const auto searched = std::get<FlowValueStates>(BuildFlowValueStates(a.flow));
  Check(shared.reachable == searched.reachable && shared.states == searched.states &&
      shared.canonical == searched.canonical);

  const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(a.flow));
  const auto cycles = std::get<FlowCycles>(AnalyzeFlowCycles(a.flow));
  const auto statements = std::get<FlowStatements>(AnalyzeFlowStatements(a.flow, cycles, &demand));
  const auto standalone = std::get<FlowStatements>(AnalyzeFlowStatements(a.flow, cycles));
  Check(statements.observations.size() == standalone.observations.size());
  for (std::size_t i = 0; i < statements.observations.size(); ++i)
    Check(statements.observations[i].demanded == standalone.observations[i].demanded);
  Check(std::get<TreeStructureError>(AnalyzeFlowStatements(other_flow, cycles, &demand)) ==
      TreeStructureError::kOwnership);

  const CanonicalBindingProjection bindings(fixture.tree.symbols.size(),
      projection.aliases, projection.storage);
  Fixture other(4, false);
  auto foreign = other.Projection();
  foreign.checked_inputs = &checked;
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(other.tree, foreign)) == TreeStructureError::kOwnership);
  foreign.checked_inputs = nullptr;
  foreign.canonical_bindings = &bindings;
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(other.tree, foreign)) == TreeStructureError::kOwnership);
  ++fixture.original.cfg_revision.value;
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(fixture.tree, projection)) == TreeStructureError::kOwnership);
}
// Independent source programs exercise control/value feedback. Their domains
// are checked against literal language outcomes, then emitted source is run
// against separately written JS, never against this graph or its facts.
std::pair<std::uint64_t,std::size_t> ControlCompletions(unsigned form,bool reverse,bool split,
    unsigned copies,bool original,bool emit=false) {
  Fixture f(0,false);auto& tree=f.tree;
  const auto expr=[&](TreeExpression node,FlowValueEquation equation=UnknownFlowValue{}) {
    ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});
    f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto stmt=[&](TreeStatement node) {
    StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;
  };
  const auto scope=[&](ScopeId parent) {
    ScopeId id{static_cast<unsigned>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,parent});return id;
  };
  const auto block=[&](ScopeId at,std::vector<StmtId> children) {
    const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());
    return stmt(BlockStmt{at,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});
  };
  const auto read=[&](SymbolId binding){return expr(SymbolExpr{binding},FlowBindingValue{binding});};
  const auto call=expr(CallExpr{read({0}),{0,0},CallReference::kValue});
  if(form<=3){tree.names.push_back(u"saved");tree.symbols.push_back({{1},{1},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}});}
  std::vector<StmtId> body;
  const auto constant=expr(TreeLiteral{form==8?TreeLiteral{NullLiteral{}}:TreeLiteral{BooleanLiteral{form==2||form==3||form==4||form==7}}});
  ExprId control=constant;
  for(unsigned i=0;i<copies;++i) {
    const NameId name{static_cast<unsigned>(tree.names.size())};const auto suffix=std::to_string(i);
    tree.names.push_back(u"copy"+std::u16string(suffix.begin(),suffix.end()));
    const SymbolId symbol{static_cast<unsigned>(tree.symbols.size())};
    tree.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
    body.push_back(stmt(DeclarationStmt{symbol,control}));control=read(symbol);
  }
  ExprId result{};
  if(form<=2) {
    body.push_back(stmt(DeclarationStmt{{1},{}}));
    const auto assign=[&](ExprId value){return stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{1}},value},FlowExpressionValue{value})});};
    const auto yes=scope({1});
    auto consequent=block(yes,{assign(call)});
    if(split){const auto outer=scope({1});tree.scopes[yes.value].parent=outer;consequent=block(outer,{consequent});}
    const auto alternate=form==1?std::optional<StmtId>{}:block(scope({1}),{assign(expr(TreeLiteral{IntegerLiteral{7}}))});
    body.push_back(stmt(IfStmt{control,consequent,alternate}));result=read({1});
  } else if(form==3) {
    body.push_back(stmt(DeclarationStmt{{1},control}));
    const auto loop=stmt(LoopStmt{});const auto at=scope({1});
    control=expr(UnaryExpr{TreeUnary::kNot,read({1})});
    const auto stop=block(scope(at),{stmt(BreakStmt{loop,{}})});
    const auto value=expr(TreeLiteral{BooleanLiteral{false}});
    const auto write=stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{1}},value},FlowExpressionValue{value})});
    auto loop_body=block(at,{stmt(IfStmt{control,stop,{}}),write,stmt(ExpressionStmt{call})});
    if(split){const auto outer=scope({1});tree.scopes[at.value].parent=outer;loop_body=block(outer,{loop_body});}
    std::get<LoopStmt>(tree.statements[loop.value].statement).body=loop_body;body.push_back(loop);result=read({1});
  } else if(form<=5) {
    const auto seven=expr(TreeLiteral{IntegerLiteral{7}});
    result=expr(ConditionalExpr{control,seven,call},FlowChoiceValue{control,seven,call});
  } else {
    const auto operation=form==6?TreeLogical::kAnd:form==7?TreeLogical::kOr:TreeLogical::kNullish;
    result=expr(LogicalExpr{operation,control,call},FlowLogicalValue{operation,control,call});
  }
  body.push_back(stmt(ReturnStmt{result}));
  const auto first=tree.children.size();tree.children.insert(tree.children.end(),body.begin(),body.end());
  std::get<BlockStmt>(tree.statements[0].statement)={{1},static_cast<unsigned>(first),static_cast<unsigned>(body.size())};
  const auto x=tree.expressions.size(),b=tree.symbols.size(),s=tree.statements.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);
  f.plan.read_sources.resize(x);f.plan.read_literals.resize(x);f.plan.replacements.resize(x);f.plan.transports.resize(x);
  f.plan.omitted.resize(s);f.plan.statements.resize(s);f.private_bindings.assign(b,1);f.private_bindings[0]=0;
  f.original.bindings=b;f.original.statements=s;f.original.input_ranges.resize(x);
  ExprId called=call;
  if(reverse) {
    const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(x-1-id.value)};};
    for(auto& item:tree.expressions)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,CallExpr>)value.callee=map(value.callee);
      else if constexpr(std::is_same_v<T,AssignmentExpr>)value.value=map(value.value);
      else if constexpr(std::is_same_v<T,UnaryExpr>)value.operand=map(value.operand);
      else if constexpr(std::is_same_v<T,ConditionalExpr>){value.condition=map(value.condition);value.consequent=map(value.consequent);value.alternate=map(value.alternate);}
      else if constexpr(std::is_same_v<T,LogicalExpr>){value.left=map(value.left);value.right=map(value.right);}
      else Check(std::is_same_v<T,SymbolExpr>||std::is_same_v<T,TreeLiteral>);
    },item.expression);
    for(auto& item:tree.statements)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,DeclarationStmt>){if(value.initializer)value.initializer=map(*value.initializer);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)value.expression=map(value.expression);
      else if constexpr(std::is_same_v<T,IfStmt>)value.condition=map(value.condition);
      else if constexpr(std::is_same_v<T,ReturnStmt>){if(value.value)value.value=map(*value.value);}
    },item.statement);
    for(auto& equation:f.equations)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,FlowExpressionValue>)value.expression=map(value.expression);
      else if constexpr(std::is_same_v<T,FlowChoiceValue>){value.condition=map(value.condition);value.consequent=map(value.consequent);value.alternate=map(value.alternate);}
      else if constexpr(std::is_same_v<T,FlowLogicalValue>){value.left=map(value.left);value.right=map(value.right);}
    },equation);
    for(auto& id:f.order)id=map(id);
    std::reverse(tree.expressions.begin(),tree.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    control=map(control);called=map(called);result=map(result);
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  auto projection=f.Projection();auto input=f.Input();if(!original){projection.original=nullptr;input.original=nullptr;}
  const auto prepared=PrepareRecoveryProjection(tree,projection,input);
  Check(std::holds_alternative<RecoveryProjection>(prepared));const auto& current=std::get<RecoveryProjection>(prepared);
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(current.flow));
  const auto calls=[&](const RecoveryFlow& flow,const FlowLiveness& states) {
    unsigned reachable=0;for(unsigned i=0;i<flow.events.size();++i)
      if(states.reachable[i]&&flow.events[i].kind==FlowEventKind::kEvaluation&&flow.events[i].expression==called)++reachable;
    return reachable;
  };
  Check(calls(current.flow,live)==(form==2||form==3||form==5||form==8?1U:0U));
  for(const auto& event:current.flow.events)if(event.kind==FlowEventKind::kTruthBranch&&event.expression==control) {
    unsigned arms=0;for(auto edge=event.outgoing;edge;edge=current.flow.edges[*edge].outgoing)++arms;
    Check(arms==(form==3?2U:1U));
  }
  const auto truth=current.flow.normal_truths[result.value];
  if(form==0||form==4) {
    if(!current.expressions.kinds[result.value].IsNumber()||truth!=TruthDomains::Truthy())
      std::cerr<<"control result form="<<form<<" reverse="<<reverse<<" copies="<<copies
          <<" number="<<current.expressions.kinds[result.value].IsNumber()<<" truth="<<(truth==TruthDomains::Truthy())<<'\n';
    Check(current.expressions.kinds[result.value].IsNumber()&&truth==TruthDomains::Truthy());
  }
  if(form==1)Check(truth==TruthDomains::One(TruthDomain::kUndefined));
  if(form==3||form==6||form==9)Check(truth==TruthDomains::One(TruthDomain::kFalsy)||form==3&&truth==(TruthDomains::Truthy()|TruthDomains::One(TruthDomain::kFalsy)));
  if(form==7)Check(truth==TruthDomains::Truthy());
  if(form==3)Check(live.reachable[current.flow.terminal.value]);
  if(copies==0) {
    const auto checked=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,current.flow,live,input));
    Check(checked.expressions[result.value]==current.expressions.kinds[result.value]);Check(checked.truths[result.value]==truth);
  }
  if(copies==0&&form==0) {
    // Same occurrence IDs, changed proposal: both control and value facts
    // must rebuild. Reusing the committed executable mask loses the call.
    auto candidate=f.plan;candidate.primitives.push_back(BooleanLiteral{true});
    candidate.transports[control.value]=ExpressionTransport{control,PrimitiveId{static_cast<unsigned>(candidate.primitives.size()-1)}};
    const RecoveryExpressionInput changed{candidate,f.equations,f.order,input.original};
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,changed));
    Check(calls(trial.flow,std::get<FlowLiveness>(AnalyzeFlowLiveness(trial.flow)))==1);
    Check(!trial.expressions.kinds[result.value].IsNumber());
    Check(calls(current.flow,live)==0);
    Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,input)));
  }
  if(emit) {
    std::ostringstream output;const auto printed=PrintFunctionTree(tree,output);
    Check(std::holds_alternative<PrintedFunction>(printed));Check(!std::get<PrintedFunction>(printed).incomplete);
    std::cout<<nlohmann::json{{"form",form},{"copies",copies},{"reverse",reverse},{"split",split},{"original",original},
        {"source",output.str()},{"expressions",x},{"edges",current.flow.edges.size()},{"work",(current.flow.events.size() + current.flow.edges.size())},{"bytes",(current.flow.events.capacity() * sizeof(current.flow.events[0]) + current.flow.edges.capacity() * sizeof(current.flow.edges[0]))}}<<'\n';
  }
  return {(current.flow.events.size() + current.flow.edges.size()),(current.flow.events.capacity() * sizeof(current.flow.events[0]) + current.flow.edges.capacity() * sizeof(current.flow.edges[0]))};
}
// Synthetic path-range certificates exercise the shared consumer. Decoded
// FunctionTree tests separately prove publication of the control/edge owner.
std::pair<std::uint64_t,std::size_t> PureControlPhases(bool reverse) {
  using namespace analysis;
  // Conditional adapter fixture, not a decoded phased-selection certificate.
  // Decoded normal selections independently check the equations; decoded
  // phased functions separately check physical branch and source behavior.
  Fixture f(0,false);auto& tree=f.tree;
  ExprId input{0},fallback{1},selection{2};
  tree.expressions={{{SymbolExpr{{0}}},{0}},{{TreeLiteral{source::IntegerLiteral{7}}},{0}},
      {{LogicalExpr{TreeLogical::kNullish,input,fallback}},{0}}};
  f.equations={FlowBindingValue{{0}},FlowPrimitiveReference{{1}},UnknownFlowValue{}};
  f.order={input,fallback,selection};
  if(reverse) {
    input={2};fallback={1};selection={0};
    std::reverse(tree.expressions.begin(),tree.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    std::get<LogicalExpr>(tree.expressions[selection.value].expression)={TreeLogical::kNullish,input,fallback};
    f.order={input,fallback,selection};
  }
  tree.statements.push_back({ReturnStmt{selection},{0}});tree.children={StmtId{1}};
  std::get<BlockStmt>(tree.statements[0].statement).child_count=1;
  f.plan.read_sources.resize(3);f.plan.read_literals.resize(3);f.plan.replacements.resize(3);f.plan.transports.resize(3);
  f.plan.omitted.resize(2);f.plan.statements.resize(2);
  f.original.input_ranges.resize(3);f.original.statements=2;
  const auto null=TruthDomains::One(TruthDomain::kNull),undefined=TruthDomains::One(TruthDomain::kUndefined);
  for(unsigned i=0;i<2;++i) {
    OriginalOperation operation{};operation.life=ValueLife::kLive;operation.block={i*2};
    operation.control=OriginalControlInput{input,OriginalControlKind::kNullishSelection,
        PureTruthTest{i?null.Complement():TruthDomains::All(),i?undefined:null,PureTruthOutcome::kDecision}};
    f.original.operations.push_back(operation);
    f.original.phases.push_back({{i*2},{i},ExceptionPhase::kBefore,OpId{i}});
    f.original.phases.push_back({{i*2+1},{i},ExceptionPhase::kCommit,OpId{i}});
  }
  const auto projection=f.Projection();
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,f.Input()));
  for(unsigned mask=0;mask<16;++mask) {
    TruthDomains selected;for(unsigned value=0;value<4;++value)if(mask&(1U<<value))selected|=TruthDomains::One(static_cast<TruthDomain>(value));
    auto truths=model.flow.normal_truths;truths[input.value]=selected;
    for(unsigned i=0;i<2;++i) {
      TruthDomains visited,taken;
      // Independent finite interpreter: the undefined test runs only after
      // the null test failed. In particular null never reaches the second.
      for(unsigned value=0;value<4;++value)if(mask&(1U<<value)) {
        const auto domain=static_cast<TruthDomain>(value);if(i&&domain==TruthDomain::kNull)continue;
        visited|=TruthDomains::One(domain);
        if(domain==(i?TruthDomain::kUndefined:TruthDomain::kNull))taken|=TruthDomains::One(domain);
      }
      for(const auto phase:{ExceptionPhase::kBefore,ExceptionPhase::kCommit}) {
        const WorkBlockId block{i*2+(phase==ExceptionPhase::kCommit)};
        const auto current=FindOriginalControlPhase(model.flow,block,phase,OpId{i});Check(current.has_value());
        Check(!FindOriginalPhase(model.flow,block,phase,OpId{i}));
        const auto actual=OriginalControlDomains(model.flow,OpId{i},truths);Check(actual.has_value());
        Check(actual->evaluated==visited&&actual->true_values==taken&&actual->false_values==(visited&taken.Complement()));
      }
    }
  }
  for(const auto literal:{TreeLiteral{NullLiteral{}},TreeLiteral{UndefinedLiteral{}},TreeLiteral{BooleanLiteral{false}},TreeLiteral{BooleanLiteral{true}}}) {
    auto candidate=f.plan;const PrimitiveId value{static_cast<unsigned>(candidate.primitives.size())};candidate.primitives.push_back(literal);
    candidate.transports[input.value]=ExpressionTransport{input,value};
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,{candidate,f.equations,f.order,&f.original}));
    const auto domains=OriginalControlDomains(trial.flow,OpId{1});Check(domains.has_value());
    Check(domains->evaluated==(PrimitiveTruthDomains(literal,tree.texts)&null.Complement()));
    Check(FindOriginalControlPhase(trial.flow,{3},ExceptionPhase::kCommit,OpId{1}).has_value());
  }
  auto native=projection;native.original=&f.original;
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(tree.expressions.size());
  native.evaluations=evaluations;native.normal_stores=stores;
  const auto raw=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,native));
  Check(std::holds_alternative<RecoveryFlow>(BuildRecoveryFlow(tree,native)));
  native.original=nullptr;const auto cleared=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,native,raw));
  Check(cleared.original_phases.empty()&&cleared.original_phases.capacity()==0);
  return {(raw.events.size() + raw.edges.size()),(raw.events.capacity() * sizeof(raw.events[0]) + raw.edges.capacity() * sizeof(raw.edges[0]))};
}
std::pair<std::uint64_t,std::size_t> OriginalControlKinds(bool reverse,unsigned count=1,unsigned copies=0) {
  using namespace analysis;
  Fixture f(0,false);auto& tree=f.tree;
  const auto expr=[&](TreeExpression value,FlowValueEquation equation=UnknownFlowValue{}) {
    ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({value,{0}});
    f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto stmt=[&](TreeStatement value) {
    StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({value,{0}});return id;
  };
  const auto block=[&](ScopeId scope,StmtId child) {
    const auto first=tree.children.size();tree.children.push_back(child);
    return stmt(BlockStmt{scope,static_cast<unsigned>(first),1});
  };
  tree.names.push_back(u"saved");tree.symbols.push_back({{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kPhiJoin});
  const auto declared=stmt(DeclarationStmt{{1},{}});
  f.original.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language()});
  std::vector<StmtId> body{declared};std::vector<ExprId> conditions,stores,reads;
  std::vector<std::pair<ExprId,OriginalSourceDefinition>> definitions;
  std::vector<std::pair<StmtId,OriginalSourceDefinition>> declarations;
  for(unsigned i=0;i<count;++i) {
    const ScopeId yes{static_cast<unsigned>(tree.scopes.size())},no{yes.value+1};
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});tree.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    auto condition=expr(BinaryExpr{BinaryOperator::kStrictEqual,expr(SymbolExpr{{0}},FlowBindingValue{{0}}),expr(TreeLiteral{source::IntegerLiteral{0}})});
    for(unsigned copy=0;copy<copies;++copy) {
      const SymbolId binding{static_cast<unsigned>(tree.symbols.size())};const NameId name{static_cast<unsigned>(tree.names.size())};
      const auto suffix=std::to_string(binding.value);tree.names.push_back(u"condition"+std::u16string(suffix.begin(),suffix.end()));
      tree.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
      const auto declaration=stmt(DeclarationStmt{binding,condition});body.push_back(declaration);
      // A layout variation retains its SSA copy correspondence. Omitting it
      // is a different, explicitly unproved input rather than queue-order evidence.
      const OpId operation{static_cast<unsigned>(f.original.operations.size())};
      const ValueId value{static_cast<unsigned>(f.original.values.size())};
      f.original.values.push_back({OpResult{operation},ValueKinds::Boolean()});
      OriginalOperation save{};save.life=ValueLife::kLive;save.result=value;save.expression=save.result_expression=condition;
      f.original.operations.push_back(save);
      declarations.emplace_back(declaration,OriginalSourceDefinition{OriginalResultDefinition{operation,value,condition},binding,condition});
      condition=expr(SymbolExpr{binding},FlowBindingValue{binding});
    }
    const auto number=expr(UnaryExpr{TreeUnary::kPlus,expr(SymbolExpr{{0}},FlowBindingValue{{0}})});
    const auto first=expr(AssignmentExpr{SymbolTarget{{1}},number},FlowExpressionValue{number});
    const auto seven=expr(TreeLiteral{source::IntegerLiteral{7}},FlowPrimitiveReference{{1}});
    const auto second=expr(AssignmentExpr{SymbolTarget{{1}},seven},FlowExpressionValue{seven});
    body.push_back(stmt(IfStmt{condition,block(yes,stmt(ExpressionStmt{first})),block(no,stmt(ExpressionStmt{second}))}));
    const auto read=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
    body.push_back(stmt(ExpressionStmt{expr(UnaryExpr{TreeUnary::kNegate,read})}));
    conditions.push_back(condition);stores.push_back(first);reads.push_back(read);
    const EdgeId edge{static_cast<unsigned>(f.original.edges.size())};
    f.original.edges.push_back({{i*3},{i*3+1},FlowEdgeKind::kTaken,0});
    f.original.edges.push_back({{i*3},{i*3+2},FlowEdgeKind::kFallthrough,1});
    const OpId branch_id{static_cast<unsigned>(f.original.operations.size())};
    f.original.edge_controls.insert(f.original.edge_controls.end(),{branch_id,branch_id});
    OriginalOperation branch{};branch.life=ValueLife::kLive;
    branch.control=OriginalControlInput{condition,OriginalControlKind::kPredicate,
        PureTruthTest{TruthDomains::All(),TruthDomains::Truthy(),PureTruthOutcome::kDecision}};
    f.original.operations.push_back(branch);
    const ValueId value{static_cast<unsigned>(f.original.values.size())};
    f.original.values.push_back({PhiDefinition{{i*3+3}},ValueKinds::FiniteNumber()});
    definitions.emplace_back(first,OriginalSourceDefinition{OriginalPhiDefinition{value,edge},{1},number});
    definitions.emplace_back(second,OriginalSourceDefinition{OriginalPhiDefinition{value,EdgeId{edge.value+1}},{1},seven});
  }
  const auto root=tree.children.size();tree.children.insert(tree.children.end(),body.begin(),body.end());
  std::get<BlockStmt>(tree.statements[0].statement)={{1},static_cast<unsigned>(root),static_cast<unsigned>(body.size())};
  const auto x=tree.expressions.size(),s=tree.statements.size(),b=tree.symbols.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);
  f.plan.read_sources.resize(x);f.plan.read_literals.resize(x);f.plan.replacements.resize(x);f.plan.transports.resize(x);
  f.plan.omitted.resize(s);f.plan.statements.resize(s);f.private_bindings.assign(b,1);f.private_bindings[0]=0;
  f.original.statements=s;f.original.bindings=b;f.original.input_ranges.resize(x);
  if(reverse) {
    const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(x-1-id.value)};};
    for(auto& node:tree.expressions)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,UnaryExpr>)value.operand=map(value.operand);
      else if constexpr(std::is_same_v<T,BinaryExpr>){value.left=map(value.left);value.right=map(value.right);}
      else if constexpr(std::is_same_v<T,AssignmentExpr>)value.value=map(value.value);
      else Check(std::is_same_v<T,SymbolExpr>||std::is_same_v<T,TreeLiteral>);
    },node.expression);
    for(auto& node:tree.statements)std::visit([&](auto& value) {
      using T=std::decay_t<decltype(value)>;
      if constexpr(std::is_same_v<T,IfStmt>)value.condition=map(value.condition);
      else if constexpr(std::is_same_v<T,ExpressionStmt>)value.expression=map(value.expression);
      else if constexpr(std::is_same_v<T,DeclarationStmt>){if(value.initializer)value.initializer=map(*value.initializer);}
    },node.statement);
    for(auto& value:f.equations)if(auto* expression=std::get_if<FlowExpressionValue>(&value))expression->expression=map(expression->expression);
    for(auto& value:f.order)value=map(value);
    for(auto& [site,definition]:definitions) {
      site=map(site);
      definition.input=map(definition.input);
    }
    for(auto& [site,definition]:declarations) {
      definition.input=map(definition.input);
      if(auto* result=std::get_if<OriginalResultDefinition>(&definition.origin))
        result->operand=map(result->operand);
    }
    std::reverse(tree.expressions.begin(),tree.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    for(auto& id:conditions)id=map(id);for(auto& id:stores)id=map(id);for(auto& id:reads)id=map(id);
    for(auto& operation:f.original.operations) {
      if(operation.control)operation.control->expression=map(operation.control->expression);
      if(operation.expression)operation.expression=map(*operation.expression);
      if(operation.result_expression)operation.result_expression=map(*operation.result_expression);
    }
  }
  f.original.definitions=OriginalDefinitions<ExprId>(x);
  for(auto& [site,definition]:definitions)f.original.definitions.Store(site,std::move(definition));
  if(copies)f.original.declarations=OriginalDefinitions<StmtId>(s);
  for(auto& [site,definition]:declarations)f.original.declarations.Store(site,std::move(definition));
  const auto condition=conditions.front(),first=stores.front(),read=reads.front();
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  auto projection=f.Projection();std::vector<std::uint8_t> stable(b);stable[0]=1;projection.stable_entries=stable;
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,f.Input()));
  Check(model.flow.original_controls.size()==count*(1+copies));
  for(const auto at:reads)Check(model.expressions.kinds[at.value].IsFiniteNumber());
  unsigned native_initializers=0;
  for(const auto& definition:model.flow.definitions)
    if(definition.kind==FlowDefinitionKind::kInitializer&&definition.declaration) {
      Check(definition.original==f.original.declarations.Find(*definition.declaration));++native_initializers;
    }
  Check(native_initializers==count*copies);
  if(count==1) {
    Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,f.Input())));
  }
  auto gap=model.flow;gap.original_controls.clear();
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(gap));
  const auto unknown=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,gap,live,f.Input()));
  Check(unknown.expressions[read.value].IsNumber()&&!unknown.expressions[read.value].IsFiniteNumber());
  Check(OriginalDefinitionKinds(gap,*f.original.definitions.Find(first)).IsEmpty());
  const auto phi=std::get<OriginalPhiDefinition>(f.original.definitions.Find(first)->origin).value;
  const OriginalSourceDefinition saved{OriginalSavedDefinition{phi,IncomingKey{EdgeId{0}}},{1},f.original.definitions.Find(first)->input};
  Check(OriginalDefinitionKinds(model.flow,saved).IsFiniteNumber());Check(OriginalDefinitionKinds(gap,saved).IsEmpty());
  if(count==1) {
    // The same source assignments may implement copies on unconditional arm
    // exits, after the raw decision. Those edges have no decision of their own
    // and no physical source action. Shared completion provenance still owns
    // the upstream predicate; do not demand a second jump phase certificate.
    auto forwarded=f.original;
    forwarded.edges[0]={{1},{3},FlowEdgeKind::kTaken,0};
    forwarded.edges[1]={{2},{3},FlowEdgeKind::kTaken,0};
    for(auto& owner:forwarded.edge_controls)owner.reset();
    const RecoveryExpressionInput forwarded_input{f.plan,f.equations,f.order,&forwarded};
    const auto forwarded_model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,forwarded_input));
    auto no_decision=forwarded_model.flow;no_decision.original_controls.clear();
    const auto forwarded_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(no_decision));
    const auto preserved=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,no_decision,forwarded_live,forwarded_input));
    Check(preserved.expressions[read.value].IsFiniteNumber());
    Check(OriginalDefinitionProof(no_decision,saved).state==FlowOriginalProofState::kAvailable);
    auto candidate=f.plan;candidate.primitives.push_back(BooleanLiteral{true});
    candidate.transports[condition.value]=ExpressionTransport{condition,PrimitiveId{static_cast<unsigned>(candidate.primitives.size()-1)}};
    const RecoveryExpressionInput changed{candidate,f.equations,f.order,&forwarded};
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,changed));
    Check(trial.expressions.kinds[read.value].IsNumber()&&!trial.expressions.kinds[read.value].IsFiniteNumber());
    forwarded.edge_controls.clear();
    const auto missing=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,forwarded_input));
    Check(missing.expressions.kinds[read.value].IsNumber()&&!missing.expressions.kinds[read.value].IsFiniteNumber());
  }
  if(count==1) {
    auto truths=model.flow.normal_truths;truths[condition.value]=TruthDomains::One(TruthDomain::kFalsy);
    using Recovery = analysis::MethodAnalysisContext::Recovery;
    Recovery::OriginalGraph graph(&f.original);
    Recovery::ProofIndex proofs;
    FlowDefinition site{};
    site.write = first;
    site.original = f.original.definitions.Find(first);
    auto* row = proofs.Resolve(model.flow, site, graph);
    Check(row && row->control == analysis::OpId{copies});
    const auto compare_proof = [&](const RecoveryFlow& candidate) {
      Check(proofs.Resolve(candidate, site, graph) == row);
      const auto indexed = proofs.Evaluate(candidate, site, row, truths);
      const auto cold = OriginalDefinitionProof(candidate, *site.original, truths);
      Check(indexed.state == cold.state && indexed.kinds == cold.kinds);
    };
    compare_proof(model.flow);
    compare_proof(gap);
    Check(OriginalDefinitionControl(model.flow,saved)==analysis::OpId{copies});
    Check(OriginalDefinitionKinds(model.flow,saved,truths).IsEmpty());
    Check(OriginalDefinitionKinds(model.flow,*f.original.definitions.Find(first),truths).IsEmpty());
    Check(OriginalDefinitionProof(model.flow,saved,truths).state==FlowOriginalProofState::kUnreachable);
    Check(OriginalDefinitionProof(gap,saved,truths).state==FlowOriginalProofState::kUnavailable);
    truths[condition.value]={};
    compare_proof(model.flow);
    Check(OriginalDefinitionProof(model.flow,saved,truths).state==FlowOriginalProofState::kPending);
    Check(OriginalDefinitionProof(model.flow,*f.original.definitions.Find(first),truths).state==FlowOriginalProofState::kPending);
    truths[condition.value]=TruthDomains::Truthy();
    Check(OriginalDefinitionKinds(model.flow,saved,truths).IsFiniteNumber());
    compare_proof(model.flow);
    compare_proof(gap);
    compare_proof(model.flow);
    site.original = &saved;
    Check(!proofs.Resolve(model.flow, site, graph));
    Check(OriginalDefinitionProof(model.flow,saved,truths).state==FlowOriginalProofState::kAvailable);
    const auto* branch=std::get_if<IfStmt>(&tree.statements[body[1+copies].value].statement);Check(branch&&branch->alternate);
    const auto& block=std::get<BlockStmt>(tree.statements[branch->alternate->value].statement);
    const auto second=std::get<ExpressionStmt>(tree.statements[tree.children[block.first_child].value].statement).expression;
    Check(OriginalDefinitionKinds(model.flow,*f.original.definitions.Find(second),truths).IsEmpty());
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
    const auto cold=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,model.flow,live,f.Input()));
    Check(cold.expressions[read.value].IsFiniteNumber());
  }
  const auto input=copies?*std::get<DeclarationStmt>(tree.statements[body[1].value].statement).initializer:condition;
  for(const auto substituted:{condition,input}) {
    auto candidate=f.plan;candidate.primitives.push_back(BooleanLiteral{true});
    candidate.transports[substituted.value]=ExpressionTransport{substituted,PrimitiveId{static_cast<unsigned>(candidate.primitives.size()-1)}};
    const RecoveryExpressionInput changed{candidate,f.equations,f.order,&f.original};
    const auto current=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,changed));
    Check(current.expressions.kinds[read.value].IsNumber()&&!current.expressions.kinds[read.value].IsFiniteNumber());
  }
  auto no_raw=projection;no_raw.original=nullptr;
  no_raw.evaluations=model.expressions.evaluations;no_raw.normal_stores=model.expressions.normal_stores;
  no_raw.normal_bindings=model.expressions.bindings;no_raw.normal_kinds=model.expressions.kinds;
  const auto plain=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,no_raw,model.flow));
  Check(plain.original_controls.empty()&&plain.original_controls.capacity()==0);
  Check(plain.normal_truths.empty()&&plain.normal_truths.capacity()==0);
  for(const auto& definition:plain.definitions)Check(definition.original==nullptr);
  return {(model.flow.events.size() + model.flow.edges.size()),(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))};
}
// Conditional effect certificates are synthetic inputs to the solver here;
// decoded FunctionTree tests independently verify their publication boundary.
void OriginalIntrinsicEffects(bool reverse) {
  using L=analysis::LanguageEffect;using X=analysis::ExceptionalCompletion;
  Fixture f(1,reverse);
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Language(),{}});
  f.original.values.push_back({analysis::OpResult{{0}},analysis::ValueKinds::Number(),{}});
  const auto expression=f.values[0];
  const auto operand=std::get<UnaryExpr>(f.tree.expressions[expression.value].expression).operand;
  const auto callee=std::get<CallExpr>(f.tree.expressions[operand.value].expression).callee;
  f.original.operations.push_back({{0},{0},0,analysis::ValueId{1},L::kNone,L::kNone,X::kImpossible,
      analysis::ValueLife::kLive,{0},expression,{},expression,expression});
  auto projection=f.Projection();std::vector<std::uint8_t> stable(f.tree.symbols.size(),0);stable[0]=1;projection.stable_entries=stable;
  const auto effects=[&](const RecoveryProjection& model,ExprId id) {
    for(const auto& event:model.flow.events)if(event.kind==FlowEventKind::kEvaluation&&event.expression==id) {
      Check(event.effects.has_value());return *event.effects;
    }
    Check(false);return SourceEffects{};
  };
  const auto current=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(effects(current,expression).Evaluation()==ExpressionEvaluation::kInert);
  Check(HasLanguageEffect(effects(current,operand).normal,L::kUserCode));
  // The executable-completion solve itself consumes the proof, before final
  // edge compaction. A final-only refinement would publish stale joint facts.
  auto conservative=current.flow;
  std::optional<FlowPoint> action;
  for(unsigned i=0;i<conservative.events.size();++i) {
    auto& event=conservative.events[i];event.original_effect_valid=false;
    if(event.kind==FlowEventKind::kEvaluation&&event.expression==expression)action=FlowPoint{i};
  }
  Check(action.has_value());const auto edge=conservative.edges.size();
  conservative.edges.push_back({*action,conservative.terminal,FlowCompletion::kThrow,
      conservative.events[conservative.terminal.value].incoming,conservative.events[action->value].outgoing});
  conservative.events[conservative.terminal.value].incoming=edge;conservative.events[action->value].outgoing=edge;
  const auto states=std::get<FlowValueStates>(BuildFlowValueStates(conservative));
  const FlowEffectInput completion{current.expressions.evaluations,current.expressions.normal_stores,current.expressions.evaluations,{}};
  const auto solved=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(f.tree,conservative,states,f.Input(),&completion));
  Check(!solved.executable[edge]);
  Check(solved.original_effects[action->value]);

  // Without statement boundaries, the projected graph no longer proves
  // that any original effect survives. The throw edge must become executable.
  auto without_boundaries=conservative;
  without_boundaries.statements.clear();
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(without_boundaries));
  const auto fallback=std::get<FlowNormalKinds>(
      CheckedFlowNormalKinds(f.tree,without_boundaries,live,f.Input(),&completion));
  Check(fallback.executable[edge]);
  for(const auto preserved:fallback.original_effects)Check(!preserved);

  // Result-value identity alone does not establish an intrinsic-effect bound.
  f.original.operations[0].intrinsic_expression.reset();
  const auto value_only=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(effects(value_only,expression).exceptional==X::kMayThrow);
  Check(HasLanguageEffect(effects(value_only,expression).normal,L::kUserCode));
  f.original.operations[0].intrinsic_expression=expression;
  // Retaining the same source node/operation IDs cannot retain a certificate
  // after a projected operand edit. Unknown entry identity also withdraws it.
  f.plan.read_sources[callee.value]=SymbolId{0};
  const auto changed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(effects(changed,expression).exceptional==X::kMayThrow);
  Check(HasLanguageEffect(effects(changed,expression).normal,L::kUserCode));
  f.plan.read_sources[callee.value].reset();stable[0]=0;
  const auto unknown=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(HasLanguageEffect(effects(unknown,expression).normal,L::kUserCode));
  // Normal and exceptional callbacks are independent, and UserCode denotes
  // transitive effects rather than an isolated bit eligible for intersection.
  const SourceEffects callback=CallbackEffects();
  const auto split=IntersectSourceEffects(callback,{L::kNone,L::kUserCode,X::kMayThrow});
  Check(split.normal==L::kNone&&HasLanguageEffect(split.before_throw,L::kUserCode)&&split.exceptional==X::kMayThrow);
  const auto guard=IntersectSourceEffects({L::kGuard,L::kGuard,X::kMayThrow},callback);
  Check(guard.normal==L::kGuard&&guard.before_throw==L::kGuard&&guard.exceptional==X::kMayThrow);
  // An update's extra lexical GetValue is not its conversion action. Even a
  // valid intrinsic no-throw certificate cannot erase an unproved TDZ read.
  auto update_tree=f.tree;
  update_tree.expressions[expression.value].expression=UpdateExpr{SymbolId{1},UpdateDirection::kIncrement,UpdateResult::kPrefix};
  FlowEvent read;read.kind=FlowEventKind::kRead;read.expression=expression;read.original_effect_valid=true;
  const FlowEffectInput facts{current.expressions.evaluations,current.expressions.normal_stores,current.expressions.evaluations,current.expressions.kinds};
  const auto read_effect=EvaluateFlowEventEffects(current.flow,update_tree,read,facts);
  Check(read_effect.intrinsic&&read_effect.intrinsic->exceptional==X::kMayThrow);
  Check(read_effect.retention==ExpressionEvaluation::kRequired);
}

// A candidate's omitted declaration must not inherit initialization from the
// committed plan supplied to the old flow adapter. Effects must see the same
// candidate completion state. Expected TDZ is derived from no lexical gen.
void CandidatePlan(bool reverse) {
  Fixture f(1,reverse);
  auto stale=f.Projection();const auto omissions=f.plan.omitted;stale.omitted=omissions;
  f.plan.omitted[f.declarations[0].value]=1;
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,stale,f.Input()));
  Check(!trial.initialized_reads[f.reads[0].value]);
  Check(trial.expressions.evaluations[f.reads[0].value]==ExpressionEvaluation::kRequired);
}
void InitializedCaptureReference() {
  Fixture f(0, false);
  auto& tree = f.tree;
  const SymbolId capture{1};
  const ExprId read{0};
  tree.owner = {1};
  tree.capture_scope = ScopeId{2};
  tree.scopes[0].parent = tree.capture_scope;
  tree.scopes.push_back({ScopeKind::kCaptures, {}});
  tree.names.push_back(u"captured");
  tree.symbols.push_back({*tree.capture_scope, {1}, BindingKind::kCapture,
      DeclarationKind::kConst, NameEvidence::kMetadata, {}});
  tree.captures.push_back({capture, {{0}, {1}}});
  tree.expressions.push_back({SymbolExpr{capture}, {0}});
  tree.statements.push_back({ReturnStmt{read}, {0}});
  tree.children.push_back({1});
  std::get<BlockStmt>(tree.statements[0].statement).child_count = 1;
  f.order.push_back(read);
  f.equations.push_back(FlowBindingValue{capture});
  f.plan.aliases.resize(2); f.plan.storage.resize(2); f.plan.literals.resize(2); f.plan.read_bindings.resize(2);
  f.private_bindings.resize(2);
  f.plan.omitted.resize(2); f.plan.statements.resize(2);
  f.plan.read_sources.resize(1); f.plan.read_literals.resize(1); f.plan.replacements.resize(1); f.plan.transports.resize(1);
  f.original.statements = 2;
  f.original.bindings = 2;
  f.original.input_ranges.resize(1);
  f.original.cells.emplace();
  f.original.cells->bindings.push_back({{analysis::CapturedDepth{0}, {0}}, capture, *tree.capture_scope, {}});
  f.original.cells->references.push_back(OriginalCellReference{{0}, CellAccessKind::kLoad, read});
  auto& operation = f.original.operations.emplace_back();
  operation.expression = operation.intrinsic_expression = read;
  operation.exceptional = analysis::ExceptionalCompletion::kImpossible;
  for (bool proved : {false, true}) {
    operation.initialized_capture_read = proved;
    const auto model = std::get<RecoveryProjection>(PrepareRecoveryProjection(tree, f.Projection(), f.Input()));
    const auto* reference = FindFlowOriginalCellReference(model.flow, {0});
    Check(reference && bool(model.initialized_reads[read.value]) == proved);
    const auto& event = model.flow.events[reference->point.value];
    Check(event.initialized_capture_read == proved);
    bool throws = false;
    for (auto edge = event.outgoing; edge; edge = model.flow.edges[*edge].outgoing)
      throws |= model.flow.edges[*edge].active && model.flow.edges[*edge].completion == FlowCompletion::kThrow;
    Check(throws != proved);
  }
  // Reuse the immutable cell incidence graph across read substitutions.
  const auto inputs = RecoveryFlowInputs::Verify(tree, &f.original);
  Check(inputs.CellIndex() && inputs.CellIndex()->accesses.size() == 1);
  auto shared = f.Projection();
  shared.checked_inputs = &inputs;
  const auto first = std::get<RecoveryProjection>(PrepareRecoveryProjection(tree, shared, f.Input()));
  Check(FindFlowOriginalCellReference(first.flow, {0}));
  // Keeping the same read ID cannot transfer the proof to another binding.
  f.plan.read_sources[read.value] = SymbolId{0};
  const auto trial = std::get<RecoveryProjection>(PrepareRecoveryProjection(tree, f.Projection(), f.Input()));
  Check(!FindFlowOriginalCellReference(trial.flow, {0}));
  const auto changed = std::get<RecoveryProjection>(PrepareRecoveryProjection(tree, shared, f.Input()));
  Check(!FindFlowOriginalCellReference(changed.flow, {0}));
  Check(FindFlowOriginalCellReference(first.flow, {0}));
  f.plan.read_sources[read.value].reset();
  const auto restored = std::get<RecoveryProjection>(PrepareRecoveryProjection(tree, shared, f.Input()));
  Check(FindFlowOriginalCellReference(restored.flow, {0}));
  Check(std::ranges::none_of(trial.flow.events,
      [](const FlowEvent& event) { return event.initialized_capture_read; }));
}
// Reference identity is independent of value replacement and InitializeBinding.
// The same producer must rebuild these facts for a candidate even when its
// legacy adapter still describes the committed plan.
void OriginalCellReferences(bool reverse) {
  Fixture f(1,reverse);const auto read=f.reads[0];const analysis::OpId operation{0};
  OriginalOperation raw{};raw.life=analysis::ValueLife::kLive;
  raw.normal=raw.before_throw=analysis::LanguageEffect::kNone;
  raw.exceptional=analysis::ExceptionalCompletion::kImpossible;
  raw.expression=raw.intrinsic_expression=read;
  f.original.operations.push_back(raw);
  f.original.phases={{{0},{0},analysis::ExceptionPhase::kBefore,operation},
      {{1},{0},analysis::ExceptionPhase::kCommit,operation}};
  f.original.cells.emplace();
  f.original.cells->bindings.push_back({{analysis::EnvironmentId{0},{0}},SymbolId{1},ScopeId{1},f.declarations[0]});
  f.original.cells->references.push_back(OriginalCellReference{{0},CellAccessKind::kLoad,read});
  // Synthetic checked allocation input, separate from the lexical read.
  const analysis::OpId allocation{1};
  OriginalOperation allocated{};allocated.life=analysis::ValueLife::kLive;
  allocated.normal=analysis::LanguageEffect::kAllocation;allocated.exceptional=analysis::ExceptionalCompletion::kImpossible;
  f.original.operations.push_back(allocated);
  f.original.cells->references.resize(2);f.original.cells->bindings[0].activation=OriginalCellActivation{allocation,f.declarations[0]};
  const std::array definitions{analysis::EnvironmentDefinition{analysis::CapturedDepth{0},analysis::PushEnvironment{1}}};
  auto index=std::get<analysis::EnvironmentIndex>(analysis::EnvironmentIndex::Build(definitions));
  auto environments=std::make_shared<analysis::ValueEnvironments>(analysis::ValueEnvironments{
      f.tree.value_revision,f.tree.cfg_revision,analysis::EnvironmentFlow{std::move(index)}});
  environments->revision=f.tree.value_revision;environments->cfg_revision=f.tree.cfg_revision;
  environments->flow.before.resize(2);environments->normal_after.resize(2);
  environments->flow.allocations.push_back({allocation.value,analysis::EnvironmentId{0}});
  environments->normal_after[allocation.value]=analysis::EnvironmentId{0};
  f.original.environments=environments;
  const auto projection=f.Projection();
  const auto current=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  const auto* reference=FindFlowOriginalCellReference(current.flow,operation);Check(reference);
  Check(current.flow.original_actions[0]&&current.flow.original_actions[0]->before==reference->point);
  Check(current.initialized_reads[read.value]);
  // Move only the source declaration into a nested lexical scope. The raw
  // allocation marker remains before it. Both units have the same partition
  // at retained accesses, so unequal ScopeIds must not reject the trial.
  auto narrowed=f;auto& nested=narrowed.tree;
  const ScopeId inner{static_cast<unsigned>(nested.scopes.size())};
  nested.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  const StmtId block{static_cast<unsigned>(nested.statements.size())};
  const auto old_children=nested.children;
  Check(old_children.size()==3);
  nested.children={old_children[0],block,old_children[1],old_children[2]};
  std::get<BlockStmt>(nested.statements[0].statement).child_count=2;
  nested.statements.push_back({BlockStmt{inner,2,2},{0}});
  narrowed.plan.omitted.resize(nested.statements.size());narrowed.plan.statements.resize(nested.statements.size());
  narrowed.original.statements=nested.statements.size();
  narrowed.plan.omitted[narrowed.declarations[0].value]=1;
  narrowed.plan.statements[old_children[1].value]=BindingInitializer{{1},narrowed.stores[0],DeclarationKind::kLet};
  auto projected=narrowed.Projection();
  const std::array regions{SourceRegion{{2},{4}}};
  std::vector<std::optional<SourcePosition>> positions(nested.statements.size());
  for(unsigned i=0;i<positions.size();++i)positions[i]=SourcePosition{i};
  const std::array<SourceBindingScope,2> scopes{EnclosingBindingScope{},ProjectedBindingScope{{0}}};
  const std::array<SourceAllocation,1> allocations{inner};
  projected.source_scopes.regions=regions;projected.source_scopes.occurrences=positions;
  projected.source_scopes.bindings=scopes;projected.source_scopes.allocations=allocations;
  const auto moved=std::get<RecoveryProjection>(PrepareRecoveryProjection(nested,projected,narrowed.Input()));
  Check(std::get<ScopeBindingLifetime>(moved.flow.bindings[1].lifetime).scope==inner);
  Check(FindFlowOriginalCellReference(moved.flow,operation));
  Check(moved.initialized_reads[read.value]);
  // Re-entering only the candidate scope changes the observed cell partition.
  // Recompute against the changed graph; an old certificate is not its proof.
  auto repeated=moved.flow;const auto lifetime=std::get<ScopeBindingLifetime>(repeated.bindings[1].lifetime);
  repeated.edges.push_back({lifetime.leave,lifetime.enter,FlowCompletion::kJump,
      repeated.events[lifetime.enter.value].incoming,repeated.events[lifetime.leave.value].outgoing});
  repeated.events[lifetime.leave.value].outgoing=repeated.events[lifetime.enter.value].incoming=repeated.edges.size()-1;
  const std::array unit_query{FlowUnitQuery{{1},{1},repeated.statements[narrowed.declarations[0].value]}};
  Check(std::get<FlowUnitRelations>(AnalyzeFlowUnits(repeated,unit_query)).queries[0]==FlowUnitRelation::kDifferent);
  f.original.cells->bindings[0].activation.reset();
  auto incomplete=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!FindFlowOriginalCellReference(incomplete.flow,operation));
  f.original.cells->bindings[0].activation=OriginalCellActivation{allocation,{}};
  const auto deferred=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(FindFlowOriginalCellReference(deferred.flow,operation) && deferred.initialized_reads[read.value]);
  f.original.cells->bindings[0].activation=OriginalCellActivation{operation,{}};
  incomplete=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!FindFlowOriginalCellReference(incomplete.flow,operation));
  f.original.cells->bindings[0].activation=OriginalCellActivation{allocation,{}};
  environments->normal_after[allocation.value].reset();
  incomplete=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!FindFlowOriginalCellReference(incomplete.flow,operation));
  environments->normal_after[allocation.value]=analysis::EnvironmentId{0};
  f.original.cells->bindings[0].activation=OriginalCellActivation{allocation,f.declarations[0]};
  // A literal is a value, not an access to the original unit. A candidate
  // must withdraw the physical proof and effect cap.
  f.plan.read_literals[read.value]=PrimitiveId{1};
  const auto literal=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!FindFlowOriginalCellReference(literal.flow,operation));
  Check(!literal.flow.original_actions[0]&&!literal.flow.original_effects[read.value]);
  const auto phases=f.original.phases;f.original.phases.clear();
  const auto normal_literal=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!normal_literal.flow.original_actions[0]);
  Check(!FindFlowOriginalCellReference(normal_literal.flow,operation)&&!normal_literal.flow.original_effects[read.value]);
  f.original.phases=phases;
  f.plan.read_literals[read.value].reset();
  f.plan.read_bindings[1]=SymbolId{0};
  const auto alias=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(!FindFlowOriginalCellReference(alias.flow,operation));
  Check(!alias.flow.original_actions[0]&&!alias.flow.original_effects[read.value]);
  f.plan.read_bindings[1].reset();
  // Omitting initialization preserves the referent, but makes GetValue throw.
  // Raw LDLEXVAR's no-throw fact cannot erase the source lexical obligation.
  f.plan.omitted[f.declarations[0].value]=1;
  const auto uninitialized=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(FindFlowOriginalCellReference(uninitialized.flow,operation));
  Check(!uninitialized.initialized_reads[read.value]);
  Check(uninitialized.expressions.evaluations[read.value]==ExpressionEvaluation::kRequired);
  auto missing=current.flow;missing.bindings[1].lifetime=CompletionOnlyLifetime{};
  Check(!FindFlowOriginalCellReference(missing,operation));
  missing=current.flow;missing.scopes.reset();
  Check(!FindFlowOriginalCellReference(missing,operation));
  missing=current.flow;std::get<ScopeBindingLifetime>(missing.bindings[1].lifetime).scope=ScopeId{0};
  Check(!FindFlowOriginalCellReference(missing,operation));
  missing=current.flow;missing.references[missing.original_cell_references[0]->value].binding=SymbolId{0};
  Check(!FindFlowOriginalCellReference(missing,operation));
  missing=current.flow;missing.references[missing.original_cell_references[0]->value].site=f.values[0];
  Check(!FindFlowOriginalCellReference(missing,operation));
  // Missing raw ownership is released even when a previous owner had cells.
  auto plain=projection;plain.original=nullptr;
  plain.evaluations=current.expressions.evaluations;plain.normal_stores=current.expressions.normal_stores;
  const auto reused=std::get<RecoveryFlow>(BuildRecoveryFlow(f.tree,plain,current.flow));
  Check(reused.original_cell_references.empty()&&reused.original_cell_references.capacity()==0);
}
// Each candidate facet replaces a different semantic action. The old adapter
// deliberately retains the committed arrays; expectations come from lexical
// InitializeBinding versus ordinary PutValue and from actual retained calls.
std::pair<std::uint64_t,std::size_t> CandidateDeclarations(bool reverse,unsigned count=1) {
  Fixture f(count,reverse);
  const auto statement_count=f.tree.statements.size();
  f.plan.declaration_values.resize(statement_count);f.plan.declaration_completions.resize(statement_count);
  f.plan.statement_values.resize(statement_count);f.plan.undefined_stores.resize(statement_count);
  const auto declaration=f.declarations[0];
  const auto evaluation=*std::get<DeclarationStmt>(f.tree.statements[declaration.value].statement).initializer;
  // Give the declaration its OWN required call; a candidate must retain it
  // without replaying another statement's owned expression occurrence.
  const ExprId callee{static_cast<unsigned>(f.tree.expressions.size())};
  f.tree.expressions.push_back({SymbolExpr{{0}},{0}});f.equations.push_back(FlowBindingValue{{0}});f.order.push_back(callee);
  f.tree.expressions[evaluation.value].expression=CallExpr{callee,{0,0},CallReference::kValue};
  f.equations[evaluation.value]=UnknownFlowValue{};
  const auto expression_count=f.tree.expressions.size();
  f.plan.read_sources.resize(expression_count);f.plan.read_literals.resize(expression_count);
  f.plan.replacements.resize(expression_count);f.plan.transports.resize(expression_count);
  f.original.input_ranges.resize(expression_count);
  const auto old=f.Projection();
  const auto binding=std::get<DeclarationStmt>(f.tree.statements[declaration.value].statement).symbol;
  StmtId store{};
  for(unsigned i=0;i<statement_count;++i)if(const auto* expression=std::get_if<ExpressionStmt>(&f.tree.statements[i].statement);
      expression&&expression->expression==f.stores[0])store={i};
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  const auto projected=[&](const RecoveryExpressionInput& input,std::string_view phase) {
    auto result=PrepareRecoveryProjection(f.tree,old,input);
    if(const auto* error=std::get_if<TreeStructureError>(&result)) {
      std::cerr<<"candidate count="<<count<<" phase="<<phase<<" error="<<static_cast<unsigned>(*error)<<'\n';
      Check(false);
    }
    return std::get<RecoveryProjection>(std::move(result));
  };
  auto input=f.Input();
  auto values=f.plan.declaration_values;
  values[declaration.value]=DeclarationValue{evaluation,{}};
  input.bindings.declaration_values=values;
  const auto discarded=projected(input,"discarded");
  Check(!discarded.initialized_reads[f.reads[0].value]);
  Check(discarded.flow.normal_exits[evaluation.value].has_value());
  Check(std::none_of(discarded.flow.definitions.begin(),discarded.flow.definitions.end(),[&](const auto& definition){
    return definition.binding==binding&&definition.declaration==declaration;
  }));
  input=f.Input();auto completions=f.plan.declaration_completions;
  completions[declaration.value]=DeclarationCompletion{binding,evaluation,DeclarationKind::kLet};
  input.bindings.declaration_completions=completions;
  const auto completed=projected(input,"completed");
  Check(completed.initialized_reads[f.reads[0].value]);
  Check(completed.flow.normal_exits[evaluation.value].has_value());
  Check(std::any_of(completed.flow.definitions.begin(),completed.flow.definitions.end(),[&](const auto& definition){
    return definition.binding==binding&&definition.declaration==declaration&&definition.kind==FlowDefinitionKind::kUndefined;
  }));
  input=f.Input();auto initializers=f.plan.statements;auto omitted=f.plan.omitted;
  initializers[store.value]=BindingInitializer{binding,f.stores[0],DeclarationKind::kLet};omitted[declaration.value]=1;
  input.bindings.statements=initializers;input.bindings.omitted=omitted;
  const auto moved=projected(input,"moved");
  Check(moved.initialized_reads[f.reads[0].value]);
  Check(!moved.flow.normal_exits[evaluation.value]);
  Check(std::any_of(moved.flow.definitions.begin(),moved.flow.definitions.end(),[&](const auto& definition){
    return definition.binding==binding&&definition.declaration==store&&definition.kind==FlowDefinitionKind::kInitializer;
  }));
  input=f.Input();auto residuals=f.plan.statement_values;
  residuals[store.value]=std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
  input.bindings.statement_values=residuals;
  const auto residual=projected(input,"residual");
  Check(!residual.flow.normal_exits[call.value]);
  Check(std::none_of(residual.flow.definitions.begin(),residual.flow.definitions.end(),[&](const auto& definition){
    return definition.binding==binding&&definition.write==f.stores[0];
  }));
  // Views borrow only synchronous owners; neither trial alters the committed
  // plan nor shares its initialized result with a subsequent candidate.
  const auto current=projected(f.Input(),"current");
  Check(current.initialized_reads[f.reads[0].value]);
  Check(!f.plan.omitted[declaration.value]&&!f.plan.statements[store.value]);
  auto moved_input=f.Input();moved_input.bindings.statements=initializers;moved_input.bindings.omitted=omitted;
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(f.tree,old,moved_input)));
  return {(discarded.flow.events.size() + discarded.flow.edges.size())+(completed.flow.events.size() + completed.flow.edges.size())+(moved.flow.events.size() + moved.flow.edges.size())+(residual.flow.events.size() + residual.flow.edges.size())+(current.flow.events.size() + current.flow.edges.size()),
      std::max({(discarded.flow.events.capacity() * sizeof(discarded.flow.events[0]) + discarded.flow.edges.capacity() * sizeof(discarded.flow.edges[0])),(completed.flow.events.capacity() * sizeof(completed.flow.events[0]) + completed.flow.edges.capacity() * sizeof(completed.flow.edges[0])),(moved.flow.events.capacity() * sizeof(moved.flow.events[0]) + moved.flow.edges.capacity() * sizeof(moved.flow.edges[0])),(residual.flow.events.capacity() * sizeof(residual.flow.events[0]) + residual.flow.edges.capacity() * sizeof(residual.flow.edges[0])),(current.flow.events.capacity() * sizeof(current.flow.events[0]) + current.flow.edges.capacity() * sizeof(current.flow.edges[0]))})};
}
// A snapshot trial is the final source transaction, including disappearance
// of lexical completion. Its old initializer must not regenerate the removed
// cell or replay the moved call. Retaining a selected component is a no-op.
void SnapshotPlan(bool reverse,bool native,bool outlined=false) {
  Fixture f(1,reverse);
  const auto statements=f.tree.statements.size();
  f.plan.forwarded_values.resize(statements);f.plan.declaration_values.resize(statements);
  f.plan.declaration_completions.resize(statements);
  const auto declaration=f.declarations[0];const SymbolId binding{1};StmtId store{};
  for(unsigned i=0;i<statements;++i)if(const auto* expression=std::get_if<ExpressionStmt>(&f.tree.statements[i].statement);
      expression&&expression->expression==f.stores[0])store={i};
  if(native) {
    f.plan.omitted[declaration.value]=1;
    f.plan.statements[store.value]=BindingInitializer{binding,f.stores[0],DeclarationKind::kLet};
  }
  std::optional<ExprId> residual;
  if(outlined) {
    const auto callee=ExprId{static_cast<unsigned>(f.tree.expressions.size())};
    residual=ExprId{callee.value+1};
    f.tree.expressions.push_back({SymbolExpr{{0}},{0}});
    f.tree.expressions.push_back({CallExpr{callee,{0,0},CallReference::kValue},{0}});
    std::get<DeclarationStmt>(f.tree.statements[declaration.value].statement).initializer=residual;
    f.equations.push_back(FlowBindingValue{{0}});f.equations.push_back(UnknownFlowValue{});
    f.order.insert(f.order.end(),{callee,*residual});
    const auto expressions=f.tree.expressions.size();
    f.plan.read_sources.resize(expressions);f.plan.read_literals.resize(expressions);
    f.plan.replacements.resize(expressions);f.plan.transports.resize(expressions);
    f.original.input_ranges.resize(expressions);
    f.plan.declaration_completions[declaration.value]=DeclarationCompletion{binding,residual,DeclarationKind::kLet};
  }
  const SnapshotMove move{binding,declaration,f.reads[0],f.values[0],f.stores[0],store,store};
  const std::array moves{move};const std::array forward{SnapshotSelection::kForward};
  const auto planned=PlanSnapshotProjection(f.plan,moves,forward,PrimitiveId{0});
  Check(std::holds_alternative<SnapshotProjection>(planned));const auto& delta=std::get<SnapshotProjection>(planned);
  auto input=f.Input();input.bindings=delta.View(f.plan);
  auto annotated=f.Projection();
  annotated.transported_reads=delta.transported_reads;
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,annotated,input));
  Check(trial.flow.expression_transports[f.values[0].value]==binding);
  Check(std::none_of(trial.flow.definitions.begin(),trial.flow.definitions.end(),[&](const auto& definition){return definition.binding==binding;}));
  Check(trial.flow.binding_presence[binding.value]==SourceBindingPresence::kElided);
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  Check(std::count_if(trial.flow.events.begin(),trial.flow.events.end(),[&](const auto& event){return event.expression==call&&event.kind==FlowEventKind::kEvaluation;})==1);
  Check(!input.bindings.statements[store.value]&&!input.bindings.declaration_completions[store.value]);
  if(residual) {
    Check(!input.bindings.declaration_completions[declaration.value]&&input.bindings.declaration_values[declaration.value]->value==*residual);
    Check(trial.flow.normal_exits[residual->value].has_value());
    Check(std::count_if(trial.flow.events.begin(),trial.flow.events.end(),[&](const auto& event){return event.expression==*residual&&event.kind==FlowEventKind::kEvaluation;})==1);
    Check(f.plan.declaration_completions[declaration.value].has_value());
  }
  Check(f.plan.statements[store.value].has_value()==native&&!f.plan.replacements[f.reads[0].value]);
  const std::array retained{SnapshotSelection::kRetain};
  const auto kept=std::get<SnapshotProjection>(PlanSnapshotProjection(f.plan,moves,retained,PrimitiveId{0}));
  const auto borrowed = kept.View(f.plan);
  Check(borrowed.statements.data() == f.plan.statements.data() &&
        borrowed.omitted.data() == f.plan.omitted.data() &&
        borrowed.declaration_values.data() == f.plan.declaration_values.data() &&
        borrowed.declaration_completions.data() == f.plan.declaration_completions.data() &&
        borrowed.replacements.data() == f.plan.replacements.data() &&
        borrowed.forwarded_values.data() == f.plan.forwarded_values.data() &&
        borrowed.transports.data() == f.plan.transports.data() && kept.transported_reads.empty());
  RecoveryChanges changes;
  std::size_t commits = 0;
  const auto invalidate = [&]{ ++commits; };
  kept.Publish(f.plan, changes, invalidate);
  Check(changes.Empty() && commits == 0);
  Check(std::holds_alternative<SnapshotProjection>(PlanSnapshotProjection(f.plan,moves,forward,PrimitiveId{0})));
  Check(std::get<TreeStructureError>(PlanSnapshotProjection(f.plan,moves,{},PrimitiveId{0}))==TreeStructureError::kOwnership);
  const std::array repeated{move, move};
  const std::array twice{SnapshotSelection::kForward, SnapshotSelection::kForward};
  const auto published = std::get<SnapshotProjection>(PlanSnapshotProjection(f.plan, repeated, twice, PrimitiveId{0}));
  published.Publish(f.plan, changes, invalidate);
  Check(!changes.Empty() && changes.Entries().size() == commits);
  Check(borrowed.replacements.data() == f.plan.replacements.data() &&
        f.plan.replacements[f.reads[0].value] == f.values[0]);
  changes.Clear();
  delta.Publish(f.plan, changes, invalidate);
  Check(changes.Empty());
  const auto committed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(committed.flow.expression_transports.empty());
  Check(trial.flow.edges.size()==committed.flow.edges.size());
  for(std::size_t i=0;i<trial.flow.edges.size();++i) {
    const auto& before=trial.flow.edges[i];const auto& after=committed.flow.edges[i];
    Check(before.from==after.from&&before.to==after.to&&before.completion==after.completion);
  }
  Check(trial.flow.events.size()==committed.flow.events.size());
  for(std::size_t i=0;i<trial.flow.events.size();++i) {
    const auto& before=trial.flow.events[i];const auto& after=committed.flow.events[i];
    Check(before.kind==after.kind&&before.owner==after.owner&&before.read==after.read&&
        before.effect==after.effect&&before.read_completion==after.read_completion&&
        before.carried_intrinsic==after.carried_intrinsic&&before.original_effect_valid==after.original_effect_valid);
  }
  Check(trial.initialized_reads==committed.initialized_reads&&
      trial.flow.expressions==committed.flow.expressions&&
      trial.expressions.kinds==committed.expressions.kinds);
  Check(std::none_of(committed.flow.definitions.begin(),committed.flow.definitions.end(),[&](const auto& definition){return definition.binding==binding;}));
  Check(std::count_if(committed.flow.events.begin(),committed.flow.events.end(),[&](const auto& event){return event.expression==call&&event.kind==FlowEventKind::kEvaluation;})==1);
  if(residual)Check(committed.flow.normal_exits[residual->value].has_value());

}
std::pair<std::uint64_t,std::size_t> SnapshotBatch(unsigned count,bool reverse) {
  Fixture f(count,reverse);const auto statements=f.tree.statements.size();
  f.plan.forwarded_values.resize(statements);f.plan.declaration_values.resize(statements);f.plan.declaration_completions.resize(statements);
  std::vector<std::optional<StmtId>> owners(f.tree.expressions.size());
  for(unsigned i=0;i<statements;++i)if(const auto* expression=std::get_if<ExpressionStmt>(&f.tree.statements[i].statement))owners[expression->expression.value]=StmtId{i};
  std::vector<SnapshotMove> moves;std::vector<SnapshotSelection> selections(count,SnapshotSelection::kForward);
  for(unsigned i=0;i<count;++i)moves.push_back({{i+1},f.declarations[i],f.reads[i],f.values[i],f.stores[i],*owners[f.stores[i].value],{}});
  const auto delta=std::get<SnapshotProjection>(PlanSnapshotProjection(f.plan,moves,selections,PrimitiveId{0}));
  auto input=f.Input();input.bindings=delta.View(f.plan);
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),input));
  Check(std::none_of(trial.flow.definitions.begin(),trial.flow.definitions.end(),[](const auto& definition){return definition.binding!=SymbolId{0};}));
  std::vector<unsigned> evaluations(f.tree.expressions.size());
  for(const auto& event:trial.flow.events)if(event.expression&&event.kind==FlowEventKind::kEvaluation)++evaluations[event.expression->value];
  for(unsigned i=0;i<count;++i) {
    Check(trial.flow.binding_presence[i+1]==SourceBindingPresence::kElided);
    const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[i].value].expression).operand;
    Check(evaluations[call.value]==1);
  }
  Check(std::holds_alternative<SnapshotProjection>(PlanSnapshotProjection(f.plan,moves,selections,PrimitiveId{0})));
  return {trial.flow.events.size(),trial.flow.edges.size()};
}
// Hand-checked namespace graph: report's fixed inner shadow rejects move 3;
// restoring move 3's input shadow then rejects every saved move. An independent
// report lookup outside that shadow remains movable. No solver builds expected
// selections. Binding/expression IDs are permuted independently of regions.
std::pair<std::uint64_t,std::size_t> SnapshotRestoration(unsigned count,bool reverse,bool nested,bool free,bool storage=false) {
  RecoveryFlow current{},draft{};const unsigned bindings=count+5,expressions=count+2;
  const auto id=[&](unsigned i){return SymbolId{reverse?bindings-1-i:i};};
  const auto expr=[&](unsigned i){return ExprId{reverse?expressions-1-i:i};};
  current.bindings.resize(bindings);current.binding_presence.assign(bindings,SourceBindingPresence::kRetained);
  current.source_spellings.resize(bindings);current.source_name_spellings={SourceSpellingId{0},SourceSpellingId{1}};
  current.source_regions={{{0},{10}},{{2},{8}},{{3},{7}}};
  current.source_occurrences={SourcePosition{5},SourcePosition{1}};
  for(unsigned i=0;i<bindings;++i) {
    current.bindings[id(i).value].scope=OriginalBindingScope{SourceRegionId{i==2?2U:i==3?1U:0U}};
    current.source_spellings[id(i).value]={i==3?0U:i==2?1U:i<2?i:i-2};
  }
  current.source_shadows={{id(0),SourceRegionId{1},id(3)},{id(1),SourceRegionId{2},id(2)}};
  if(free) {
    current.source_spellings[id(0).value]={count+3};current.source_spellings[id(1).value]={count+4};
    current.source_shadows.clear();
  }
  if(storage)current.binding_presence[id(2).value]=SourceBindingPresence::kElided;
  auto names=std::get<SourceNameFacts>(AnalyzeSourceNames(current,current.binding_presence,current.source_shadows));
  current.source_names=std::move(names.index);
  draft.expression_transports.resize(expressions);std::vector<SnapshotMove> moves;
  for(unsigned i=0;i<expressions;++i) {
    const auto binding=id(i==0?3U:i<count+1?i+3:count+4);
    const auto root=nested&&i==expressions-1?id(3):binding;
    draft.expression_transports[expr(i).value]=root;
    const auto source=storage&&i==expressions-1?id(3):i==0||i==expressions-1?id(1):id(0);
    const auto owner=StmtId{i==expressions-1&&!storage?1U:0U};
    if(free)draft.names.push_back({{0},NameId{source==id(0)?0U:1U},expr(i),owner});
    else draft.references.push_back({{0},source,FlowReferenceKind::kRead,expr(i),{},owner,{}});
    moves.push_back({binding,{0},expr(i),expr(i),{},{0},{}});
  }
  const auto analyzed=PlanSnapshotRetention(current,draft,moves,{});
  Check(std::holds_alternative<SnapshotRetention>(analyzed));const auto& result=std::get<SnapshotRetention>(analyzed);
  for(unsigned i=0;i<expressions-1;++i)Check(result.selections[i]==SnapshotSelection::kRetain);
  Check(result.selections.back()==(nested||storage?SnapshotSelection::kRetain:SnapshotSelection::kForward));
  Check(std::holds_alternative<SnapshotRetention>(PlanSnapshotRetention(current,draft,moves,{})));
  current.source_names.reset();const auto unknown=std::get<SnapshotRetention>(PlanSnapshotRetention(current,draft,moves,{}));
  for(const auto selection:unknown.selections)Check(selection==SnapshotSelection::kRetain);
  return {result.work,result.allocated_bytes};
}
std::pair<std::uint64_t,std::size_t> JointProjectionSource(bool reverse,unsigned count,bool before,bool emit) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};tree.origins={OriginalSite{{0},{0}}};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  tree.names={u"input",u"report",u"saved"};
  for(unsigned i=0;i<2;++i){tree.symbols.push_back({{0},{i},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}});tree.parameters.push_back({{i},{},false});}
  tree.symbols.push_back({{1},{2},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}});
  tree.statements.push_back({BlockStmt{{1},0,0},{0}});
  const auto expr=[&](TreeExpression node){ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;};
  const auto read=[&](unsigned symbol){return expr(SymbolExpr{{symbol}});};
  const auto call=[&](unsigned symbol,std::vector<ExprId> arguments){const auto first=tree.arguments.size();tree.arguments.insert(tree.arguments.end(),arguments.begin(),arguments.end());return expr(CallExpr{read(symbol),{static_cast<unsigned>(first),static_cast<unsigned>(arguments.size())},CallReference::kValue});};
  const auto stmt=[&](TreeStatement node){StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;};
  const auto declaration=stmt(DeclarationStmt{{2},call(0,{})});
  std::vector<StmtId> body;
  if(!before)body.push_back(declaration);
  std::vector<ExprId> sequences;
  for(unsigned i=0;i<count;++i) {
    const auto sequence=expr(SequenceExpr{read(2),call(0,{})});sequences.push_back(sequence);
    body.push_back(stmt(ExpressionStmt{call(1,{sequence})}));
  }
  // The discarded-right case used to request flow after borrowing provisional
  // expression facts. Mix it with value-used sequences in arbitrary arena order.
  const auto tail=expr(SequenceExpr{call(1,{read(2)}),expr(TreeLiteral{IntegerLiteral{7}})});
  sequences.push_back(tail);body.push_back(stmt(ExpressionStmt{tail}));
  if(before)body.push_back(declaration);
  body.push_back(stmt(ReturnStmt{read(2)}));tree.children=body;
  std::get<BlockStmt>(tree.statements[0].statement).child_count=body.size();
  if(reverse) {
    const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(tree.expressions.size()-1-id.value)};};
    for(auto& item:tree.expressions)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,CallExpr>)node.callee=map(node.callee);
      else if constexpr(std::is_same_v<T,SequenceExpr>){node.left=map(node.left);node.right=map(node.right);}
    },item.expression);
    for(auto& item:tree.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,DeclarationStmt>){if(node.initializer)node.initializer=map(*node.initializer);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)node.expression=map(node.expression);
      else if constexpr(std::is_same_v<T,ReturnStmt>){if(node.value)node.value=map(*node.value);}
    },item.statement);
    for(auto& argument:tree.arguments)argument=map(argument);
    for(auto& sequence:sequences)sequence=map(sequence);
    std::reverse(tree.expressions.begin(),tree.expressions.end());
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto loops=std::get<LoopSyntax>(PlanLoopSyntax(tree));const auto nullish=std::get<NullishSyntax>(PlanNullishSyntax(tree));
  const auto plan=std::get<BindingInitializers>(PlanBindingInitializers(tree,loops,nullish));
  if(!before)for(const auto sequence:sequences)Check(plan.replacements[sequence.value].has_value());
  else if(count)Check(!plan.replacements[sequences[0].value]);
  if(emit) {
    std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output)));
    std::cout<<nlohmann::json{{"source",output.str()},{"count",count},{"reverse",reverse},{"before",before},{"nodes",plan.cost.nodes},{"edges",plan.cost.edges}}<<'\n';
  }
  return {plan.cost.nodes + plan.cost.edges, plan.replacements.size()};
}
void Case(bool reverse) {
  Fixture f(1,reverse);
  const auto compare_refinement = [&](const RecoveryProjection& projection) {
    auto input = f.Input();
    input.normal_kinds = projection.flow.normal_kinds;
    const auto rebuilt = AnalyzeRecoveryExpressions(f.tree, input, projection.initialized_reads, projection.flow.original_evaluation_demand);
    const auto identities = AnalyzeRecoveryValueIdentities(f.tree, input);
    const auto& shared = projection.expressions;
    Check(rebuilt.bindings == shared.bindings && rebuilt.literals == shared.literals &&
          rebuilt.roots == shared.roots && rebuilt.lexical == shared.lexical);
    Check(rebuilt.evaluations == shared.evaluations && rebuilt.normal_stores == shared.normal_stores &&
          rebuilt.kinds == shared.kinds);
    Check(identities.bindings == shared.bindings && identities.literals == shared.literals);
  };
  const auto provisional=AnalyzeRecoveryExpressions(f.tree,f.Input(),{});
  Check(provisional.evaluations[f.reads[0].value]==ExpressionEvaluation::kRequired);
  const auto current=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  compare_refinement(current);
  // The same proposal has distinct intermediate/final precision. Only the
  // completed owner is suitable for publication to an in-progress pass.
  Check(current.expressions.evaluations[f.reads[0].value]==ExpressionEvaluation::kInert);
  Check(current.initialized_reads[f.reads[0].value]);
  Check(current.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kInert);
  auto stale=f.Input();stale.normal_kinds=current.expressions.kinds;
  Check(std::get<TreeStructureError>(PrepareRecoveryProjection(f.tree,f.Projection(),stale))==TreeStructureError::kOwnership);
  f.plan.replacements[f.reads[0].value]=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  f.plan.transports[f.stores[0].value]=ExpressionTransport{f.values[0],PrimitiveId{0}};
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  compare_refinement(trial);
  std::reverse(f.order.begin(),f.order.end());
  const auto reordered=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(reordered.expressions.evaluations==trial.expressions.evaluations);
  Check(reordered.expressions.kinds==trial.expressions.kinds);
  std::reverse(f.order.begin(),f.order.end());
  Check(trial.expressions.kinds[f.reads[0].value]==analysis::ValueKinds::Language());
  Check(trial.flow.normal_kinds[f.reads[0].value]==analysis::ValueKinds::Language());
  Check(trial.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kRequired);
  Check(trial.expressions.evaluations[f.stores[0].value]==ExpressionEvaluation::kInert);
  Check(trial.expressions.bindings[f.stores[0].value]==std::nullopt);
  const auto retained=trial.flow.events.capacity()*sizeof(FlowEvent)+
      trial.flow.edges.capacity()*sizeof(FlowEdge)+trial.flow.definitions.capacity()*sizeof(FlowDefinition)+
      trial.flow.references.capacity()*sizeof(FlowReference)+
      trial.expressions.bindings.capacity()*sizeof(std::optional<SymbolId>)+
      trial.expressions.literals.capacity()*sizeof(std::optional<PrimitiveId>)+
      trial.expressions.roots.capacity()*sizeof(ExprId)+trial.expressions.kinds.capacity()*sizeof(analysis::ValueKinds)+
      trial.initialized_reads.capacity()*sizeof(std::uint8_t);
  Check(trial.flow.normal_exits[std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand.value].has_value());
  Check(trial.flow.normal_exits[f.stores[0].value].has_value());
  Check(current.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kInert);
  f.plan.replacements[f.reads[0].value].reset();f.plan.transports[f.stores[0].value].reset();
  f.plan.omitted[f.declarations[0].value]=1;
  const auto uninitialized=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(uninitialized.flow.statements == current.flow.statements);
  Check(uninitialized.flow.expressions == current.flow.expressions);
  const auto declaration = f.declarations[0];
  const auto entry = uninitialized.flow.statements[declaration.value];
  const auto& omitted = uninitialized.flow.events[entry.value];
  Check(!omitted.owner && omitted.provenance == FlowProvenance::kChanged && omitted.outgoing.has_value());
  const auto& bypass = uninitialized.flow.edges[*omitted.outgoing];
  Check(bypass.completion == FlowCompletion::kNormal && !bypass.outgoing &&
        bypass.to == current.flow.statement_semantics[declaration.value]->normal_exit);
  Check(!uninitialized.initialized_reads[f.reads[0].value]);
  Check(uninitialized.expressions.evaluations[f.reads[0].value]==ExpressionEvaluation::kRequired);
  // Supplying another projection's bootstrap proof is not a trial API option.
  f.plan.omitted[f.declarations[0].value]=0;
  f.plan.replacements[f.reads[0].value]=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;f.plan.transports[f.stores[0].value]=ExpressionTransport{f.values[0],PrimitiveId{0}};
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input())));
  f.plan.replacements[f.reads[0].value]=f.reads[0];
  Check(std::get<TreeStructureError>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()))==TreeStructureError::kOwnership);
  f.plan.replacements[f.reads[0].value].reset();f.plan.transports[f.stores[0].value].reset();
  auto raw=f.Input();raw.original=nullptr;
  const auto source_only=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),raw));
  // Source ToNumber proves Number without raw IR; it cannot borrow the old
  // operand's finite range. Absence of correspondence selects no second solver.
  Check(source_only.expressions.kinds==source_only.flow.normal_kinds);
  Check(source_only.expressions.kinds[f.reads[0].value].IsNumber());
  Check(!source_only.expressions.kinds[f.reads[0].value].IsFiniteNumber());
  Check(source_only.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kInert);
}
void ChangedDefinition(bool reverse) {
  Fixture f(1,reverse);
  // The original successful operation produces Number; replacing the written
  // value with a parameter must recompute downstream domains despite retained raw input evidence.
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  const auto unknown=std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
  f.InputEvidence(f.values[0]);
  f.plan.replacements[f.values[0].value]=unknown;
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(trial.expressions.kinds[f.reads[0].value]==analysis::ValueKinds::Language());
  Check(trial.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kRequired);
}
void OriginalEntries(bool reverse) {
  Fixture f(1,reverse);
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  const auto entry=std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Number()});
  std::vector<std::uint8_t> stable{1,0};auto projection=f.Projection();projection.stable_entries=stable;
  const auto typed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(typed.expressions.kinds[entry.value].IsNumber());
  stable[0]=0;
  const auto exposed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(exposed.expressions.kinds[entry.value]==analysis::ValueKinds::Language());
  stable[0]=1;f.original.values[0].domain=analysis::ValueKinds::Language();
  const auto unknown=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(unknown.expressions.kinds[entry.value]==analysis::ValueKinds::Language());
  std::get<analysis::ParameterEntry>(std::get<analysis::EntryDefinition>(f.original.values[0].origin)).index=1;
  Check(std::get<TreeStructureError>(PrepareRecoveryProjection(f.tree,projection,f.Input()))==TreeStructureError::kOwnership);
}
void RestEntryKinds(bool reverse) {
  Fixture f(1,reverse);
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  const auto entry=std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
  f.tree.parameters[0].rest=true;
  // This raw slot is the first actual rest argument. Even an exact Number
  // proof for it must never refine the invocation-created array to Number.
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Number()});
  std::vector<std::uint8_t> stable{1,0};auto projection=f.Projection();projection.stable_entries=stable;
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(model.expressions.kinds[entry.value]==analysis::ValueKinds::Defined());
  Check(model.flow.normal_truths[entry.value]==TruthDomains::Truthy());
  Check(model.flow.invocation_values.size()==1);
  auto candidate=f.plan;candidate.read_literals[entry.value]=PrimitiveId{0};
  const auto changed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,{candidate,f.equations,f.order,&f.original}));
  Check(changed.flow.normal_truths[entry.value]==TruthDomains::One(TruthDomain::kUndefined));
  Check(changed.flow.invocation_values.size()==1); // Signature creation still executes.
}
// Deliberately slow small-graph oracle: whole-state rescans and a separately
// written five-element lattice. It does not reuse production liveness, sparse
// dependencies or source type transfer to compute the expected read domains.
void KindOracle(unsigned seed,bool reverse) {
  enum class Type {kBottom,kNumber,kString,kDefined,kLanguage};
  const auto join=[](Type a,Type b) {
    if(a==Type::kBottom)return b;if(b==Type::kBottom||a==b)return a;
    if(a==Type::kLanguage||b==Type::kLanguage)return Type::kLanguage;
    return Type::kDefined;
  };
  const auto kinds=[](Type value) {
    using K=analysis::ValueKinds;
    switch(value) {
      case Type::kBottom:return K{};case Type::kNumber:return K::Number();
      case Type::kString:return K::String();case Type::kDefined:return K::Defined();
      case Type::kLanguage:return K::Language();
    }
    std::abort();
  };
  Fixture f(1,reverse);RecoveryFlow flow{};flow.original=&f.original;
  flow.bindings.resize(2);flow.bindings[0]={BindingKind::kParameter};
  flow.bindings[1]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate};
  constexpr unsigned points=8;
  flow.events.resize(points);
  const auto point=[&](unsigned i){return FlowPoint{reverse?points-1-i:i};};
  flow.entry=point(0);flow.terminal=point(points-1);
  const auto expr=[&](TreeExpression node,FlowValueEquation equation) {
    ExprId id{static_cast<unsigned>(f.tree.expressions.size())};f.tree.expressions.push_back({std::move(node),{0}});
    f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto number=expr(TreeLiteral{IntegerLiteral{9}},FlowPrimitiveReference{{1}});
  f.tree.texts.push_back(u"value");f.plan.primitives.push_back(TextId{0});
  const auto string=expr(TreeLiteral{TextId{0}},FlowPrimitiveReference{{2}});
  const auto unknown=expr(SymbolExpr{{0}},FlowBindingValue{{0}});
  std::vector<Type> definitions(points,Type::kBottom),incoming(points,Type::kBottom);
  std::vector<std::optional<ExprId>> reads(points);
  const auto random=[&] {seed=seed*1664525u+1013904223u;return seed;};
  for(unsigned i=0;i<points;++i) {
    const auto choice=i==0?0u:random()%5;
    if(choice<3) {
      definitions[i]=choice==0?Type::kNumber:choice==1?Type::kString:Type::kLanguage;
      const auto value=choice==0?number:choice==1?string:unknown;
      const FlowDefinitionId id{static_cast<unsigned>(flow.definitions.size())};
      flow.definitions.push_back({point(i),{1},FlowDefinitionKind::kAssignment,{},value});
      flow.events[point(i).value].definition=id;flow.events[point(i).value].kind=FlowEventKind::kDefinition;
    } else {
      reads[i]=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
      flow.events[point(i).value].read=SymbolId{1};flow.events[point(i).value].kind=FlowEventKind::kRead;
      flow.references.push_back({point(i),{1},FlowReferenceKind::kRead,*reads[i]});
    }
  }
  struct Edge {unsigned from,to;};std::vector<Edge> edges;
  for(unsigned i=0;i+1<points;++i)edges.push_back({i,i+1});
  for(unsigned i=1;i<points;++i)if(random()%2)edges.push_back({i,random()%points});
  for(const auto& edge:edges) {
    const auto from=point(edge.from),to=point(edge.to);
    flow.edges.push_back({from,to,edge.from<edge.to?FlowCompletion::kNormal:FlowCompletion::kThrow,
        flow.events[to.value].incoming,flow.events[from.value].outgoing});
    flow.events[to.value].incoming=flow.events[from.value].outgoing=flow.edges.size()-1;
  }
  incoming[0]=Type::kLanguage;
  bool changed=true;
  while(changed) {
    changed=false;
    for(const auto& edge:edges) {
      const auto out=definitions[edge.from]==Type::kBottom?incoming[edge.from]:definitions[edge.from];
      const auto merged=join(incoming[edge.to],out);
      if(incoming[edge.to]!=merged){incoming[edge.to]=merged;changed=true;}
    }
  }
  const auto size=f.tree.expressions.size();
  f.plan.replacements.resize(size);f.plan.transports.resize(size);f.plan.read_sources.resize(size);f.plan.read_literals.resize(size);
  f.original.input_ranges.resize(size);
  // Retain finite raw inputs deliberately; projected reaching values must
  // determine the answer, independently of operand-only correspondence.
  for(const auto read:reads)if(read)f.InputEvidence(*read);
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto actual=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,flow,live,f.Input()));
  for(unsigned i=0;i<points;++i)if(reads[i])Check(actual.expressions[reads[i]->value]==kinds(incoming[i]));
  Check(std::holds_alternative<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,flow,live,f.Input())));
}
void CompletionTypes(unsigned form,bool reverse,bool emit) {
  Fixture f(1,reverse);auto& tree=f.tree;
  const auto stmt=[&](TreeStatement node) {
    StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;
  };
  const auto expr=[&](TreeExpression node,FlowValueEquation equation=UnknownFlowValue{}) {
    ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});
    f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto scope=[&](ScopeKind kind=ScopeKind::kBlock,ScopeId parent=ScopeId{1}) {
    ScopeId id{static_cast<unsigned>(tree.scopes.size())};tree.scopes.push_back({kind,parent});return id;
  };
  const auto block=[&](std::vector<StmtId> children,ScopeId region) {
    const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());
    return stmt(BlockStmt{region,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});
  };
  const bool numeric=form%2==0,loop=form>=2;
  if(!numeric) {
    const auto call=std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand;
    const auto ignored=expr(TreeLiteral{UndefinedLiteral{}},FlowPrimitiveReference{{0}});
    tree.expressions[f.values[0].value].expression=SequenceExpr{ignored,call};
    f.equations[f.values[0].value]=FlowExpressionValue{call};
  }
  const auto body=tree.children;tree.children.clear();
  const auto try_scope=scope();
  StmtId protected_body;
  if(loop) {
    const auto repeated=stmt(LoopStmt{});const auto loop_scope=scope(ScopeKind::kBlock,try_scope);
    const auto iteration_scope=scope(ScopeKind::kBlock,loop_scope);
    const auto input=expr(SymbolExpr{{0}},FlowBindingValue{{0}});
    const auto condition=expr(CallExpr{input,{0,0},CallReference::kValue});
    const auto choose=stmt(IfStmt{condition,block({body[1],body[2]},iteration_scope),
        block({stmt(BreakStmt{repeated,{}})},scope(ScopeKind::kBlock,loop_scope))});
    std::get<LoopStmt>(tree.statements[repeated.value].statement).body=block({choose},loop_scope);
    protected_body=block({repeated},try_scope);
  } else protected_body=block({body[1]},try_scope);
  const auto catch_scope=scope(ScopeKind::kCatch);
  tree.names.push_back(u"error");tree.symbols.push_back({catch_scope,{static_cast<unsigned>(tree.names.size()-1)},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
  const auto catch_read=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
  const auto handler=block({stmt(ExpressionStmt{expr(UnaryExpr{TreeUnary::kNegate,catch_read})})},catch_scope);
  const auto attempt=stmt(TryStmt{protected_body,CatchClause{{2},handler},{}});
  const auto returned=stmt(ReturnStmt{expr(SymbolExpr{{1}},FlowBindingValue{{1}})});
  // Distinct source occurrences: the loop owns the old discard; the outside
  // observation gets its own read instead of sharing syntax nodes.
  auto after=body[2];ExprId after_read=f.reads[0];
  if(loop) {
    after_read=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
    after=stmt(ExpressionStmt{expr(UnaryExpr{TreeUnary::kNegate,after_read})});
  }
  const auto first=tree.children.size();tree.children.insert(tree.children.end(),{body[0],attempt,after,returned});
  std::get<BlockStmt>(tree.statements[0].statement)={tree.body_scope,static_cast<unsigned>(first),4};
  const auto bindings=tree.symbols.size(),expressions=tree.expressions.size(),statements=tree.statements.size();
  f.plan.aliases.resize(bindings);f.plan.storage.resize(bindings);f.plan.read_bindings.resize(bindings);f.plan.literals.resize(bindings);f.private_bindings.resize(bindings,1);
  f.plan.replacements.resize(expressions);f.plan.transports.resize(expressions);f.plan.read_sources.resize(expressions);f.plan.read_literals.resize(expressions);
  f.plan.omitted.resize(statements);f.plan.statements.resize(statements);
  f.original.bindings=bindings;f.original.statements=statements;f.original.input_ranges.resize(expressions);
  f.InputEvidence(after_read);
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto actual=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),f.Input()));
  Check(actual.expressions.kinds[after_read.value].IsNumber()==numeric);
  Check(actual.expressions.kinds[catch_read.value].IsNumber()==(numeric||!loop));
  Check(actual.expressions.evaluations[std::get<ExpressionStmt>(tree.statements[after.value].statement).expression.value]==
      (numeric?ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired));
  std::ostringstream output;
  // Source-adapter fixture only: it makes no claim to an original ABC/SSA
  // certificate. Actual decoded originals remain in function_tree_test.
  const auto printed=PrintFunctionTree(tree,output,nullptr,&f.original);
  Check(std::holds_alternative<PrintedFunction>(printed));
  if(emit)std::cout<<nlohmann::json{{"form",form},{"reverse",reverse},{"source",output.str()}}<<'\n';
}

void ScopeExitSource(unsigned form,unsigned copies,bool split,bool emit,bool narrowed=false) {
  const bool loop=form==0||form==1,thrown=form==2;
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};tree.origins={OriginalSite{{0},{0}}};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  const auto scope=[&](ScopeId parent,ScopeKind kind=ScopeKind::kBlock){ScopeId id{static_cast<unsigned>(tree.scopes.size())};tree.scopes.push_back({kind,parent});return id;};
  const auto repeated_scope=loop?scope({1}):ScopeId{1};
  auto enclosing=split?scope(repeated_scope):repeated_scope;const auto local_scope=scope(enclosing);
  tree.names={u"input",u"saved",u"local"};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
      {{1},{1},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}},
      {narrowed?ScopeId{1}:local_scope,{2},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  tree.parameters={{{0},{},false}};
  const auto expr=[&](TreeExpression node){ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;};
  const auto stmt=[&](TreeStatement node){StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;};
  const auto block=[&](ScopeId at,const std::vector<StmtId>& children){const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());return stmt(BlockStmt{at,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});};
  const auto call=[&](SymbolId callee){return expr(CallExpr{expr(SymbolExpr{callee}),{0,0},CallReference::kValue});};
  const auto root=stmt(BlockStmt{});const auto saved=stmt(DeclarationStmt{{1},{}});
  std::optional<StmtId> repeated;if(loop)repeated=stmt(LoopStmt{});
  std::vector<StmtId> local_statements;SymbolId callee{0};
  for(unsigned i=0;i<copies;++i) {
    const SymbolId copied{static_cast<unsigned>(tree.symbols.size())};const NameId name{static_cast<unsigned>(tree.names.size())};
    const auto suffix=std::to_string(i);tree.names.push_back(u"copy"+std::u16string(suffix.begin(),suffix.end()));tree.symbols.push_back({local_scope,name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
    local_statements.push_back(stmt(DeclarationStmt{copied,expr(SymbolExpr{callee})}));callee=copied;
  }
  if(narrowed)local_statements.push_back(stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{2}},call(callee)})}));
  else local_statements.push_back(stmt(DeclarationStmt{{2},call(callee)}));
  local_statements.push_back(stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{1}},expr(SymbolExpr{{2}})})}));
  if(loop)local_statements.push_back(form==0?stmt(BreakStmt{*repeated,{}}):stmt(ContinueStmt{*repeated,{}}));
  else if(thrown)local_statements.push_back(stmt(ThrowStmt{call({0})}));
  else local_statements.push_back(stmt(ReturnStmt{expr(SymbolExpr{{2}})}));
  auto body=block(local_scope,local_statements);if(split)body=block(enclosing,{body});
  StmtId entry=body;
  if(loop) {
    const auto stop=block(scope(repeated_scope),{stmt(BreakStmt{*repeated,{}})});
    const auto choose=stmt(IfStmt{call({0}),body,stop});
    std::get<LoopStmt>(tree.statements[repeated->value].statement).body=block(repeated_scope,{choose});entry=*repeated;
  } else if(thrown) {
    const auto caught_scope=scope({1},ScopeKind::kCatch);const SymbolId error{static_cast<unsigned>(tree.symbols.size())};
    const NameId name{static_cast<unsigned>(tree.names.size())};tree.names.push_back(u"error");tree.symbols.push_back({caught_scope,name,BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
    tree.arguments={expr(SymbolExpr{error}),expr(SymbolExpr{{1}})};
    const auto caught=block(caught_scope,{stmt(ExpressionStmt{expr(CallExpr{expr(SymbolExpr{{0}}),{0,2},CallReference::kValue})})});
    entry=stmt(TryStmt{body,CatchClause{error,caught},{}});
  }
  std::vector<StmtId> statements{saved};if(narrowed)statements.push_back(stmt(DeclarationStmt{{2},{}}));statements.push_back(entry);if(form!=3)statements.push_back(stmt(ReturnStmt{expr(SymbolExpr{{1}})}));
  const auto first=tree.children.size();tree.children.insert(tree.children.end(),statements.begin(),statements.end());
  std::get<BlockStmt>(tree.statements[root.value].statement)={{1},static_cast<unsigned>(first),static_cast<unsigned>(statements.size())};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::ostringstream output;const auto printed=PrintFunctionTree(tree,output);
  Check(std::holds_alternative<PrintedFunction>(printed));const auto& facts=std::get<PrintedFunction>(printed);Check(!facts.incomplete);
  if(emit)std::cout<<nlohmann::json{{"form",form},{"copies",copies},{"split",split},{"source",output.str()},
      {"bindings",tree.symbols.size()},{"statements",tree.statements.size()},{"expressions",tree.expressions.size()},
      {"work",facts.work},{"allocated_bytes",facts.allocated_bytes}}<<'\n';
}
// Unit sites are allocation/transfer facts, never numeric domains or a fixed
// for-loop shape. Saved pre-reset values and current post-reset values differ.
// This manually specified completion graph has an independent scalar oracle;
// it is not a certificate for a decoded original loop/capture program.
void CurrentUnitKinds(bool reverse,bool loop,unsigned form,unsigned count=1) {
  Fixture f(count,reverse);RecoveryFlow flow{};flow.original=&f.original;
  const auto size=count*5;flow.events.resize(size);flow.bindings.resize(count+1);
  auto scopes=MakeFlowScopes(f.tree);
  const std::array<std::optional<FlowLoopScope>,1> units{FlowLoopScope{}};
  IndexFlowLoopScopes(*scopes,units);
  scopes->events.resize(size,{ScopeId{1},ScopeId{1}});
  scopes->loop_events.resize(size,{StmtId{0},StmtId{0}});flow.scopes=scopes;
  const auto point=[&](unsigned i){return FlowPoint{reverse?size-1-i:i};};flow.entry=point(0);
  for(unsigned n=0;n<count;++n) {
    const SymbolId binding{n+1};auto& cell=flow.bindings[binding.value];cell.kind=BindingKind::kLocal;
    cell.cell_access=(form==4||form==9)?CellVisibility::kExternal:CellVisibility::kClosed;
    cell.lifetime=loop?FlowBindingLifetime{LoopBindingLifetime{{0}}}:FlowBindingLifetime{ScopeBindingLifetime{{1},point(0),point(size-1)}};
    const auto first=point(n*5),input=point(n*5+1),boundary=point(n*5+2),commit=point(n*5+3),read=point(n*5+4);
    flow.events[first.value].definition=FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
    flow.definitions.push_back({first,binding,FlowDefinitionKind::kInitializer,{},f.values[n]});
    flow.events[input.value].kind=FlowEventKind::kCopyInput;flow.events[input.value].read=binding;
    if(form<=2) {
      flow.events[boundary.value].kind=loop?FlowEventKind::kEnterIterationEnvironment:FlowEventKind::kEnterScope;
      if(loop)flow.events[boundary.value].loop_environment=StmtId{0};else flow.events[boundary.value].scope=ScopeId{1};
    }
    if(form==3||form==4||form==8||form==9)flow.events[boundary.value].effects=CallbackEffects();
    if(form!=2&&form!=8&&form!=9) {
      flow.events[commit.value].definition=FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
      FlowDefinition carried{commit,binding,FlowDefinitionKind::kIterationCopy};
      carried.input=FlowCapturedValue{form==1?commit:input,binding};flow.definitions.push_back(carried);
    }
    if(form==5) {
      scopes->events[boundary.value]={UnmodeledScope{},UnmodeledScope{}};
      scopes->loop_events[boundary.value]={UnmodeledScope{},UnmodeledScope{}};
    }
    if(form==6) {
      scopes->events[read.value]={IncomingScope{},IncomingScope{}};
      scopes->loop_events[read.value]={ExitedLoopScope{{0}},ExitedLoopScope{{0}}};
    }
    flow.events[read.value].kind=FlowEventKind::kRead;flow.events[read.value].read=binding;
    flow.references.push_back({read,binding,FlowReferenceKind::kRead,f.reads[n]});
  }
  for(unsigned i=0;i+1<size;++i) {
    const auto from=point(i),to=point(i+1);
    flow.edges.push_back({from,to,FlowCompletion::kNormal,flow.events[to.value].incoming,flow.events[from.value].outgoing});
    flow.events[to.value].incoming=flow.events[from.value].outgoing=flow.edges.size()-1;
  }
  if(form==7)flow.scopes.reset();
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto solve=[&]() {
    return CheckedFlowNormalKinds(f.tree,flow,live,f.Input());
  };
  const auto actual=std::get<FlowNormalKinds>(solve());
  // An explicit pre-boundary saved scalar survives allocation and callbacks.
  // A current-cell dependency sampled after allocation has no old definition.
  const bool known=form==0||form==3||form==4||form==5||form==8;
  for(auto id:f.reads)Check(actual.expressions[id.value]==(known?analysis::ValueKinds::Number():analysis::ValueKinds::Language()));
  Check(std::holds_alternative<FlowNormalKinds>(solve()));
}
void UnitCapabilityContract() {
  Fixture f(1,false);RecoveryFlow flow{};flow.events.resize(2);flow.bindings.resize(1);
  auto scopes=MakeFlowScopes(f.tree);
  scopes->events.resize(2,{ScopeId{1},ScopeId{1}});
  const std::array<std::optional<FlowLoopScope>,1> loops{FlowLoopScope{}};
  IndexFlowLoopScopes(*scopes,loops);scopes->loop_events.resize(2,{StmtId{0},StmtId{0}});flow.scopes=scopes;
  const FlowEdge edge{{0},{1},FlowCompletion::kNormal};
  flow.bindings[0].lifetime=EnclosingBindingLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kCurrent);
  flow.bindings[0].lifetime=CompletionOnlyLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kCompletionOnly);
  flow.bindings[0].lifetime=UnmodeledBindingLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kUnmodeled);
  for(bool loop:{false,true}) {
    flow.bindings[0].lifetime=loop?FlowBindingLifetime{LoopBindingLifetime{{0}}}:
        FlowBindingLifetime{ScopeBindingLifetime{{1},{0},{1}}};
    flow.scopes=scopes;Check(flow.BindingUnit({0})==FlowUnitCapability::kCurrent);
    Check(flow.TransferBinding({0},edge)==FlowUnitTransfer::kPreserved);
    {
      flow.bindings[0].allocation=FlowPoint{1};
      const auto transfer=flow.TransferForBinding({0});
      Check(transfer(edge)==FlowUnitTransfer::kPreserved);
      Check(transfer(FlowEdge{{1},{0},FlowCompletion::kNormal})==FlowUnitTransfer::kEnded);
      Check(transfer(edge)==FlowUnitTransfer::kPreserved);
    }
    flow.bindings[0].allocation.reset();
    Check(flow.TransferBinding({1},edge)==FlowUnitTransfer::kUnmodeled);
    flow.scopes.reset();Check(flow.BindingUnit({0})==FlowUnitCapability::kUnmodeled);
    Check(flow.TransferBinding({0},edge)==FlowUnitTransfer::kUnmodeled);
    Check(flow.TransferBinding({1},edge)==FlowUnitTransfer::kPreserved);
  }
}
// Actual source-adapter execution: a completed conversion initializes a
// native loop unit; callback accessibility is shared with every current/trial
// consumer. Independent JS below supplies the behavior, never engine inputs.
void CurrentUnitSource(bool captured,unsigned count,bool reverse,bool emit,bool update=false) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};tree.origins={OriginalSite{{0},{0}}};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}},{ScopeKind::kBlock,ScopeId{2}},
      {ScopeKind::kBlock,ScopeId{3}},{ScopeKind::kCatch,ScopeId{1}}};
  tree.names={u"input",u"report",u"current",u"error",u"callback"};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
      {{0},{1},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
      {{1},{2},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}},
      {{5},{3},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}},
      {{1},{4},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  tree.parameters={{{0},{},false},{{1},{},false}};
  const auto expr=[&](TreeExpression node){ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;};
  const auto stmt=[&](TreeStatement node){StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;};
  const auto block=[&](ScopeId scope,const std::vector<StmtId>& children) {
    const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());
    return stmt(BlockStmt{scope,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});
  };
  const auto read=[&](unsigned symbol){return expr(SymbolExpr{{symbol}});};
  const auto integer=[&](std::int32_t value){return expr(TreeLiteral{IntegerLiteral{value}});};
  const auto call=[&](unsigned callee,std::optional<ExprId> argument={}) {
    const auto first=tree.arguments.size();if(argument)tree.arguments.push_back(*argument);
    return expr(CallExpr{read(callee),{static_cast<unsigned>(first),argument?1U:0U},CallReference::kValue});
  };
  const auto root=stmt(BlockStmt{}),loop=stmt(LoopStmt{});
  const auto declaration=stmt(DeclarationStmt{{2},{}});
  const auto callback=stmt(DeclarationStmt{{4},read(1)});
  const auto converted=expr(UnaryExpr{TreeUnary::kPlus,call(0)});
  const auto entry=stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{2}},converted})});
  const auto condition=expr(BinaryExpr{analysis::BinaryOperator::kGreater,read(2),integer(0)});
  std::vector<StmtId> body{stmt(IfStmt{expr(UnaryExpr{TreeUnary::kNot,condition}),block({4},{stmt(BreakStmt{loop,{}})}),{}})};
  if(captured)tree.closure_captures={{2},{4}};
  body.push_back(stmt(ExpressionStmt{call(1,captured?expr(FunctionExpr{{1},{0,2}}):read(2))}));
  for(unsigned i=0;i<count;++i) {
    const ScopeId scope{static_cast<unsigned>(tree.scopes.size())};
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});body.push_back(block(scope,{}));
  }
  body.push_back(stmt(ExpressionStmt{expr(UnaryExpr{TreeUnary::kNegate,read(2)})}));
  body.push_back(stmt(ExpressionStmt{call(1,expr(UnaryExpr{TreeUnary::kNegate,read(2)}))}));
  if(update)body.push_back(stmt(ExpressionStmt{expr(UpdateExpr{{2},UpdateDirection::kDecrement,UpdateResult::kPostfix})}));
  else {
    const auto next=expr(BinaryExpr{analysis::BinaryOperator::kSubtract,read(2),integer(1)});
    body.push_back(stmt(ExpressionStmt{expr(AssignmentExpr{SymbolTarget{{2}},next})}));
  }
  body.push_back(stmt(ContinueStmt{loop,{}}));
  std::get<LoopStmt>(tree.statements[loop.value].statement).body=block({3},body);
  const auto handler=block({5},{stmt(ExpressionStmt{call(1,read(3))})});
  const auto attempt=block({2},{entry,loop});
  const auto first=tree.children.size();tree.children.insert(tree.children.end(),{declaration,callback,stmt(TryStmt{attempt,CatchClause{SymbolId{3},handler},{}}),stmt(ReturnStmt{integer(0)})});
  std::get<BlockStmt>(tree.statements[root.value].statement)={{1},static_cast<unsigned>(first),4};
  if(reverse) {
    const auto map=[&](StmtId id){return StmtId{static_cast<unsigned>(tree.statements.size()-1-id.value)};};
    for(auto& child:tree.children)child=map(child);
    for(auto& item:tree.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,LoopStmt>)node.body=map(node.body);
      else if constexpr(std::is_same_v<T,IfStmt>){node.consequent=map(node.consequent);if(node.alternate)node.alternate=map(*node.alternate);}
      else if constexpr(std::is_same_v<T,BreakStmt>||std::is_same_v<T,ContinueStmt>)node.target=map(node.target);
      else if constexpr(std::is_same_v<T,TryStmt>){node.body=map(node.body);if(node.handler)node.handler->body=map(node.handler->body);}
    },item.statement);
    tree.body=map(tree.body);std::reverse(tree.statements.begin(),tree.statements.end());
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  OriginalFlow original{};original.identity=tree.identity;original.method=tree.method;original.value_revision=tree.value_revision;original.cfg_revision=tree.cfg_revision;
  original.statements=tree.statements.size();original.bindings=tree.symbols.size();original.input_ranges.resize(tree.expressions.size());
  const auto loops=std::get<LoopSyntax>(PlanLoopSyntax(tree));const auto nullish=std::get<NullishSyntax>(PlanNullishSyntax(tree));
  const auto plan=std::get<BindingInitializers>(PlanBindingInitializers(tree,loops,nullish,&original));
  if(count==0) {
  }
  std::ostringstream output;
  if(captured) {
    FunctionTree child{};child.owner={1};child.callable=CallableKind::kFunction;child.strictness=Strictness::kStrict;
    child.names={u"current",u"report"};child.parameter_scope={0};child.body_scope={1};child.capture_scope=ScopeId{2};child.body={0};
    child.scopes={{ScopeKind::kParameters,ScopeId{2}},{ScopeKind::kFunctionBody,ScopeId{0}},{ScopeKind::kCaptures,{}}};
    child.symbols={{{2},{0},BindingKind::kCapture,DeclarationKind::kLet,NameEvidence::kMetadata,{}},{{2},{1},BindingKind::kCapture,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
    child.captures={{{0},{tree.owner,{2}}},{{1},{tree.owner,{4}}}};child.origins={OriginalSite{{0},{0}}};
    child.texts={u"set"};
    child.expressions={{SymbolExpr{{1}},{0}},{TreeLiteral{TextId{0}},{0}},
      {CallExpr{{0},{0,1},CallReference::kValue},{0}},{AssignmentExpr{SymbolTarget{{0}},ExprId{2}},{0}}};child.arguments={{1}};
    child.statements={{BlockStmt{{1},0,1},{0}},{ExpressionStmt{{3}},{0}}};child.children={{1}};
    ConstructedFamily family;family.root={1};family.members={{std::move(child),{},{}},{tree,{}, {}}};
    Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family,output)));
  } else Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"captured",captured},{"count",count},{"reverse",reverse},
      {"nodes",plan.cost.nodes},{"edges",plan.cost.edges},{"update",update}}<<'\n';
}
void UpdateSource(bool reverse,bool numeric,bool increment,bool prefix,bool emit,bool caught=false) {
  Fixture f(1,reverse);auto& tree=f.tree;
  const auto expr=[&](TreeExpression node,FlowValueEquation equation=UnknownFlowValue{}) {
    const ExprId id{static_cast<unsigned>(tree.expressions.size())};
    tree.expressions.push_back({std::move(node),{0}});f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto stmt=[&](TreeStatement node) {
    const StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;
  };
  if(!numeric) {
    const auto call=std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand;
    const auto ignored=expr(TreeLiteral{UndefinedLiteral{}},FlowPrimitiveReference{{0}});
    tree.expressions[f.values[0].value].expression=SequenceExpr{ignored,call};f.equations[f.values[0].value]=FlowExpressionValue{call};
  }
  const SymbolId report{2};const NameId name{static_cast<unsigned>(tree.names.size())};tree.names.push_back(u"report");
  tree.symbols.push_back({{0},name,BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}});
  tree.parameters.push_back({report,{},false});
  const auto update=expr(UpdateExpr{{1},increment?UpdateDirection::kIncrement:UpdateDirection::kDecrement,
      prefix?UpdateResult::kPrefix:UpdateResult::kPostfix});
  const auto after=expr(SymbolExpr{{1}},FlowBindingValue{{1}});tree.arguments={update,after};
  const auto call=expr(CallExpr{expr(SymbolExpr{report},FlowBindingValue{report}),{0,2},CallReference::kValue});
  tree.children.insert(tree.children.begin()+2,stmt(ExpressionStmt{call}));
  tree.children.push_back(stmt(ReturnStmt{expr(SymbolExpr{{1}},FlowBindingValue{{1}})}));
  std::get<BlockStmt>(tree.statements[0].statement).child_count=tree.children.size();
  if(caught) {
    const auto roots=tree.children;tree.children.clear();
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});tree.scopes.push_back({ScopeKind::kCatch,ScopeId{1}});
    const NameId error_name{static_cast<unsigned>(tree.names.size())};tree.names.push_back(u"error");
    tree.symbols.push_back({{3},error_name,BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
    const auto block=[&](ScopeId scope,std::vector<StmtId> children) {
      const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());
      return stmt(BlockStmt{scope,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});
    };
    const auto body=block({2},{roots[2],roots[3]});
    tree.arguments.push_back(expr(SymbolExpr{{1}},FlowBindingValue{{1}}));
    tree.arguments.push_back(expr(SymbolExpr{{3}},FlowBindingValue{{3}}));
    const auto handler=block({3},{stmt(ExpressionStmt{expr(CallExpr{expr(SymbolExpr{report},FlowBindingValue{report}),{2,2},CallReference::kValue})})});
    const auto attempt=stmt(TryStmt{body,CatchClause{SymbolId{3},handler},{}});
    const auto first=tree.children.size();tree.children.insert(tree.children.end(),{roots[0],roots[1],attempt,roots[4]});
    std::get<BlockStmt>(tree.statements[0].statement)={{1},static_cast<unsigned>(first),4};
  }
  const auto x=tree.expressions.size(),s=tree.statements.size(),b=tree.symbols.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);f.private_bindings.resize(b,0);
  f.plan.read_sources.resize(x);f.plan.read_literals.resize(x);f.plan.replacements.resize(x);f.plan.transports.resize(x);
  f.plan.omitted.resize(s);f.plan.statements.resize(s);f.original.statements=s;f.original.bindings=b;
  f.original.input_ranges.resize(x);
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),f.Input()));
  for(const auto expression:{update,after,f.reads[0]})
    Check(model.expressions.kinds[expression.value]==(numeric?analysis::ValueKinds::Number():analysis::ValueKinds::Language()));
  bool captured=false;
  for(const auto& definition:model.flow.definitions)if(definition.kind==FlowDefinitionKind::kUpdate) {
    Check(definition.input&&definition.input->binding==SymbolId{1});
    const auto& read=model.flow.events[definition.input->point.value];
    Check(read.kind==FlowEventKind::kRead);captured=true;
    // Initialization discharges this GetValue, not the later ToNumeric.
    Check(read.effect==ExpressionEvaluation::kInert);
    for(auto edge=read.outgoing;edge;edge=model.flow.edges[*edge].outgoing)
      Check(model.flow.edges[*edge].completion!=FlowCompletion::kThrow);
  }
  Check(captured);
  for(const auto& event:model.flow.events)if(event.kind==FlowEventKind::kEvaluation&&event.expression==update) {
    Check(event.input&&event.input->value<model.flow.captured_inputs.size());
    const auto& input=model.flow.captured_inputs[event.input->value];
    Check(input.kinds==(numeric?analysis::ValueKinds::Number():analysis::ValueKinds::Language()));
    for(const auto& definition:model.flow.definitions)if(definition.kind==FlowDefinitionKind::kUpdate)Check(definition.input==input.value);
    Check(event.effects.has_value());
    Check(HasLanguageEffect(event.effects->normal,analysis::LanguageEffect::kUserCode)==!numeric);
    Check((event.effects->exceptional==analysis::ExceptionalCompletion::kImpossible)==numeric);
    if(numeric)for(auto edge=event.outgoing;edge;edge=model.flow.edges[*edge].outgoing)
      Check(model.flow.edges[*edge].completion!=FlowCompletion::kThrow);
  }
  // Whole update retention includes the success-only write independently of
  // whether converting the captured input can invoke callbacks or throw.
  Check(model.expressions.evaluations[update.value]==ExpressionEvaluation::kRequired);
  auto source_input=f.Input();source_input.original=nullptr;
  auto source_prepared=PrepareRecoveryProjection(tree,f.Projection(),source_input);
  Check(std::holds_alternative<RecoveryProjection>(source_prepared));
  const auto source_only=std::get<RecoveryProjection>(std::move(source_prepared));
  Check(source_only.expressions.kinds==model.expressions.kinds);
  Check(source_only.flow.captured_inputs.size()==model.flow.captured_inputs.size());
  for(std::size_t i=0;i<model.flow.captured_inputs.size();++i)
    Check(source_only.flow.captured_inputs[i].kinds==model.flow.captured_inputs[i].kinds);
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),f.Input())));
  if(numeric) {
    auto replacements=f.plan.replacements;
    replacements[f.values[0].value]=std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand;
    auto candidate=BindingPlanView{f.plan};candidate.replacements=replacements;
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),{candidate,f.equations,f.order,&f.original}));
    for(const auto expression:{update,after,f.reads[0]})Check(trial.expressions.kinds[expression.value]==analysis::ValueKinds::Language());
    Check(trial.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kRequired);
    Check(model.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kInert);
    for(const auto& event:trial.flow.events)if(event.kind==FlowEventKind::kEvaluation&&event.expression==update)
      Check(event.effects&&HasLanguageEffect(event.effects->normal,analysis::LanguageEffect::kUserCode));
  }
  std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&f.original)));
  if(emit)std::cout<<nlohmann::json{{"source",output.str()},{"numeric",numeric},{"increment",increment},{"prefix",prefix},{"reverse",reverse},{"caught",caught}}<<'\n';
}
// Closure is a property of the published product, independent of source layout.
// A value can dominate a syntactically retained read whose completion is
// impossible. Skipping transport must not publish that value for the dead read.
void SparseCompletionGuard(bool reverse,unsigned hops) {
  Fixture f(1,false);RecoveryFlow flow{};flow.original=&f.original;
  flow.bindings.resize(2);flow.bindings[0]={BindingKind::kParameter};
  flow.bindings[1]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate};
  const unsigned count=4+hops;
  const auto point=[&](unsigned id){return FlowPoint{reverse?count-1-id:id};};
  flow.events.resize(count);flow.entry=point(0);flow.terminal=point(count-1);
  const auto number=*std::get<DeclarationStmt>(f.tree.statements[f.declarations[0].value].statement).initializer;
  flow.definitions.push_back({point(0),{1},FlowDefinitionKind::kInitializer,{},number});
  flow.events[point(0).value].kind=FlowEventKind::kDefinition;flow.events[point(0).value].definition=FlowDefinitionId{0};
  flow.events[point(1).value].kind=FlowEventKind::kEvaluation;flow.events[point(1).value].expression=number;
  const auto read=point(count-2);flow.events[read.value].kind=FlowEventKind::kRead;
  flow.events[read.value].expression=f.reads[0];flow.events[read.value].read=SymbolId{1};
  flow.references.push_back({read,{1},FlowReferenceKind::kRead,f.reads[0]});
  const auto edge=[&](unsigned from,unsigned to,FlowCompletion completion) {
    const auto source=point(from),target=point(to);const auto id=flow.edges.size();
    flow.edges.push_back({source,target,completion,flow.events[target.value].incoming,flow.events[source.value].outgoing});
    flow.events[target.value].incoming=id;flow.events[source.value].outgoing=id;
  };
  edge(0,1,FlowCompletion::kNormal);edge(1,count-1,FlowCompletion::kNormal);edge(1,2,FlowCompletion::kThrow);
  for(unsigned i=2;i+1<count;++i)edge(i,i+1,FlowCompletion::kNormal);
  std::vector<ExpressionEvaluation> effects(f.tree.expressions.size(),ExpressionEvaluation::kInert);
  std::vector<std::uint8_t> stores(f.tree.expressions.size());
  const FlowEffectInput completion{effects,stores,effects,{}};
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto solved=CheckedFlowNormalKinds(f.tree,flow,live,f.Input(),&completion);
  Check(std::holds_alternative<FlowNormalKinds>(solved));
  const auto& result=std::get<FlowNormalKinds>(solved);
  Check(result.executable.size()==flow.edges.size());
  for(std::size_t i=0;i<result.executable.size();++i)Check(result.executable[i]==(i<2));
  Check(result.expressions[f.reads[0].value]==analysis::ValueKinds::Language());

  // The exceptional edge alone reaches the read. A callback confined to
  // normal completion must not widen it. Vary the guard in both directions.
  // Track the synthetic slot and expose its cell to user code independently.
  flow.bindings[1].cell_access = CellVisibility::kExternal;
  auto& boundary = flow.events[point(1).value];
  boundary.expression.reset();
  boundary.effect = ExpressionEvaluation::kRequired;
  using L = analysis::LanguageEffect;
  for (bool before_throw : {false, true, false}) {
    boundary.effects = SourceEffects{before_throw ? L::kNone : L::kUserCode,
        before_throw ? L::kUserCode : L::kNone, analysis::ExceptionalCompletion::kMayThrow};
    const auto current = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto answer = std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree, flow, current, f.Input(), &completion));
    Check(answer.executable[2]);
    const auto observed = answer.expressions[f.reads[0].value];
    Check(before_throw ? observed == analysis::ValueKinds::Language() : observed.IsNumber());
  }
}
void CheckPhaseArena() {
  abcd::PhaseArena outer;
  std::pmr::vector<int> stable(3, 42, &outer);
  void* previous = nullptr;
  try {
    abcd::PhaseArena inner;
    std::pmr::vector<int> transient(4, 1, &inner);
    previous = transient.data();
    stable.resize(1024, 77);  // Parent storage must survive the inner rewind.
    throw 1;
  } catch (int) {}
  abcd::PhaseArena next;
  std::pmr::vector<int> reused(4, 9, &next);
  Check(previous == reused.data());
  struct alignas(128) Row { int value; };
  std::pmr::vector<Row> aligned(2, Row{7}, &next);
  std::pmr::vector<Row> spilled(4096, Row{8}, &next);
  Check(reinterpret_cast<std::uintptr_t>(aligned.data()) % alignof(Row) == 0);
  Check(reinterpret_cast<std::uintptr_t>(spilled.data()) % alignof(Row) == 0);
  Check(stable.front() == 42 && stable.back() == 77 && spilled.back().value == 8);
}

void SuspendedDefinitionContributions() {
  using K = analysis::ValueKinds;
  FlowKindScratch scratch;
  scratch.Reset(4, 4);
  scratch.Suspend(3, 1, {});
  Check(scratch.withheld.empty());
  const NormalValueDomain number{K::Number()};
  const NormalValueDomain boolean{K::Boolean()};
  const auto narrowed = number.Meet(K::FiniteNumber());
  Check(narrowed != number);
  scratch.Suspend(3, 1, number);
  scratch.Suspend(3, 1, boolean);
  scratch.Suspend(3, 1, number);
  Check(narrowed.Join(scratch.withheld[1]) == number.Join(boolean));
  Check(scratch.withheld[0] == NormalValueDomain{} && scratch.withheld[2] == NormalValueDomain{});
  // Rejection and a smaller trial must not transfer any earlier contribution.
  scratch.Reset(2, 2);
  scratch.Suspend(1, 0, boolean);
  Check(scratch.withheld.size() == 1 && scratch.withheld.front() == boolean);
}
void IncrementalCandidates() {
  {
    // The same expression may move between points, gain or lose a TDZ
    // proof, or be evaluated for a different retention demand.
    Fixture f(4, false);
    const auto a = f.reads[1], b = f.reads[2];
    std::get<SymbolExpr>(f.tree.expressions[b.value].expression).loading = analysis::ModuleLoading::kLazy;
    analysis::MethodAnalysisContext::Recovery::ReadTransitions transitions;
    RecoveryFlow flow;
    std::vector<ExpressionEvaluation> demand(f.tree.expressions.size());
    const FlowEffectInput input{demand, {}, {}, {}};
    for (const auto id : {a, b, a}) {
      FlowEvent event{FlowEventKind::kRead, {}, {}, id};
      for (const auto use : {ExpressionEvaluation::kRequired, ExpressionEvaluation::kInert}) {
        demand[id.value] = use;
        for (const auto state : {FlowReadCompletion::kInitialized, FlowReadCompletion::kUnproved,
                                 FlowReadCompletion::kInitialized}) {
          for (bool receiver : {false, true, false}) {
            event.initialized_receiver_read = receiver;
            const FlowEventProof proof{state, !receiver};
            const auto cold = EvaluateFlowEventEffects(flow, f.tree, event, input, proof);
            const auto warm = transitions.Resolve(flow, f.tree, event, input, proof);
            Check(cold.retention == warm.retention && cold.intrinsic == warm.intrinsic);
          }
        }
      }
    }
  }
  {
    using Recovery = analysis::MethodAnalysisContext::Recovery;
    using K = analysis::ValueKinds;
    const NormalValueDomain number{K::Number()}, boolean{K::Boolean()};
    const auto both = number.Join(boolean);
    Recovery::SettledAnalysis join;
    Check(join.Merge(number, boolean) == both);
    Check(join.Merge(number, {}) == number);
    Check(join.Merge({}, boolean) == boolean);
    Check(join.Merge(number, number) == number);
    Check(join.Merge(number, boolean) == both);
    Recovery::ProofIndex::Row proof;
    proof.domain = K::Number();
    Check(proof.Restrict(both) == number);
    Check(proof.Restrict({}) == NormalValueDomain{});
    Check(proof.operand == both);
    Check(proof.Restrict(boolean) == NormalValueDomain{});
    Check(proof.Restrict(both) == number);
  }
  for (bool reverse : {false, true}) {
    Fixture f(8, reverse);
    analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
    FlowKindScratch scratch;
    auto compare = [&](bool rejected = false) {
      auto input = f.Input();
      auto projection = f.Projection();
      auto standalone = PrepareRecoveryProjection(f.tree, projection, input);
      projection.checked_inputs = &method.inputs;
      input.canonical_order = method.Order();
      input.method = &method;
      auto candidate = TryPrepareRecoveryProjection(f.tree, projection, input, &scratch);
      if (rejected) {
        Check(std::get<TreeStructureError>(standalone) == std::get<TreeStructureError>(candidate));
        return;
      }
      const auto& direct = std::get<RecoveryProjection>(standalone);
      auto& incremental = std::get<RecoveryProjection>(candidate);
      const auto& a = direct.expressions;
      const auto& b = incremental.expressions;
      Check(a.roots == b.roots && a.evaluations == b.evaluations && a.lexical == b.lexical);
      Check(a.kinds == b.kinds && a.literals == b.literals && a.bindings == b.bindings);
      Check(a.normal_stores == b.normal_stores && direct.initialized_reads == incremental.initialized_reads);
      Check(direct.flow.normal_truths == incremental.flow.normal_truths);
      Check(direct.flow.events.size() == incremental.flow.events.size());
      for (std::size_t i = 0; i < direct.flow.events.size(); ++i) {
        const auto& x = direct.flow.events[i];
        const auto& y = incremental.flow.events[i];
        Check(x == y);
        Check(x.original_effect_valid == y.original_effect_valid && x.read_completion == y.read_completion);
      }
      Check(direct.flow.edges.size() == incremental.flow.edges.size());
      for (std::size_t i = 0; i < direct.flow.edges.size(); ++i) {
        const auto& x = direct.flow.edges[i];
        const auto& y = incremental.flow.edges[i];
        Check(x.active == y.active && x.present == y.present && x.completion == y.completion);
        Check(x.from == y.from && x.to == y.to && x.incoming == y.incoming && x.outgoing == y.outgoing);
      }
      scratch.graph.Retire(incremental.flow);
    };
    compare();
    Check(bool(method.base));
    Check(method.refinement.ready);
    compare();
    Check(method.refinement.ready && method.refinement.rows.size() == f.tree.expressions.size());
    for (const auto id : f.order) Check(!method.refinement.rows.at(id.value).changed);
    Check(method.candidate.changed_edges.empty() && method.candidate.changed_bindings.empty());
    Check(std::ranges::count(method.candidate.affected, 1) == 0);
    Check(!scratch.forwards.empty());
    Check(std::ranges::any_of(scratch.forward_heads, [](auto id) { return id.has_value(); }));
    // Neither active nor dormant links can escape the candidate.
    for (auto& row : scratch.forwards) row.next = FlowLink(0);
    Check(scratch.edge_rows.size() > scratch.edge_inputs.size());
    std::fill(scratch.edge_rows.begin(), scratch.edge_rows.end(), FlowLink(0));
    for (auto& edge : scratch.edge_inputs) edge.commits = edge.forwards = edge.callbacks = FlowLink(0);
    std::fill(scratch.forward_heads.begin(), scratch.forward_heads.end(), FlowLink(0));
    const auto call = std::get<UnaryExpr>(f.tree.expressions[f.values[1].value].expression).operand;
    const auto callee = std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
    Check(method.transfers.at(callee.value).dependencies.proof_parent == call);
    Check(method.transfers.at(call.value).proof_children_indexed);
    Check(scratch.occurrences.at(f.reads[1].value).WakesAction());
    Check(!scratch.occurrences.at(f.values[1].value).WakesAction());
    for (auto& state : scratch.occurrences) {
      state.action = FlowKindScratch::ActionUse::kEffects;
      state.wakes_parent = true;
    }
    compare();
    {
      // Isolate proof propagation from the source adapter's own edits.
      // An unmodeled callee invalidates the call, but not a replacement
      // whose only value input is an independent primitive.
      RecoveryFlow graph;
      graph.original = &f.original;
      graph.events.resize(1);
      // Observe the enclosing unary operation. The call event itself
      // would also depend on its callee through effect readiness.
      graph.events[0].expression = f.values[1];
      graph.events[0].provenance = FlowProvenance::kPreserved;
      graph.expressions.resize(f.tree.expressions.size());
      graph.statements.resize(f.tree.statements.size());
      graph.original_effects.resize(graph.expressions.size());
      graph.original_effects[f.values[1].value] = SourceEffects{};
      std::vector<ExpressionEvaluation> evaluations(graph.expressions.size(), ExpressionEvaluation::kRequired);
      std::vector<std::uint8_t> stores(graph.expressions.size());
      const FlowEffectInput completion{evaluations, stores, evaluations, {}};
      const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(graph));
      const auto literal = *std::get<DeclarationStmt>(f.tree.statements[f.declarations[0].value].statement).initializer;
      for (bool replaced : {false, true, false}) {
        if (replaced) f.plan.replacements[call.value] = literal;
        else f.plan.replacements[call.value].reset();
        auto input = f.Input();
        const auto independent = std::get<FlowNormalKinds>(
            AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
        input.canonical_order = method.Order();
        input.method = &method;
        const auto shared = std::get<FlowNormalKinds>(
            AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
        Check(shared.original_effects == independent.original_effects);
        Check(shared.original_effects.at(0) == replaced);
      }
    }
    Check(method.transfers.at(f.results[1].value).valid);
    Check(scratch.nodes.at(f.values[1].value).Settled());
    Check(!scratch.nodes.at(f.reads[1].value).Settled());
    Check(!scratch.nodes.at(f.results[1].value).Settled());
    Check(method.transfers.at(f.reads[2].value).dependencies.proof_parent == f.results[2]);
    Check(scratch.occurrences.at(f.reads[2].value).wakes_parent);
    Check(method.transfers.at(f.values[1].value).closed_index);
    Check(method.transfers.at(f.stores[1].value).closed_index);
    const auto saved = method.transfers.at(f.values[1].value).settled.fixed;
    Check(!saved.kinds.IsEmpty());
    // Simulate a deleted edge, a changed target and a shorter next graph.
    auto& events = scratch.graph.events;
    events.front().owner = StmtId{42};
    events.front().SetProperty({FlowPropertyId{UINT32_MAX - 1}, FlowPropertyPhase::kKey});
    Check(events.front().Property() == FlowPropertySite{FlowPropertyId{UINT32_MAX - 1}, FlowPropertyPhase::kKey});
    auto changed_phase = events.front();
    changed_phase.SetProperty({FlowPropertyId{UINT32_MAX - 1}, FlowPropertyPhase::kAccess});
    Check(changed_phase != events.front());
    events.front().initialized_capture_read = true;
    events.back().kind = FlowEventKind::kSuspend;
    events.back().original_effect_valid = true;
    // Even a matching read and owner must not transfer its old proof,
    // input capture, discard site or intrinsic completion to this plan.
    bool found_read = false;
    for (auto& event : events) {
      if (event.kind != FlowEventKind::kRead) continue;
      found_read = true;
      event.input = FlowInputId{42};
      event.discarded = DiscardedId{42};
      event.original_effect_valid = !event.original_effect_valid;
      event.initialized_receiver_read = !event.initialized_receiver_read;
      event.effects.reset();
    }
    Check(found_read);
    events.push_back({});
    auto& rows = scratch.graph.edges;
    rows.front().present = rows.front().active = false;
    rows.back().to = FlowPoint{UINT32_MAX};
    rows.push_back({});
    compare();
    events.resize(events.size() / 2);
    rows.resize(rows.size() / 2);
    compare();
    Check(std::ranges::count(method.candidate.affected, 1) == 0);
    f.plan.replacements[f.values[2].value] = f.results[1];
    compare(true);  // A shared source occurrence must still be rejected.
    Check(method.candidate.changed_edges.size() == 1);
    Check(method.candidate.affected[f.values[2].value] && !method.candidate.affected[f.results[1].value]);
    f.plan.replacements[f.values[2].value].reset();
    f.plan.read_literals[f.reads[2].value] = PrimitiveId{1};
    compare();
    Check(method.candidate.changed_bindings.size() == 1);
    Check(method.transfers.at(f.values[1].value).settled.fixed == saved);
    Check(scratch.nodes.at(f.reads[2].value).Settled());
    Check(!scratch.nodes.at(f.reads[2].value).Canonical());
    Check(!scratch.nodes.at(f.results[2].value).Canonical());
    Check(method.transfers.at(f.reads[2].value).dependencies.proof_parent == f.results[2]);
    Check(!scratch.occurrences.at(f.reads[2].value).wakes_parent);
    // A fixed operand no longer needs a value wakeup. Proof withdrawal
    // remains independently observable through the existing cold oracle.
    for (std::size_t i = 0; i < scratch.dependencies.size(); ++i) {
      const auto& dep = scratch.dependencies[i];
      if (dep.kind == FlowKindScratch::DependencyKind::kValue &&
          dep.target.value < f.tree.expressions.size() && dep.source.value < f.tree.expressions.size())
        Check(!scratch.nodes[dep.source.value].Settled() || !scratch.nodes[dep.target.value].Settled());
    }
    Check(method.transfers.at(f.results[2].value).settled.fixed.kinds.IsEmpty());
    Check(method.candidate.affected[f.results[2].value] && !method.candidate.affected[f.results[1].value]);
    f.plan.read_literals[f.reads[2].value].reset();
    compare();
    Check(!scratch.nodes.at(f.reads[2].value).Settled());
    Check(scratch.occurrences.at(f.reads[2].value).wakes_parent);
    Check(std::ranges::count(method.candidate.affected, 1) == 0);
    // A replacement bypasses the original syntax cone. Restore it and
    // check withdrawal from a changed callee against the independent solve.
    f.plan.replacements[f.values[1].value] = call;
    compare();
    Check(!scratch.occurrences.at(f.values[1].value).base_equation);
    {
      auto input = f.Input();
      input.method = &method;
      input.canonical_order = method.Order();
      const auto* initial = method.overlay.rows.data();
      Check(initial && method.overlay.changed.empty());
      Check(std::holds_alternative<UnknownFlowValue>(initial[f.values[1].value]));
      {
        const ProjectionEquations outer(f.tree, input, scratch);
        Check(outer.Rows().data() == initial);
        Check(std::get<FlowExpressionValue>(outer.Rows()[f.values[1].value]).expression == call);
        {
          const ProjectionEquations nested(f.tree, input, scratch);
          Check(nested.Rows().data() != initial);
        }
        Check(outer.Rows().data() == initial);
      }
      Check(method.overlay.rows.data() == initial && method.overlay.changed.empty());
      Check(std::holds_alternative<UnknownFlowValue>(initial[f.values[1].value]));
    }
    Check(scratch.occurrences.at(f.stores[1].value).dirty_input);
    Check(!scratch.nodes.at(f.stores[1].value).Canonical());
    f.plan.replacements[f.values[1].value].reset();
    f.plan.read_literals[callee.value] = PrimitiveId{1};
    compare();
    f.plan.read_literals[callee.value].reset();
    compare();
    Check(scratch.occurrences.at(f.values[1].value).base_equation);
    Check(!scratch.occurrences.at(f.stores[1].value).dirty_input);
    Check(scratch.nodes.at(f.stores[1].value).Canonical());
    Check(method.transfers.at(callee.value).dependencies.proof_parent == call);
    auto flow = std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree, f.Projection(), f.Input())).flow;
    RecoveryTopology topology;
    std::optional<FlowInitializationOrder> retained;
    auto build = [&] { return std::get<FlowInitializationProgram>(
        BuildFlowInitializationProgram(flow, &retained, &topology)); };
    const auto initial = build();
    Check(topology.Matches(flow));
    const auto again = build();
    Check(initial.states == again.states && retained->order.Matches(flow));
    flow.edges.front().active = !flow.edges.front().active;
    Check(!topology.Matches(flow));
    flow.edges.front().active = !flow.edges.front().active;
    std::swap(flow.edges.front().to, flow.edges.front().from);
    Check(!topology.Matches(flow));
  }
}

// The second guard opens after the first initialized observation. Losing
// that proof must wake the read even when its normal value never changes.
void ReadFrontierWithdrawal() {
  for (bool reverse : {false, true}) {
    Fixture f(4, reverse);
    analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
    auto input = f.Input();
    input.canonical_order = method.Order();
    input.method = &method;
    auto projection = f.Projection();
    projection.checked_inputs = &method.inputs;
    FlowKindScratch scratch;
    auto model = std::get<RecoveryProjection>(TryPrepareRecoveryProjection(f.tree, projection, input, &scratch));
    auto& flow = model.flow;
    const auto site = f.reads.front();
    Check(method.refinement.rows.at(site.value).read);
    const auto read = std::ranges::find_if(flow.references, [&](const FlowReference& ref) {
      const auto* id = std::get_if<ExprId>(&ref.site);
      return ref.kind == FlowReferenceKind::kRead && id && *id == site;
    });
    Check(read != flow.references.end());
    const auto point = read->point;
    const auto entry = flow.events[point.value].incoming;
    const auto exit = flow.events[point.value].outgoing;
    Check(entry.has_value() && exit.has_value());
    const FlowEffectInput completion{model.expressions.evaluations, model.expressions.normal_stores, {}, {}};
    const auto states = std::get<FlowValueStates>(BuildFlowValueStates(flow, nullptr, &f.tree, &completion));
    for (bool withdraw : {false, true, false}) {
      auto program = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
      const FlowInitializationId state{static_cast<std::uint32_t>(program.states++)};
      program.observations.at(read - flow.references.begin()) = state;
      program.clauses.push_back({state, FlowInitializationValue::kInitialized, *entry});
      if (withdraw) program.clauses.push_back({state, FlowInitializationValue::kUninitialized, *exit});
      const auto cold = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, flow, states, f.Input(), &completion, &program));
      const auto warm = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion, &program));
      Check(cold.initialized_reads[site.value] == !withdraw);
      Check(cold.initialized_reads == warm.initialized_reads && cold.read_completions == warm.read_completions);
      Check(cold.expressions == warm.expressions && cold.truths == warm.truths);
      Check(cold.executable == warm.executable && cold.reached == warm.reached);
      Check(cold.original_effects == warm.original_effects);
    }
  }
}

void ReuseKindScratch() {
  {
    Fixture f(4, false);
    auto model = std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
    auto& flow = model.flow;
    const auto states = std::get<FlowValueStates>(BuildFlowValueStates(flow));
    // A standalone flow may retain physical reads without their reference
    // rows. The sparse builder proof must not follow a copied graph.
    auto sparse = flow;
    const auto removed = std::erase_if(sparse.references, [](const FlowReference& reference) {
      return reference.kind == FlowReferenceKind::kRead;
    });
    Check(removed != 0);
    const auto recovered = std::get<FlowValueStates>(BuildFlowValueStates(sparse));
    Check(recovered.states == states.states && recovered.canonical == states.canonical);
    const auto input = f.Input();
    const auto init = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    const FlowEffectInput completion{model.expressions.evaluations, model.expressions.normal_stores, {}, {}};
    FlowKindScratch local;
    ProjectionEquations equations(f.tree, input, local);
    for (auto& event : flow.events) {
      event.original_effect_valid = !event.original_effect_valid;
      event.read_completion = FlowReadCompletion::kUnproved;
    }
    const auto before = flow.events;
    const auto owned = std::get<FlowNormalKinds>(
        AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion, &init));
    Check(before == flow.events);
    auto compact = std::get<FlowValueStates>(
        BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true));
    Check(compact.states.size() <= states.states.size());
    Check(compact.read_sources.size() == flow.references.size());
    const auto joined = std::get<FlowNormalKinds>(
        AnalyzeFlowNormalKinds(f.tree, flow, compact, input, &completion, &init));
    Check(joined.expressions == owned.expressions && joined.truths == owned.truths);
    Check(joined.executable == owned.executable && joined.reached == owned.reached);
    Check(joined.initialized_reads == owned.initialized_reads && joined.original_effects == owned.original_effects);
    Check(joined.read_completions == owned.read_completions && joined.captured_inputs == owned.captured_inputs);
    auto foreign = flow;
    Check(std::get<TreeStructureError>(SolveProjectionDomains(
        f.tree, foreign, states, completion, init, equations)) == TreeStructureError::kOwnership);
    Check(before == foreign.events);
    const auto published = std::get<FlowNormalKinds>(
        SolveProjectionDomains(f.tree, flow, states, completion, init, equations));
    Check(published.original_effects.empty() && published.read_completions.empty());
    Check(owned.expressions == published.expressions && owned.truths == published.truths);
    Check(owned.executable == published.executable && owned.initialized_reads == published.initialized_reads);
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      Check(flow.events[i].original_effect_valid == owned.original_effects.at(i));
      Check(flow.events[i].read_completion == owned.read_completions.at(i));
    }
    const auto write = std::ranges::find(flow.references, FlowReferenceKind::kWrite, &FlowReference::kind);
    Check(write != flow.references.end());
    Check(states.writes.Contains(write->point, write->binding));
    auto conflict = *write;
    conflict.binding = SymbolId{write->binding.value == 0 ? 1U : 0U};
    flow.references.push_back(conflict);
    const auto multi = std::get<FlowValueStates>(BuildFlowValueStates(flow));
    Check(!multi.writes.SupportsKindSolver());
    Check(std::get<TreeStructureError>(AnalyzeFlowNormalKinds(f.tree, flow, multi, f.Input())) ==
          TreeStructureError::kOwnership);
  }
  FlowKindScratch scratch;
  for (const auto count : {201U, 4U, 400U, 200U, 800U, 4U}) {
    Fixture f(count, true);
    const auto fresh = std::get<RecoveryProjection>(
        PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
    auto reused = std::get<RecoveryProjection>(
        TryPrepareRecoveryProjection(f.tree, f.Projection(), f.Input(), &scratch));
    const DeclarationExpressionSource source{f.tree, f.plan, fresh.expressions, f.equations, f.order};
    auto overlay = f.Input();
    auto omitted = f.plan.omitted;
    overlay.bindings.omitted = omitted;
    const auto trial = std::get<RecoveryProjection>(
        TryPrepareRecoveryProjection(f.tree, f.Projection(), overlay, &scratch, &source));
    Check(trial.expressions.kinds == fresh.expressions.kinds);
    Check(trial.expressions.lexical == fresh.expressions.lexical);
    Check(trial.expressions.evaluations == fresh.expressions.evaluations);
    Check(trial.expressions.bindings == fresh.expressions.bindings);
    // A same-size value overlay cannot borrow declaration-only identities.
    auto replacements = f.plan.replacements;
    replacements[f.values[2].value] = f.results[1];
    overlay.bindings.replacements = replacements;
    Check(std::get<TreeStructureError>(
        TryPrepareRecoveryProjection(f.tree, f.Projection(), overlay, &scratch, &source)) ==
        TreeStructureError::kOwnership);
    auto full_input = f.Input();
    full_input.normal_kinds = reused.flow.normal_kinds;
    const auto full = AnalyzeRecoveryExpressions(f.tree, full_input, reused.initialized_reads,
                                                 reused.flow.original_evaluation_demand);
    Check(full.evaluations == reused.expressions.evaluations);
    Check(full.kinds == reused.expressions.kinds);
    Check(full.normal_stores == reused.expressions.normal_stores);
    Check(fresh.flow.normal_truths == reused.flow.normal_truths);
    Check(fresh.initialized_reads == reused.initialized_reads);
    Check(fresh.expressions.evaluations == reused.expressions.evaluations);
    Check(fresh.flow.edges.size() == reused.flow.edges.size());
    for (std::size_t i = 0; i < fresh.flow.edges.size(); ++i)
      Check(fresh.flow.edges[i].active == reused.flow.edges[i].active);
    Check(scratch.equations.empty());
    Check(scratch.occurrences.size() == f.tree.expressions.size());
    Check(scratch.effect_demand.size() == reused.flow.events.size());
    for (std::size_t i = 0; i < reused.flow.events.size(); ++i)
      Check(reused.flow.events[i].read_completion == fresh.flow.events[i].read_completion);
    Check(scratch.edge_rows.size() == reused.flow.edges.size());
    Check(std::ranges::count_if(scratch.edge_rows, [](auto row) { return row.has_value(); }) ==
          static_cast<std::ptrdiff_t>(scratch.edge_inputs.size()));
    const auto event_capacity = reused.flow.events.capacity();
    const auto edge_capacity = reused.flow.edges.capacity();
    scratch.graph.Retire(reused.flow);
    Check(!scratch.graph.events.empty() && !scratch.graph.edges.empty());
    // Neither a retired proof nor a stale link may leak into the candidate.
    scratch.graph.edges.front().active = false;
    scratch.graph.edges.front().present = false;
    scratch.graph.edges.back().incoming = FlowLink(0);
    scratch.graph.edges.back().outgoing = FlowLink(0);
    Check(scratch.graph.events.capacity() == event_capacity && scratch.graph.edges.capacity() == edge_capacity);
    // Poison the retained high-water storage. The next solve must rebuild all rows.
    std::fill(scratch.initialization_states.begin(), scratch.initialization_states.end(),
              FlowKindScratch::InitializationState::kMixed);
    std::fill(scratch.initialization_edges.begin(), scratch.initialization_edges.end(), FlowLink(0));
    std::fill(scratch.observers.begin(), scratch.observers.end(), FlowLink(0));
    Check(scratch.read_completions.size() == fresh.flow.events.size());
    std::fill(scratch.read_completions.begin(), scratch.read_completions.end(),
              FlowReadCompletion::kInitialized);
    if (scratch.initialization_states.empty()) Check(scratch.observer_next.empty());
    std::fill(scratch.missing.begin(), scratch.missing.end(), 123U);
    std::fill(scratch.withheld.begin(), scratch.withheld.end(),
              NormalValueDomain{analysis::ValueKinds::Language()});
    for (auto& state : scratch.nodes) {
      state.resolved = true;
      state.result = FlowKindScratch::NodeState::Result::kCanonical;
    }
    std::fill(scratch.normal_stores.begin(), scratch.normal_stores.end(), 1U);
    // Same tree and dimensions, different replacement. Storage can survive,
    // but the new proposal must re-resolve the affected equation.
    const auto index = f.values[2].value;
    const auto input = f.Input();
    {
      const ProjectionEquations unchanged(f.tree, input, scratch);
      Check(unchanged.Rows().data() == input.equations.data());
    }
    f.plan.replacements[index] = f.results[1];
    {
      const ProjectionEquations equations(f.tree, input, scratch);
      const auto* data = equations.Rows().data();
      Check(data != input.equations.data());
      {
        Fixture other(4, true);
        other.plan.replacements[other.values[2].value] = other.results[1];
        const auto nested_input = other.Input();
        const ProjectionEquations nested(other.tree, nested_input, scratch);
        Check(nested.Rows().data() != data);
      }
      Check(equations.Rows().data() == data);
      Check(std::get<FlowExpressionValue>(equations.Rows()[index]).expression == f.results[1]);
    }
    const auto capacity = scratch.equations.capacity();
    f.plan.replacements[index] = f.results[3];
    {
      const ProjectionEquations equations(f.tree, input, scratch);
      Check(std::get<FlowExpressionValue>(equations.Rows()[index]).expression == f.results[3]);
    }
    Check(scratch.equations.empty() && scratch.equations.capacity() == capacity);
    // A subsequent solve must also discard an unfinished queue.
    scratch.constants.push_back({{0}, analysis::ValueKinds::Language(), {}});
    scratch.invalidations.push_back({{0}, {}});
    scratch.pending.push_back({0});
    scratch.nodes.front().queued = true;
    scratch.heads.front() = 0U;
  }
}

void SparseStateScaling() {
  Fixture fixture(4,true);
  const auto projection=std::get<RecoveryProjection>(PrepareRecoveryProjection(fixture.tree,fixture.Projection(),fixture.Input()));
  const auto& flow=projection.flow;
  const auto state=std::get<FlowValueStates>(BuildFlowValueStates(flow));
  Check(std::holds_alternative<FlowValueStates>(BuildFlowValueStates(flow)));
  const auto other=flow;
  Check(std::get<TreeStructureError>(AnalyzeFlowNormalKinds(fixture.tree,other,state,fixture.Input()))==TreeStructureError::kOwnership);
  // Operand metadata alone is not a conditional result/definition proof.
  // It must not create a validity propagation component with no consumers.
  const auto metadata=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(fixture.tree,flow,state,fixture.Input()));
  auto source_flow=flow;source_flow.original=nullptr;
  auto source_input=fixture.Input();source_input.original=nullptr;
  const auto source_states=std::get<FlowValueStates>(BuildFlowValueStates(source_flow));
  const auto source=std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(fixture.tree,source_flow,source_states,source_input));
  Check(metadata.expressions==source.expressions);
  Check(metadata.truths==source.truths);
}

void CallbackTransport() {
  FunctionTree tree{};
  tree.expressions={{SymbolExpr{{0}},{0}},{CallExpr{{0},{0,0},CallReference::kValue},{0}}};
  std::vector<ExpressionEvaluation> evaluations(2,ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(2);
  const FlowEffectInput input{evaluations,stores,{},{},{}};
  for(unsigned length : {64U,65U,128U,129U,200U,201U,400U,1000U}) {
    RecoveryFlow flow;
    flow.events.resize(length);
    flow.bindings.resize(2);
    flow.bindings[0].kind=BindingKind::kLocal;
    flow.bindings[0].exposure=FlowBindingExposure::kObservable;
    flow.bindings[1].exposure=FlowBindingExposure::kPrivate;
    for(auto& event:flow.events)event.effect=ExpressionEvaluation::kInert;
    for(unsigned i=1;i<length;++i) {
      flow.events[i-1].outgoing=flow.edges.size();
      flow.events[i].incoming=flow.edges.size();
      flow.edges.push_back({{i-1},{i},FlowCompletion::kNormal,{},{}});
    }
    auto& call=flow.events[length/2];
    call.kind=FlowEventKind::kEvaluation;
    call.expression=ExprId{1};
    call.effect=ExpressionEvaluation::kRequired;
    flow.events[length-2].read=SymbolId{0};
    flow.events[length-1].read=SymbolId{1};
    const auto dense=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto live=std::get<FlowLiveness>(AnalyzeInitializerLiveness(flow));
    Check(live.reachable==dense.reachable && live.live_definitions==dense.live_definitions);
    for(unsigned b:{0U,1U})Check(live.live_in.Contains({flow.entry,{b}}));
    Check(live.live_in.Contains({{1},{1}}));
    Check(live.live_in.Contains({{1},{0}}) == (length <= 128));
    for(bool refined:{false,true}) {
      if(refined)flow.original_effects={std::nullopt,SourceEffects{}};
      std::optional<BindingActions> actions;
      const auto states=std::get<FlowValueStates>(BuildFlowValueStates(flow,nullptr,&tree,&input,&actions));
      Check(actions.has_value()==(length>kDirectBindingFlowSize));
      if (actions) {
        const auto reused=std::get<FlowLiveness>(AnalyzeInitializerLiveness(flow,&*actions));
        Check(reused.reachable==live.reachable && reused.live_definitions==live.live_definitions);
        Check(reused.live_in.size()==live.live_in.size());
        for(const auto fact:live.live_in)Check(reused.live_in.Contains(fact));
      }
      const auto entry=[&](unsigned b) {
        return std::binary_search(states.states.begin(),states.states.end(),LiveBinding{flow.entry,{b}});
      };
      Check(entry(1) && entry(0)==refined);
    }
  }
}

namespace manager_test {
using namespace abcd::source::detail;
struct Probe {
  mutable int builds = 0;
  mutable int destroyed = 0;
  bool fail = false;
};
struct Owned {
  const Probe& probe;
  int id;
  Owned(const Probe& p, int i) : probe(p), id(i) {}
  Owned(Owned&& other) noexcept : probe(other.probe), id(std::exchange(other.id, 0)) {}
  ~Owned() { if (id) probe.destroyed = probe.destroyed * 10 + id; }
};
struct Source {
  using Requires = Analyses<>;
  using Result = Owned;
  static Owned Build(const Probe& p) { ++p.builds; return {p, 1}; }
};
struct Consumer {
  using Requires = Analyses<Source>;
  using Result = Owned;
  static Owned Build(const Probe& p, const Request<Source>& source) {
    const auto& first = source.Get();
    Check(&first == &source.Get() && &first.probe == &p);
    if (p.fail) throw std::bad_alloc{};
    return {p, 2};
  }
};
struct Queries final : AnalysisManager<Probe, Source, Consumer> {
  explicit Queries(const Probe& p) : AnalysisManager(p) {}
  void Run() { (void)Get<Consumer>(); }
  bool Published() const { return Ready<Consumer>(); }
};
void CheckLifetime() {
  Probe outer, inner;
  inner.fail = true;
  {
    Queries a(outer);
    Check(outer.builds == 0);
    a.Run();
    {
      Queries b(inner);
      try { b.Run(); Check(false); }
      catch (const std::bad_alloc&) { Check(!b.Published()); }
    }
    Check(inner.builds == 1 && inner.destroyed == 1 && outer.destroyed == 0);
    a.Run();
    Check(outer.builds == 1 && a.Published());
  }
  Check(outer.destroyed == 21);
}
struct Cycle { using Requires = Analyses<Cycle>; };
static_assert(ValidOrder(Analyses<>{}, Analyses<Source,Consumer>{}));
static_assert(!ValidOrder(Analyses<>{}, Analyses<Source,Source>{}));
static_assert(!ValidOrder(Analyses<>{}, Analyses<Consumer>{}));
static_assert(!ValidOrder(Analyses<>{}, Analyses<Cycle>{}));
static_assert(!std::is_copy_constructible_v<ProjectionAnalyses>);
static_assert(!std::is_move_constructible_v<ProjectionAnalyses>);
using BaseEquations = std::vector<FlowValueEquation>;
static_assert(!std::is_constructible_v<ProjectionInputs, RecoveryProjection&&,
    BindingInitializers&, FunctionTree&, BaseEquations&, PrimitiveId, RecoveryCost&>);
static_assert(!std::is_constructible_v<ProjectionInputs, RecoveryProjection&,
    BindingInitializers&, FunctionTree&, BaseEquations&&, PrimitiveId, RecoveryCost&>);

void CheckProjectionQueries() {
  for (unsigned count : {128U,129U,200U,201U,400U}) {
    RecoveryProjection projection;
    auto& flow = projection.flow;
    flow.entry={0};
    flow.bindings.resize(1);
    flow.bindings.front().kind=BindingKind::kLocal;
    flow.bindings.front().exposure=FlowBindingExposure::kObservable;
    flow.events.resize(count);
    for (unsigned i=1;i<count;++i) {
      flow.events[i-1].outgoing=i-1;
      flow.events[i].incoming=i-1;
      flow.edges.push_back({{i-1},{i}});
    }
    flow.events.back().read=SymbolId{0};
    projection.binding_actions.emplace(flow);
    const auto live=std::get<FlowLiveness>(AnalyzeInitializerLiveness(flow));
    const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(flow));
    const BindingInitializers plan{};
    const FunctionTree tree{};
    RecoveryCost cost{};
    const BaseEquations equations;
    const ProjectionInputs inputs{projection, plan, tree, equations, {}, cost};
    for (const bool live_first : {false,true}) {
      ProjectionAnalyses scope(inputs);
      Check(!scope.HasPaths() && !scope.HasLiveness());
      if (live_first) (void)scope.Liveness();
      else (void)scope.Demand();
      Check(scope.HasPaths()==(count>kDirectBindingFlowSize));
      const auto& a=scope.Liveness();
      const auto& b=scope.Demand();
      Check(!scope.HasPaths() && &scope.Liveness()==&a && &scope.Demand()==&b);
      Check(a.live_definitions==live.live_definitions && a.reachable==live.reachable);
      Check(a.live_in.size()==live.live_in.size() && a.unavailable.size()==live.unavailable.size());
      for (const auto fact:live.live_in) Check(a.live_in.Contains(fact));
      for (const auto fact:live.unavailable) Check(a.unavailable.Contains(fact));
      Check(b.owner==&flow && b.definitions==demand.definitions && b.retained==demand.retained);
    }
    // Same owner and topology, different read roots. End all borrows first.
    const auto old=flow.TopologyStamp();
    flow.events.back().read.reset();
    ProjectionAnalyses replacement(inputs);
    Check(flow.TopologyStamp()==old && !replacement.Liveness().live_in.size());
    Check(!replacement.HasPaths());
  }
}

std::vector<std::uint8_t> ReferenceCoverage(const RecoveryFlow& flow, const FlowLiveness& live) {
  std::vector<std::size_t> counts(flow.bindings.size());
  std::vector<std::uint8_t> result(flow.definitions.size());
  for (std::size_t i = 0; i < result.size(); ++i)
    counts[flow.definitions[i].binding.value] += live.live_definitions[i] != 0;
  for (const auto fact : live.live_in)
    if (fact.point == flow.entry || flow.ResetsBinding(fact.binding, fact.point))
      ++counts[fact.binding.value];
  for (const auto fact : live.unavailable) ++counts[fact.binding.value];
  for (std::size_t i = 0; i < result.size(); ++i)
    result[i] = counts[flow.definitions[i].binding.value] == (live.live_definitions[i] != 0);
  return result;
}

void CheckCompetingDefinitions() {
  RecoveryFlow flow;
  flow.bindings.resize(1);
  flow.definitions.resize(257);
  for (auto& definition : flow.definitions) definition.binding = {0};
  FlowLiveness live;
  for (unsigned count : {0U, 1U, 2U, 256U, 257U}) {
    live.live_definitions.assign(flow.definitions.size(), 0);
    std::fill_n(live.live_definitions.begin(), count, 1);
    const auto actual = std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow, live));
    Check(actual.definitions == ReferenceCoverage(flow, live));
  }
}

void CheckSolvedReachability() {
  for (const auto count : {1U, 200U, 201U, 400U}) {
    for (bool reverse : {false, true}) {
      Fixture f(count, reverse);
      auto prepare = [&] {
        return std::get<RecoveryProjection>(
            PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
      };
      auto original = prepare();
      auto sample = std::move(original);
      if (const auto* order = sample.PlacementDominance()) {
        Check(order->Matches(sample.flow));
        const auto moved = std::get<FlowInitializationOrder>(sample.TakePlacementOrder());
        Check(moved.order.Matches(sample.flow) && !sample.PlacementDominance());
      }
      const auto live = std::get<FlowLiveness>(AnalyzeInitializerLiveness(sample.flow));
      Check(!live.reachable.empty());
      Check(sample.TakeReachability() == live.reachable);
      Check(sample.TakeReachability().empty());
      auto projected = prepare();
      RecoveryCost cost{};
      const ProjectionInputs inputs{projected, f.plan, f.tree, f.equations, {}, cost};
      ProjectionAnalyses queries(inputs);
      Check(queries.Liveness().reachable == live.reachable);
      Check(projected.TakeReachability().empty());
      const auto expected = ReferenceCoverage(sample.flow, live);
      if (reverse) (void)queries.Constants();
      const auto& coverage = queries.Coverage();
      Check(coverage.definitions == expected);
      (void)queries.Constants();
      queries.Retain({RecoveryFact::kLiveness});
      Check(&queries.Coverage() == &coverage);
      queries.Retain({});
      Check(queries.Coverage().definitions == expected);
      Check(queries.Liveness().reachable == live.reachable);
      auto stale = prepare();
      ++stale.flow.edge_activity_revision;
      Check(stale.TakeReachability().empty());
      Check(!stale.PlacementDominance() && !stale.TakeLivenessPaths());
      auto changed = prepare();
      changed.flow.entry = changed.flow.terminal;
      Check(changed.TakeReachability().empty());
      Check(!changed.PlacementDominance() && !changed.TakeLivenessPaths());
    }
  }
}

void CheckTransitiveQueries() {
  RecoveryProjection projection;
  auto& flow = projection.flow;
  flow.entry = {0};
  flow.events.resize(201);
  flow.bindings.resize(1);
  flow.bindings.front().kind = BindingKind::kLocal;
  flow.bindings.front().exposure = FlowBindingExposure::kObservable;
  for (unsigned i = 1; i < flow.events.size(); ++i) {
    flow.events[i-1].outgoing = i-1;
    flow.events[i].incoming = i-1;
    flow.edges.push_back({{i-1}, {i}});
  }
  flow.events.back().read = SymbolId{0};
  const BindingInitializers plan{};
  const FunctionTree tree{};
  RecoveryCost cost{};
  const BaseEquations equations;
  const ProjectionInputs inputs{projection, plan, tree, equations, {}, cost};
  {
    ProjectionAnalyses scope(inputs);
    Check(!scope.HasPrivateReads());
    Check(scope.Statements().observations.empty() && !scope.HasLiveness() && !scope.HasPaths());
    (void)scope.Demand();
    Check(scope.HasPaths() && !scope.HasLiveness());
    const auto& constants = scope.Constants();
    Check(scope.HasLiveness() && !scope.HasPaths());
    const auto count = scope.Liveness().live_in.size();
    Check(count && cost.live_facts == count);
    Check(scope.Copies().reads.empty() && cost.live_facts == count);
    scope.Retain({RecoveryFact::kConstants});
    Check(!scope.HasLiveness() && &constants == &scope.Constants());
    Check(scope.Copies().reads.empty() && cost.live_facts == 2 * count);
    scope.Retain({});
    Check(!scope.HasLiveness() && !scope.HasPaths());
  }
  // A dependency failure must preserve the independent solver's error.
  flow.entry = {201};
  const auto expected = std::get<TreeStructureError>(AnalyzeInitializerLiveness(flow));
  ProjectionAnalyses failed(inputs);
  try { (void)failed.Constants(); Check(false); }
  catch (TreeStructureError error) { Check(error == expected && !failed.HasLiveness()); }
}

void CheckEffectInvalidation() {
  RecoveryFlow flow;
  flow.entry={0};
  flow.events.resize(4);
  flow.bindings.resize(1);
  flow.bindings[0].kind=BindingKind::kLocal;
  flow.bindings[0].exposure=FlowBindingExposure::kObservable;
  for (auto& event:flow.events) event.effect=ExpressionEvaluation::kInert;
  for (unsigned i=1;i<4;++i) {
    flow.events[i-1].outgoing=i-1;
    flow.events[i].incoming=i-1;
    flow.edges.push_back({{i-1},{i}});
  }
  const BindingActions actions(flow);
  const auto stamp=flow.TopologyStamp();
  const LiveBinding fact{{3},{0}};
  Check(BindingPaths(flow,actions).Source(fact,true).point==flow.entry);
  flow.events[1].effect=ExpressionEvaluation::kRequired;
  Check(flow.TopologyStamp()==stamp);
  const BindingPaths refreshed(flow,actions);
  Check(refreshed.Source(fact,true).point==FlowPoint{2});
  Check(refreshed.Source(fact,false).point==flow.entry);
}
}  // namespace manager_test

void SharedActionsKeepSeparatePaths() {
  // A single binding stores the point at the root. Uneven trees mix
  // terminal and internal links. Branches must retain their own versions.
  for (unsigned width : {1U, 2U, 3U, 5U, 200U, 201U, 1024U}) {
    RecoveryFlow tree;
    tree.events.resize(5);
    tree.bindings.resize(width);
    tree.entry = {0};
    const auto link = [&](unsigned from, unsigned to) {
      const FlowLink id{tree.edges.size()};
      tree.edges.push_back(FlowEdge{{from}, {to}, FlowCompletion::kNormal,
          tree.events[to].incoming, tree.events[from].outgoing});
      tree.events[to].incoming = tree.events[from].outgoing = id;
    };
    link(0, 1); link(1, 2); link(1, 3); link(3, 4);
    for (unsigned i = 0; i < width; ++i)
      tree.bindings[i].allocation = FlowPoint{i % 2 ? 1U : 3U};
    const BindingActions actions(tree);
    const BindingPaths paths(tree, actions);
    for (unsigned i = 0; i < width; ++i) {
      Check(paths.Source({{2}, {i}}, false).point.value == (i % 2 ? 2U : 0U));
      Check(paths.Source({{4}, {i}}, false).point.value == (i % 2 ? 3U : 4U));
    }
  }
  RecoveryFlow flow;
  flow.events.resize(3);
  flow.bindings.resize(2);
  flow.bindings[1].allocation=FlowPoint{1};
  flow.entry={0};
  flow.edges={FlowEdge{{0},{2}},FlowEdge{{1},{2},FlowCompletion::kNormal,FlowLink{0}}};
  flow.events[0].outgoing=0;
  flow.events[1].outgoing=1;
  flow.events[2].incoming=1;
  // The second predecessor is unreachable but the full graph must retain it.
  const BindingActions actions(flow);
  Check(actions.ActionsAt({1}).size()==1);
  const std::vector<std::uint8_t> reachable{1,0,1};
  const LiveBinding join{{2},{0}};
  const BindingPaths all(flow,actions);
  BindingPaths executable(flow,actions,reachable);
  Check(all.Source(join,false)==join);
  Check(executable.Source(join,false).point==flow.entry);
  Check(!std::move(executable).ReleaseComplete());
  const std::vector<std::uint8_t> complete{1,1,1};
  Check(BindingPaths(flow,actions,complete).ReleaseComplete().has_value());
  Check(all.Source(join,false)==join);
}

void IncrementalJoinRetraction() {
  using Cell = analysis::MethodAnalysisContext::Recovery::Grounded::Initialization;
  GroundedJoins<Cell> joins;
  // Two independent cyclic components. An external arm, never a backedge,
  // is the support for each bit. Check narrowing, deletion, splitting and
  // restoration, including removal of the last node from the program.
  const auto run = [&](unsigned first, bool second, bool back, bool fresh) {
    joins.Begin(second ? 8 : 7);
    if (first) joins.Seed(0, {static_cast<std::uint8_t>(first)});
    joins.Connect(0, 1);
    joins.Connect(1, 2);
    if (back) joins.Connect(2, 1);
    joins.Connect(2, 3);
    if (second) {
      joins.Seed(7, {2});
      joins.Connect(7, 2);
    }
    joins.Seed(4, {1});
    joins.Connect(4, 5);
    joins.Connect(5, 6);
    joins.Connect(6, 5);
    joins.Solve();
    const auto mask = first | (second ? 2U : 0U);
    Check(joins.Value(1).bits == (back ? mask : first));
    Check(joins.Value(2).bits == mask && joins.Value(3).bits == mask);
    for (unsigned i : {4U, 5U, 6U}) {
      Check(joins.Value(i).bits == 1);
      Check(joins.Recomputed(i) == fresh);
    }
  };
  run(1, true, true, true);
  run(1, true, true, false);
  Check(!joins.Recomputed(1) && !joins.Recomputed(3));
  run(1, false, true, false);
  Check(joins.Recomputed(1) && !joins.Recomputed(0));
  run(0, false, true, false);
  run(0, true, false, false);
  run(1, true, true, false);

  // Exhaust all edge sets on three vertices, including self loops. Change
  // one edge at a time and compare to independent cold path propagation.
  for (unsigned seeds : {1U, 3U, 0U, 2U}) {
    for (unsigned n = 0; n < 512; ++n) {
      const auto edges = n ^ (n >> 1);
      unsigned cold[] = {seeds & 1U, 0U, seeds & 2U};
      joins.Begin(3);
      for (unsigned i = 0; i < 3; ++i)
        joins.Seed(i, {static_cast<std::uint8_t>(cold[i])});
      for (unsigned e = 0; e < 9; ++e)
        if (edges & (1U << e)) joins.Connect(e / 3, e % 3);
      joins.Solve();
      for (unsigned pass = 0; pass < 3; ++pass)
        for (unsigned e = 0; e < 9; ++e)
          if (edges & (1U << e)) cold[e % 3] |= cold[e / 3];
      for (unsigned i = 0; i < 3; ++i) Check(joins.Value(i).bits == cold[i]);
    }
  }
}

// A dormant arm has no value at the first fixed point. When its predicate
// is grounded later, its intermediate binding already contains Language.
// A shortcut must not replace that contribution with the earlier undefined.
void GroundedForwarding() {
  for (bool late : {false, true}) {
    Fixture f(1, false);
    const auto selector = f.values.front();
    if (late) f.equations[selector.value] = FlowExpressionValue{selector};
    auto input = f.Input();
    input.original = nullptr;
    RecoveryFlow flow;
    flow.events.resize(5);
    flow.bindings.resize(f.tree.symbols.size());
    flow.bindings[1].exposure = FlowBindingExposure::kPrivate;
    flow.definitions.push_back({{0}, {1}, FlowDefinitionKind::kUndefined});
    flow.events[0].definition = FlowDefinitionId{0};
    flow.events[2].expression = selector;
    flow.references.push_back({{4}, {1}, FlowReferenceKind::kRead, f.reads.front()});
    const auto link = [&](unsigned from, unsigned to) {
      const auto id = flow.edges.size();
      flow.edges.push_back({{from}, {to}, FlowCompletion::kNormal,
                            flow.events[to].incoming, flow.events[from].outgoing});
      flow.events[to].incoming = id;
      flow.events[from].outgoing = id;
    };
    link(0,1); link(1,4); link(1,2); link(2,3); link(3,4);
    std::vector<ExpressionEvaluation> effects(f.equations.size(), ExpressionEvaluation::kRequired);
    std::vector<std::uint8_t> stores(f.equations.size());
    FlowEffectInput completion{effects, stores, effects, {}};
    const auto run = [&](bool project) {
      const auto states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, project));
      Check(std::ranges::count(states.states, LiveBinding{{3},{1}}) == (project ? 0 : 1));
      return std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion));
    };
    const auto cold = run(false);
    const auto compact = run(true);
    Check(cold.truths == compact.truths && cold.expressions == compact.expressions);
    Check(cold.executable == compact.executable && cold.reached == compact.reached);
    Check(cold.reached[3]);
    Check((cold.truths[f.reads.front().value] == TruthDomains::One(TruthDomain::kUndefined)) != late);
    // A previous candidate admitted only the undefined arm. If grounding
    // widens the selector, both physical successors must become reachable.
    flow.events.resize(7);
    flow.events[4].expression = f.reads.front();
    link(4,5); flow.edges.back().completion = FlowCompletion::kTaken;
    link(4,6); flow.edges.back().completion = FlowCompletion::kNotTaken;
    analysis::MethodAnalysisContext::Recovery method(f.tree, nullptr, f.order, f.equations, f.plan.primitives);
    method.candidate.affected.resize(f.equations.size());
    method.refinement.rows.resize(f.equations.size());
    auto& saved = method.refinement.rows[f.reads.front().value];
    saved.canonical = true;
    saved.truth = TruthDomains::One(TruthDomain::kUndefined);
    method.refinement.ready = true;
    auto warm_input = input;
    warm_input.method = &method;
    warm_input.canonical_order = method.Order();
    for (const auto kind : {FlowEventKind::kTruthBranch, FlowEventKind::kNullishBranch}) {
      flow.events[4].kind = kind;
      const auto states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true));
      FlowInitializationProgram program;
      program.owner = &flow;
      program.topology = flow.TopologyStamp();
      program.events = flow.events.size();
      program.completions = flow.edges.size();
      program.observations.emplace_back(FlowInitializationValue::kInitialized);
      const auto reference = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion, &program));
      const auto warm = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, flow, states, warm_input, &completion, &program));
      Check(warm.reached == reference.reached && warm.executable == reference.executable);
      Check(warm.truths == reference.truths && warm.expressions == reference.expressions);
      Check(warm.reached[5] == (late || kind == FlowEventKind::kNullishBranch));
      Check(warm.reached[6] == (late || kind == FlowEventKind::kTruthBranch));
    }
  }
}

// Both arms are private forwarding paths, with distinct definitions behind
// them. Delete the second ingress, change its definition and restore it.
void MixedJoinTransitions() {
  Fixture f(1, false);
  auto input = f.Input();
  input.original = nullptr;
  analysis::MethodAnalysisContext::Recovery method(f.tree, nullptr, f.order, f.equations, f.plan.primitives);
  method.candidate.affected.resize(f.equations.size());
  auto warm_input = input;
  warm_input.method = &method;
  warm_input.canonical_order = method.Order();
  std::vector<ExpressionEvaluation> effects(f.equations.size(), ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(f.equations.size());
  FlowEffectInput completion{effects, stores, effects, {}};
  const auto run = [&](bool second, bool defined) {
    RecoveryFlow flow;
    flow.events.resize(5);
    flow.bindings.resize(f.tree.symbols.size());
    flow.bindings[1].exposure = FlowBindingExposure::kPrivate;
    flow.definitions.push_back({{0}, {1}, FlowDefinitionKind::kUndefined});
    flow.definitions.push_back({{2}, {1}, defined ? FlowDefinitionKind::kClassInner : FlowDefinitionKind::kUndefined});
    flow.events[0].definition = FlowDefinitionId{0};
    flow.events[2].definition = FlowDefinitionId{1};
    flow.references.push_back({{4}, {1}, FlowReferenceKind::kRead, f.reads.front()});
    const auto link = [&](unsigned from, unsigned to) {
      const auto id = flow.edges.size();
      flow.edges.push_back({{from}, {to}, FlowCompletion::kNormal,
                            flow.events[to].incoming, flow.events[from].outgoing});
      flow.events[to].incoming = id;
      flow.events[from].outgoing = id;
    };
    link(0,1); link(1,4); link(1,2); link(2,3);
    if (second) link(3,4);
    FlowInitializationProgram program;
    program.owner = &flow;
    program.topology = flow.TopologyStamp();
    program.events = flow.events.size();
    program.completions = flow.edges.size();
    program.observations.emplace_back(FlowInitializationValue::kInitialized);
    const auto solve = [&](bool warm) {
      const auto states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, warm));
      return std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(
          f.tree, flow, states, warm ? warm_input : input, &completion, &program));
    };
    const auto reference = solve(false);
    const auto actual = solve(true);
    Check(actual.expressions == reference.expressions && actual.truths == reference.truths);
    Check(actual.executable == reference.executable && actual.reached == reference.reached);
    const auto truth = actual.truths[f.reads.front().value];
    Check((truth & TruthDomains::Truthy()).Empty() == !(second && defined));
    if (second && defined) {
      Check(method.grounded && !method.grounded->mixed.empty());
      Check(method.grounded->mixed.front().output.truth == truth);
    }
  };
  run(true, true);
  run(true, true);
  run(false, true);
  run(true, false);
  run(true, true);
}

void CanonicalBoundaries() {
  for (bool loop : {false, true}) {
    RecoveryFlow flow;
    flow.events.resize(8);
    flow.bindings.resize(2);
    flow.bindings[0].exposure = FlowBindingExposure::kObservable;
    flow.bindings[1].exposure = FlowBindingExposure::kPrivate;
    for (auto& event : flow.events) event.effect = ExpressionEvaluation::kInert;
    flow.events[2].effect = ExpressionEvaluation::kRequired;
    const auto link = [&](unsigned from, unsigned to) {
      const auto index = flow.edges.size();
      flow.edges.push_back({{from}, {to}, FlowCompletion::kNormal,
                            flow.events[to].incoming, flow.events[from].outgoing});
      flow.events[to].incoming = index;
      flow.events[from].outgoing = index;
    };
    for (unsigned i = 0; i < 6; ++i) link(i, i + 1);
    if (loop) link(6, 4);
    for (unsigned binding : {0U, 1U}) {
      flow.references.push_back({{0}, {binding}, FlowReferenceKind::kWrite, {}});
      for (unsigned read : {5U, 6U, 7U})
        flow.references.push_back({{read}, {binding}, FlowReferenceKind::kRead, {}});
    }
    const auto result = std::get<FlowValueStates>(BuildFlowValueStates(flow));
    const auto source = [&](unsigned point, unsigned binding) {
      const LiveBinding key{{point}, {binding}};
      const auto at = std::lower_bound(result.states.begin(), result.states.end(), key);
      Check(at != result.states.end() && *at == key);
      return result.canonical[at - result.states.begin()].value;
    };
    for (unsigned read : {5U, 6U}) {
      Check(source(read, 0) == (loop ? 4U : 3U));
      Check(source(read, 1) == (loop ? 4U : 1U));
    }
    Check(source(7, 0) == 7 && source(7, 1) == 7);
    Check(source(2, 0) == 1);
    for (const auto& fact : result.states) {
      const auto point = source(fact.point.value, fact.binding.value);
      Check(source(point, fact.binding.value) == point);
    }
  }
}

void SharedPhysicalPredecessors() {
  for (const std::uint32_t length : {200U, 201U, 400U}) {
    RecoveryFlow flow;
    flow.events.resize(length + 1);
    flow.bindings.resize(1);
    flow.terminal = {length - 1};
    flow.events[flow.terminal.value].read = SymbolId{0};
    flow.references.push_back({flow.terminal, {0}, FlowReferenceKind::kRead, {}});
    const auto add = [&](FlowPoint from, FlowPoint to, FlowCompletion kind) {
      const auto edge = flow.edges.size();
      flow.edges.push_back({from, to, kind, flow.events[to.value].incoming, flow.events[from.value].outgoing});
      flow.events[from.value].outgoing = edge;
      flow.events[to.value].incoming = edge;
    };
    for (std::uint32_t i = 0; i + 1 < length; ++i)
      add({i}, {i + 1}, FlowCompletion::kNormal);
    add({length}, {1}, FlowCompletion::kNormal);
    add({1}, {2}, FlowCompletion::kThrow);

    auto initialization = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    const auto adjacency = initialization.reachability.Take(flow);
    Check(!adjacency.points[length]);
    Check(adjacency.incoming[1].Only() == FlowLink{0});
    Check(!adjacency.incoming[2].Only());
    Check(adjacency.incoming[3].Only() == FlowLink{2});

    initialization = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    const auto shared = std::get<FlowValueStates>(BuildFlowValueStates(flow, &initialization.reachability));
    const auto independent = std::get<FlowValueStates>(BuildFlowValueStates(flow));
    Check(shared.reachable == independent.reachable && shared.states == independent.states &&
        shared.canonical == independent.canonical);
  }
}
// A deliberately conservative result equation remains Language while a loop
// widens the captured input. Effects must wake from the input itself, even for
// a partial graph client that has not published numeric result correspondence.
void CapturedEffectClosure(bool reverse,bool unknown) {
  Fixture f(1,false);auto& tree=f.tree;
  const ExprId update{static_cast<unsigned>(tree.expressions.size())};
  tree.expressions.push_back({UpdateExpr{{1},UpdateDirection::kIncrement,UpdateResult::kPostfix},{0}});
  f.equations.push_back(UnknownFlowValue{});f.order.push_back(update);
  const auto count=tree.expressions.size();
  f.plan.read_sources.resize(count);f.plan.read_literals.resize(count);f.plan.replacements.resize(count);f.plan.transports.resize(count);
  f.original.input_ranges.resize(count);
  RecoveryFlow flow{};flow.original=&f.original;flow.bindings.resize(2);
  flow.bindings[0]={BindingKind::kParameter};flow.bindings[1]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate};
  constexpr unsigned points=6;
  const auto point=[&](unsigned id){return FlowPoint{reverse?points-1-id:id};};
  flow.events.resize(points);flow.entry=point(0);flow.terminal=point(5);
  const auto number=*std::get<DeclarationStmt>(tree.statements[f.declarations[0].value].statement).initializer;
  const auto replacement=unknown?std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand:number;
  flow.definitions={{point(0),{1},FlowDefinitionKind::kInitializer,{},number},
      {point(3),{1},FlowDefinitionKind::kAssignment,{},replacement}};
  for(unsigned i:{0U,3U}) {
    flow.events[point(i).value].kind=FlowEventKind::kDefinition;
    flow.events[point(i).value].definition=FlowDefinitionId{i==0?0U:1U};
  }
  flow.events[point(1).value].kind=FlowEventKind::kRead;flow.events[point(1).value].read=SymbolId{1};
  flow.events[point(2).value].kind=FlowEventKind::kEvaluation;flow.events[point(2).value].expression=update;
  flow.events[point(2).value].input=FlowInputId{0};
  flow.captured_inputs.push_back({point(2),{point(1),{1}}});
  const auto edge=[&](unsigned from,unsigned to,FlowCompletion completion=FlowCompletion::kNormal) {
    const auto source=point(from),target=point(to);const auto id=flow.edges.size();
    flow.edges.push_back({source,target,completion,flow.events[target.value].incoming,flow.events[source.value].outgoing});
    flow.events[target.value].incoming=id;flow.events[source.value].outgoing=id;return id;
  };
  edge(0,1);edge(1,2);edge(2,3);edge(3,4);edge(4,1);const auto thrown=edge(2,5,FlowCompletion::kThrow);
  std::vector<ExpressionEvaluation> evaluations(count,ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(count);const FlowEffectInput completion{evaluations,stores,evaluations,{}};
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto solved=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,flow,live,f.Input(),&completion));
  Check(solved.expressions[update.value]==analysis::ValueKinds::Language());
  Check(solved.captured_inputs[0]==(unknown?analysis::ValueKinds::Language():analysis::ValueKinds::Number()));
  Check(static_cast<bool>(solved.executable[thrown])==unknown);
  auto stale=completion;stale.input_kinds=solved.captured_inputs;
  Check(std::get<TreeStructureError>(CheckedFlowNormalKinds(tree,flow,live,f.Input(),&stale))==TreeStructureError::kOwnership);
}
std::uint64_t CapturedInputCosts(unsigned count,bool reverse) {
  Fixture f(count,reverse);
  for(unsigned i=0;i<count;++i) {
    f.tree.expressions[f.results[i].value].expression=UpdateExpr{{i+1},UpdateDirection::kIncrement,UpdateResult::kPostfix};
    f.equations[f.results[i].value]=UnknownFlowValue{};
  }
  auto prepared=PrepareRecoveryProjection(f.tree,f.Projection(),f.Input());
  if(const auto* error=std::get_if<TreeStructureError>(&prepared))std::cerr<<"captured cost error="<<static_cast<unsigned>(*error)<<" count="<<count<<'\n';
  Check(std::holds_alternative<RecoveryProjection>(prepared));
  const auto model=std::get<RecoveryProjection>(std::move(prepared));
  Check(model.flow.captured_inputs.size()==count);
  for(const auto& input:model.flow.captured_inputs)Check(input.kinds==analysis::ValueKinds::Number());
  if(count<=201) {
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
    const auto oracle=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input()));
    Check(oracle.expressions==model.expressions.kinds);
    for(const auto& input:oracle.captured_inputs)Check(input==analysis::ValueKinds::Number());
    Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input())));
  }
  std::cerr<<"captured inputs count="<<count<<" reverse="<<reverse<<" events="<<model.flow.events.size()<<" edges="<<model.flow.edges.size()
      <<" work="<<(model.flow.events.size() + model.flow.edges.size())<<" bytes="<<(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))<<'\n';
  return (model.flow.events.size() + model.flow.edges.size());
}
// Chained ordinary try/assignment fragments expose stale domains after final
// effect pruning; a fixed extra number of whole-graph rounds cannot satisfy it.
std::pair<std::uint64_t,std::size_t> ProjectionClosure(unsigned depth,bool known=true,bool reverse=false,bool emit=false,bool late_initialization=false,bool original=true) {
  Check(depth>0);
  Fixture f(0,false);auto& t=f.tree;
  const auto expr=[&](TreeExpression v,FlowValueEquation q=UnknownFlowValue{}){ExprId x{static_cast<unsigned>(t.expressions.size())};t.expressions.push_back({v,{0}});f.equations.push_back(q);f.order.push_back(x);return x;};
  const auto stmt=[&](TreeStatement v){StmtId x{static_cast<unsigned>(t.statements.size())};t.statements.push_back({v,{0}});return x;};
  const auto block=[&](ScopeId scope,std::vector<StmtId> children){auto first=t.children.size();t.children.insert(t.children.end(),children.begin(),children.end());return stmt(BlockStmt{scope,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});};
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});t.scopes.push_back({ScopeKind::kCatch,ScopeId{1}});
  for(const auto name:{u"number",u"saved",u"error"})t.names.push_back(name);
  t.symbols.push_back({{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
  t.symbols.push_back({{1},{2},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
  t.symbols.push_back({{3},{3},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
  std::optional<SymbolId> late;std::optional<ExprId> late_read;
  if(late_initialization) {
    late=SymbolId{static_cast<unsigned>(t.symbols.size())};
    const NameId name{static_cast<unsigned>(t.names.size())};t.names.push_back(u"later");
    t.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
    late_read=expr(SymbolExpr{*late},FlowBindingValue{*late});
  }
  const auto input=expr(SymbolExpr{{0}},FlowBindingValue{{0}});
  const auto call=expr(CallExpr{input,{0,0},CallReference::kValue});
  const auto number=known?expr(UnaryExpr{TreeUnary::kPlus,call}):call;
  const auto first=stmt(DeclarationStmt{{1},number}),second=stmt(DeclarationStmt{{2},{}});
  const auto read=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
  const auto plus=expr(UnaryExpr{TreeUnary::kPlus,read});
  const auto literal=expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}});
  const auto write=expr(AssignmentExpr{SymbolTarget{{2}},literal},FlowExpressionValue{literal});
  const auto body=block({2},{stmt(ExpressionStmt{plus}),stmt(ExpressionStmt{write})});
  const auto handler=block({3},late_read?std::vector<StmtId>{stmt(ExpressionStmt{*late_read})}:std::vector<StmtId>{});
  const auto attempt=stmt(TryStmt{body,CatchClause{SymbolId{3},handler},{}});
  std::vector<StmtId> sequence{first,second,attempt};
  SymbolId prior{2};
  for(unsigned i=1;i<depth;++i) {
    const SymbolId binding{static_cast<unsigned>(t.symbols.size())};
    const NameId name{static_cast<unsigned>(t.names.size())};const auto suffix=std::to_string(i);t.names.push_back(u"next"+std::u16string(suffix.begin(),suffix.end()));
    t.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
    const ScopeId scope{static_cast<unsigned>(t.scopes.size())};t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    const ScopeId caught{static_cast<unsigned>(t.scopes.size())};t.scopes.push_back({ScopeKind::kCatch,ScopeId{1}});
    const auto declaration=stmt(DeclarationStmt{binding,{}});
    const auto read_prior=expr(SymbolExpr{prior},FlowBindingValue{prior});
    const auto convert=expr(UnaryExpr{TreeUnary::kPlus,read_prior});
    const auto value=expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}});
    const auto assign=expr(AssignmentExpr{SymbolTarget{binding},value},FlowExpressionValue{value});
    const auto body_next=block(scope,{stmt(ExpressionStmt{convert}),stmt(ExpressionStmt{assign})});
    const SymbolId catch_symbol{static_cast<unsigned>(t.symbols.size())};
    const NameId catch_name{static_cast<unsigned>(t.names.size())};t.names.push_back(u"error"+std::u16string(suffix.begin(),suffix.end()));
    t.symbols.push_back({caught,catch_name,BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
    const auto catch_next=block(caught,{});
    sequence.push_back(declaration);sequence.push_back(stmt(TryStmt{body_next,CatchClause{catch_symbol,catch_next},{}}));
    prior=binding;
  }
  auto result=expr(SymbolExpr{prior},FlowBindingValue{prior});
  const auto returned=stmt(ReturnStmt{expr(UnaryExpr{TreeUnary::kNegate,result})});
  if(late)sequence.push_back(stmt(DeclarationStmt{*late,expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})}));
  const auto begin=t.children.size();sequence.push_back(returned);t.children.insert(t.children.end(),sequence.begin(),sequence.end());
  std::get<BlockStmt>(t.statements[0].statement)={{1},static_cast<unsigned>(begin),static_cast<unsigned>(sequence.size())};
  const auto b=t.symbols.size(),e=t.expressions.size(),s=t.statements.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);f.private_bindings.resize(b,1);f.private_bindings[0]=0;
  f.plan.read_sources.resize(e);f.plan.read_literals.resize(e);f.plan.replacements.resize(e);f.plan.transports.resize(e);f.plan.omitted.resize(s);f.plan.statements.resize(s);
  f.original.statements=s;f.original.bindings=b;f.original.input_ranges.resize(e);
  if(reverse) {
    const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(e-1-id.value)};};
    for(auto& item:t.expressions)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,CallExpr>)node.callee=map(node.callee);
      else if constexpr(std::is_same_v<T,AssignmentExpr>)node.value=map(node.value);
      else if constexpr(std::is_same_v<T,UnaryExpr>)node.operand=map(node.operand);
    },item.expression);
    for(auto& item:t.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,DeclarationStmt>){if(node.initializer)node.initializer=map(*node.initializer);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)node.expression=map(node.expression);
      else if constexpr(std::is_same_v<T,ReturnStmt>){if(node.value)node.value=map(*node.value);}
    },item.statement);
    for(auto& equation:f.equations)if(auto* value=std::get_if<FlowExpressionValue>(&equation))value->expression=map(value->expression);
    for(auto& id:f.order)id=map(id);
    std::reverse(t.expressions.begin(),t.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    result=map(result);if(late_read)late_read=map(*late_read);
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(t)));
  auto projection=f.Projection();auto projected_input=f.Input();
  if(!original){projection.original=nullptr;projected_input.original=nullptr;}
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(t,projection,projected_input));
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
  const auto final=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,model.flow,live,projected_input));
  Check(model.expressions.kinds==final.expressions);
  Check(model.expressions.kinds[result.value].IsNumber()==known);
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(model.flow));
  bool seen_late=false;
  for(const auto& reference:model.flow.references) {
    const bool completed=initialized.Completed(reference.binding,reference.point);
    if(const auto* site=std::get_if<ExprId>(&reference.site)) {
      Check(model.initialized_reads[site->value]==completed);
      seen_late|=late_read&&*site==*late_read;
    }
    if(reference.kind==FlowReferenceKind::kRead)
      Check((model.flow.events[reference.point.value].read_completion==FlowReadCompletion::kInitialized)==completed);
  }
  Check(!late_read||seen_late);
  if(depth==1) {
    const auto equations=std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(model.flow));
    auto other_projection=model.flow;
    const FlowEffectInput effects{model.expressions.evaluations,model.expressions.normal_stores,model.expressions.evaluations,{}};
    Check(std::get<TreeStructureError>(CheckedFlowNormalKinds(t,other_projection,live,projected_input,&effects,&equations))==TreeStructureError::kOwnership);
    Check(!other_projection.references.empty());
    std::reverse(other_projection.references.begin(), other_projection.references.end());
    const auto duplicate = other_projection.references.front();
    other_projection.references.push_back(duplicate);
    const auto reordered = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(other_projection));
    Check(reordered.observations.size() == other_projection.references.size());
    Check(reordered.observations.front() == reordered.observations.back());
    const auto baseline = std::get<FlowNormalKinds>(
        CheckedFlowNormalKinds(t,model.flow,live,projected_input,&effects,&equations));
    const auto checked = std::get<FlowNormalKinds>(
        CheckedFlowNormalKinds(t,other_projection,live,projected_input,&effects,&reordered));
    Check(checked.expressions == baseline.expressions && checked.executable == baseline.executable &&
          checked.initialized_reads == baseline.initialized_reads &&
          checked.read_completions == baseline.read_completions);
    std::vector<ExpressionEvaluation> original_assignments(t.expressions.size());
    for(const auto& definition:model.flow.definitions) {
      if(definition.write&&(definition.kind==FlowDefinitionKind::kAssignment||
          definition.kind==FlowDefinitionKind::kInitializer))
        original_assignments[definition.write->value]=definition.effect==FlowWriteEffect::kInert?
            ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired;
    }
    auto explicit_seed=effects;
    explicit_seed.assignments=original_assignments;
    auto inferred_seed=effects;
    inferred_seed.assignments={};
    const auto expected=std::get<FlowNormalKinds>(
        CheckedFlowNormalKinds(t,model.flow,live,projected_input,&explicit_seed,&equations));
    const auto actual=std::get<FlowNormalKinds>(
        CheckedFlowNormalKinds(t,model.flow,live,projected_input,&inferred_seed,&equations));
    Check(actual.expressions==expected.expressions && actual.truths==expected.truths &&
          actual.executable==expected.executable && actual.initialized_reads==expected.initialized_reads &&
          actual.read_completions==expected.read_completions && actual.original_effects==expected.original_effects);
    Check(std::get<TreeStructureError>(
        CheckedFlowNormalKinds(t,model.flow,live,projected_input,&inferred_seed))==TreeStructureError::kOwnership);
  }
  if(emit) {
    std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(t,output,nullptr,original?&f.original:nullptr)));
    std::cout<<nlohmann::json{{"source",output.str()},{"depth",depth},{"known",known},{"reverse",reverse},{"original",original}}<<'\n';
  }
  return {(model.flow.events.size() + model.flow.edges.size()),(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))};
}
// The only feasible catch payload is literal 7: parameter conversion is
// outside try, the Number conversion cannot throw, and its arm returns. A
// retained original result proof is therefore finite even when an inert
// statement in that returning arm is omitted. Impossible failures must not
// permanently invalidate the proof published for the reachable handler.
enum class RawClosureEdit {kNone,kUnknownRead,kChangedThrowPath};
std::pair<std::uint64_t,std::size_t> RawProjectionClosure(bool changed,RawClosureEdit edit=RawClosureEdit::kNone,bool reverse=false,unsigned copies=1,bool resource=false) {
  Fixture f(0,false);auto& t=f.tree;
  const auto expr=[&](TreeExpression v,FlowValueEquation q=UnknownFlowValue{}){ExprId x{static_cast<unsigned>(t.expressions.size())};t.expressions.push_back({v,{0}});f.equations.push_back(q);f.order.push_back(x);return x;};
  const auto stmt=[&](TreeStatement v){StmtId x{static_cast<unsigned>(t.statements.size())};t.statements.push_back({v,{0}});return x;};
  const auto block=[&](ScopeId scope,std::vector<StmtId> children){auto first=t.children.size();t.children.insert(t.children.end(),children.begin(),children.end());return stmt(BlockStmt{scope,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});};
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});t.scopes.push_back({ScopeKind::kCatch,ScopeId{1}});
  t.names.push_back(u"number");t.names.push_back(u"error");
  t.symbols.push_back({{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
  t.symbols.push_back({{4},{2},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});
  const auto value=expr(UnaryExpr{TreeUnary::kPlus,expr(SymbolExpr{{0}},FlowBindingValue{{0}})});
  const auto declare=stmt(DeclarationStmt{{1},value});
  const auto unused=stmt(ExpressionStmt{expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})});
  const auto numeric_read=expr(SymbolExpr{{1}},FlowBindingValue{{1}});
  const auto conversion=stmt(ExpressionStmt{expr(UnaryExpr{TreeUnary::kPlus,numeric_read})});
  const auto returned=stmt(ReturnStmt{expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})});
  std::vector<StmtId> removable{unused};
  for(unsigned i=1;i<copies;++i)removable.push_back(stmt(ExpressionStmt{expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})}));
  auto arm_statements=removable;arm_statements.push_back(conversion);arm_statements.push_back(returned);
  const auto arm=block({3},arm_statements);
  const auto branch=stmt(IfStmt{expr(SymbolExpr{{0}},FlowBindingValue{{0}}),arm,{}});
  const auto thrown=stmt(ThrowStmt{expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})});
  const auto throw_marker=stmt(ExpressionStmt{expr(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}})});
  const auto body=block({2},{branch,throw_marker,thrown});
  auto caught_read=expr(SymbolExpr{{2}},FlowBindingValue{{2}});
  auto result=expr(UnaryExpr{TreeUnary::kNegate,caught_read});
  const auto handler=block({4},{stmt(ReturnStmt{result})});
  const auto attempt=stmt(TryStmt{body,CatchClause{SymbolId{2},handler},{}});
  const auto first=t.children.size();t.children.insert(t.children.end(),{declare,attempt});std::get<BlockStmt>(t.statements[0].statement)={{1},static_cast<unsigned>(first),2};
  const auto b=t.symbols.size(),e=t.expressions.size(),s=t.statements.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);f.private_bindings.resize(b,1);f.private_bindings[0]=0;
  f.plan.read_sources.resize(e);f.plan.read_literals.resize(e);f.plan.replacements.resize(e);f.plan.transports.resize(e);f.plan.omitted.resize(s);f.plan.statements.resize(s);for(auto site:removable)f.plan.omitted[site.value]=changed;
  if(edit==RawClosureEdit::kUnknownRead)f.plan.read_sources[numeric_read.value]=SymbolId{0};
  if(edit==RawClosureEdit::kChangedThrowPath)f.plan.omitted[throw_marker.value]=1;
  f.original.statements=s;f.original.bindings=b;f.original.input_ranges.resize(e);
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Language()});
  // This model fixture supplies explicit phase correspondence. A raw Catch
  // domain without its pending-exception entry cannot refine the source join.
  f.original.phases={{{0},{0},analysis::ExceptionPhase::kBefore,analysis::OpId{0}},
      {{1},{0},analysis::ExceptionPhase::kCommit,analysis::OpId{0}},
      {{2},{1},analysis::ExceptionPhase::kCatch,{}},
      {{3},{1},analysis::ExceptionPhase::kBefore,analysis::OpId{1}},
      {{4},{1},analysis::ExceptionPhase::kCommit,analysis::OpId{1}}};
  f.original.values.push_back({analysis::OpResult{{0},analysis::WorkBlockId{1}},analysis::ValueKinds::FiniteNumber()});
  f.original.operations.push_back({{0},{0},0,analysis::ValueId{1},analysis::LanguageEffect::kNone,analysis::LanguageEffect::kNone,analysis::ExceptionalCompletion::kImpossible,analysis::ValueLife::kLive,{0},result,{},result,result});
  f.original.values.push_back({analysis::CatchDefinition{{2}},analysis::ValueKinds::FiniteNumber()});
  f.original.catches.resize(b);f.original.catches[2]=OriginalCatchBinding{{2},{2},handler};
  OriginalOperation raised{};raised.block={3};raised.life=analysis::ValueLife::kLive;
  raised.exceptional=analysis::ExceptionalCompletion::kMayThrow;raised.statement=thrown;
  raised.expression=std::get<ThrowStmt>(t.statements[thrown.value].statement).value;
  raised.statement_kind=OriginalStatementKind::kThrow;f.original.operations.push_back(raised);
  f.original.exceptional_exits.push_back({analysis::OpId{1},{0},analysis::LanguageEffect::kNone,
      analysis::ValueHandler{{{0},{0},{0}},{2}}});
  if(reverse) {
    const auto map=[&](ExprId id){return ExprId{static_cast<unsigned>(e-1-id.value)};};
    for(auto& item:t.expressions)if(auto* unary=std::get_if<UnaryExpr>(&item.expression))unary->operand=map(unary->operand);
    for(auto& item:t.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,DeclarationStmt>){if(node.initializer)node.initializer=map(*node.initializer);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)node.expression=map(node.expression);
      else if constexpr(std::is_same_v<T,ReturnStmt>){if(node.value)node.value=map(*node.value);}
      else if constexpr(std::is_same_v<T,ThrowStmt>)node.value=map(node.value);
      else if constexpr(std::is_same_v<T,IfStmt>)node.condition=map(node.condition);
    },item.statement);
    for(auto& id:f.order)id=map(id);
    std::reverse(t.expressions.begin(),t.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    std::reverse(f.plan.read_sources.begin(),f.plan.read_sources.end());result=map(result);caught_read=map(caught_read);f.original.operations[0].expression=result;f.original.operations[0].result_expression=result;f.original.operations[0].intrinsic_expression=result;
    f.original.operations[1].expression=map(*f.original.operations[1].expression);
  }
  std::vector<std::uint8_t> stable{1,0,0};auto projection=f.Projection();projection.stable_entries=stable;
  if(resource) {
    OriginalOperation allocation{};allocation.block={5};allocation.life=analysis::ValueLife::kLive;
    allocation.normal=allocation.before_throw=analysis::LanguageEffect::kAllocation;
    allocation.exceptional=analysis::ExceptionalCompletion::kMayThrow;
    f.original.operations.push_back(allocation);
    f.original.phases.push_back({{5},{2},analysis::ExceptionPhase::kBefore,analysis::OpId{2}});
    f.original.phases.push_back({{6},{2},analysis::ExceptionPhase::kCommit,analysis::OpId{2}});
    f.original.exceptional_exits.push_back({analysis::OpId{2},{0},analysis::LanguageEffect::kAllocation,
        analysis::ValueHandler{{{0},{0},{0}},{2}}});
    f.original.exception_causes={analysis::ExceptionCause::kUnclassified,analysis::ExceptionCause::kResourceExhaustion};
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(t)));
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(t,projection,f.Input()));
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
  const auto final=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,model.flow,live,f.Input()));
  Check(final.expressions[result.value].IsFiniteNumber()==(edit==RawClosureEdit::kNone));
  Check(final.expressions[caught_read.value].IsFiniteNumber()==(edit==RawClosureEdit::kNone));
  Check(model.expressions.kinds==final.expressions);
  if(resource) {
    Check(model.flow.original_exceptions.back()&&std::holds_alternative<FlowExcludedResourceFailure>(*model.flow.original_exceptions.back()));
    Check(!model.flow.original_actions.back());
    Check(!FindOriginalPhase(model.flow,{5},analysis::ExceptionPhase::kBefore,analysis::OpId{2}));
    // Resource observability is an independent proof input, not another
    // target contract. Its retained analysis must still model allocation.
    Check(NormalValueEffects(EmptyObjectExpr{}, {}, ResourceFailureScope::kObservable).exceptional ==
        analysis::ExceptionalCompletion::kMayThrow);
    Check(NormalValueEffects(EmptyObjectExpr{}, {}, ResourceFailureScope::kExcluded).exceptional ==
        analysis::ExceptionalCompletion::kImpossible);
    auto unclassified=f.original;unclassified.exception_causes.clear();
    auto unknown_input=f.Input();unknown_input.original=&unclassified;
    const auto unknown=std::get<RecoveryProjection>(PrepareRecoveryProjection(t,projection,unknown_input));
    Check(!unknown.flow.original_exceptions.back());
    Check(OriginalCatchKinds(unknown.flow,*unclassified.catches[2]).IsEmpty());
  }
  if(edit==RawClosureEdit::kNone&&copies==1) {
    Check(model.flow.original_exceptions.size()==(resource?2:1)&&model.flow.original_exceptions[0]);
    if (!changed && !reverse && !resource) {
      // An unfinished child makes closure observations incomplete. The
      // catch still uses its own lexical unit and dispatch port.
      auto cells = AnalyzeSourceCells(t);
      cells.captures_complete = false;
      cells.access[2] = CellVisibility::kUnmodeled;
      auto incomplete = projection;
      incomplete.cells = &cells;
      incomplete.evaluations = model.expressions.evaluations;
      incomplete.normal_stores = model.expressions.normal_stores;
      const auto flow = std::get<RecoveryFlow>(BuildRecoveryFlow(t, incomplete));
      Check(!flow.unit_captures_complete);
      Check(FindOriginalPhase(flow, {2}, analysis::ExceptionPhase::kCatch).has_value());
      Check(flow.original_exceptions[0].has_value());
    }
    auto gap=f.original;gap.operations[1].statement_kind.reset();
    const RecoveryExpressionInput incomplete{f.plan,f.equations,f.order,&gap};
    const auto unknown=std::get<RecoveryProjection>(PrepareRecoveryProjection(t,projection,incomplete));
    Check(FindOriginalPhase(unknown.flow,{2},analysis::ExceptionPhase::kCatch).has_value());
    Check(OriginalCatchKinds(unknown.flow,*gap.catches[2]).IsEmpty());
    Check(unknown.expressions.kinds[caught_read.value].IsNumber()&&!unknown.expressions.kinds[caught_read.value].IsFiniteNumber());
    const auto unknown_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(unknown.flow));
    const auto independently=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,unknown.flow,unknown_live,incomplete));
    Check(independently.expressions==unknown.expressions.kinds);
    // A finally after the local catch does not change its incoming value.
    // The same cleanup before that catch must still withdraw raw provenance.
    auto cleanup=t;auto cleanup_plan=f.plan;auto cleanup_original=f.original;
    const ScopeId cleanup_scope{static_cast<unsigned>(cleanup.scopes.size())};
    const StmtId finalizer{static_cast<unsigned>(cleanup.statements.size())};
    cleanup.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    cleanup.statements.push_back({BlockStmt{cleanup_scope,0,0},{0}});
    std::get<TryStmt>(cleanup.statements[attempt.value].statement).finalizer=finalizer;
    cleanup_plan.omitted.resize(cleanup.statements.size());cleanup_plan.statements.resize(cleanup.statements.size());
    cleanup_original.statements=cleanup.statements.size();
    auto cleanup_projection=projection;cleanup_projection.omitted=cleanup_plan.omitted;
    cleanup_projection.initializers=cleanup_plan.statements;
    const RecoveryExpressionInput cleanup_input{cleanup_plan,f.equations,f.order,&cleanup_original};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(cleanup)));
    const auto conservative=std::get<RecoveryProjection>(PrepareRecoveryProjection(cleanup,cleanup_projection,cleanup_input));
    Check(FindOriginalPhase(conservative.flow,{2},analysis::ExceptionPhase::kCatch).has_value());
    Check(conservative.flow.original_exceptions[0].has_value());
    Check(OriginalCatchKinds(conservative.flow,*cleanup_original.catches[2])==OriginalCatchKinds(model.flow,*f.original.catches[2]));
    auto intervening=t;auto intervening_plan=f.plan;auto intervening_original=f.original;
    const auto protected_body=std::get<TryStmt>(intervening.statements[attempt.value].statement).body;
    const auto protected_scope=std::get<BlockStmt>(intervening.statements[protected_body.value].statement).scope;
    const ScopeId wrapper_scope{static_cast<unsigned>(intervening.scopes.size())};
    intervening.scopes.push_back({ScopeKind::kBlock,intervening.scopes[protected_scope.value].parent});
    intervening.scopes[protected_scope.value].parent=wrapper_scope;
    const ScopeId final_scope{static_cast<unsigned>(intervening.scopes.size())};intervening.scopes.push_back({ScopeKind::kBlock,wrapper_scope});
    const StmtId inner_finalizer{static_cast<unsigned>(intervening.statements.size())};intervening.statements.push_back({BlockStmt{final_scope,0,0},{0}});
    const StmtId inner_try{static_cast<unsigned>(intervening.statements.size())};intervening.statements.push_back({TryStmt{protected_body,{},inner_finalizer},{0}});
    const StmtId wrapper{static_cast<unsigned>(intervening.statements.size())};
    intervening.statements.push_back({BlockStmt{wrapper_scope,static_cast<unsigned>(intervening.children.size()),1},{0}});intervening.children.push_back(inner_try);
    std::get<TryStmt>(intervening.statements[attempt.value].statement).body=wrapper;
    intervening_plan.omitted.resize(intervening.statements.size());intervening_plan.statements.resize(intervening.statements.size());intervening_original.statements=intervening.statements.size();
    auto intervening_projection=projection;intervening_projection.omitted=intervening_plan.omitted;intervening_projection.initializers=intervening_plan.statements;
    const RecoveryExpressionInput intervening_input{intervening_plan,f.equations,f.order,&intervening_original};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(intervening)));
    const auto crossing=std::get<RecoveryProjection>(PrepareRecoveryProjection(intervening,intervening_projection,intervening_input));
    Check(!crossing.flow.original_exceptions[0]);Check(OriginalCatchKinds(crossing.flow,*intervening_original.catches[2]).IsEmpty());
    // Change only the successful binding commit's provenance: its incoming
    // pending value is unchanged. Withdrawal must replay that contribution,
    // even when no value-domain change can wake the incoming edge again.
    auto changed_commit=model.flow;
    for(const auto& definition:changed_commit.definitions)
      if(definition.kind==FlowDefinitionKind::kCatch)
        changed_commit.events[definition.point.value].provenance=FlowProvenance::kChanged;
    const auto withdrawn=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,changed_commit,live,f.Input()));
    Check(withdrawn.expressions[caught_read.value].IsNumber());
    Check(!withdrawn.expressions[caught_read.value].IsFiniteNumber());
    // A qualified erased-guard input need not be on the source throw path.
    // Its completion provenance still owns the original exception exclusion.
    // Use the returning arm to distinguish this dependency from ordinary CFG
    // propagation; the held value's domain and catch payload remain unchanged.
    auto guarded=model.flow;
    const auto held=std::get<ExpressionStmt>(t.statements[unused.value].statement).expression;
    const auto input_point=guarded.expressions[held.value];
    guarded.events[input_point.value].provenance=FlowProvenance::kChanged;
    const auto unrelated=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,guarded,live,f.Input()));
    Check(unrelated.expressions[caught_read.value].IsFiniteNumber());
    const auto handler_point=FindOriginalPhase(guarded,{2},analysis::ExceptionPhase::kCatch);
    Check(handler_point.has_value());
    guarded.original_exceptions.push_back(FlowExcludedGuardFailure{held,input_point,*handler_point});
    const auto invalid_guard=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,guarded,live,f.Input()));
    Check(invalid_guard.expressions[caught_read.value].IsNumber());
    Check(!invalid_guard.expressions[caught_read.value].IsFiniteNumber());
    // An erased Number-only conversion has the SAME conditional input duty:
    // a changed held read must withdraw the old catch payload bound even when
    // it is not on the printed exception path and the value domain is stable.
    guarded.original_exceptions.back()=FlowExcludedNumberFailure{held,input_point,*handler_point};
    const auto invalid_number=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,guarded,live,f.Input()));
    Check(invalid_number.expressions[caught_read.value].IsNumber());
    Check(!invalid_number.expressions[caught_read.value].IsFiniteNumber());
  }
  return {(model.flow.events.size() + model.flow.edges.size()),(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))};
}
void ValueKindIntersection() {
  using K=analysis::ValueKinds;
  std::vector<K> domains{K{},K::Language(),K::Defined(),K::String(),K::Boolean(),K::ZeroOrOnePrimitive(),
    K::Number(),K::NonNaNNumber(),K::FiniteNumber(),K::FiniteNonzeroNumber(),K::Hole(),K::Environment(),K::OtherInternal(),K::Unknown()};
  for(auto numeric:{K::NonNaNNumber(),K::FiniteNumber(),K::FiniteNonzeroNumber()}) {
    domains.push_back(numeric.WithoutInt32MinTag());domains.push_back(numeric.WithIntegralNumber());
    domains.push_back(numeric.WithIntegralNumber().WithoutInt32MinTag());
  }
  for(auto internal:{K::Hole(),K::Environment(),K::OtherInternal()})domains.push_back(K::Language().Join(internal));
  Check(K::Boolean().Meet(K::Number()).IsEmpty());
  Check(K::Unknown().Meet(K::Number())==K::Number());
  Check(K::FiniteNumber().WithoutInt32MinTag().Meet(K::FiniteNumber().WithIntegralNumber())==
      K::FiniteNumber().WithoutInt32MinTag().WithIntegralNumber());
  for(auto a:domains)for(auto b:domains) {
    Check(a.Meet(b)==b.Meet(a));Check(a.Meet(a)==a);
    Check(a.Meet(b).Join(a)==a);Check(a.Meet(b).Join(b)==b);
    Check(a.Meet(a.Join(b))==a);Check(a.Join(a.Meet(b))==a);
    for(auto c:domains) {
      Check(a.Meet(b).Meet(c)==a.Meet(b.Meet(c)));
      if(a.Join(b)==b)Check(a.Meet(c).Join(b.Meet(c))==b.Meet(c));
    }
  }
}
// A retained raw result can refine a source join whose unused branch has a
// different category. Partially solved operands must not leak an incompatible
// category before the other branch is visited (arena order is not semantics).
void RawConditionalClosure(bool reverse) {
  Fixture f(0,false);auto& t=f.tree;
  t.expressions={
    {TreeLiteral{BooleanLiteral{true}},{0}},
    {SymbolExpr{{0}},{0}},
    {TreeLiteral{BooleanLiteral{false}},{0}},
    {ConditionalExpr{{0},{1},{2}},{0}}};
  f.plan.primitives.push_back(BooleanLiteral{true});f.plan.primitives.push_back(BooleanLiteral{false});
  f.equations={FlowPrimitiveReference{{2}},FlowBindingValue{{0}},FlowPrimitiveReference{{3}},FlowChoiceValue{{0},{1},{2}}};
  f.order={{0},{1},{2},{3}};
  t.statements.push_back({ReturnStmt{ExprId{3}},{0}});t.children={{1}};
  std::get<BlockStmt>(t.statements[0].statement).child_count=1;
  f.plan.read_sources.resize(4);f.plan.read_literals.resize(4);f.plan.replacements.resize(4);f.plan.transports.resize(4);
  f.plan.omitted.resize(2);f.plan.statements.resize(2);f.original.statements=2;f.original.input_ranges.resize(4);
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Number()});
  f.original.values.push_back({analysis::OpResult{{0},{}},analysis::ValueKinds::Number()});
  ExprId result{3};
  if(reverse) {
    t.expressions[3].expression=ConditionalExpr{{3},{2},{1}};
    f.equations[3]=FlowChoiceValue{{3},{2},{1}};
    std::reverse(t.expressions.begin(),t.expressions.end());std::reverse(f.equations.begin(),f.equations.end());
    for(auto& id:f.order)id.value=3-id.value;
    result={0};std::get<ReturnStmt>(t.statements[1].statement).value=result;
  }
  f.original.operations.push_back({{0},{0},0,analysis::ValueId{1},analysis::LanguageEffect::kNone,analysis::LanguageEffect::kNone,analysis::ExceptionalCompletion::kImpossible,analysis::ValueLife::kLive,{0},result,{},result});
  std::vector<std::uint8_t> stable{1};auto projection=f.Projection();projection.stable_entries=stable;
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(t)));
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(t,projection,f.Input()));
  Check(model.expressions.kinds[result.value].IsNumber());
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
  const auto final=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,model.flow,live,f.Input()));
  Check(final.expressions[result.value].IsNumber());

  // Switching the guard back must reconnect the unresolved read even
  // when the intervening proposal was retired.
  projection.original = nullptr;
  analysis::MethodAnalysisContext::Recovery method(t, nullptr, f.order, f.equations, f.plan.primitives);
  FlowKindScratch scratch;
  const auto control = std::get<ConditionalExpr>(t.expressions[result.value].expression).condition;
  for (bool use_literal : {false, true, false, true}) {
    f.plan.transports[control.value].reset();
    if (use_literal) f.plan.transports[control.value] = ExpressionTransport{control, PrimitiveId{3}};
    RecoveryExpressionInput input{f.plan, f.equations, f.order, nullptr};
    auto direct = std::get<RecoveryProjection>(PrepareRecoveryProjection(t, projection, input));
    input.method = &method;
    input.canonical_order = method.Order();
    auto checked = projection;
    checked.checked_inputs = &method.inputs;
    auto reused = std::get<RecoveryProjection>(TryPrepareRecoveryProjection(t, checked, input, &scratch));
    Check(scratch.nodes[result.value].Settled() == use_literal);
    const auto dynamic = std::get<ConditionalExpr>(t.expressions[result.value].expression).consequent;
    Check(scratch.occurrences[dynamic.value].wakes_parent == !use_literal);
    Check(reused.flow.normal_truths == direct.flow.normal_truths);
    Check(reused.flow.normal_kinds == direct.flow.normal_kinds);
    Check(reused.flow.events == direct.flow.events);
    scratch.graph.Retire(reused.flow);
  }
}
void ReadPhaseInitialization(bool reverse,bool early,bool emit=false) {
  Fixture f(1,reverse);auto& tree=f.tree;
  const ExprId update{static_cast<unsigned>(tree.expressions.size())};
  tree.expressions.push_back({UpdateExpr{{1},UpdateDirection::kIncrement,UpdateResult::kPostfix},{0}});
  f.equations.push_back(UnknownFlowValue{});f.order.push_back(update);
  const StmtId statement{static_cast<unsigned>(tree.statements.size())};
  tree.statements.push_back({ExpressionStmt{update},{0}});
  tree.children.insert(early?tree.children.begin():tree.children.end(),statement);
  std::get<BlockStmt>(tree.statements[0].statement).child_count=tree.children.size();
  const auto size=tree.expressions.size();
  f.plan.replacements.resize(size);f.plan.transports.resize(size);f.plan.read_sources.resize(size);f.plan.read_literals.resize(size);
  f.plan.omitted.resize(tree.statements.size());f.plan.statements.resize(tree.statements.size());
  f.original.statements=tree.statements.size();f.original.input_ranges.resize(size);
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),f.Input()));
  bool seen=false,conversion=false;
  for(const auto& event:model.flow.events)if(event.expression==update) {
    bool throws=false;
    for(auto edge=event.outgoing;edge;edge=model.flow.edges[*edge].outgoing)
      throws|=model.flow.edges[*edge].completion==FlowCompletion::kThrow;
    if(event.kind==FlowEventKind::kRead){seen=true;Check(throws==early);}
    if(event.kind==FlowEventKind::kEvaluation){conversion=true;Check(throws==early);}
  }
  for(const auto& definition:model.flow.definitions)if(definition.kind==FlowDefinitionKind::kUpdate) {
    const auto& commit=model.flow.events[definition.point.value];
    Check(commit.effect==ExpressionEvaluation::kRequired);
    Check(commit.discarded&&model.flow.discarded[commit.discarded->value].effect==ExpressionEvaluation::kRequired);
  }
  Check(seen&&conversion);
  if(emit) {
    std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output,nullptr,&f.original)));
    std::cout<<nlohmann::json{{"source",output.str()},{"reverse",reverse},{"early",early}}<<'\n';
  }
}
void CapturedNumericKinds(bool reverse,unsigned form) {
  Fixture f(1,reverse);auto& tree=f.tree;
  const auto unknown=std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand;
  const ExprId update{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({UpdateExpr{{1},UpdateDirection::kIncrement,UpdateResult::kPostfix},{0}});
  f.equations.push_back(UnknownFlowValue{});f.order.push_back(update);
  f.plan.replacements.resize(tree.expressions.size());f.plan.transports.resize(tree.expressions.size());
  f.plan.read_sources.resize(tree.expressions.size());f.plan.read_literals.resize(tree.expressions.size());
  f.original.input_ranges.resize(tree.expressions.size());
  RecoveryFlow flow{};flow.original=&f.original;flow.events.resize(5);flow.bindings.resize(2);
  flow.bindings[1].exposure=FlowBindingExposure::kPrivate;
  const auto point=[&](unsigned i){return FlowPoint{reverse?4-i:i};};flow.entry=point(0);
  flow.definitions={{point(0),{1},FlowDefinitionKind::kInitializer,{},form==0?f.values[0]:unknown},
      {point(2),{1},FlowDefinitionKind::kAssignment,{},form==0?unknown:f.values[0]},
      {point(3),{1},FlowDefinitionKind::kUpdate,{},update,{},update}};
  if(form!=3)flow.definitions[2].input=FlowCapturedValue{point(1),{1}};
  for(unsigned i=0;i<3;++i)flow.events[flow.definitions[i].point.value].definition=FlowDefinitionId{i};
  flow.events[point(1).value].read=SymbolId{1};flow.events[point(4).value].read=SymbolId{1};
  flow.references={{point(1),{1},FlowReferenceKind::kRead,update},{point(4),{1},FlowReferenceKind::kRead,f.reads[0]}};
  const auto edge=[&](unsigned a,unsigned b,FlowCompletion completion=FlowCompletion::kNormal) {
    const auto from=point(a),to=point(b);flow.edges.push_back({from,to,completion,flow.events[to.value].incoming,flow.events[from.value].outgoing});
    flow.events[to.value].incoming=flow.events[from.value].outgoing=flow.edges.size()-1;
  };
  edge(0,1);edge(1,2);if(form==2)edge(2,4,FlowCompletion::kThrow);else {edge(2,3);edge(3,4);}
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto actual=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,flow,live,f.Input()));
  // Capture Number then overwrite with unknown, or the converse. A failed
  // conversion exposes the intervening write; success uses the old capture.
  Check(actual.expressions[f.reads[0].value]==((form==0||form==2)?analysis::ValueKinds::Number():analysis::ValueKinds::Language()));
}
void CapturedKinds(bool reverse) {
  Fixture f(1,reverse);RecoveryFlow flow{};flow.original=&f.original;flow.events.resize(5);flow.bindings.resize(2);
  flow.bindings[0].kind=BindingKind::kParameter;
  flow.bindings[1].kind=BindingKind::kCompilerTemporary;flow.bindings[1].exposure=FlowBindingExposure::kPrivate;
  const auto point=[&](unsigned i){return FlowPoint{reverse?4-i:i};};flow.entry=point(0);flow.bindings[1].allocation=point(2);
  flow.definitions={{point(0),{1},FlowDefinitionKind::kInitializer,{},f.values[0]},
      {point(3),{1},FlowDefinitionKind::kIterationCopy}};
  flow.definitions[1].input=FlowCapturedValue{point(1),{1}};
  flow.events[point(0).value].definition=FlowDefinitionId{0};flow.events[point(3).value].definition=FlowDefinitionId{1};
  flow.events[point(1).value].kind=FlowEventKind::kCopyInput;flow.events[point(1).value].read=SymbolId{1};
  flow.events[point(4).value].kind=FlowEventKind::kRead;flow.events[point(4).value].read=SymbolId{1};
  flow.references={{point(4),{1},FlowReferenceKind::kRead,f.reads[0]}};
  for(unsigned i=0;i<4;++i) {
    const auto from=point(i),to=point(i+1);
    flow.edges.push_back({from,to,FlowCompletion::kNormal,flow.events[to.value].incoming,flow.events[from.value].outgoing});
    flow.events[to.value].incoming=flow.events[from.value].outgoing=flow.edges.size()-1;
  }
  const auto solve=[&]{return std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,flow,std::get<FlowLiveness>(AnalyzeFlowLiveness(flow)),f.Input()));};
  Check(solve().expressions[f.reads[0].value].IsNumber());
  flow.definitions[1].input=FlowCapturedValue{point(3),{1}};
  Check(solve().expressions[f.reads[0].value]==analysis::ValueKinds::Language());
}
void ActivationKinds(bool reverse) {
  Fixture fixture(1,reverse);
  auto projection=std::get<RecoveryProjection>(PrepareRecoveryProjection(fixture.tree,fixture.Projection(),fixture.Input()));
  const auto boundary=projection.flow.statements[fixture.tree.children[2].value];
  const ScopeId scope{2};projection.flow.bindings[1].lifetime=ScopeBindingLifetime{scope,boundary,boundary};
  auto& event=projection.flow.events[boundary.value];event.kind=FlowEventKind::kEnterScope;event.scope=scope;
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(projection.flow));
  const auto actual=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(fixture.tree,projection.flow,live,fixture.Input()));
  Check(actual.expressions[fixture.reads[0].value]==analysis::ValueKinds::Language());
}
void ScopedExposedKinds(bool reverse,CellVisibility visibility) {
  Fixture f(1,reverse);f.private_bindings[1]=0;
  f.tree.symbols[1].kind=BindingKind::kLocal;f.tree.symbols[1].temporary.reset();
  // A distinct initialized GetValue separates the store from the observed
  // read. Its impossible TDZ completion must be refined before value solving.
  const ExprId guard{static_cast<unsigned>(f.tree.expressions.size())};
  f.tree.expressions.push_back({SymbolExpr{{1}},{0}});f.equations.push_back(FlowBindingValue{{1}});f.order.push_back(guard);
  const StmtId guard_statement{static_cast<unsigned>(f.tree.statements.size())};
  f.tree.statements.push_back({ExpressionStmt{guard},{0}});f.tree.children.insert(f.tree.children.begin()+2,guard_statement);
  ++std::get<BlockStmt>(f.tree.statements[0].statement).child_count;
  f.plan.read_sources.resize(f.tree.expressions.size());f.plan.read_literals.resize(f.tree.expressions.size());
  f.plan.replacements.resize(f.tree.expressions.size());f.plan.transports.resize(f.tree.expressions.size());
  f.plan.omitted.resize(f.tree.statements.size());f.plan.statements.resize(f.tree.statements.size());
  f.original.statements=f.tree.statements.size();f.original.input_ranges.resize(f.tree.expressions.size());
  auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(model.flow.bindings[1].cell_access==CellVisibility::kClosed);
  model.flow.bindings[1].cell_access=visibility;
  const auto after_callback=visibility==CellVisibility::kClosed?analysis::ValueKinds::Number():analysis::ValueKinds::Language();
  Check(std::holds_alternative<ScopeBindingLifetime>(model.flow.bindings[1].lifetime));
  Check(model.expressions.kinds[f.reads[0].value].IsNumber());
  bool observable=false;
  for(const auto& definition:model.flow.definitions)if(definition.binding==SymbolId{1}) {
    Check(definition.effect==FlowWriteEffect::kObservable);observable=true;
  }
  Check(observable);
  const auto read=std::find_if(model.flow.references.begin(),model.flow.references.end(),[&](const auto& reference){
    return reference.kind==FlowReferenceKind::kRead&&reference.site==FlowReferenceSite{f.reads[0]};
  });
  Check(read!=model.flow.references.end()&&model.flow.events[read->point.value].incoming);
  const auto before=model.flow.edges[*model.flow.events[read->point.value].incoming].from;
  auto& event=model.flow.events[before.value];Check(!event.definition&&event.effect==ExpressionEvaluation::kInert);
  // Small reference state: a normal numeric store establishes Number; an
  // unknown user evaluation may replace an exposed unit with any value.
  // This is a model counterexample, not an original-SSA or closure certificate.
  event.effect=ExpressionEvaluation::kRequired;
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(model.flow));
  const auto changed=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input()));
  Check(changed.expressions[f.reads[0].value]==after_callback);
  event.effect=ExpressionEvaluation::kInert;
  Check(std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input())).expressions[f.reads[0].value].IsNumber());
  // Independent two-completion counterexample: the same retained operation
  // has no normal callback but may invoke one before throwing. This model
  // graph is not a certificate for a changed canonical source tree.
  event.effect=ExpressionEvaluation::kRequired;
  event.effects=SourceEffects{analysis::LanguageEffect::kNone,analysis::LanguageEffect::kUserCode,
      analysis::ExceptionalCompletion::kMayThrow};
  Check(std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input())).expressions[f.reads[0].value].IsNumber());
  auto& completion=model.flow.edges[*model.flow.events[read->point.value].incoming].completion;
  completion=FlowCompletion::kThrow;
  Check(std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input())).expressions[f.reads[0].value]==after_callback);
  event.effects=SourceEffects{analysis::LanguageEffect::kUserCode,analysis::LanguageEffect::kNone,
      analysis::ExceptionalCompletion::kMayThrow};
  Check(std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input())).expressions[f.reads[0].value].IsNumber());
  completion=FlowCompletion::kNormal;
  Check(std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree,model.flow,live,f.Input())).expressions[f.reads[0].value]==after_callback);
}
std::pair<std::uint64_t,std::size_t> ScopedPureWriteKinds(bool reverse,bool emit=false,unsigned count=1) {
  Fixture f(count,reverse);
  for(unsigned i=1;i<f.tree.symbols.size();++i) {
    f.private_bindings[i]=0;f.tree.symbols[i].kind=BindingKind::kLocal;f.tree.symbols[i].temporary.reset();
    const auto number=std::to_string(i);auto& name=f.tree.names[f.tree.symbols[i].name.value];
    name=u"saved";name.append(number.begin(),number.end());
  }
  const SymbolId other{static_cast<unsigned>(f.tree.symbols.size())};
  const NameId name{static_cast<unsigned>(f.tree.names.size())};f.tree.names.push_back(u"other");
  f.tree.symbols.push_back({{1},name,BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}});
  const auto expression=[&](TreeExpression node,FlowValueEquation equation) {
    const ExprId id{static_cast<unsigned>(f.tree.expressions.size())};
    f.tree.expressions.push_back({std::move(node),{0}});f.equations.push_back(equation);f.order.push_back(id);return id;
  };
  const auto zero=expression(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}});
  const auto value=expression(TreeLiteral{IntegerLiteral{7}},FlowPrimitiveReference{{1}});
  const auto write=expression(AssignmentExpr{SymbolTarget{other},value},FlowExpressionValue{value});
  const StmtId declaration{static_cast<unsigned>(f.tree.statements.size())};
  f.tree.statements.push_back({DeclarationStmt{other,zero},{0}});
  const StmtId assignment{static_cast<unsigned>(f.tree.statements.size())};
  f.tree.statements.push_back({ExpressionStmt{write},{0}});
  f.tree.children.insert(f.tree.children.begin(),declaration);
  f.tree.children.insert(f.tree.children.begin()+3*count,assignment);
  const auto returned=expression(SymbolExpr{{count}},FlowBindingValue{{count}});
  const StmtId returning{static_cast<unsigned>(f.tree.statements.size())};
  f.tree.statements.push_back({ReturnStmt{returned},{0}});f.tree.children.push_back(returning);
  std::get<BlockStmt>(f.tree.statements[0].statement).child_count=f.tree.children.size();
  const auto b=f.tree.symbols.size(),e=f.tree.expressions.size(),s=f.tree.statements.size();
  f.plan.aliases.resize(b);f.plan.storage.resize(b);f.plan.read_bindings.resize(b);f.plan.literals.resize(b);f.private_bindings.resize(b,0);
  f.plan.read_sources.resize(e);f.plan.read_literals.resize(e);f.plan.replacements.resize(e);f.plan.transports.resize(e);
  f.plan.omitted.resize(s);f.plan.statements.resize(s);
  f.original.statements=s;f.original.bindings=b;f.original.input_ranges.resize(e);
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(f.tree)));
  const auto model=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input())));
  bool observable=false;
  for(const auto& d:model.flow.definitions)if(d.write==write) {
    Check(d.effect==FlowWriteEffect::kObservable);observable=true;
  }
  Check(observable);
  bool event_seen=false;
  for(const auto& event:model.flow.events)if(event.expression==write) {
    Check(event.effect==ExpressionEvaluation::kRequired&&event.effects);
    Check(!event.MayInvokeUserCode(FlowCompletion::kNormal));event_seen=true;
  }
  Check(event_seen);
  // Pure PutValue to another declarative unit must retain its observable write
  // without inventing a user callback that could replace this numeric value.
  for(unsigned i=0;i<count;++i) {
    Check(model.expressions.kinds[f.reads[i].value].IsNumber());
    Check(model.expressions.evaluations[f.results[i].value]==ExpressionEvaluation::kInert);
  }
  if(emit) {
    std::ostringstream output;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(f.tree,output,nullptr,&f.original)));
    std::cout<<nlohmann::json{{"source",output.str()},{"reverse",reverse},{"count",count},
      {"events",model.flow.events.size()},{"edges",model.flow.edges.size()},{"work",(model.flow.events.size() + model.flow.edges.size())},{"bytes",(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))}}<<'\n';
  }
  return {(model.flow.events.size() + model.flow.edges.size()),(model.flow.events.capacity() * sizeof(model.flow.events[0]) + model.flow.edges.capacity() * sizeof(model.flow.edges[0]))};
}
// Cell reachability is canonical and independent of write observability,
// entry-domain certificates and source layout. Current and candidate projections
// borrow the same unchanged owner; a different owner cannot reuse this proof.
std::pair<std::uint64_t,std::size_t> CanonicalCells(unsigned count,bool reverse) {
  Fixture f(count,reverse);
  for(unsigned i=1;i<f.tree.symbols.size();++i) {
    f.tree.symbols[i].kind=i%2?BindingKind::kLocal:BindingKind::kCatchParameter;
    f.tree.symbols[i].temporary.reset();
    if(i%3==0)f.tree.closure_captures.push_back({i});
  }
  const ExprId creation{static_cast<unsigned>(f.tree.expressions.size())};
  f.tree.expressions.push_back({FunctionExpr{{1},{0,static_cast<unsigned>(f.tree.closure_captures.size())}},{0}});
  const auto cells=AnalyzeSourceCells(f.tree);
  Check(cells.owner==&f.tree&&!cells.mapped_arguments&&cells.captures_complete);
  Check(cells.access[0]==CellVisibility::kClosed);
  for(unsigned i=1;i<f.tree.symbols.size();++i)
    Check(cells.access[i]==(i%3==0?CellVisibility::kExternal:CellVisibility::kClosed));
  Check(cells.Captured(creation).size()==f.tree.closure_captures.size());
  Check(cells.Captured({0}).empty());
  const auto run=[&]() {
    try {const auto facts=AnalyzeSourceCells(f.tree);
      Check(facts.Captured(creation).size()==f.tree.closure_captures.size());
      Check(facts.Captured({0}).empty());return std::optional<TreeStructureError>{};
    } catch(TreeStructureError error){return std::optional{error};}
  };
  Check(!run());
  return {f.tree.expressions.size(),f.tree.closure_captures.size()};
}
void CellAccessContracts(bool reverse) {
  Fixture f(1,reverse);f.private_bindings[1]=0;
  auto projection=f.Projection();
  const auto closed=AnalyzeSourceCells(f.tree);projection.cells=&closed;
  auto current=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(current.flow.bindings[1].cell_access==CellVisibility::kClosed);
  Check(current.flow.bindings[1].exposure==FlowBindingExposure::kObservable);
  Check(!current.flow.bindings[0].stable_entry); // closure proof cannot grant entry types
  f.plan.omitted[f.declarations[0].value]=1;
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(trial.flow.bindings[1].cell_access==current.flow.bindings[1].cell_access);
  Check(!trial.initialized_reads[f.reads[0].value]);
  f.plan.omitted[f.declarations[0].value]=0;
  Fixture other(1,reverse);auto wrong=other.Projection();wrong.cells=&closed;
  Check(std::get<TreeStructureError>(PrepareRecoveryProjection(other.tree,wrong,other.Input()))==TreeStructureError::kOwnership);
  f.tree.closure_captures={{1}};const auto captured=AnalyzeSourceCells(f.tree);
  projection.cells=&captured;
  f.plan.storage[1]=SymbolId{0};
  const auto shared=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(shared.flow.bindings[0].cell_access==CellVisibility::kExternal);
  Check(shared.flow.bindings[1].cell_access==CellVisibility::kExternal);
  f.tree.strictness=Strictness::kSloppy;
  Check(AnalyzeSourceCells(f.tree).access[0]==CellVisibility::kExternal);
  f.tree.callable=CallableKind::kArrow;
  Check(AnalyzeSourceCells(f.tree).access[0]==CellVisibility::kClosed);
  f.tree.callable=CallableKind::kFunction;f.tree.parameters[0].rest=true;
  Check(AnalyzeSourceCells(f.tree).access[0]==CellVisibility::kClosed);
  const SymbolId snapshot{static_cast<std::uint32_t>(f.tree.symbols.size())};
  const NameId snapshot_name{static_cast<std::uint32_t>(f.tree.names.size())};
  f.tree.names.push_back(u"$exception");
  f.tree.symbols.push_back({f.tree.symbols[1].scope, snapshot_name, BindingKind::kCompilerTemporary,
      DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kExceptionSnapshot});
  f.tree.expressions.push_back({ClassExpr{std::make_shared<ClassTree>(),{}},{0}});
  const auto incomplete=AnalyzeSourceCells(f.tree);
  Check(incomplete.access[0]==CellVisibility::kUnmodeled&&incomplete.access[1]==CellVisibility::kExternal);
  Check(!incomplete.captures_complete && incomplete.access[snapshot.value] == CellVisibility::kClosed);
  f.tree.expressions.pop_back();
  f.tree.recovery_issues.push_back({RecoveryReason::kUnsupportedControl,abc::CodeOffset{1},abc::CodeOffset{2}});
  const auto gap = AnalyzeSourceCells(f.tree);
  Check(gap.access[0] == CellVisibility::kUnmodeled && gap.access[snapshot.value] == CellVisibility::kClosed);
  f.tree.closure_captures.push_back(snapshot);
  Check(AnalyzeSourceCells(f.tree).access[snapshot.value] == CellVisibility::kExternal);
  f.tree.symbols[0].kind=BindingKind::kModule;
  Check(AnalyzeSourceCells(f.tree).access[0]==CellVisibility::kExternal);
  f.tree.recovery_issues.clear();f.tree.symbols[0].kind=BindingKind::kParameter;
  f.tree.modules.push_back({{0},{{},{0}},ModuleAccess::kReadOnly});
  Check(AnalyzeSourceCells(f.tree).access[0]==CellVisibility::kExternal);
}
void SourceEffectPhases() {
  using L=analysis::LanguageEffect;
  const std::array unknown{analysis::ValueKinds::Language()};
  const std::array primitive{analysis::ValueKinds::Number()};
  for(const auto resources:{ResourceFailureScope::kObservable,ResourceFailureScope::kExcluded}) {
    const auto receiver=NormalPropertyReceiverEffects({0},unknown,resources);
    Check(receiver.Evaluation()==ExpressionEvaluation::kRequired);
    Check(!HasLanguageEffect(receiver.normal,L::kUserCode)&&!HasLanguageEffect(receiver.before_throw,L::kUserCode));
    const auto key=NormalPropertyKeyEffects(ComputedKey{{0}},unknown,resources);
    Check(HasLanguageEffect(key.normal,L::kUserCode)&&HasLanguageEffect(key.before_throw,L::kUserCode));
    const auto allocation=NormalValueEffects(EmptyObjectExpr{},unknown,resources);
    Check(allocation.Evaluation()==ExpressionEvaluation::kRequired&&!HasLanguageEffect(allocation.normal,L::kUserCode));
    Check((allocation.Ordering()==ExpressionEvaluation::kRequired)==(resources==ResourceFailureScope::kObservable));
    Check((allocation.exceptional==analysis::ExceptionalCompletion::kMayThrow)==(resources==ResourceFailureScope::kObservable));
    const auto negate=NormalValueEffects(UnaryExpr{TreeUnary::kNegate,{0}},primitive,resources);
    Check(negate.Evaluation()==ExpressionEvaluation::kInert);
    const auto hooks=NormalValueEffects(UnaryExpr{TreeUnary::kNegate,{0}},unknown,resources);
    Check(HasLanguageEffect(hooks.normal,L::kUserCode)&&HasLanguageEffect(hooks.before_throw,L::kUserCode));
    const auto store=NormalValueEffects(AssignmentExpr{SymbolTarget{{0}},{0}},unknown,resources);
    Check(store.Evaluation()==ExpressionEvaluation::kRequired&&!HasLanguageEffect(store.normal,L::kUserCode));
    const auto put=NormalValueEffects(AssignmentExpr{MemberTarget{{0},ComputedKey{{0}}},{0}},unknown,resources);
    Check(HasLanguageEffect(put.normal,L::kUserCode)&&HasLanguageEffect(put.before_throw,L::kUserCode));
    const auto key_number=NormalPropertyKeyEffects(ComputedKey{{0}},primitive,resources);
    Check(!HasLanguageEffect(key_number.normal,L::kUserCode));
    Check((key_number.Evaluation()==ExpressionEvaluation::kInert)==(resources==ResourceFailureScope::kExcluded));
  }
}
void ActivationSource(unsigned copies,bool split,bool emit) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};tree.origins={OriginalSite{{0},{0}}};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}},{ScopeKind::kBlock,ScopeId{2}},
      {ScopeKind::kBlock,ScopeId{3}},{ScopeKind::kCatch,ScopeId{3}},
      {ScopeKind::kBlock,ScopeId{2}}};
  tree.names={u"input",u"error",u"local"};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
      {{5},{1},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}},
      {{5},{2},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  tree.parameters={{{0},{},false}};
  const auto expr=[&](TreeExpression node){ExprId id{static_cast<unsigned>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;};
  const auto stmt=[&](TreeStatement node){StmtId id{static_cast<unsigned>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;};
  const auto block=[&](ScopeId scope,const std::vector<StmtId>& children) {
    const auto first=tree.children.size();tree.children.insert(tree.children.end(),children.begin(),children.end());
    return stmt(BlockStmt{scope,static_cast<unsigned>(first),static_cast<unsigned>(children.size())});
  };
  const auto root=stmt(BlockStmt{}),loop=stmt(LoopStmt{});
  const auto call=[&](SymbolId callee){return expr(CallExpr{expr(SymbolExpr{callee}),{0,0},CallReference::kValue});};
  const auto condition=call({0});const auto attempt=block({4},{stmt(ExpressionStmt{call({0})})});
  std::vector<StmtId> handler{stmt(DeclarationStmt{{2},{}})};SymbolId callee{0};
  for(unsigned i=0;i<copies;++i) {
    const SymbolId copied{static_cast<unsigned>(tree.symbols.size())};
    const NameId name{static_cast<unsigned>(tree.names.size())};tree.names.push_back(u"copy"+std::u16string(i+1,u'x'));
    tree.symbols.push_back({{5},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});
    handler.push_back(stmt(DeclarationStmt{copied,expr(SymbolExpr{callee})}));callee=copied;
  }
  const auto error=expr(SymbolExpr{{1}}),local=expr(SymbolExpr{{2}});
  tree.arguments={error,local};
  handler.push_back(stmt(ExpressionStmt{expr(CallExpr{expr(SymbolExpr{callee}),{0,2},CallReference::kValue})}));
  const auto caught=block({5},handler);
  auto iteration=block({3},{stmt(TryStmt{attempt,CatchClause{{1},caught},{}})});
  if(split) {
    const ScopeId enclosing{static_cast<unsigned>(tree.scopes.size())};
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});tree.scopes[3].parent=enclosing;
    iteration=block(enclosing,{iteration});
  }
  const auto stopped=block({6},{stmt(BreakStmt{loop,{}})});
  const auto choose=stmt(IfStmt{condition,iteration,stopped});
  std::get<LoopStmt>(tree.statements[loop.value].statement).body=block({2},{choose});
  const auto first=tree.children.size();tree.children.push_back(loop);
  std::get<BlockStmt>(tree.statements[root.value].statement)={{1},static_cast<unsigned>(first),1};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output)));
  if(emit)std::cout<<nlohmann::json{{"copies",copies},{"split",split},{"source",output.str()}}<<'\n';
}

void CheckCarriedRecovery() {
  using namespace analysis;
  using Role = OriginalCarriedAccessKind;
  Fixture fixture(0, false);
  auto& tree = fixture.tree;
  auto& original = fixture.original;
  tree.identity.contract = SourceContract::kLanguageSourceV10;
  original.identity = tree.identity;
  tree.origins.push_back(OriginalSite{{1}, {1}});
  tree.names.insert(tree.names.end(), {u"privateState", u"0", u"other"});
  tree.texts.push_back(u"originalName");
  const SymbolId state{1};
  const NameId payload_key{2};
  tree.capture_scope = ScopeId{2};
  tree.scopes.push_back({ScopeKind::kCaptures, {}});
  tree.scopes[tree.parameter_scope.value].parent = tree.capture_scope;
  tree.symbols.push_back({*tree.capture_scope, {1}, BindingKind::kCapture,
                          DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
  const auto emit = [&](TreeExpression node, TreeOriginId origin) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(node), origin});
    return id;
  };
  const auto read = EmitCarriedSlotGuardedRead({state, payload_key}, {0}, {0}, {1}, {1}, emit);
  tree.origins.push_back(OriginalSite{{2}, {2}});
  const auto value = emit(TreeLiteral{UndefinedLiteral{}}, {2});
  const auto add_property = [&](DataProperty property) {
    const PropertyId id{static_cast<std::uint32_t>(tree.properties.size())};
    tree.properties.push_back(std::move(property));
    return id;
  };
  const auto write = EmitCarriedSlotStore({state, payload_key}, value, {2},
      CarriedStoreResult::kDiscarded, emit, add_property);
  tree.statements.push_back({ExpressionStmt{read}, {1}});
  tree.statements.push_back({ExpressionStmt{write}, {2}});
  tree.children = {{1}, {2}};
  std::get<BlockStmt>(tree.statements.front().statement).child_count = 2;
  const auto& choice = std::get<ConditionalExpr>(tree.expressions[read.value].expression);
  const auto sample = std::get<BinaryExpr>(tree.expressions[choice.condition.value].expression).left;
  const auto name = std::make_shared<const NamedTdzConstant>(
      NamedTdzConstant{{0}, {0}, std::make_shared<const std::u16string>(u"originalName")});
  original.origins = {{{0}, {0}, {}}, {{1}, {1}, {}}, {{2}, {2}, {}}};
  original.statements = tree.statements.size();
  original.bindings = tree.symbols.size();
  original.input_ranges.resize(tree.expressions.size());
  original.operations.resize(3);
  for (std::uint32_t op = 0; op < original.operations.size(); ++op) {
    auto& operation = original.operations[op];
    operation.origin = {op};
    operation.expression = read;
    operation.life = ValueLife::kLive;
  }
  auto& load = original.operations[0];
  load.normal = LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalRead;
  load.exceptional = ExceptionalCompletion::kImpossible;
  load.result = ValueId{0};
  load.result_expression = read;
  original.values.push_back({OpResult{{0}, WorkBlockId{1}}, ValueKinds::Language(), {}});
  auto& guard = original.operations[1];
  guard.block = {2};
  guard.normal = guard.before_throw = LanguageEffect::kGuard;
  guard.exceptional = ExceptionalCompletion::kMayThrow;
  guard.use_count = 1;
  original.uses.emplace_back(OperandUse{OpId{1}, OperandRole::kGuardValue, ReadPurpose::kOperand, ValueId{0}});
  auto& store = original.operations[2];
  store.block = {4};
  store.expression = write;
  store.write = write;
  store.normal = LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalWrite;
  store.exceptional = ExceptionalCompletion::kImpossible;
  for (std::uint32_t i = 0; i < 6; ++i) {
    original.phases.push_back({{i}, {i / 2}, i % 2 ? ExceptionPhase::kCommit :
                    ExceptionPhase::kBefore, OpId{i / 2}});
  }
  original.exceptional_exits.push_back({{1}, {1}, LanguageEffect::kGuard, {}});
  original.cells = OriginalCells{{{{CapturedDepth{0}, {0}}, state, *tree.capture_scope, {}, {}}},
                                 {OriginalCellReference{{0}, CellAccessKind::kLoad, sample}, {},
                                  OriginalCellReference{{0}, CellAccessKind::kStore, write}}};
  original.carried_accesses = {OriginalCarriedAccess{Role::kLoad, {0}, read, state, {}, {}},
                              OriginalCarriedAccess{Role::kGuard, {0}, read, state, OpId{0}, name},
                              OriginalCarriedAccess{Role::kStore, {0}, write, state, {}, {}}};
  original.action_regions = {{read, {0}, {1}, {0}, state, WorkBlockId{3}, OriginalReadKind::kCarriedCapture}};
  original.action_region_members = {OriginalActionRegionId{0}, OriginalActionRegionId{0}, {}};
  auto& plan = fixture.plan;
  plan.aliases.resize(tree.symbols.size());
  plan.storage.resize(tree.symbols.size());
  plan.literals.resize(tree.symbols.size());
  plan.read_bindings.resize(tree.symbols.size());
  plan.omitted.resize(tree.statements.size());
  plan.statements.resize(tree.statements.size());
  plan.replacements.resize(tree.expressions.size());
  plan.read_sources.resize(tree.expressions.size());
  plan.read_literals.resize(tree.expressions.size());
  plan.transports.resize(tree.expressions.size());
  fixture.private_bindings.resize(tree.symbols.size());
  const std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(), ExpressionEvaluation::kRequired);
  const std::vector<std::uint8_t> stores(tree.expressions.size());
  const auto build = [&]() {
    auto input = fixture.Projection();
    input.evaluations = evaluations;
    input.normal_stores = stores;
    return BuildRecoveryFlow(tree, input);
  };
  const auto tested = build();
  Check(std::holds_alternative<RecoveryFlow>(tested));
  const auto& flow = std::get<RecoveryFlow>(tested);
  Check(flow.original_regions[0] && flow.original_exceptions[0]);
  const auto* route = std::get_if<FlowOriginalException>(&*flow.original_exceptions[0]);
  Check(route && route->before == flow.actions[choice.consequent.value]->before &&
        route->thrown == flow.terminal);
  Check(flow.original_regions[0]->before == flow.actions[sample.value]->before);
  Check(flow.properties.empty());
  Check(flow.original_actions[2] && flow.original_actions[2]->normal);
  std::size_t writes = 0;
  for (const auto& event : flow.events) {
    if (!event.effects) continue;
    if (event.carried_intrinsic && HasLanguageEffect(event.effects->normal, LanguageEffect::kLexicalWrite)) {
      Check(event.definition.has_value() && event.effects->exceptional == ExceptionalCompletion::kImpossible);
      ++writes;
    }
    Check(!HasLanguageEffect(event.effects->normal, LanguageEffect::kUserCode) &&
          !HasLanguageEffect(event.effects->normal, LanguageEffect::kHeapRead) &&
          !HasLanguageEffect(event.effects->normal, LanguageEffect::kAllocation));
  }
  Check(writes == 1);
  auto& member = std::get<MemberExpr>(tree.expressions[choice.alternate.value].expression);
  member.key = NameId{3};
  Check(std::get<TreeStructureError>(build()) == TreeStructureError::kOwnership);
  member.key = payload_key;
  auto& wrong_origin = tree.expressions[choice.consequent.value].origin;
  wrong_origin = {0};
  Check(std::get<TreeStructureError>(build()) == TreeStructureError::kOwnership);
  wrong_origin = {1};
  plan.read_sources[sample.value] = SymbolId{0};
  const auto trial = build();
  Check(std::holds_alternative<RecoveryFlow>(trial));
  const auto& projected = std::get<RecoveryFlow>(trial);
  Check(!projected.original_regions[0] && !projected.original_exceptions[0] && !projected.properties.empty());
}

void RetainedRecoverySubtrees() {
  for (const bool reverse : {false, true}) {
    Fixture fixture(5, reverse);
    const auto& tree = fixture.tree;
    RecoveryFlow flow;
    flow.events.resize(3);
    flow.definitions.resize(1);
    flow.events[0].definition = FlowDefinitionId{0};
    flow.definitions[0].write = fixture.stores[1];
    flow.events[1].expression = fixture.reads[2];
    flow.events[2].expression = fixture.reads[3];
    flow.stage_boundaries = {{FlowPoint{0}, fixture.values[0], FlowStageBoundaryKind::kStage}};
    flow.result_stage_boundaries = {{FlowPoint{1}, FlowPoint{2}, false, true}};
    flow.original_evaluation_demand.resize(tree.expressions.size());
    flow.original_evaluation_demand[fixture.reads[4].value] = 1;
    auto input = fixture.Input();
    const auto order = CanonicalRecoveryOrder::Verify(tree, input.postorder);
    Check(order.has_value());
    input.canonical_order = &*order;
    const auto current = IndexRetainedRecoverySubtrees(tree, input, flow);
    Check(current[fixture.values[0].value] && current[fixture.stores[0].value]);
    Check(!current[fixture.values[1].value] && current[fixture.stores[1].value]);
    Check(!current[fixture.reads[0].value] && !current[fixture.results[1].value]);
    for (const auto i : {2U, 3U, 4U}) Check(current[fixture.results[i].value]);

    // Replacing an earlier expression with a later source subtree uses the
    // current dependency order. A primitive transport executes no subtree.
    fixture.plan.replacements[fixture.values[2].value] = fixture.results[4];
    Check(!order->For(tree, input));
    const auto replaced = IndexRetainedRecoverySubtrees(tree, input, flow);
    Check(replaced[fixture.values[2].value] && replaced[fixture.stores[2].value]);
    fixture.plan.transports[fixture.values[2].value] = ExpressionTransport{fixture.results[4], PrimitiveId{0}};
    const auto transported = IndexRetainedRecoverySubtrees(tree, input, flow);
    Check(!transported[fixture.values[2].value] && !transported[fixture.stores[2].value]);
    Check(transported[fixture.results[4].value]);
  }
}
}  // namespace
int main(int argc,char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--initialized-capture") {
    InitializedCaptureReference();
    return 0;
  }
  if (argc == 1) InitializedCaptureReference();
  YieldRelayProjection();
  RetainedRecoverySubtrees();
  if (argc == 2 && std::string_view(argv[1]) == "--stage-retention") return 0;
  CallbackTransport();
  manager_test::CheckLifetime();
  manager_test::CheckProjectionQueries();
  manager_test::CheckCompetingDefinitions();
  manager_test::CheckSolvedReachability();
  manager_test::CheckTransitiveQueries();
  manager_test::CheckEffectInvalidation();
  SharedActionsKeepSeparatePaths();
  IncrementalJoinRetraction();
  MixedJoinTransitions();
  GroundedForwarding();
  CanonicalBoundaries();
  SharedPhysicalPredecessors();
  CheckCarriedRecovery();
  for(bool reverse:{false,true})for(bool changed:{false,true})for(auto edit:{RawClosureEdit::kNone,RawClosureEdit::kUnknownRead,RawClosureEdit::kChangedThrowPath})
    RawProjectionClosure(changed,edit,reverse,1,true);
  if(argc==2&&std::string_view(argv[1])=="--resource-failures")return 0;
  OriginalCellReferences(false);OriginalCellReferences(true);
  if(argc==2&&std::string_view(argv[1])=="--cell-references")return 0;
  if(argc==2&&std::string_view(argv[1])=="--control-phases") {
    Check(PureControlPhases(false)==PureControlPhases(true));return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--control-paths") {
    for(unsigned form=0;form<10;++form)for(bool original:{false,true})for(bool reverse:{false,true})for(bool split:{false,true})
      ControlCompletions(form,reverse,split,0,original,true);
    for(unsigned form:{4U,5U})for(bool reverse:{false,true})ControlCompletions(form,reverse,false,1,false,true);
    for(unsigned copies:{200U,201U,400U,800U})for(bool reverse:{false,true})
      ControlCompletions(0,reverse,false,copies,false,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--closure-raw") {
    ValueKindIntersection();RawConditionalClosure(false);RawConditionalClosure(true);
    for(bool reverse:{false,true})for(bool changed:{false,true})for(auto edit:{RawClosureEdit::kNone,RawClosureEdit::kUnknownRead,RawClosureEdit::kChangedThrowPath})RawProjectionClosure(changed,edit,reverse);
    for(bool reverse:{false,true}) {
      std::pair<std::uint64_t,std::size_t> prior{};
      for(unsigned count:{200U,201U,400U,800U}) {
        const auto cost=RawProjectionClosure(true,RawClosureEdit::kNone,reverse,count);
        if(prior.first){Check(cost.first<prior.first*3);Check(cost.second<prior.second*3);}prior=cost;
        std::cout<<"raw closure count="<<count<<" reverse="<<reverse<<" work="<<cost.first<<" bytes="<<cost.second<<'\n';
      }
    }
    return 0;
  }

  if(argc==2&&std::string_view(argv[1])=="--closure-init") {
    for(bool original:{false,true})for(bool reverse:{false,true})for(bool known:{false,true})ProjectionClosure(1,known,reverse,false,true,original);
    return 0;
  }

  if(argc==2&&std::string_view(argv[1])=="--closure") {
    for(bool reverse:{false,true})for(bool known:{false,true}) {
      for(unsigned depth:{1U,4U})ProjectionClosure(depth,known,reverse);
      std::pair<std::uint64_t,std::size_t> prior{};
      for(unsigned depth:{200U,201U,400U,800U}) {
        const auto cost=ProjectionClosure(depth,known,reverse);
        if(prior.first){Check(cost.first<prior.first*3);Check(cost.second<prior.second*3);}
        std::cout<<"closure depth="<<depth<<" known="<<known<<" reverse="<<reverse<<" work="<<cost.first<<" bytes="<<cost.second<<'\n';
        prior=cost;
      }
    }
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--closure-source") {
    for(bool original:{false,true})for(bool reverse:{false,true})for(bool known:{false,true})for(unsigned depth:{1U,4U})ProjectionClosure(depth,known,reverse,true,false,original);
    return 0;
  }

  if(argc==2&&std::string_view(argv[1])=="--publication") {
    for(bool before:{false,true})for(bool reverse:{false,true})for(unsigned count:{0U,1U,200U,201U,400U,800U})JointProjectionSource(reverse,count,before,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--read-phases") {
    for(bool reverse:{false,true})for(bool early:{false,true})ReadPhaseInitialization(reverse,early,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--updates") {
    for(bool reverse:{false,true})for(bool early:{false,true})ReadPhaseInitialization(reverse,early);
    for(bool reverse:{false,true})for(bool unknown:{false,true})CapturedEffectClosure(reverse,unknown);
    for(bool caught:{false,true})for(bool reverse:{false,true})for(bool numeric:{false,true})for(bool increment:{false,true})for(bool prefix:{false,true})UpdateSource(reverse,numeric,increment,prefix,true,caught);
    return 0;
  }
  for(bool reverse:{false,true})for(bool early:{false,true})ReadPhaseInitialization(reverse,early);
  for(bool reverse:{false,true})for(unsigned form=0;form<4;++form)CapturedNumericKinds(reverse,form);
  if(argc==2&&std::string_view(argv[1])=="--unit-source") {
    for(bool update:{false,true})for(bool captured:{false,true})for(bool reverse:{false,true})for(unsigned count:{0U,1U,200U,201U,400U,800U})CurrentUnitSource(captured,count,reverse,true,update);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--unit-kinds") {
    UnitCapabilityContract();
    for(unsigned form=0;form<10;++form)for(bool loop:{false,true})for(bool reverse:{false,true})CurrentUnitKinds(reverse,loop,form);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--effects") {
    for(bool reverse:{false,true})ScopedPureWriteKinds(reverse,true);
    return 0;
  }
  for(bool reverse:{false,true}){CandidatePlan(reverse);CandidateDeclarations(reverse);SnapshotPlan(reverse,false);SnapshotPlan(reverse,true);SnapshotPlan(reverse,false,true);}
  for(bool reverse:{false,true})for(bool nested:{false,true})for(bool free:{false,true})SnapshotRestoration(1,reverse,nested,free);
  for(bool reverse:{false,true})SnapshotRestoration(1,reverse,false,false,true);
  if(argc==2&&std::string_view(argv[1])=="--snapshot-plan") {
    std::uint64_t previous=0,previous_projection=0;
    for(unsigned count:{200U,201U,400U,800U}) {
      const auto [work,bytes]=SnapshotRestoration(count,false,false,false);
      Check(!previous||work<previous*3);previous=work;
      SnapshotRestoration(count,true,false,true);
      const auto [projection_work,projection_bytes]=SnapshotBatch(count,false);SnapshotBatch(count,true);
      Check(!previous_projection||projection_work<previous_projection*3);previous_projection=projection_work;
      std::cout<<"snapshot retirement count="<<count<<" work="<<work<<" bytes="<<bytes<<" projection_work="<<projection_work<<" projection_bytes="<<projection_bytes<<'\n';
    }
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--candidate-plan")return 0;
  if(argc==2&&std::string_view(argv[1])=="--captured-kinds"){CapturedKinds(false);CapturedKinds(true);return 0;}
  if(argc==2&&std::string_view(argv[1])=="--projected-lifetime") {
    for(unsigned form=0;form<4;++form)for(unsigned copies:{0U,1U,200U,201U,400U,800U})for(bool split:{false,true})ScopeExitSource(form,copies,split,true,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--scope-exits") {
    for(unsigned form=0;form<4;++form)for(unsigned copies:{0U,1U,200U,201U})for(bool split:{false,true})ScopeExitSource(form,copies,split,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--activation") {
    for(unsigned copies:{0U,1U,200U,201U})for(bool split:{false,true})ActivationSource(copies,split,true);
    return 0;
  }
  if(argc==2&&std::string_view(argv[1])=="--source") {
    for(unsigned form=0;form<4;++form)for(bool reverse:{false,true})CompletionTypes(form,reverse,true);
    return 0;
  }
  for(unsigned form=0;form<4;++form){ScopeExitSource(form,0,false,false);ScopeExitSource(form,0,false,false,true);}
  for(unsigned form=0;form<10;++form)for(bool original:{false,true})for(bool reverse:{false,true})for(bool split:{false,true})
    ControlCompletions(form,reverse,split,0,original);
  for(unsigned form:{4U,5U})for(bool reverse:{false,true})ControlCompletions(form,reverse,false,1,false);
  std::pair<std::uint64_t,std::size_t> control_cost{};
  for(unsigned copies:{200U,201U,400U,800U}) {
    const auto cost=ControlCompletions(0,false,false,copies,false);Check(cost==ControlCompletions(0,true,false,copies,false));
    if(control_cost.first){const double ratio=copies==201?1.1:2.5;Check(cost.first<control_cost.first*ratio);Check(cost.second<control_cost.second*ratio);}
    control_cost=cost;std::cout<<"control copies="<<copies<<" work="<<cost.first<<" bytes="<<cost.second<<'\n';
  }
  FixedRecoveryInputs();
  SharedSourceScopeLayout();
  PackedLiveness();
  CheckPhaseArena();
  SuspendedDefinitionContributions();
  IncrementalCandidates();
  ReadFrontierWithdrawal();
  ReuseKindScratch();
  SparseStateScaling();
  // The exceptional chain stays unreachable under either event numbering.
  for(bool reverse:{false,true})for(unsigned hops:{1U,4U,200U,201U,400U,800U})
    SparseCompletionGuard(reverse,hops);
  CapturedKinds(false);CapturedKinds(true);ActivationKinds(false);ActivationKinds(true);
  for(const auto visibility:{CellVisibility::kClosed,CellVisibility::kExternal,CellVisibility::kUnmodeled})
    for(bool reverse:{false,true})ScopedExposedKinds(reverse,visibility);
  ScopedPureWriteKinds(false);ScopedPureWriteKinds(true);
  SourceEffectPhases();
  CellAccessContracts(false);CellAccessContracts(true);
  std::pair<std::uint64_t,std::size_t> cells_previous;
  CanonicalCells(1,false);CanonicalCells(1,true);
  for(unsigned count:{200U,201U,400U,800U})for(bool reverse:{false,true}) {
    const auto measured=CanonicalCells(count,reverse);
    if(!reverse) {
      Check(!cells_previous.first||measured.first<cells_previous.first*3);
      Check(!cells_previous.second||measured.second<cells_previous.second*3);
      cells_previous=measured;
      std::cout<<"canonical cells count="<<count<<" work="<<measured.first<<" bytes="<<measured.second<<'\n';
    }
  }
  std::uint64_t effects_work=0;std::size_t effects_bytes=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    const auto [work,bytes]=ScopedPureWriteKinds(false,false,count);ScopedPureWriteKinds(true,false,count);
    Check(!effects_work||work<effects_work*3);Check(!effects_bytes||bytes<effects_bytes*3);
    effects_work=work;effects_bytes=bytes;
    std::cout<<"completion effects count="<<count<<" work="<<work<<" bytes="<<bytes<<'\n';
  }
  ActivationSource(0,false,false);ActivationSource(1,true,false);
  for(bool before:{false,true})for(bool reverse:{false,true}) {
    std::pair<std::uint64_t,std::size_t> previous;
    for(unsigned count:{0U,1U,200U,201U,400U,800U}) {
      const auto current=JointProjectionSource(reverse,count,before,false);
      if (count >= 200) Check(current.first > 0 && current.second > 0);
      if (count >= 201) {
        Check(current.first < previous.first * 3);
        Check(current.second < previous.second * 3);
      }
      previous=current;
    }
  }
  for(bool reverse:{false,true})for(bool known:{false,true}) {
    for(unsigned depth:{1U,4U})ProjectionClosure(depth,known,reverse);
    std::pair<std::uint64_t,std::size_t> prior{};
    for(unsigned depth:{200U,201U,400U,800U}) {
      const auto cost=ProjectionClosure(depth,known,reverse);
      if(prior.first){Check(cost.first<prior.first*3);Check(cost.second<prior.second*3);}prior=cost;
    }
  }
  for(bool original:{false,true})for(bool reverse:{false,true})for(bool known:{false,true}) {
    ProjectionClosure(1,known,reverse,false,true,original);
    if(!original)for(unsigned depth:{1U,4U,200U,201U,400U,800U})ProjectionClosure(depth,known,reverse,false,false,original);
  }
  ValueKindIntersection();RawConditionalClosure(false);RawConditionalClosure(true);
  for(bool reverse:{false,true})for(bool changed:{false,true})for(auto edit:{RawClosureEdit::kNone,RawClosureEdit::kUnknownRead,RawClosureEdit::kChangedThrowPath})RawProjectionClosure(changed,edit,reverse);
  for(bool reverse:{false,true}) {
    std::pair<std::uint64_t,std::size_t> prior{};
    for(unsigned count:{200U,201U,400U,800U}) {
      const auto cost=RawProjectionClosure(true,RawClosureEdit::kNone,reverse,count);
      if(prior.first){Check(cost.first<prior.first*3);Check(cost.second<prior.second*3);}prior=cost;
    }
  }
  Check(PureControlPhases(false)==PureControlPhases(true));
  OriginalControlKinds(false);OriginalControlKinds(true);
  for(bool reverse:{false,true})for(unsigned copies:{1U,4U,200U,201U}) {
    const auto measured=OriginalControlKinds(reverse,1,copies);
    std::cout<<"control ready copies="<<copies<<" reverse="<<reverse<<" work="<<measured.first<<" bytes="<<measured.second<<'\n';
  }
  for(bool reverse:{false,true}) {
    std::pair<std::uint64_t,std::size_t> previous{};
    for(unsigned count:{200U,201U,400U,800U}) {
      const auto measured=OriginalControlKinds(reverse,count);
      Check(!previous.first||measured.first<previous.first*3);Check(!previous.second||measured.second<previous.second*3);
      previous=measured;
      std::cout<<"original controls count="<<count<<" reverse="<<reverse<<" work="<<measured.first<<" bytes="<<measured.second<<'\n';
    }
  }
  OriginalIntrinsicEffects(false);OriginalIntrinsicEffects(true);
  for(bool reverse:{false,true})for(bool unknown:{false,true})CapturedEffectClosure(reverse,unknown);
  for(bool reverse:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{200U,201U,400U,800U}) {
      const auto work=CapturedInputCosts(count,reverse);
      if(previous)Check(work<previous*3);previous=work;
    }
  }
  for(bool caught:{false,true})for(bool reverse:{false,true})for(bool numeric:{false,true})for(bool increment:{false,true})for(bool prefix:{false,true})UpdateSource(reverse,numeric,increment,prefix,false,caught);
  Case(false);Case(true);ChangedDefinition(false);ChangedDefinition(true);
  OriginalEntries(false);OriginalEntries(true);RestEntryKinds(false);RestEntryKinds(true);UnitCapabilityContract();
  for(unsigned form=0;form<10;++form)for(bool loop:{false,true})for(bool reverse:{false,true})CurrentUnitKinds(reverse,loop,form);
  for(unsigned seed=0;seed<512;++seed)for(bool reverse:{false,true})KindOracle(seed,reverse);
  for(unsigned form=0;form<4;++form)for(bool reverse:{false,true})CompletionTypes(form,reverse,false);
  std::uint64_t work=0;std::size_t bytes=0;
  std::pair<std::uint64_t,std::size_t> previous;
  for(auto count:{200u,201u,400u,800u}) {
    const auto candidate=CandidateDeclarations(true,count);
    if(previous.first){Check(candidate.first<previous.first*3);Check(candidate.second<previous.second*3);}previous=candidate;
    Fixture f(count,true);const auto result=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
    work=result.flow.events.size()+result.flow.edges.size();bytes=result.flow.events.capacity()*sizeof(result.flow.events[0])+result.flow.edges.capacity()*sizeof(result.flow.edges[0]);
  }
}
