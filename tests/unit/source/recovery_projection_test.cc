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
#include <initializer_list>
#include <source_location>
#include <memory>
#include <memory_resource>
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
    const BindingPaths paths(flow, actions, states.Reachable());
    Check(states.HasCanonicalLayout());
    for (std::size_t i = 0; i < states.states.size(); ++i)
      Check(states.CanonicalPoint(i) == paths.Source(states.states[i], true).point);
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
void SharedSpellingOrder() {
  RecoveryFlow flow;
  flow.bindings.resize(4);
  flow.bindings[0].scope = OriginalBindingScope{SourceRegionId{0}};
  flow.bindings[1].scope = ProjectedBindingScope{SourceRegionId{1}};
  flow.bindings[2].scope = EnclosingBindingScope{};
  flow.bindings[3].scope = UnmodeledBindingScope{};
  flow.source_spellings = {{2}, {0}, {3}, {1}};
  flow.source_regions = {{{1}, {9}}, {{3}, {5}}};
  auto layout = std::make_shared<SourceScopeLayout>();
  layout->regions = flow.source_regions;
  layout->spellings = flow.source_spellings;
  layout->spelling_owners = {{1}, {3}, {0}, {2}};
  using Presence = SourceBindingPresence;
  std::array<Presence, 4> presence{};
  SourceNameIndex recycled;
  recycled.scope_peer.resize(4, SymbolId{1});
  recycled.enclosing.resize(4, SymbolId{1});
  recycled.precision.resize(4, SourceNameResolution::kAmbiguous);
  for (unsigned mask = 0; mask < 16; ++mask) {
    for (unsigned i = 0; i < 4; ++i)
      presence[i] = mask & (1U << i) ? Presence::kRetained : Presence::kElided;
    flow.bindings[1].scope = ProjectedBindingScope{SourceRegionId{mask % 2}};
    flow.source_scope_layout.reset();
    const auto cold = std::get<SourceNameFacts>(AnalyzeSourceNames(flow, presence, {}));
    flow.source_scope_layout = layout;
    auto current = std::get<SourceNameFacts>(AnalyzeSourceNames(flow, presence, {}, std::move(recycled)));
    const auto& a = cold.index;
    const auto& b = current.index;
    Check(a.precision == b.precision && b.scope_peer.empty() && b.enclosing.empty());
    Check(current.shadows.empty() && a.ranges.size() == b.ranges.size());
    for (std::size_t i = 0; i < a.ranges.size(); ++i) {
      const auto& x = a.ranges[i];
      const auto& y = b.ranges[i];
      Check(x.binding == y.binding && x.spelling == y.spelling &&
            x.region.first == y.region.first && x.region.last == y.region.last);
    }
    recycled = std::move(current.index);
  }

  // An elided declaration must still have valid input provenance.
  presence[0] = Presence::kElided;
  flow.bindings[0].scope = ProjectedBindingScope{SourceRegionId{2}};
  Check(std::get<TreeStructureError>(AnalyzeSourceNames(flow, presence, {})) == TreeStructureError::kOwnership);
  flow.bindings[0].scope = ProjectedBindingScope{SourceRegionId{1}};
  presence[0] = Presence::kRetained;
  // A stale inverse must not hide coincident local declarations.
  auto changed = std::make_shared<SourceScopeLayout>(*layout);
  changed->spellings[0] = changed->spellings[1];
  flow.source_scope_layout = changed;
  const auto overlap = std::get<SourceNameFacts>(AnalyzeSourceNames(flow, presence, {}));
  Check(overlap.index.precision[0] == SourceNameResolution::kAmbiguous);
  Check(!overlap.index.scope_peer.empty());

  auto& index = flow.source_names.emplace(std::move(recycled));
  const auto* ranges = index.ranges.data();
  flow.binding_presence.assign(presence.begin(), presence.end());
  const auto* retained = flow.binding_presence.data();
  FlowKindScratch scratch;
  scratch.graph.Retire(flow);
  RecoveryFlow fresh;
  scratch.graph.Supply(fresh);
  Check(!flow.source_names && fresh.source_names && fresh.source_names->ranges.empty() &&
        fresh.source_names->precision.empty() && fresh.binding_presence.empty());
  fresh.source_scope_layout = layout;
  fresh.bindings.resize(4);
  for (auto& binding : fresh.bindings) {
    binding.kind = BindingKind::kParameter;
    binding.scope = EnclosingBindingScope{};
  }
  auto names = std::get<FlowBindingNames>(AnalyzeFlowBindingNames(fresh, {},
      {std::move(fresh.binding_presence), {}, std::move(fresh.source_names)}));
  Check(names.index && names.index->ranges.data() == ranges && names.index->ranges.size() == 4);
  Check(names.presence.data() == retained && names.presence.size() == 4);
  RecoveryFlow legacy;
  auto empty = std::get<FlowBindingNames>(AnalyzeFlowBindingNames(legacy, {}, std::move(names)));
  Check(!empty.index && empty.presence.empty() && empty.shadows.empty());
}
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
  FlowKindScratch schedule;
  const auto check_order = [&](const RecoveryExpressionInput& candidate, bool borrowed) {
    auto standalone = candidate;
    standalone.canonical_order = nullptr;
    ProjectionEquations outer(fixture.tree, candidate, schedule);
    const auto result = outer.Order();
    Check((result.data() == candidate.postorder.data()) == borrowed);
    const std::vector<ExprId> expected(result.begin(), result.end());
    {
      ProjectionEquations nested(fixture.tree, standalone, schedule);
      const auto independent = nested.Order();
      Check(independent.data() != result.data());
      Check(std::ranges::equal(result, independent));
      Check(outer.Order().data() == result.data());
    }
    Check(std::ranges::equal(expected, outer.Order()));
  };
  check_order(input, true);
  const auto reused = PrepareRecoveryProjection(fixture.tree, projection, input);
  fixture.plan.replacements[fixture.reads.front().value] = fixture.values.front();
  Check(canonical->For(fixture.tree, input).has_value());
  check_order(input, true);
  fixture.plan.replacements[fixture.reads.front().value].reset();
  // A forward replacement updates the order. A cycle must still be refused.
  const auto early = fixture.values.front();
  const auto later = fixture.reads.back();
  fixture.plan.replacements[early.value] = later;
  Check(!canonical->For(fixture.tree, input).has_value());
  check_order(input, false);
  // An effective transport masks a forward replacement completely.
  fixture.plan.transports[early.value] = ExpressionTransport{later, PrimitiveId{0}};
  check_order(input, true);
  fixture.plan.transports[early.value].reset();
  // The replacement now reaches an expression and its child outside
  // the original postorder. Neither has an indexed syntax row.
  {
    auto partial = input;
    partial.postorder = input.postorder.first(fixture.order.size() - 2);
    const auto prefix = CanonicalRecoveryOrder::Verify(fixture.tree, partial.postorder);
    Check(prefix.has_value());
    partial.canonical_order = &*prefix;
    fixture.plan.replacements[early.value] = fixture.results.back();
    check_order(partial, false);
    fixture.plan.replacements[early.value] = later;
  }
  const auto updated = canonical->Update(fixture.tree, input);
  Check(std::ranges::find(updated, later) < std::ranges::find(updated, early));
  fixture.plan.replacements[later.value] = early;
  bool rejected_cycle = false;
  try { (void)canonical->Update(fixture.tree, input); }
  catch (TreeStructureError error) { rejected_cycle = error == TreeStructureError::kOwnership; }
  Check(rejected_cycle);
  rejected_cycle = false;
  try {
    ProjectionEquations cyclic(fixture.tree, input, schedule);
    (void)cyclic.Order();
  } catch (TreeStructureError error) { rejected_cycle = error == TreeStructureError::kOwnership; }
  Check(rejected_cycle);
  fixture.plan.replacements[later.value].reset();
  check_order(input, false);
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
  Check(edit.flow.scopes->events.data() != a.flow.scopes->events.data() &&
        edit.flow.scopes->lexical == a.flow.scopes->lexical);
  Check(!a.flow.bindings.front().stable_entry && edit.flow.bindings.front().stable_entry);
  Check(b.flow.scopes->lexical != a.flow.scopes->lexical);
  Check(a.initialized_reads == b.initialized_reads && a.flow.normal_kinds == b.flow.normal_kinds);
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
  Check(retained->order.Tree().nodes.size() == fresh.order.Tree().nodes.size());
  for (std::size_t i = 0; i < fresh.order.Tree().nodes.size(); ++i) {
    Check(retained->order.Tree().nodes[i].begin == fresh.order.Tree().nodes[i].begin);
    Check(retained->order.Tree().nodes[i].end == fresh.order.Tree().nodes[i].end);
  }
  const RecoveryFlow other_flow = a.flow;
  Check(std::get<TreeStructureError>(BuildFlowValueStates(other_flow, &initialization.reachability)) ==
      TreeStructureError::kOwnership);
  const auto shared = std::get<FlowValueStates>(BuildFlowValueStates(a.flow, &initialization.reachability));
  const auto searched = std::get<FlowValueStates>(BuildFlowValueStates(a.flow));
  Check(std::ranges::equal(shared.Reachable(), searched.Reachable()) && shared.states == searched.states &&
      shared.canonical == searched.canonical);

  const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(a.flow));
  const auto cycles = std::get<FlowCycles>(AnalyzeFlowCycles(a.flow));
  const auto statements = std::get<FlowStatements>(AnalyzeFlowStatements(a.flow, cycles, &demand));
  const auto standalone = std::get<FlowStatements>(AnalyzeFlowStatements(a.flow, cycles));
  Check(statements.rows.size() == standalone.rows.size());
  for (std::size_t i = 0; i < statements.rows.size(); ++i)
    Check(statements.rows[i].full.demanded == standalone.rows[i].full.demanded);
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
std::pair<std::uint64_t,std::size_t> CheckControlCompletions(unsigned form,bool reverse,bool split,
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
    if(!current.flow.normal_kinds[result.value].IsNumber()||truth!=TruthDomains::Truthy())
      std::cerr<<"control result form="<<form<<" reverse="<<reverse<<" copies="<<copies
          <<" number="<<current.flow.normal_kinds[result.value].IsNumber()<<" truth="<<(truth==TruthDomains::Truthy())<<'\n';
    Check(current.flow.normal_kinds[result.value].IsNumber()&&truth==TruthDomains::Truthy());
  }
  if(form==1)Check(truth==TruthDomains::One(TruthDomain::kUndefined));
  if(form==3||form==6||form==9)Check(truth==TruthDomains::One(TruthDomain::kFalsy)||form==3&&truth==(TruthDomains::Truthy()|TruthDomains::One(TruthDomain::kFalsy)));
  if(form==7)Check(truth==TruthDomains::Truthy());
  if(form==3)Check(live.reachable[current.flow.terminal.value]);
  if(copies==0) {
    const auto checked=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(tree,current.flow,live,input));
    Check(checked.expressions[result.value]==current.flow.normal_kinds[result.value]);Check(checked.truths[result.value]==truth);
  }
  if(copies==0&&form==0) {
    // Same occurrence IDs, changed proposal: both control and value facts
    // must rebuild. Reusing the committed executable mask loses the call.
    auto candidate=f.plan;candidate.primitives.push_back(BooleanLiteral{true});
    candidate.transports[control.value]=ExpressionTransport{control,PrimitiveId{static_cast<unsigned>(candidate.primitives.size()-1)}};
    const RecoveryExpressionInput changed{candidate,f.equations,f.order,input.original};
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,changed));
    Check(calls(trial.flow,std::get<FlowLiveness>(AnalyzeFlowLiveness(trial.flow)))==1);
    Check(!trial.flow.normal_kinds[result.value].IsNumber());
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
  for(const auto at:reads)Check(model.flow.normal_kinds[at.value].IsFiniteNumber());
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
    Check(trial.flow.normal_kinds[read.value].IsNumber()&&!trial.flow.normal_kinds[read.value].IsFiniteNumber());
    forwarded.edge_controls.clear();
    const auto missing=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,projection,forwarded_input));
    Check(missing.flow.normal_kinds[read.value].IsNumber()&&!missing.flow.normal_kinds[read.value].IsFiniteNumber());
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
    Check(current.flow.normal_kinds[read.value].IsNumber()&&!current.flow.normal_kinds[read.value].IsFiniteNumber());
  }
  auto no_raw=projection;no_raw.original=nullptr;
  no_raw.evaluations=model.expressions.evaluations;no_raw.normal_stores=model.expressions.normal_stores;
  no_raw.normal_bindings=model.expressions.bindings;no_raw.normal_kinds=model.flow.normal_kinds;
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
  // An occurrence can subscribe to proof withdrawal without contributing
  // any domain. Reuse storage across missing, mismatched and restored sites.
  {
    using Graph = analysis::MethodAnalysisContext::Recovery::OriginalGraph;
    Graph graph(&f.original);
    RecoveryFlow flow;
    flow.original = &f.original;
    const auto count = f.tree.expressions.size();
    flow.events.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) flow.expressions.push_back(FlowPoint{i});
    flow.original_results.resize(1);
    FlowTraversal ports;
    std::pmr::vector<analysis::ValueKinds> domains;
    const auto collect = [&](bool indexed) {
      ports.Refresh(flow);
      Graph::CollectDomains(flow, count, domains, indexed ? &graph : nullptr, indexed,
                            indexed ? &ports : nullptr);
    };
    collect(true);
    Check(domains.empty() && domains.capacity() == 0);
    flow.original_results[0] = FlowOriginalResult{operand, {operand.value}, {operand.value}};
    collect(true);
    Check(domains.empty() && ports.ResultUser(operand.value) == operand);
    flow.original_results[0] = FlowOriginalResult{expression, {expression.value}, {expression.value}};
    collect(true);
    Check(domains.size() == count && domains[expression.value] == analysis::ValueKinds::Number());
    Check(!ports.ResultUser(operand.value) && ports.ResultUser(expression.value) == expression);
    flow.original_results[0].reset();
    collect(false);
    Check(domains.empty());
    flow.original_results[0] = FlowOriginalResult{expression, {expression.value}, {expression.value}};
    collect(false);
    Check(domains.size() == count && domains[operand.value].IsEmpty() &&
          domains[expression.value] == analysis::ValueKinds::Number());
  }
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
  const FlowEffectInput facts{current.expressions.evaluations,current.expressions.normal_stores,current.expressions.evaluations,current.flow.normal_kinds};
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
      trial.flow.normal_kinds==committed.flow.normal_kinds);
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
          rebuilt.kinds == projection.flow.normal_kinds);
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
  auto stale=f.Input();stale.normal_kinds=current.flow.normal_kinds;
  Check(std::get<TreeStructureError>(PrepareRecoveryProjection(f.tree,f.Projection(),stale))==TreeStructureError::kOwnership);
  f.plan.replacements[f.reads[0].value]=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  f.plan.transports[f.stores[0].value]=ExpressionTransport{f.values[0],PrimitiveId{0}};
  const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  compare_refinement(trial);
  std::reverse(f.order.begin(),f.order.end());
  const auto reordered=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,f.Projection(),f.Input()));
  Check(reordered.expressions.evaluations==trial.expressions.evaluations);
  Check(reordered.flow.normal_kinds==trial.flow.normal_kinds);
  std::reverse(f.order.begin(),f.order.end());
  Check(trial.flow.normal_kinds[f.reads[0].value]==analysis::ValueKinds::Language());
  Check(trial.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kRequired);
  Check(trial.expressions.evaluations[f.stores[0].value]==ExpressionEvaluation::kInert);
  Check(trial.expressions.bindings[f.stores[0].value]==std::nullopt);
  const auto retained=trial.flow.events.capacity()*sizeof(FlowEvent)+
      trial.flow.edges.capacity()*sizeof(FlowEdge)+trial.flow.definitions.capacity()*sizeof(FlowDefinition)+
      trial.flow.references.capacity()*sizeof(FlowReference)+
      trial.expressions.bindings.capacity()*sizeof(std::optional<SymbolId>)+
      trial.expressions.literals.capacity()*sizeof(std::optional<PrimitiveId>)+
      trial.expressions.roots.capacity()*sizeof(ExprId)+trial.flow.normal_kinds.capacity()*sizeof(analysis::ValueKinds)+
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
  raw.normal_kinds = source_only.flow.normal_kinds;
  const auto independent = AnalyzeRecoveryExpressions(f.tree, raw, source_only.initialized_reads,
      source_only.flow.original_evaluation_demand);
  Check(independent.kinds == source_only.flow.normal_kinds);
  Check(independent.kinds.data() != source_only.flow.normal_kinds.data());
  Check(source_only.flow.normal_kinds[f.reads[0].value].IsNumber());
  Check(!source_only.flow.normal_kinds[f.reads[0].value].IsFiniteNumber());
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
  Check(trial.flow.normal_kinds[f.reads[0].value]==analysis::ValueKinds::Language());
  Check(trial.expressions.evaluations[f.results[0].value]==ExpressionEvaluation::kRequired);
}
void OriginalEntries(bool reverse) {
  Fixture f(1,reverse);
  const auto call=std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
  const auto entry=std::get<CallExpr>(f.tree.expressions[call.value].expression).callee;
  f.original.values.push_back({analysis::EntryDefinition{analysis::ParameterEntry{0}},analysis::ValueKinds::Number()});
  std::vector<std::uint8_t> stable{1,0};auto projection=f.Projection();projection.stable_entries=stable;
  const auto typed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(typed.flow.normal_kinds[entry.value].IsNumber());
  stable[0]=0;
  const auto exposed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(exposed.flow.normal_kinds[entry.value]==analysis::ValueKinds::Language());
  stable[0]=1;f.original.values[0].domain=analysis::ValueKinds::Language();
  const auto unknown=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,f.Input()));
  Check(unknown.flow.normal_kinds[entry.value]==analysis::ValueKinds::Language());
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
  Check(model.flow.normal_kinds[entry.value]==analysis::ValueKinds::Defined());
  Check(model.flow.normal_truths[entry.value]==TruthDomains::Truthy());
  Check(model.flow.invocation_values.size()==1);
  auto candidate=f.plan;candidate.read_literals[entry.value]=PrimitiveId{0};
  const auto changed=std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree,projection,{candidate,f.equations,f.order,&f.original}));
  Check(changed.flow.normal_truths[entry.value]==TruthDomains::One(TruthDomain::kUndefined));
  Check(changed.flow.invocation_values.size()==1); // Signature creation still executes.
}
void NativeLoopPlanOrder() {
  using Plan = analysis::MethodAnalysisContext::Recovery::NativeLoopPlan;
  const StmtId outer{200}, inner{3}, entry{47};
  std::array<Plan::Input, 4> rows{{
      {SymbolId{19}, outer, entry}, {SymbolId{5}, inner, StmtId{12}},
      {SymbolId{2}, outer, entry}, {SymbolId{19}, outer, entry}}};
  const Plan plan(rows, std::pmr::get_default_resource());
  Check(plan.Entry(entry) == outer && plan.Entry(StmtId{12}) == inner && !plan.Entry(StmtId{15}));
  Check(std::ranges::equal(plan.Members(outer), std::array<unsigned, 2>{2, 0}));
  Check(std::ranges::equal(plan.Members(inner), std::array<unsigned, 1>{1}));
  Check(plan.Members(StmtId{99}).empty());
  for (bool alias : {false, true}) {
    auto invalid = rows;
    if (alias) invalid.back().entry = StmtId{8};
    else invalid[1].entry = entry;
    bool rejected = false;
    try { (void)Plan(invalid, std::pmr::get_default_resource()); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    Check(rejected);
  }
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
  Check(actual.flow.normal_kinds[after_read.value].IsNumber()==numeric);
  Check(actual.flow.normal_kinds[catch_read.value].IsNumber()==(numeric||!loop));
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
  auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(f.tree));
  const std::array<FlowLoopMember, 1> units{{{StmtId{0}, {}}}};
  scopes.loops = BuildLoopFlowIndex(units);
  scopes.events.resize(size,{ScopeId{1},ScopeId{1}});
  scopes.loop_events.resize(size,{StmtId{0},StmtId{0}});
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
      scopes.events[boundary.value]={UnmodeledScope{},UnmodeledScope{}};
      scopes.loop_events[boundary.value]={UnmodeledScope{},UnmodeledScope{}};
    }
    if(form==6) {
      scopes.events[read.value]={IncomingScope{},IncomingScope{}};
      scopes.loop_events[read.value]={ExitedLoopScope{{0}},ExitedLoopScope{{0}}};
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
  std::pmr::vector<RecoveryFlow::BindingTransfers::Row> rows;
  Fixture f(1,false);RecoveryFlow flow{};flow.events.resize(2);flow.bindings.resize(1);
  FlowScopes scopes(BuildLexicalFlowIndex(f.tree));
  scopes.events.resize(2,{ScopeId{1},ScopeId{1}});
  const std::array<FlowLoopMember, 1> loops{{{StmtId{0}, {}}}};
  scopes.loops = BuildLoopFlowIndex(loops);scopes.loop_events.resize(2,{StmtId{0},StmtId{0}});flow.scopes=scopes;
  const FlowEdge edge{{0},{1},FlowCompletion::kNormal};
  flow.bindings[0].lifetime=EnclosingBindingLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kCurrent);
  flow.bindings[0].lifetime=CompletionOnlyLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kCompletionOnly);
  flow.bindings[0].lifetime=UnmodeledBindingLifetime{};
  Check(flow.BindingUnit({0})==FlowUnitCapability::kUnmodeled);
  flow.bindings[0].exposure = FlowBindingExposure::kPrivate;
  flow.edges.push_back(edge);
  flow.events[0].outgoing = 0;
  flow.events[1].incoming = 0;
  BindingPathIndex paths;
  paths.states.resize(2);
  paths.states[1].root = FlowPoint{0};
  const LiveBinding end{{1}, {0}};
  for(bool loop:{false,true}) {
    flow.bindings[0].lifetime=loop?FlowBindingLifetime{LoopBindingLifetime{{0}}}:
        FlowBindingLifetime{ScopeBindingLifetime{{1},{0},{1}}};
    flow.scopes=scopes;Check(flow.BindingUnit({0})==FlowUnitCapability::kCurrent);
    Check(flow.TransferBinding({0},edge)==FlowUnitTransfer::kPreserved);
    {
      flow.bindings[0].allocation=FlowPoint{1};
      RecoveryFlow::BindingTransfers units(flow, rows);
      Check(!units.OriginalEntry({0}));
      units.MarkOriginalEntry({0});
      Check(units.Capability({0}) == FlowUnitCapability::kCurrent);
      Check(units.OriginalEntry({0}));
      const auto transfer=units.For({0});
      Check(paths.ForwardClosed(flow, end, transfer).point == FlowPoint{0});
      Check(transfer(edge)==FlowUnitTransfer::kPreserved);
      Check(transfer(FlowEdge{{1},{0},FlowCompletion::kNormal})==FlowUnitTransfer::kEnded);
      Check(transfer(edge)==FlowUnitTransfer::kPreserved);
    }
    {
      flow.bindings[0].allocation = FlowPoint{0};
      RecoveryFlow::BindingTransfers reset(flow, rows);
      Check(paths.ForwardClosed(flow, end, reset.For({0})) == end);
    }
    flow.bindings[0].allocation.reset();
    Check(flow.TransferBinding({1},edge)==FlowUnitTransfer::kUnmodeled);
    flow.scopes.reset();Check(flow.BindingUnit({0})==FlowUnitCapability::kUnmodeled);
    Check(flow.TransferBinding({0},edge)==FlowUnitTransfer::kUnmodeled);
    Check(flow.TransferBinding({1},edge)==FlowUnitTransfer::kPreserved);
    // Same flow address and event count, different scope evidence.
    RecoveryFlow::BindingTransfers fresh(flow, rows);
    Check(!fresh.OriginalEntry({0}));
    Check(fresh.For({0})(edge) == FlowUnitTransfer::kUnmodeled);
    Check(paths.ForwardClosed(flow, end, fresh.For({0})) == end);
    Check(fresh.For({1})(edge) == FlowUnitTransfer::kPreserved);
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
    Check(model.flow.normal_kinds[expression.value]==(numeric?analysis::ValueKinds::Number():analysis::ValueKinds::Language()));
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
  Check(source_only.flow.normal_kinds==model.flow.normal_kinds);
  Check(source_only.flow.captured_inputs.size()==model.flow.captured_inputs.size());
  for(std::size_t i=0;i<model.flow.captured_inputs.size();++i)
    Check(source_only.flow.captured_inputs[i].kinds==model.flow.captured_inputs[i].kinds);
  Check(std::holds_alternative<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),f.Input())));
  if(numeric) {
    auto replacements=f.plan.replacements;
    replacements[f.values[0].value]=std::get<UnaryExpr>(tree.expressions[f.values[0].value].expression).operand;
    auto candidate=BindingPlanView{f.plan};candidate.replacements=replacements;
    const auto trial=std::get<RecoveryProjection>(PrepareRecoveryProjection(tree,f.Projection(),{candidate,f.equations,f.order,&f.original}));
    for(const auto expression:{update,after,f.reads[0]})Check(trial.flow.normal_kinds[expression.value]==analysis::ValueKinds::Language());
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
  analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
  FlowKindScratch scratch;
  auto warm = f.Input();
  warm.method = &method;
  warm.canonical_order = method.Order();
  using L = analysis::LanguageEffect;
  for (bool before_throw : {false, true, false}) {
    boundary.effects = SourceEffects{before_throw ? L::kNone : L::kUserCode,
        before_throw ? L::kUserCode : L::kNone, analysis::ExceptionalCompletion::kMayThrow};
    const auto current = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto answer = std::get<FlowNormalKinds>(CheckedFlowNormalKinds(f.tree, flow, current, f.Input(), &completion));
    Check(answer.executable[2]);
    const auto observed = answer.expressions[f.reads[0].value];
    Check(before_throw ? observed == analysis::ValueKinds::Language() : observed.IsNumber());

    // Compare a live exceptional path against the ordinary queue, including
    // every guarded forwarding hop. Changing the callback phase must reach
    // the read even when the same scratch and syntax are reused.
    FlowInitializationProgram program;
    program.owner = &flow;
    program.topology = flow.TopologyStamp();
    program.events = flow.events.size();
    program.completions = flow.edges.size();
    program.observations.emplace_back(FlowInitializationValue::kInitialized);
    RecoveryFlow::BindingTransfers units(flow, scratch.binding_units);
    const auto states = std::get<FlowValueStates>(BuildFlowValueStates(
        flow, nullptr, &f.tree, &completion, nullptr, nullptr, false, nullptr, nullptr, &units));
    const auto reference = std::get<FlowNormalKinds>(
        AnalyzeFlowNormalKinds(f.tree, flow, states, f.Input(), &completion, &program));
    ProjectionEquations equations(f.tree, warm, scratch);
    FlowTraversal::Replay replay(method.candidate.traversal, flow);
    SolvedEventProofs proofs;
    const auto projected = std::get<FlowNormalKinds>(SolveProjectionDomains(
        f.tree, flow, states, completion, program, equations, units, proofs, ResultCoverage::kMethodIndex, &replay));
    Check(projected.reached == reference.reached && projected.executable == reference.executable);
    Check(projected.activated_edges == reference.activated_edges && projected.expressions == reference.expressions);
    Check(projected.truths == reference.truths && projected.initialized_reads == reference.initialized_reads);
    Check(projected.expressions[f.reads[0].value] == observed);
    Check(proofs.Matches(flow));
    for (unsigned i = 0; i < count; ++i) {
      Check(proofs.Get(i).original_effect_valid == bool(reference.original_effects[i]));
      Check(proofs.Read(i) == reference.read_completions[i]);
    }
  }
}
void CheckIntrinsicEffectsIndex() {
  using K = analysis::ValueKinds;
  FunctionTree tree;
  tree.expressions.push_back({TreeLiteral{IntegerLiteral{7}}, {0}});
  tree.expressions.push_back({UnaryExpr{TreeUnary::kPlus, {0}}, {0}});
  tree.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kSubtract, {0}, {1}}, {0}});
  tree.expressions.push_back({UpdateExpr{{1}, UpdateDirection::kIncrement, UpdateResult::kPrefix}, {0}});
  tree.expressions.push_back({EmptyObjectExpr{}, {0}});
  tree.expressions.push_back({UnaryExpr{TreeUnary::kClassKey, {0}}, {0}});
  tree.expressions.push_back({UnaryExpr{TreeUnary::kNot, {0}}, {0}});
  tree.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kStrictEqual, {0}, {1}}, {0}});
  tree.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kIn, {0}, {1}}, {0}});
  abcd::PhaseArena arena;
  IntrinsicEffectsIndex shared(tree, &arena);
  const auto count = tree.expressions.size();
  std::vector<K> kinds(count, K::Language());
  RecoveryFlow flow;
  flow.original_effects.resize(count);
  flow.original_effects[2] = SourceEffects{};
  FlowEvent event{FlowEventKind::kEvaluation, {}, {}, ExprId{2}};
  std::vector<ExpressionEvaluation> required(count, ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(count);
  const FlowEffectInput cold{required, stores, required, kinds, {}};
  auto warm = cold;
  warm.intrinsics = &shared;
  for (auto left : {K::Number(), K::Language(), K{}, K::Number()}) {
    kinds[0] = left;
    for (auto right : {K::Boolean(), K::Language(), K::String()}) {
      kinds[1] = right;
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto& node = tree.expressions[i].expression;
        Check(shared.NeedsOperands({i}) == NormalValueEffectsReadOperands(node));
        Check(shared.ReadsKinds({i}) == (i == 1 || i == 2 || i == 3 || i == 5));
        for (auto scope : {ResourceFailureScope::kExcluded, ResourceFailureScope::kObservable,
                           ResourceFailureScope::kExcluded})
          Check(shared.Resolve(tree, {i}, kinds, scope, right) ==
                NormalValueEffects(node, kinds, scope, right));
      }
      for (bool valid : {true, false, true}) {
        const FlowEventProof proof{FlowReadCompletion::kUnproved, valid};
        const auto expected = EvaluateFlowEventEffects(flow, tree, event, cold, proof);
        const auto actual = EvaluateFlowEventEffects(flow, tree, event, warm, proof);
        Check(expected.retention == actual.retention && expected.intrinsic == actual.intrinsic);
      }
    }
  }
  FunctionTree other;
  other.expressions.push_back({SymbolExpr{{0}}, {0}});
  Check(shared.Resolve(other, {0}, kinds, kSourceResourceFailures) ==
        NormalValueEffects(other.expressions.front().expression, kinds, kSourceResourceFailures));
}

void OverlappingProjectionBuffers() {
  Fixture f(4, true);
  const auto cold = std::get<RecoveryProjection>(
      PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
  FlowKindStorage worker;
  FlowKindScratch scratch;
  scratch.Acquire(worker);
  const auto make = [&] {
    auto p = std::get<RecoveryProjection>(
        TryPrepareRecoveryProjection(f.tree, f.Projection(), f.Input(), &scratch));
    Check(p.flow.normal_kinds == cold.flow.normal_kinds && p.flow.normal_truths == cold.flow.normal_truths);
    Check(p.initialized_reads == cold.initialized_reads && p.expressions.roots == cold.expressions.roots);
    Check(p.expressions.evaluations == cold.expressions.evaluations);
    return p;
  };
  auto first = make();
  auto second = make();
  const auto* a = first.flow.events.data();
  const auto* b = second.flow.events.data();
  const auto* roots = second.expressions.roots.data();
  const auto* reads = second.initialized_reads.data();
  Check(a && b && a != b && roots && reads);
  scratch.Retire(first);
  Check(!scratch.spare && second.expressions.roots == cold.expressions.roots);
  std::ranges::fill(second.expressions.roots, ExprId{UINT32_MAX});
  std::ranges::fill(second.initialized_reads, 0xff);
  scratch.Retire(second);
  scratch.Release(worker);
  Check(worker.spare && worker.spare->graph.events.empty() && worker.spare->graph.edges.empty());
  Check(worker.spare->expressions.roots.empty() && worker.spare->initialized.empty());
  scratch.Acquire(worker);
  auto current = make();
  auto trial = make();
  // Events and edges use the latest template. Other columns supply
  // capacity independently of which physical template was retained.
  Check(current.flow.events.data() == b && trial.flow.events.data() == a);
  Check(trial.expressions.roots.data() == roots && trial.initialized_reads.data() == reads);
  scratch.Retire(trial);
  auto retry = make();
  Check(retry.flow.events.data() == a && current.flow.events.data() == b);
  Check(current.initialized_reads == cold.initialized_reads && current.expressions.roots == cold.expressions.roots);
  scratch.Retire(retry);
  scratch.Retire(current);
  scratch.Release(worker);
}

void CheckScopeBufferOwnership() {
  Fixture f(4, true);
  const auto cold = std::get<RecoveryProjection>(
      PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
  const auto& expected = *cold.flow.scopes;
  Check(!expected.events.empty() && expected.loop_events.empty());
  FlowKindStorage worker;
  FlowKindScratch scratch;
  scratch.Acquire(worker);
  RecoveryFlow discarded;
  auto& scopes = discarded.scopes.emplace(BuildLexicalFlowIndex(f.tree));
  const std::array<FlowLoopMember, 1> units{{{StmtId{0}, {}}}};
  scopes.loops = BuildLoopFlowIndex(units);
  const std::weak_ptr<const LexicalFlowIndex> lexical = scopes.lexical;
  const std::weak_ptr<const LoopFlowIndex> loops = scopes.loops;
  scopes.events.resize(expected.events.size() * 2, {UnmodeledScope{}, UnmodeledScope{}});
  scopes.loop_events.resize(expected.events.size(), {StmtId{0}, ExitedLoopScope{{0}}});
  const auto* events = scopes.events.data();
  const auto* native = scopes.loop_events.data();
  scratch.graph.Retire(discarded);
  Check(!discarded.scopes && lexical.expired() && loops.expired());
  scratch.Release(worker);
  scratch.Acquire(worker);
  // A smaller graph must retain neither stale rows nor the prior forest.
  // Another candidate can use the native column while this one is live.
  auto warm = std::get<RecoveryProjection>(
      TryPrepareRecoveryProjection(f.tree, f.Projection(), f.Input(), &scratch));
  const auto& rebuilt = *warm.flow.scopes;
  Check(rebuilt.events.data() == events && rebuilt.events.size() == expected.events.size());
  Check(!rebuilt.loops && rebuilt.loop_events.capacity() == 0);
  FlowScopes concurrent;
  scratch.graph.SupplyScopes(concurrent, true);
  concurrent.loop_events.push_back({UnmodeledScope{}, UnmodeledScope{}});
  Check(concurrent.loop_events.data() == native);
  for (std::size_t i = 0; i < expected.events.size(); ++i) {
    Check(rebuilt.events[i].before == expected.events[i].before);
    Check(rebuilt.events[i].after == expected.events[i].after);
  }
  Check(warm.initialized_reads == cold.initialized_reads &&
        warm.flow.normal_kinds == cold.flow.normal_kinds);
  auto copy = warm.flow;
  Check(copy.scopes->lexical == rebuilt.lexical && copy.scopes->events.data() != events);
  scratch.graph.Retire(warm.flow);
  RecoveryFlow next;
  scratch.graph.Supply(next);
  Check(!next.scopes);
  scratch.graph.SupplyScopes(next.scopes.emplace(), false);
  next.scopes->events.push_back({UnmodeledScope{}, UnmodeledScope{}});
  Check(next.scopes->events.data() == events && next.scopes->loop_events.empty());
  Check(copy.scopes->events.front().before == expected.events.front().before);
  scratch.Release(worker);
}

void CheckTruthBufferOwnership() {
  FlowKindScratch scratch;
  RecoveryFlow retired;
  retired.normal_truths.assign(8, TruthDomains::All());
  const auto* storage = retired.normal_truths.data();
  scratch.graph.Retire(retired);
  auto& rows = scratch.BeginTruths(2, 6);
  Check(rows.data() == storage && rows.size() == 6);
  for (auto truth : rows) Check(truth.Empty());
  rows[0] = TruthDomains::Truthy();
  rows[1] = TruthDomains::Nullish();
  rows[4] = TruthDomains::All();
  auto published = scratch.TakeTruths(rows, 2);
  Check(published.data() == storage && published.size() == 2);

  // A live result cannot lend its buffer. The fact tail stays in scratch.
  auto& wide = scratch.BeginTruths(2, 32);
  Check(&wide == &scratch.work_truths);
  wide[0] = TruthDomains::Nullish();
  wide[31] = TruthDomains::All();
  auto second = scratch.TakeTruths(wide, 2);
  Check(second.data() != wide.data() && second.size() == 2);
  Check(second.front() == TruthDomains::Nullish() && second.back().Empty());
  Check(published.front() == TruthDomains::Truthy() && published.back() == TruthDomains::Nullish());

  // An abandoned solve must not seed its successor, even at identical size.
  retired.normal_truths = std::move(published);
  scratch.graph.Retire(retired);
  scratch.BeginTruths(3, 5)[2] = TruthDomains::All();
  auto& retry = scratch.BeginTruths(3, 5);
  for (auto truth : retry) Check(truth.Empty());
  Check(scratch.TakeTruths(retry, 3).data() == storage);
  auto& empty = scratch.BeginTruths(0, 0);
  Check(scratch.TakeTruths(empty, 0).empty());
}

void CheckPhysicalRetention() {
  using Eval = ExpressionEvaluation;
  using Kind = FlowEventKind;
  Fixture f(1, false);
  RecoveryFlow flow;
  flow.bindings.resize(2);
  flow.events.resize(8);
  const SourceEffects callback{analysis::LanguageEffect::kUserCode, analysis::LanguageEffect::kNone,
                               analysis::ExceptionalCompletion::kMayThrow};
  auto& e = flow.events;
  e[0].effect = Eval::kRequired;
  e[1] = FlowEvent{Kind::kTruthBranch, {}, {}, f.reads.front()};
  e[1].effects = callback;
  e[2] = FlowEvent{Kind::kObjectSpread};
  e[3] = FlowEvent{Kind::kObjectPrototype};
  e[4].initialized_receiver_read = true;
  e[4].effects = callback;
  for (unsigned i = 0; i < 3; ++i) {
    flow.definitions.push_back({{5 + i}, {1}, FlowDefinitionKind::kUndefined});
    e[5 + i] = FlowEvent{Kind::kDefinition, {}, FlowDefinitionId{i}};
    e[5 + i].effects = i == 1 ? callback : SourceEffects{};
    e[5 + i].carried_intrinsic = i != 0;
  }
  const auto refine = [&] { return RefineRecoveryFlowEffects(flow, f.tree, {}, {}); };
  for (const auto write : {FlowWriteEffect::kInert, FlowWriteEffect::kObservable, FlowWriteEffect::kInert}) {
    for (auto& definition : flow.definitions) definition.effect = write;
    Check(std::holds_alternative<FlowRefinement>(refine()));
    Check(e[0].effect == Eval::kRequired && !e[0].effects);
    Check(e[1].effect == Eval::kInert && e[1].effects == callback);
    for (const auto i : {2, 3}) Check(e[i].effect == Eval::kRequired && e[i].effects.has_value());
    Check(e[4].effect == Eval::kInert && e[4].effects == SourceEffects{});
    const auto retention = write == FlowWriteEffect::kObservable ? Eval::kRequired : Eval::kInert;
    Check(e[5].effect == retention && e[5].effects == SourceEffects{});
    Check(e[6].effect == Eval::kRequired && e[6].effects == callback);
    Check(e[7].effect == retention && e[7].effects == SourceEffects{});
    for (const auto& event : e) {
      const auto query = EvaluateFlowEventEffects(flow, f.tree, event, {});
      Check(query.retention == event.effect && query.intrinsic == event.effects);
    }
  }
  e[7].effects.reset();
  Check(std::get<TreeStructureError>(refine()) == TreeStructureError::kOwnership);
  e[7].effects = SourceEffects{};
  e[7].definition = FlowDefinitionId{3};
  Check(std::get<TreeStructureError>(refine()) == TreeStructureError::kOwnership);
  e[7].carried_intrinsic = false;
  Check(std::get<TreeStructureError>(refine()) == TreeStructureError::kOwnership);
}

void CheckJointStoreEffects() {
  using Eval = ExpressionEvaluation;
  using Policy = FlowStoreState::Policy;
  Fixture f(1, false);
  RecoveryFlow flow;
  FlowKindScratch scratch;
  const auto id = f.stores.front();
  const auto count = f.tree.expressions.size();
  FlowEvent event{FlowEventKind::kEvaluation, {}, {}, id};
  std::vector<Eval> evaluations(count, Eval::kRequired);
  std::vector<Eval> seed(count, Eval::kInert), expected(count, Eval::kRequired);
  std::vector<std::uint8_t> prior(count, 1), normal(count);
  std::vector<analysis::ValueKinds> kinds(count, analysis::ValueKinds::Language());
  FlowEffectInput joint{evaluations, prior, {}, kinds};
  joint.joint_stores = &scratch.stores;
  const FlowEffectInput cold{evaluations, normal, expected, kinds};
  const auto compare = [&](Eval evaluation, bool success) {
    expected[id.value] = evaluation;
    normal[id.value] = success;
    const auto current = joint.Store(id);
    Check(current.evaluation == evaluation && current.normal == success);
    const auto a = EvaluateFlowEventEffects(flow, f.tree, event, joint);
    const auto b = EvaluateFlowEventEffects(flow, f.tree, event, cold);
    Check(a.retention == b.retention && a.intrinsic == b.intrinsic);
  };
  // Borrow before any storage exists. A prior normal-store proof cannot
  // seed this candidate, even with a supplied assignment table.
  compare(Eval::kRequired, false);
  joint.assignments = seed;
  compare(Eval::kInert, false);
  for (auto policy : {Policy::kObservable, Policy::kPrivateAssignment, Policy::kInitialization}) {
    FlowKindScratch::Fresh(scratch.stores, count);
    auto& state = scratch.stores[id.value];
    state.policy = policy;
    compare(Eval::kInert, false);
    for (bool success : {true, false, true}) {
      state.Publish(success);
      const bool required = policy == Policy::kObservable || (policy == Policy::kPrivateAssignment && !success);
      compare(required ? Eval::kRequired : Eval::kInert, success);
    }
  }
  scratch.stores.clear();
  joint.assignments = {};
  compare(Eval::kRequired, false);
  scratch.stores.resize(count);
  scratch.stores[id.value].evaluation = Eval::kInert;
  compare(Eval::kInert, false);
  Check(seed[id.value] == Eval::kInert && prior[id.value] == 1);

  // Refinement must ignore the opposite provisional proof. Alternate
  // decisions on one physical projection and compare independent storage.
  const auto model = std::get<RecoveryProjection>(PrepareRecoveryProjection(f.tree, f.Projection(), f.Input()));
  for (bool success : {true, false, true}) {
    auto direct = model.flow;
    auto reused = model.flow;
    normal[id.value] = success;
    auto& store = scratch.stores[id.value];
    store.policy = Policy::kPrivateAssignment;
    store.Publish(!success);
    Check(std::holds_alternative<FlowRefinement>(
        RefineRecoveryFlowEffects(direct, f.tree, evaluations, normal)));
    Check(std::holds_alternative<FlowRefinement>(
        RefineRecoveryFlowEffects(reused, f.tree, evaluations, normal, {}, nullptr, scratch.stores)));
    Check(store.refined == (success ? Eval::kInert : Eval::kRequired));
    Check(store.normal != success && store.evaluation != store.refined);
    Check(direct.events == reused.events && direct.ActiveEdgeCount() == reused.ActiveEdgeCount());
    for (std::size_t i = 0; i < direct.edges.size(); ++i)
      Check(direct.edges[i].active == reused.edges[i].active);
  }
}

void CheckBindingOriginClassification() {
  using Grounded = analysis::MethodAnalysisContext::Recovery::Grounded;
  using Arms = std::array<unsigned, 8>;
  FlowKindScratch scratch;
  // Facts 0 and 1 are external producers. Fact 2 is an alias that may
  // name a later join. Facts 3..6 each have two guarded physical inputs.
  const auto compare = [&](Grounded& owner, unsigned base, unsigned parent, const Arms& arms) {
    FlowKindScratch::BindingReplay replay(scratch, base, 7);
    replay.FinishReads();
    replay.Append({base + parent}, {base + 2}, {}, false);
    replay.AliasInput();
    for (unsigned j = 0; j < 4; ++j) {
      const auto start = replay.Size();
      for (unsigned n = 2 * j; n < 2 * j + 2; ++n)
        replay.Append({base + arms[n]}, {base + 3 + j}, {}, false);
      replay.Group(start);
    }
    if (replay.NeedsSolve()) owner.ClassifyBindings(scratch, base);
    replay.Publish(owner.mixed.size());

    // Independent least solution over both producer bits. Do not compress
    // aliases, fold self edges or assume any discovery order here.
    std::array<unsigned, 7> bits{1, 2};
    for (unsigned pass = 0; pass < bits.size(); ++pass) {
      bits[2] |= bits[parent];
      for (unsigned i = 0; i < arms.size(); ++i) bits[3 + i / 2] |= bits[arms[i]];
    }
    unsigned mixed = 0;
    for (unsigned j = 0; j < 4; ++j) {
      const auto mask = bits[3 + j];
      auto& group = scratch.joins[j];
      Check(group.Admit() && !group.Admit());
      for (auto n = group.first; n < group.end; ++n) {
        const auto& row = scratch.forwards[n];
        Check(!row.pending_origin);
        Check(row.common == (mask == 1 || mask == 2));
        Check(row.mixed == (mask == 3));
      }
      if (mask == 3) Check(scratch.aliases.JoinSlot(3 + j) == mixed++);
      else Check(scratch.aliases.JoinSlot(3 + j) == j);
    }
    Check(owner.mixed.size() == mixed);
  };

  // No mixed transitions and no unresolved inputs. Any attempt to create
  // a method-owned equation table here would allocate and fail.
  Grounded direct(std::pmr::null_memory_resource());
  compare(direct, 2, 0, {0, 2, 3, 4, 4, 4, 6, 6});
  compare(direct, 5, 0, {0, 2, 3, 4, 4, 4, 6, 6});
  scratch.aliases.DiscardPlan();
  Grounded owner(std::pmr::new_delete_resource());
  for (unsigned parent : {0U, 1U, 3U, 6U}) {
    for (unsigned left = 0; left < 7; ++left) {
      for (unsigned right = 0; right < 7; ++right) {
        const Arms arms{0, left, 2, 3, 4, right, 5, 6};
        compare(owner, 1, parent, arms);
        compare(owner, 8, parent, arms);
        // Alternate direct rows, forward references and a rootless cycle
        // against the same method-owned incremental solver.
        compare(owner, 3, parent, {0, 0, 3, 3, 6, 5, 5, 6});
      }
    }
  }
}

void BindingPlanReplay() {
  CheckBindingOriginClassification();
  FlowKindScratch scratch;
  {
    auto& index = scratch.aliases;
    index.Reset(66);
    // Join IDs can coincide with fact IDs, including the terminal itself.
    index.JoinAt(31, 0);
    index.JoinAt(32, 32);
    index.JoinAt(64, 1);
    index.Parent(0, 1);
    index.Parent(1, 31);
    index.Parent(63, 32);
    index.Parent(65, 64);
    for (unsigned pass = 0; pass < 2; ++pass) {
      const auto first = index.Resolve(0);
      Check(first.id == 31 && first.join == FlowLink{0});
      const auto middle = index.Resolve(63);
      Check(middle.id == 32 && middle.join == FlowLink{32});
      const auto last = index.Resolve(65);
      Check(last.id == 64 && last.join == FlowLink{1});
    }
    index.Parent(2, 3);
    index.Parent(3, 4);
    index.Parent(4, 2);
    const auto cycle = index.Resolve(2);
    Check(!cycle.join && index.Resolve(3).id == cycle.id && index.Resolve(4).id == cycle.id);
    index.SetMixed(31, 5);
    Check(index.JoinSlot(31) == 5 && index.JoinSlot(32) == 32 && index.JoinSlot(64) == 1);
    index.Reset(32);
    Check(!index.Resolve(31).join && index.Resolve(0).id == 0);
    index.Reset(66);
    Check(index.Resolve(65).id == 65 && !index.Resolve(64).join);
    // A payload can become a tag word after growth. Poison every slot,
    // change the tag prefix, and verify all untouched roots after reuse.
    for (unsigned count : {16U, 17U, 257U, 15U, 0U, 257U, 32U, 33U, 1U, 66U}) {
      index.Reset(count);
      Check(!index.HasPlan() && index.size() == count);
      for (unsigned id = 0; id < count; ++id) {
        const auto result = index.Resolve(id);
        Check(result.id == id && !result.join);
      }
      for (unsigned id = 0; id < count; ++id) {
        if (id % 2) index.Parent(id, id - 1);
        else index.JoinAt(id, id);
      }
      for (unsigned id = 0; id < count; ++id) {
        const auto result = index.Resolve(id);
        const auto owner = id & ~1U;
        Check(result.id == owner && result.join == FlowLink{owner});
      }
      for (unsigned id = 0; id < count; id += 2) index.SetMixed(id, 0x55555555U);
      index.PublishPlan();
    }
    index.Reset(0);
  }
  using Replay = FlowKindScratch::BindingReplay;
  {
    // No alias rows. Drop the final join without changing either guarded
    // arm. The copied tail must lose its old classification on a miss.
    const auto joins_only = [&](bool second, bool rebuild) {
      Replay pass(scratch, 1, 8);
      pass.FinishReads();
      for (const auto target : {4U, 8U}) {
        const auto first = pass.Size();
        pass.Append({1}, {target}, {}, false);
        pass.Append({2}, {target}, {}, false);
        if (target == 4 || second) pass.Group(first);
      }
      Check(pass.NeedsSolve() == rebuild);
      for (auto& row : scratch.forwards) {
        const bool active = second || row.target.value == 4;
        Check(!row.alias && !row.mixed && row.common == (!rebuild && active));
        row.common = active;
      }
      Check(scratch.aliases.JoinSlot(3) == 0);
      if (second) Check(scratch.aliases.JoinSlot(7) == 1);
      else Check(!scratch.aliases.Resolve(7).join && scratch.aliases.Resolve(7).id == 7);
      pass.Publish(0);
    };
    joins_only(true, true);
    joins_only(true, false);
    joins_only(false, true);
    joins_only(false, false);
    joins_only(true, true);
    scratch.aliases.Reset(0);
  }
  {
    // Only the middle pair and the optional final alias contribute to
    // origin equations. All other rows still need new activation links.
    const auto replay = [&](unsigned dynamic, unsigned tail, unsigned reads, bool alias,
                            unsigned arm, bool rebuild) {
      const unsigned base = reads + 1;
      Replay pass(scratch, base, 5 + tail);
      FlowLink head;
      for (unsigned i = 0; i < reads; ++i) head = pass.AppendRead({base}, {i}, head, false);
      pass.FinishReads();
      pass.Append({base + dynamic}, {base + 2}, head, dynamic != 0);
      const auto first = pass.Size();
      pass.Append({base}, {base + 3}, {}, false);
      pass.Append({base + arm}, {base + 3}, {}, false);
      pass.Group(first);
      if (alias) {
        pass.Append({base + 3}, {base + 4}, {}, false);
        pass.AliasInput();
      }
      for (unsigned i = 0; i < tail; ++i)
        pass.Append({base + dynamic}, {base + 5 + i}, head, true);
      Check(pass.NeedsSolve() == rebuild);
      const auto& row = scratch.forwards[reads];
      Check(row.source.value == base + dynamic && row.target.value == base + 2);
      Check(row.next == head && row.bypass == (dynamic != 0));
      Check(!row.alias && !row.common && !row.mixed && !row.sampled);
      Check(scratch.forwards.size() == first + 2 + unsigned(alias) + tail);
      Check(scratch.aliases.JoinSlot(3) == 0);
      // An unsupported group still has input dependencies. Do not use
      // common/mixed as a proxy for membership in the origin graph.
      pass.Publish(0);
    };
    replay(0, 7, 0, true, 1, true);
    replay(1, 0, 3, true, 1, false);
    replay(0, 9, 0, true, 1, false);
    replay(1, 0, 0, false, 1, true);  // Last alias disappeared.
    replay(0, 3, 1, false, 1, false);
    replay(0, 3, 1, false, 2, true);  // Unclassified arm changed.
    scratch.aliases.Reset(scratch.aliases.size());
    replay(0, 3, 1, false, 2, true);
    scratch.aliases.Reset(0);
  }
  {
    // Vary the physical gaps before and between joins independently of
    // the read prefix. Preserve the exact two origin equations and alias.
    const auto shifted = [&](unsigned gaps, unsigned reads, unsigned source, bool rebuild) {
      const unsigned base = reads + 1;
      Replay pass(scratch, base, 8);
      FlowLink head;
      for (unsigned i = 0; i < reads; ++i) head = pass.AppendRead({base}, {i}, head, false);
      pass.FinishReads();
      const auto dynamic = [&](unsigned bit, unsigned target) {
        if (gaps & bit) pass.Append({base + 1}, {base + target}, head, true);
      };
      dynamic(1, 2);
      const auto left = pass.Size();
      pass.Append({base}, {base + 3}, head, false);
      pass.Append({base + 1}, {base + 3}, {}, false);
      pass.Group(left);
      dynamic(2, 4);
      pass.Append({base + source}, {base + 5}, {}, false);
      pass.AliasInput();
      dynamic(4, 6);
      const auto right = pass.Size();
      pass.Append({base + 5}, {base + 7}, {}, false);
      pass.Append({base + source}, {base + 7}, head, false);
      pass.Group(right);
      Check(pass.NeedsSolve() == rebuild);
      Check(scratch.displaced_inputs.empty());
      Check(scratch.joins.size() == 2 && scratch.joins[0].first == left && scratch.joins[1].first == right);
      Check(!scratch.joins[0].origin_or_admission && !scratch.joins[1].origin_or_admission);
      Check(scratch.forwards[left].next == head && scratch.forwards[right + 1].next == head);
      for (auto i = reads; i < scratch.forwards.size(); ++i) {
        auto& row = scratch.forwards[i];
        const auto target = row.target.value - base;
        Check(!row.sampled && row.alias == (target == 5));
        Check(row.mixed == (!rebuild && target == 3));
        Check(row.common == (!rebuild && target == 7));
        row.mixed = target == 3;
        row.common = target == 7;
        row.sampled = true;
      }
      if (rebuild) scratch.aliases.SetMixed(3, 0);
      Check(scratch.aliases.JoinSlot(7) == 1);
      Check(scratch.joins[1].Admit());
      pass.Publish(1);
    };
    shifted(0, 0, 0, true);
    for (unsigned before = 0; before < 8; ++before) {
      for (unsigned after = 0; after < 8; ++after) {
        shifted(before, 1, 0, false);
        shifted(after, 1, 0, false);
        shifted(before, 12, 0, false);
        shifted(after, 0, 0, false);
      }
    }
    shifted(0, 2, 1, true);  // Changed alias despite displaced groups.
    shifted(7, 0, 1, false);
    {
      Replay abandoned(scratch, 12, 8);
      for (unsigned i = 0; i < 11; ++i) abandoned.AppendRead({12}, {i}, {}, false);
      Check(!scratch.displaced_inputs.empty());
    }
    shifted(7, 0, 1, true);
    scratch.aliases.Reset(0);
  }
  // Facts 0 and 1 feed a shared join through a private alias at 2.
  // Guard links and bypass flags must be fresh even on a structural hit.
  const auto propose = [&](bool alias, unsigned source, bool bypass, bool rebuild,
                           unsigned reads = 1, unsigned base = 2) {
    Replay replay(scratch, base, 4);
    const FlowKindScratch::NodeId read_source{bypass ? base : base + 1};
    FlowLink head;
    for (unsigned i = 0; i < reads; ++i)
      head = replay.AppendRead(read_source, {i}, head, false);
    replay.FinishReads();
    replay.Append({base}, {base + 2}, {}, false);
    if (alias) replay.AliasInput();
    const auto start = replay.Size();
    replay.Append({base + 2}, {base + 3}, head, bypass);
    replay.Append({base + source - 2}, {base + 3}, {}, false);
    replay.Group(start);
    Check(replay.NeedsSolve() == rebuild);
    Check(scratch.forwards.size() == reads + 3 && start == reads + 1);
    for (unsigned i = reads; i; --i) {
      Check(head && *head == i - 1);
      const auto& row = scratch.forwards[*head];
      Check(row.source.value == read_source.value && row.target.value == i - 1);
      Check(!row.alias && !row.mixed && !row.common);
      head = row.next;
    }
    Check(!head);
    Check(scratch.joins.size() == 1 && !scratch.joins.front().origin_or_admission);
    Check(scratch.joins.front().first == start && scratch.joins.front().end == start + 2);
    auto& left = scratch.forwards[start];
    auto& right = scratch.forwards[start + 1];
    Check(left.source.value == base + 2 && left.target.value == base + 3 && left.bypass == bypass);
    Check(left.next == (reads ? FlowLink{reads - 1} : FlowLink{}));
    Check(!left.sampled && !right.sampled);
    Check(!right.next && scratch.aliases.JoinSlot(3) == 0);
    if (rebuild) {
      Check(scratch.aliases.Resolve(2).id == (alias ? 0U : 2U));
      Check(!left.mixed && !left.common);
      left.mixed = right.mixed = true;
      scratch.aliases.SetMixed(3, 0);
    } else {
      Check(left.mixed && right.mixed);
      Check(scratch.aliases.JoinSlot(3) == 0 && scratch.binding_plan.mixed == 1);
    }
    replay.Publish(1);
    Check(scratch.joins[0].Admit());
    left.next.reset();
    right.next = FlowLink{start};
    left.sampled = right.sampled = true;  // Never reuse activation state.
  };
  propose(true, 3, false, true);
  propose(true, 3, true, false);
  // Changing the number of reads or the expression prefix never changes
  // an origin equation. A changed relative endpoint still invalidates it.
  propose(true, 3, false, false, 0);
  propose(true, 3, true, false, 7, 8);
  propose(true, 3, false, false, 2, 8);
  propose(true, 3, false, false, 2, 3);
  propose(true, 2, true, true, 4, 5);
  propose(true, 3, true, true);
  propose(false, 3, true, true);
  propose(false, 3, false, false);
  propose(true, 3, false, true);
  propose(true, 2, false, true);
  {
    Replay abandoned(scratch, 2, 4);
    abandoned.AppendRead({2}, {0}, {}, false);
    abandoned.AppendRead({3}, {1}, FlowLink{0}, false);
    // Abandon after a new read displaced an old fact input.
  }
  propose(true, 2, true, true);
  {
    Replay shortened(scratch, 2, 4);
    shortened.FinishReads();
    shortened.Append({2}, {4}, {}, false);
    shortened.AliasInput();
    shortened.Append({4}, {5}, {}, false);
    shortened.AliasInput();
    Check(!shortened.NeedsSolve());
    Check(scratch.joins.empty() && scratch.aliases.empty());
    Check(!scratch.forwards[1].mixed && !scratch.forwards[1].common);
  }
  propose(true, 2, true, true);
}

void CheckCatchIndex() {
  FlowKindScratch scratch;
  auto& index = scratch.catches;
  RecoveryFlow flow;
  const auto start = [&](unsigned events) {
    flow.events.resize(events);
    flow.definitions.clear();
    index.Begin();
  };
  const auto bind = [&](std::optional<FlowPoint> entry, unsigned expected) {
    const auto id = static_cast<std::uint32_t>(flow.definitions.size());
    flow.definitions.push_back({{0}, {0}, FlowDefinitionKind::kCatch});
    flow.definitions.back().catch_entry = entry;
    index.Bind(flow, id);
    Check(index.Ordinal(flow, FlowDefinitionId{id}) == expected);
  };
  start(131);
  bind(FlowPoint{0}, 0);
  flow.definitions.push_back({{0}, {0}, FlowDefinitionKind::kUndefined});
  bind(FlowPoint{0}, 0);
  bind(FlowPoint{64}, 1);
  bind(FlowPoint{130}, 2);
  bind(FlowPoint{64}, 1);
  bind({}, 3);
  bind({}, 4);
  Check(index.size() == 5 && index[0].value == 0 && index[1].value == 3);
  // The retained slot for entry 64 still contains ordinal 1. Its new
  // representative belongs to entry 63, so it cannot certify an alias.
  start(65);
  bind(FlowPoint{2}, 0);
  bind(FlowPoint{63}, 1);
  bind(FlowPoint{64}, 2);
  bind(FlowPoint{63}, 1);
  Check(index.size() == 3);
  bool rejected = false;
  try {
    bind(FlowPoint{65}, 3);
  } catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  Check(rejected);
  start(131);
  bind({}, 0);
  bind(FlowPoint{130}, 1);
  bind(FlowPoint{130}, 1);
  Check(index.size() == 2);
  start(0);
  Check(index.size() == 0);
}

void CheckCandidateDeltas() {
  FlowKindScratch scratch;
  using Node = FlowKindScratch::NodeId;
  // Independent guards keep their first samples. The active use list
  // needs only one subscription for adjacent identical source/target pairs.
  {
    FlowKindScratch::BindingReplay empty(scratch, 1, 8192);
    empty.FinishReads();
    Check(!empty.NeedsSolve());
    empty.Publish(0);
    Check(!scratch.forwards.capacity() && !scratch.forward_heads.capacity());
  }
  {
    FlowKindScratch::BindingReplay dormant(scratch, 1, 64);
    dormant.FinishReads();
    const auto item = dormant.Append({64}, {1}, {}, false);
    Check(!dormant.NeedsSolve());
    dormant.Publish(0);
    Check(!scratch.forward_heads.capacity());
    Check(scratch.SubscribeForward(item, 1, 64, false));
    Check(scratch.TakeForward(63) == item);
  }
  {
    FlowKindScratch::BindingReplay next(scratch, 1, 2);
    Check(scratch.forward_heads.empty());
    next.FinishReads();
    Check(!next.NeedsSolve());
    next.Publish(0);
  }
  bool needs_sample = false;
  const auto subscribe = [&](Node from, Node to, bool sampled = false) {
    const FlowLink id{scratch.forwards.size()};
    scratch.forwards.push_back({from, to, {}});
    needs_sample = scratch.SubscribeForward(id, 1, 2, sampled);
    return id;
  };
  subscribe({1}, {1});
  Check(!needs_sample && scratch.forward_heads.empty());
  const auto first_use = subscribe({1}, {3});
  Check(scratch.forward_heads.size() == 2 && !scratch.forward_heads[1]);
  Check(needs_sample);
  subscribe({1}, {3});
  Check(!needs_sample);
  subscribe({1}, {1});
  Check(!needs_sample);
  Check(scratch.forward_heads[0] == first_use && !scratch.forwards[*first_use].next);
  const auto other_source = subscribe({2}, {3});
  const auto other_target = subscribe({1}, {4});
  Check(scratch.forward_heads[0] == other_target && scratch.forwards[*other_target].next == first_use);
  Check(scratch.forward_heads[1] == other_source && !scratch.forwards[*other_source].next);
  // Two guards open after the source was queued. The next widening must
  // still visit both of them, even if the first dispatch skipped them.
  subscribe({1}, {5}, true);
  const auto recent = subscribe({1}, {6}, true);
  subscribe({1}, {6}, true);
  Check(!needs_sample);
  Check(scratch.TakeForward(0) == other_target);
  Check(scratch.TakeForward(0) == recent);
  // A withdrawal or widened domain cuts off all older samples, including
  // marks behind the old head. Only newer activations can be skipped.
  const auto older = subscribe({1}, {7}, true);
  const auto barrier = subscribe({1}, {8}, true);
  scratch.RefreshForward(0);
  subscribe({1}, {8}, true);
  Check(needs_sample);
  const auto latest = subscribe({1}, {9}, true);
  Check(scratch.TakeForward(0) == barrier && scratch.forwards[*barrier].next == older);
  Check(scratch.TakeForward(0) == latest);
  Check(scratch.TakeForward(1) == other_source);
  // A deferred grounding arm has not sampled the source at all.
  subscribe({2}, {5}, true);
  const auto deferred = subscribe({2}, {6});
  Check(scratch.TakeForward(1) == deferred);
  auto& closed = scratch.forwards[*latest];
  closed.mixed = closed.closed_mixed = true;
  Check(scratch.TakeForward(0, true) == barrier);
  closed.closed_mixed = true;
  Check(scratch.TakeForward(0, false) == latest);  // withdrawal
  closed.closed_mixed = true;
  scratch.RefreshForward(0);
  Check(scratch.TakeForward(0, true) == latest);   // late widening
  scratch.Reset(4097, 3);
  FlowKindScratch::DeltaWorklist work(scratch);
  const Node source{1};
  auto& state = scratch.nodes[source.value];
  Check(work.Revoke(source));
  Check(!work.Revoke(source));
  state.truth_dirty = true;
  work.Enqueue(source);
  work.Enqueue(source);
  unsigned restored = 0;
  const auto restore = [&](Node node) {
    ++restored;
    Check(node.value == source.value && state.changed);
    state.kinds_dirty = true;
    work.Enqueue(node);
  };
  const auto delta = work.Take(restore);
  Check(delta.source.value == 1 && delta.kinds && delta.truth && delta.withdraw);
  Check(work.Empty() && !state.queued && !state.kinds_dirty && !state.truth_dirty);
  // A later self-edge update is a new wake, with no second proof replay.
  state.truth_dirty = true;
  work.Enqueue(source);
  const auto next = work.Take(restore);
  Check(!next.kinds && next.truth && !next.withdraw && restored == 1 && work.Empty());
  Check(scratch.Pending().capacity() == 0);
  // A chain runs in the inline slot while older siblings remain on the
  // spill stack. Duplicate requests cannot move an older item to the top.
  const auto take = [&] { return work.Take([](Node) {}).source.value; };
  work.Enqueue({0});
  work.Enqueue({2});
  work.Enqueue({3});
  Check(scratch.Pending().size() == 2 && take() == 3);
  for (unsigned i = 4; i < 80; ++i) {
    work.Enqueue({i});
    work.Enqueue({2});
    Check(take() == i && scratch.Pending().size() == 2);
  }
  Check(take() == 2);
  work.Enqueue({1});
  Check(take() == 1 && take() == 0 && work.Empty());
  // Reject a candidate with both the top slot and a spill outstanding.
  work.Enqueue({0});
  work.Enqueue({2});
  scratch.Reset(4097, 3);
  Check(work.Empty() && !scratch.nodes[0].queued && !scratch.nodes[2].queued);

  auto& users = scratch.Proofs();
  FlowLink first, other;
  users.Append(first, Node{2});
  users.Append(first, Node{2});
  users.Append(other, Node{2});
  Check(first != other && !users.First(source));
  unsigned notifications = 0;
  const auto notify = [&](Node id) {
    Check(id.value == 2);
    ++notifications;
  };
  users.Activate(first, source, false, notify);
  Check(!first && other && !notifications);
  users.Withdraw(source, notify);
  Check(notifications == 1);
  users.Activate(other, source, true, notify);
  Check(!other && notifications == 2);
  users.Subscribe(Node{4096}, Node{2});
  users.Subscribe(Node{4096}, Node{2});
  Check(!users.First(Node{4095}) && !users.First(Node{64}));
  users.Withdraw(Node{4096}, notify);
  Check(notifications == 3);
  scratch.Reset(2, 1);
  Check(!users.First(source) && !users.First(Node{4096}) && work.Empty());
  Check(work.Revoke(source));
}

void CheckGuardedEdgeRows() {
  FlowKindScratch scratch;
  auto& rows = scratch.EdgeRows();
  const auto project = [&](unsigned count, std::initializer_list<unsigned> order) {
    rows.Begin(count, 1);
    std::vector<FlowLink> expected(count);
    std::size_t distinct = 0;
    for (unsigned edge : order) {
      Check(rows.Find(edge) == expected[edge]);
      auto& row = rows.Bind(edge);
      if (!expected[edge]) {
        expected[edge] = FlowLink{distinct++};
        Check(!row.dependencies && !row.constants && !row.invalidations &&
              !row.forwards && !row.callbacks && !row.commits);
        row.dependencies = row.constants = row.invalidations =
            row.forwards = row.callbacks = row.commits = FlowLink{edge};
      }
      Check(row.commits == FlowLink{edge} && rows.Find(edge) == expected[edge]);
    }
    Check(rows.size() == distinct);
    for (unsigned edge = 0; edge < count; ++edge) {
      Check(rows.Find(edge) == expected[edge]);
      if (const auto id = expected[edge]) Check(rows[*id].callbacks == FlowLink{edge});
    }
  };
  project(66, {0, 31, 32, 63, 64, 65, 31});
  project(66, {65, 32, 0, 65});
  project(1, {0});
  project(32, {31, 0, 31});
  project(33, {32, 31});
  project(66, {});
  project(0, {});
  project(66, {0, 31, 32, 63, 64, 65, 31});
  project(1025, {1023, 992, 0, 32, 1, 33, 1024, 1023, 31, 63});
  project(1025, {63, 32, 1023, 0, 992, 32, 1, 1023});
  project(1025, {992, 0, 63, 1024});
  project(33, {32, 0, 31, 0});
  project(1025, {1024, 992, 1023, 0, 31});

  // Fail promotion and directory migration independently. A failed
  // allocation must not expose an unbound row or lose the existing one.
  struct Fault final : std::pmr::memory_resource {
    bool fail = false;
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
      if (fail) throw std::bad_alloc{};
      return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
      std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
      return this == &other;
    }
  } memory;
  FlowKindStorage::EdgeRowIndex sparse(&memory);
  sparse.Begin(1024, 32);
  sparse.Bind(1023).callbacks = FlowLink{0};
  const auto interrupt = [&](unsigned edge, std::size_t before) {
    memory.fail = true;
    bool refused = false;
    try { sparse.Bind(edge); } catch (const std::bad_alloc&) { refused = true; }
    memory.fail = false;
    Check(refused && !sparse.Find(edge) && sparse.size() == before);
    Check(sparse.Find(1023) == FlowLink{0} && sparse[0].callbacks == FlowLink{0});
  };
  interrupt(992, 1);
  sparse.Bind(992).forwards = FlowLink{3};
  interrupt(0, 2);
  Check(sparse.Find(992) == FlowLink{1});
  sparse.Bind(0).constants = FlowLink{8};
  Check(sparse.Find(1023) == FlowLink{0} && sparse.Find(992) == FlowLink{1});
  Check(sparse.Bind(992).forwards == FlowLink{3} && sparse.Find(0) == FlowLink{2});

  // Reuse a small directory, one promoted page and the existing payload
  // capacity. A single distant page must not require a graph-sized map.
  memory.fail = true;
  constexpr unsigned extent = 1U << 20;
  sparse.Begin(extent, extent);
  Check(!sparse.Bind(extent - 1).callbacks);
  Check(!sparse.Bind(0).forwards);
  Check(!sparse.Bind(extent - 32).constants);
  Check(sparse.Find(extent - 1) == FlowLink{0} && sparse.Find(0) == FlowLink{1});
  Check(sparse.Find(extent - 32) == FlowLink{2});
  Check(!sparse.Find(1023) && !sparse.Find(992) && !sparse.Find(extent - 33));
  sparse.Begin(32, 32);
  Check(!sparse.Find(extent - 1) && !sparse.Find(0));
  Check(!sparse.Bind(31).callbacks && !sparse.Find(0));
}

void CheckWorkerRows() {
  FlowKindStorage worker;
  const FlowKindScratch::EdgeInputs* first_input = nullptr;
  const FlowKindScratch::Dependency* first = nullptr;
  const auto append = [](FlowKindScratch& scratch, std::uint32_t index) {
    scratch.dependencies.Append({{index}, {index + 1}, {}, {}, {}, {},
                                 FlowKindScratch::DependencyKind::kValue});
  };
  const auto value = NormalValueDomain{analysis::ValueKinds::Language()};
  {
    FlowKindScratch outer;
    outer.Acquire(worker);
    outer.graph.events.resize(5);
    outer.graph.edges.resize(3);
    outer.work_edges.assign(3, 1);
    outer.traversal.proof_routes.Begin(5);
    outer.traversal.proof_routes.Subscribe(1, 3);
    Check(outer.traversal.proof_routes.Finish());
    outer.traversal.observers.Observe(0, 3, 7);
    outer.traversal.observers.Finish(1);
    outer.EdgeRows().Begin(3, 1);
    outer.EdgeRows().Bind(2).callbacks = FlowLink{7};
    first_input = &outer.EdgeRows()[0];
    for (unsigned i = 0; i < 257; ++i) append(outer, i);
    outer.Suspend(4097, 0, value);
    outer.Suspend(4097, 4096, value);
    Check(outer.touched_pages.size() == 2 && !outer.Withheld(2048));
    Check(outer.Withheld(4096) && *outer.Withheld(4096) == value);
    {
      FlowKindScratch nested;
      nested.Acquire(worker);
      Check(nested.EdgeRows().size() == 0 && !nested.EdgeRows().Find(2));
      Check(!nested.traversal.observers.First(3));
      append(nested, 9);
      nested.Release(worker);
    }
    Check(outer.dependencies.size() == 257 && outer.dependencies[0].source.value == 0);
    outer.Reset(2, 1);
    outer.Proofs().Subscribe({0}, {0});
    FlowKindScratch::DeltaWorklist pending(outer);
    pending.Enqueue({0});
    pending.Enqueue({1});
    Check(outer.Pending().size() == 1);
    Check(!outer.Withheld(4096) && !outer.Withheld(0));
    outer.Suspend(1, 0, value);
    Check(outer.Withheld(0) && !outer.Withheld(1));
    append(outer, 4);
    first = &outer.dependencies[0];
    outer.Release(worker);
  }
  Check(worker.graph.events.empty() && worker.graph.events.capacity() >= 5);
  Check(worker.graph.edges.empty() && worker.graph.edges.capacity() >= 3);
  Check(worker.work_edges.empty() && worker.work_edges.capacity() >= 3);
  Check(worker.worker_edge_rows.size() == 0 && !worker.worker_edge_rows.Find(2));
  Check(!worker.traversal.proof_routes.Has(1));
  Check(!worker.traversal.observers.First(3));
  Check(worker.worker_blocks.size() == 3);
  Check(worker.worker_pending.empty() && worker.worker_pending.capacity() >= 1);
  Check(!worker.worker_proofs.First({0}));
  for (const auto& block : worker.worker_blocks) Check(block.empty());
  try {
    FlowKindScratch next;
    next.Acquire(worker);
    next.EdgeRows().Begin(3, 1);
    Check(!next.EdgeRows().Bind(1).callbacks && !next.EdgeRows().Find(2));
    Check(first_input == &next.EdgeRows()[0]);
    append(next, 17);
    Check(&next.dependencies[0] == first && next.dependencies[0].source.value == 17);
    // An abandoned planner never publishes the partially constructed graph.
    next.graph.events.resize(7);
    throw TreeStructureError::kOwnership;
  } catch (TreeStructureError error) { Check(error == TreeStructureError::kOwnership); }
  FlowKindScratch retry;
  retry.Acquire(worker);
  Check(retry.graph.events.empty() && retry.dependencies.size() == 0);
  retry.Release(worker);
}

void CheckPackedColumns() {
  PackedColumn<std::uint32_t> detached;
  std::weak_ptr<std::pmr::monotonic_buffer_resource> owner;
  {
    BindingInitializers plan;
    PackColumns(ColumnSize{plan.omitted, 3u}, ColumnSize{plan.entry_counts, 5u},
                ColumnSize{plan.statements, 2u}, ColumnSize{plan.storage, 0u});
    owner = plan.entry_counts.get_allocator().block;
    Check(!owner.expired() && plan.omitted.get_allocator().block == owner.lock());
    Check(plan.statements.get_allocator().block == owner.lock() && !plan.statements[0]);
    Check(plan.storage.empty() && plan.entry_counts[3] == 0 && plan.omitted[0] == 0);
    plan.entry_counts[3] = 19;
    auto copy = plan;
    Check(!copy.entry_counts.get_allocator().block);
    copy.entry_counts[3] = 11;
    auto moved = std::move(plan);
    detached = std::move(moved.entry_counts);
    Check(detached[3] == 19 && copy.entry_counts[3] == 11);
  }
  Check(!owner.expired() && detached[3] == 19);
  detached = PackedColumn<std::uint32_t>{};
  Check(owner.expired());
}
void CheckPhaseArena() {
  abcd::PhaseArena outer;
  void* tail = outer.allocate(40, 8);
  outer.deallocate(tail, 40, 8);
  void* recycled = outer.allocate(40, 8);
  Check(recycled == tail);
  {
    abcd::PhaseArena nested;
    outer.deallocate(recycled, 40, 8);
    // Even an empty nested scope must retain its entry mark.
    void* local = nested.allocate(40, 8);
    Check(local != recycled);
    nested.deallocate(local, 40, 8);
  }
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
  Check(scratch.Withheld(1) && narrowed.Join(*scratch.Withheld(1)) == number.Join(boolean));
  Check(!scratch.Withheld(0) && !scratch.Withheld(2));
  // Rejection and a smaller trial must not transfer any earlier contribution.
  scratch.Reset(2, 2);
  scratch.Suspend(1, 0, boolean);
  Check(scratch.Withheld(0) && *scratch.Withheld(0) == boolean && !scratch.Withheld(1));
}
void SharedExpressionDeltas() {
  for (bool reverse : {false, true}) {
    // Bootstrap with an existing replacement. Its source must notify
    // the replacement and its own syntax parent, in either ID order.
    Fixture f(2, reverse);
    const auto producer = f.reads[0], target = f.reads[1];
    PhaseArena memory;
    analysis::MethodAnalysisContext::Recovery method(
        f.tree, &f.original, f.order, f.equations, f.plan.primitives, &memory);
    FlowKindScratch scratch;
    const auto compare = [&](bool replace, bool edit_source) {
      if (replace) f.plan.replacements[target.value] = producer;
      else f.plan.replacements[target.value].reset();
      if (edit_source) f.plan.read_literals[producer.value] = PrimitiveId{1};
      else f.plan.read_literals[producer.value].reset();
      auto input = f.Input();
      auto projection = f.Projection();
      const auto cold = TryPrepareRecoveryProjection(f.tree, projection, input, nullptr);
      input.method = &method;
      input.canonical_order = method.Order();
      projection.checked_inputs = &method.inputs;
      const auto warm = TryPrepareRecoveryProjection(f.tree, projection, input, &scratch);
      Check(cold.index() == warm.index());
      if (const auto* error = std::get_if<TreeStructureError>(&cold)) {
        Check(*error == std::get<TreeStructureError>(warm));
      } else if (const auto* expected = std::get_if<RecoveryProjection>(&cold)) {
        const auto& actual = std::get<RecoveryProjection>(warm);
        Check(actual.expressions.roots == expected->expressions.roots);
        Check(actual.flow.normal_kinds == expected->flow.normal_kinds);
        Check(actual.expressions.evaluations == expected->expressions.evaluations);
        Check(actual.initialized_reads == expected->initialized_reads);
      }
      Check(method.base && method.base->rows.get_allocator().resource() == &memory);
      const auto& delta = method.candidate;
      Check(delta.affected[producer.value] == edit_source);
      Check(delta.affected[f.results[0].value] == edit_source);
      Check(delta.affected[target.value] == (!replace || edit_source));
      Check(delta.affected[f.results[1].value] == (!replace || edit_source));
      Check(delta.changed_edges.size() == (replace ? 0U : 1U));
      Check(delta.changed_bindings.size() == (replace ? 0U : 1U) + (edit_source ? 1U : 0U));
    };
    compare(true, false);
    compare(true, true);
    compare(false, true);
    compare(false, false);
    compare(true, false);
  }
  {
    // Repeated operands of one parent need a single notification, even
    // when visits to a different child are interleaved.
    PhaseArena arena;
    analysis::MethodAnalysisContext::Recovery::Base base(&arena);
    base.rows.resize(2);
    for (unsigned i : {0U, 2U, 5U}) {
      base.Connect(0, ExprId{i});
      base.Connect(1, ExprId{0});
      base.Connect(0, ExprId{i});
    }
    Check(base.parents.size() == 3 && !base.rows[1].multiple);
    std::vector<ExprId> uses;
    base.VisitParents(base.rows[0], [&](ExprId id) { uses.push_back(id); });
    Check(uses == std::vector<ExprId>{ExprId{5}, ExprId{2}, ExprId{0}});
    uses.clear();
    base.VisitParents(base.rows[1], [&](ExprId id) { uses.push_back(id); });
    Check(uses == std::vector<ExprId>{ExprId{0}});
  }
  for (bool reverse : {false, true}) {
    Fixture f(4, reverse);
    // This shared input is a legal postorder dependency. The adapter
    // still independently checks whether the occurrence can be emitted.
    const auto shared = f.reads[0];
    for (auto index : {1U, 2U})
      std::get<UnaryExpr>(f.tree.expressions[f.results[index].value].expression).operand = shared;
    analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
    FlowKindScratch scratch;
    for (bool override_read : {false, true, true, false, false}) {
      if (override_read) f.plan.read_literals[shared.value] = PrimitiveId{1};
      else f.plan.read_literals[shared.value].reset();
      auto input = f.Input();
      auto projection = f.Projection();
      const auto cold = TryPrepareRecoveryProjection(f.tree, projection, input, nullptr);
      projection.checked_inputs = &method.inputs;
      input.canonical_order = method.Order();
      input.method = &method;
      const auto warm = TryPrepareRecoveryProjection(f.tree, projection, input, &scratch);
      Check(warm.index() == cold.index());
      if (const auto* error = std::get_if<TreeStructureError>(&cold)) {
        Check(*error == std::get<TreeStructureError>(warm));
      } else if (const auto* expected = std::get_if<RecoveryProjection>(&cold)) {
        const auto& actual = std::get<RecoveryProjection>(warm);
        Check(actual.flow.normal_kinds == expected->flow.normal_kinds);
        Check(actual.expressions.evaluations == expected->expressions.evaluations);
        Check(actual.initialized_reads == expected->initialized_reads);
      }
      Check(method.base && method.Order());
      const auto& rows = method.base->rows;
      const auto& source = rows.at(method.Order()->Rank(shared).value());
      std::vector<ExprId> parents;
      method.base->VisitParents(source, [&](ExprId parent) { parents.push_back(parent); });
      Check(parents == std::vector<ExprId>{f.results[2], f.results[1], f.results[0]});
      for (auto index : {0U, 1U, 2U})
        Check(method.candidate.affected[f.results[index].value] == override_read);
      Check(!method.candidate.affected[f.results[3].value]);
      if (method.refinement.ready)
        for (const auto& row : method.refinement.rows) Check(!row.child_changed);
      Check(!method.candidate.affected[f.reads[1].value]);
    }
  }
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
            // A cached and an uncached path can agree on the wrong effect.
            // Check the independent lexical and module loading rules too.
            const bool required = !receiver && use == ExpressionEvaluation::kRequired &&
                (id == b || state != FlowReadCompletion::kInitialized);
            const auto expected = required
                ? NormalValueEffects(f.tree.expressions[id.value].expression, {}, kSourceResourceFailures)
                : SourceEffects{};
            Check(cold.retention == expected.Evaluation() && cold.intrinsic == expected);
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
    static_assert(sizeof(Recovery::SettledTransfer) < sizeof(Recovery::SettledAnalysis));
    Recovery::SettledTransfer join;
    Check(join.Merge(number, boolean) == both);
    Check(join.Merge(boolean, number) == both);
    // Reversed activation reuses the old union without rewriting its
    // key. An ordered transfer must still reject the reverse lookup.
    Check(join.Matches(number.kinds, boolean.kinds, both.truth));
    Check(!join.Matches(boolean.kinds, number.kinds, both.truth));
    const NormalValueDomain yes{K::Boolean(), TruthDomains::Truthy()};
    const NormalValueDomain nonzero{K::Number(), TruthDomains::Truthy()};
    Check(join.Merge(yes, nonzero) == yes.Join(nonzero));
    Check(join.output.truth == TruthDomains::Truthy());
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
      Check(direct.flow.normal_kinds == incremental.flow.normal_kinds);
      Check(a.literals == b.literals && a.bindings == b.bindings);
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
      const auto capacity = b.roots.capacity();
      const auto property_capacity = incremental.flow.properties.capacity();
      const auto region_capacity = incremental.flow.original_regions.capacity();
      scratch.Retire(incremental);
      Check(scratch.graph.properties.empty() && scratch.graph.properties.capacity() == property_capacity);
      Check(scratch.graph.original_regions.empty() && scratch.graph.original_regions.capacity() == region_capacity);
      auto& retired = scratch.expression_storage;
      Check(retired.roots.size() == f.tree.expressions.size() && retired.roots.capacity() == capacity);
      Check(retired.bindings.empty() && retired.literals.empty() && retired.normal_stores.empty());
      std::ranges::fill(retired.roots, ExprId{UINT32_MAX});
      std::ranges::fill(retired.lexical, LexicalDependency::kEnclosingEnvironment);
      std::ranges::fill(retired.evaluations, ExpressionEvaluation::kRequired);
      Check(scratch.work_initialized.empty() && scratch.work_reached.empty());
      scratch.work_initialized.assign(f.tree.expressions.size(), 0xff);
      scratch.work_reached.assign(direct.flow.events.size(), 0xff);
    };
    compare();
    Check(bool(method.base));
    Check(method.refinement.ready);
    compare();
    Check(method.refinement.ready && method.refinement.rows.size() == f.tree.expressions.size());
    for (const auto id : f.order) {
      const auto& row = method.refinement.rows.at(id.value);
      Check(!row.child_changed);
    }
    Check(method.candidate.changed_edges.empty() && method.candidate.changed_bindings.empty());
    Check(std::ranges::count(method.candidate.affected, 1) == 0);
    Check(!scratch.forwards.empty());
    Check(std::ranges::any_of(scratch.forward_heads, [](auto id) { return id.has_value(); }));
    // Poison each recycled column. The next comparison must still agree
    // with an independent cold projection.
    auto& spare = scratch.binding_storage;
    Check(spare.states.empty() && spare.canonical.empty() && spare.read_sources.empty());
    Check(spare.states.capacity() > 0);
    auto& work = scratch.binding_buffers;
    Check(work.actions.slots.empty() && work.actions.packed.empty());
    Check(work.paths.maps.empty() && work.paths.states.empty());
    auto& init = work.initialization;
    Check(init.points.empty() && init.incoming.empty() && init.clear_flags.empty());
    Check(init.observations.empty() && init.clauses.empty());
    work.actions.slots.push_back(UINT32_MAX);
    work.actions.packed.push_back(UINT32_MAX);
    work.paths.maps.push_back({});
    auto& stale = work.paths.states.emplace_back();
    stale.callback = FlowPoint{UINT32_MAX - 1};
    stale.rank = UINT32_MAX;
    init.incoming.emplace_back().Add(0);
    init.points.assign(1, 0xff);
    init.clear_flags.assign(1, 0xff);
    init.observations.emplace_back(FlowInitializationId{UINT32_MAX});
    init.clauses.push_back({FlowInitializationId{UINT32_MAX}, FlowInitializationId{UINT32_MAX}, {}});
    spare.states.push_back({});
    spare.canonical.push_back(FlowPoint{UINT32_MAX});
    spare.read_sources.push_back(FlowPoint{UINT32_MAX});
    scratch.aliases.Reset(scratch.aliases.size() + 1);
    scratch.joins.push_back({UINT32_MAX, UINT32_MAX, true});
    // Neither active nor dormant links can escape the candidate.
    for (auto& row : scratch.forwards) row.next = FlowLink(0);
    scratch.EdgeRows().Begin(66, 1);
    for (unsigned i : {0U, 1U, 31U, 32U, 65U}) {
      auto& edge = scratch.EdgeRows().Bind(i);
      edge.commits = edge.forwards = edge.callbacks = FlowLink(0);
    }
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
    Check(scratch.occurrences.at(f.reads[2].value).occurrence == FlowKindScratch::ValueOccurrence::kOverride);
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
        Check(std::ranges::count(outer.MethodOverrides(), f.values[1]) == 1);
        Check(std::get<FlowExpressionValue>(outer.Rows()[f.values[1].value]).expression == call);
        {
          const ProjectionEquations nested(f.tree, input, scratch);
          Check(nested.Rows().data() != initial);
          Check(std::ranges::equal(nested.MethodOverrides(), outer.MethodOverrides()));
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
    for (const auto id : {callee, call, f.values[1], f.stores[1]})
      Check(method.candidate.affected[id.value]);
    Check(!method.candidate.affected[f.results[1].value]);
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
    std::weak_ptr<const FlowTopologyIndex> lifetime;
    const abcd::analysis::DominatorNode* nodes = nullptr;
    {
      const auto initial = build();
      Check(topology.Matches(flow));
      Check(retained->order.verified_links && topology.VerifiedLinks());
      lifetime = topology.Index();
      nodes = topology.Index()->tree.nodes.data();
      Check(retained->order.Tree().nodes.data() == nodes);
      // An early verifier and the subsequent initialization pass must
      // borrow the same immutable tree, including after a payload change.
      FlowDominanceCache verifier(flow, &topology);
      Check(!verifier.PriorMatch(flow, topology).has_value());
      const auto saved_effect = flow.events.front().effect;
      flow.events.front().effect = saved_effect == ExpressionEvaluation::kRequired
          ? ExpressionEvaluation::kInert : ExpressionEvaluation::kRequired;
      Check(verifier.For(flow).Tree().nodes.data() == nodes);
      Check(verifier.PriorMatch(flow, topology) == true);
      flow.events.front().effect = saved_effect;
      RecoveryTopology different;
      Check(!verifier.PriorMatch(flow, different).has_value());
      const auto again = std::get<FlowInitializationProgram>(
          BuildFlowInitializationProgram(flow, &retained, &topology, &verifier));
      Check(!verifier.PriorMatch(flow, topology).has_value() && !verifier.Take(flow));
      Check(initial.states == again.states && initial.observations == again.observations &&
            initial.clauses.size() == again.clauses.size() && retained->order.Matches(flow));
      Check(retained->order.Tree().nodes.data() == nodes);
      const auto entry = flow.entry;
      flow.entry = FlowPoint{static_cast<std::uint32_t>(flow.events.size())};
      Check(!topology.Matches(flow) && !retained->order.Matches(flow));
      flow.entry = entry;
      // A new activity revision requires a fresh structural comparison.
      // Changing only the completion kind keeps both dimensions and links.
      Check(verifier.For(flow).Tree().nodes.data() == nodes);
      const auto original = flow.edges.front().completion;
      flow.edges.front().completion = original == FlowCompletion::kThrow
          ? FlowCompletion::kNormal : FlowCompletion::kThrow;
      ++flow.edge_activity_revision;
      Check(!verifier.PriorMatch(flow, topology).has_value() && !topology.Matches(flow));
      Check(verifier.For(flow).Tree().nodes.data() != nodes);
      Check(verifier.PriorMatch(flow, topology) == false);
      flow.edges.front().completion = original;
      ++flow.edge_activity_revision;
      Check(verifier.For(flow).Tree().nodes.data() == nodes && verifier.PriorMatch(flow, topology) == true);
      const auto restored = std::get<FlowInitializationProgram>(
          BuildFlowInitializationProgram(flow, &retained, &topology, &verifier));
      Check(restored.observations == initial.observations && retained->order.Matches(flow));
      Check(retained->order.verified_links);
      flow.edges.front().active = !flow.edges.front().active;
      Check(!topology.Matches(flow));
      flow.edges.front().active = !flow.edges.front().active;
      std::swap(flow.edges.front().to, flow.edges.front().from);
      Check(!topology.Matches(flow));
      std::swap(flow.edges.front().to, flow.edges.front().from);
      Check(topology.Matches(flow));
    }
    topology = RecoveryTopology{};
    Check(!lifetime.expired() && retained->order.Matches(flow));
    Check(retained->order.Tree().nodes.data() == nodes);
    retained.reset();
    Check(lifetime.expired());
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
    // Deliver the witness before traversal, on the incoming edge, or
    // after a separate state dispatch. A later active exit can still
    // revoke the read even if its normal continuation already opened.
    for (unsigned timing : {0U, 1U, 2U, 3U, 4U}) for (bool withdraw : {false, true, false}) {
      auto program = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
      const FlowInitializationId state{static_cast<std::uint32_t>(program.states++)};
      program.observations.at(read - flow.references.begin()) = state;
      if (timing >= 3) {
        // Share the dynamic witness across distinct physical reads.
        // Withhold one prior certificate to exercise all-or-none fallback.
        for (auto site_id : f.reads) {
          const auto it = std::ranges::find_if(flow.references, [&](const FlowReference& ref) {
            const auto* id = std::get_if<ExprId>(&ref.site);
            return ref.kind == FlowReferenceKind::kRead && id && *id == site_id;
          });
          Check(it != flow.references.end());
          program.observations.at(it - flow.references.begin()) = state;
        }
        if (timing == 4) method.refinement.rows.at(f.reads[1].value).read = false;
      }
      if (timing == 2) {
        const FlowInitializationId source{static_cast<std::uint32_t>(program.states++)};
        program.clauses.push_back({state, source, {}});
        program.clauses.push_back({source, FlowInitializationValue::kInitialized, *entry});
      } else {
        program.clauses.push_back({state, FlowInitializationValue::kInitialized,
                                   timing ? FlowLink{*entry} : FlowLink{}});
      }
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
    // A same-size reset invalidates either half of a borrowed event proof.
    RecoveryFlow flow;
    flow.events.resize(2);
    FlowKindScratch local;
    SolvedEventProofs proofs;
    local.Reset(2, 0);
    local.traversal.Refresh(flow);
    proofs.Bind(flow, local.traversal, local);
    Check(proofs.Matches(flow));
    local.Reset(2, 0);
    Check(!proofs.Matches(flow));
    proofs.Bind(flow, local.traversal, local);
    Check(proofs.Matches(flow));
    local.traversal.Refresh(flow);
    Check(!proofs.Matches(flow));
    proofs.Bind(flow, local.traversal, local);
    Check(proofs.Matches(flow));
    {
      FlowTraversal::Replay abandoned(local.traversal, flow);
      Check(abandoned.HasBase() && !proofs.Matches(flow));
      Check(!local.traversal.Size() && !local.traversal.CoversAllEdges());
    }
    Check(!proofs.Matches(flow));
    {
      FlowTraversal::Replay old(local.traversal, flow);
      local.traversal.Refresh(flow);  // A different publication supersedes old.
      bool refused = false;
      try { old.Link({0}, {1}, FlowCompletion::kNormal, FlowLink{0}, {}); }
      catch (TreeStructureError error) { refused = error == TreeStructureError::kOwnership; }
      Check(refused);
      const auto current = local.traversal.ProofRevision();
      refused = false;
      try { local.traversal.Refresh(flow, &old); }
      catch (TreeStructureError error) { refused = error == TreeStructureError::kOwnership; }
      Check(refused && local.traversal.ProofRevision() == current);
      local.traversal.guards.Begin(1);
      local.traversal.guards.Bind(0, 1);
    }
    Check(local.traversal.Size() == 2 && local.traversal.guards.First(1) == FlowLink{0});
  }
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
    auto init = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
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
    auto compressed = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(
        flow, nullptr, nullptr, nullptr, nullptr, FlowObservationLayout::kInitializedPrefix));
    const auto compared = std::get<FlowNormalKinds>(
        AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion, &compressed));
    Check(compared.initialized_reads == owned.initialized_reads && compared.read_completions == owned.read_completions);
    Check(compared.expressions == owned.expressions && compared.truths == owned.truths);
    Check(compared.executable == owned.executable && compared.reached == owned.reached);
    Check(compared.original_effects == owned.original_effects && compared.captured_inputs == owned.captured_inputs);
    ++compressed.initialized_prefix;
    Check(std::get<TreeStructureError>(AnalyzeFlowNormalKinds(
        f.tree, flow, states, input, &completion, &compressed)) == TreeStructureError::kOwnership);
    auto compact = std::get<FlowValueStates>(
        BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true));
    Check(compact.states.size() <= states.states.size());
    Check(compact.read_sources.empty() || compact.read_sources.size() == flow.references.size());
    const auto joined = std::get<FlowNormalKinds>(
        AnalyzeFlowNormalKinds(f.tree, flow, compact, input, &completion, &init));
    Check(joined.expressions == owned.expressions && joined.truths == owned.truths);
    Check(joined.executable == owned.executable && joined.reached == owned.reached);
    Check(joined.initialized_reads == owned.initialized_reads && joined.original_effects == owned.original_effects);
    Check(joined.read_completions == owned.read_completions && joined.captured_inputs == owned.captured_inputs);
    RecoveryFlow::BindingTransfers units(flow, local.binding_units);
    auto foreign = flow;
    SolvedEventProofs event_proofs;
    Check(!units.Matches(foreign));
    Check(std::get<TreeStructureError>(SolveProjectionDomains(
        f.tree, foreign, states, completion, init, equations, units, event_proofs)) == TreeStructureError::kOwnership);
    Check(before == foreign.events && init.owner == &flow);
    const auto published = std::get<FlowNormalKinds>(
        SolveProjectionDomains(f.tree, flow, states, completion, init, equations, units, event_proofs));
    Check(before == flow.events && event_proofs.Matches(flow));
    Check(std::get<TreeStructureError>(RefineRecoveryFlowEffects(foreign, f.tree,
        model.expressions.evaluations, model.expressions.normal_stores, published.executable,
        nullptr, local.stores, &event_proofs)) == TreeStructureError::kOwnership);
    Check(before == foreign.events && event_proofs.Matches(flow));
    Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(flow, f.tree,
        model.expressions.evaluations, model.expressions.normal_stores, published.executable,
        nullptr, local.stores, &event_proofs)));
    Check(!event_proofs.Matches(flow));
    Check(!init.owner);
    Check(std::get<TreeStructureError>(AnalyzeFlowNormalKinds(
        f.tree, flow, states, input, &completion, &init)) == TreeStructureError::kOwnership);
    Check(published.original_effects.empty() && published.read_completions.empty());
    // This projection has locals but no SSA entry or
    // result witnesses. Neither scratch column should be materialized.
    Check(!flow.bindings.empty() && local.entries.empty() && local.original_results.empty());
    Check(published.captured_inputs.empty() && flow.captured_inputs.size() == owned.captured_inputs.size());
    for (std::size_t i = 0; i < owned.captured_inputs.size(); ++i)
      Check(flow.captured_inputs[i].kinds == owned.captured_inputs[i]);
    Check(owned.expressions == published.expressions && owned.truths == published.truths);
    Check(owned.executable == published.executable && owned.initialized_reads == published.initialized_reads);
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      Check(flow.events[i].original_effect_valid == owned.original_effects.at(i));
      Check(flow.events[i].read_completion == owned.read_completions.at(i));
    }
    const auto write = std::ranges::find(flow.references, FlowReferenceKind::kWrite, &FlowReference::kind);
    Check(write != flow.references.end());
    const auto linked = flow.events.at(write->point.value).definition;
    Check(states.writes.ContainsAfterDefinition(write->point, write->binding) ||
          (linked && flow.definitions.at(linked->value).point == write->point &&
           flow.definitions.at(linked->value).binding == write->binding));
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
    Check(trial.flow.normal_kinds == fresh.flow.normal_kinds);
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
    Check(full.kinds == reused.flow.normal_kinds);
    Check(full.normal_stores == reused.expressions.normal_stores);
    Check(fresh.flow.normal_truths == reused.flow.normal_truths);
    Check(fresh.initialized_reads == reused.initialized_reads);
    Check(fresh.expressions.evaluations == reused.expressions.evaluations);
    Check(fresh.flow.edges.size() == reused.flow.edges.size());
    for (std::size_t i = 0; i < fresh.flow.edges.size(); ++i)
      Check(fresh.flow.edges[i].active == reused.flow.edges[i].active);
    Check(scratch.equations.empty());
    Check(scratch.occurrences.size() == f.tree.expressions.size());
    Check(scratch.traversal.Size() == reused.flow.events.size());
    for (std::size_t i = 0; i < reused.flow.events.size(); ++i)
      Check(reused.flow.events[i].read_completion == fresh.flow.events[i].read_completion);
    std::vector<bool> mapped(scratch.EdgeRows().size());
    Check(trial.flow.edges.size() == reused.flow.edges.size());
    for (std::uint32_t edge = 0; edge < trial.flow.edges.size(); ++edge) {
      if (const auto row = scratch.EdgeRows().Find(edge)) {
        Check(*row < mapped.size() && !mapped[*row]);
        const auto& event = scratch.traversal[trial.flow.edges[edge].from.value];
        Check(event.inputs);
        if (scratch.EdgeRows()[*row].callbacks) Check(event.callbacks);
        mapped[*row] = true;
      }
    }
    Check(std::ranges::all_of(mapped, [](bool present) { return present; }));
    const auto event_capacity = reused.flow.events.capacity();
    const auto edge_capacity = reused.flow.edges.capacity();
    const auto kind_capacity = reused.flow.normal_kinds.capacity();
    scratch.graph.Retire(reused.flow);
    Check(scratch.graph.normal_kinds.empty() && scratch.graph.normal_kinds.capacity() == kind_capacity);
    Check(trial.flow.normal_kinds == fresh.flow.normal_kinds);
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
    std::fill(scratch.initialization_heads.begin(), scratch.initialization_heads.end(), FlowLink(0));
    Check(scratch.traversal.Size() == fresh.flow.events.size());
    for (std::size_t point = 0; point < scratch.traversal.Size(); ++point)
      scratch.traversal.SetReadCompletion(point, FlowReadCompletion::kInitialized);
    for (std::size_t point = 0; point < scratch.traversal.Size(); ++point)
      scratch.traversal.AwaitInput(point);
    for (auto& page : scratch.withheld)
      std::fill(page.begin(), page.end(), NormalValueDomain{analysis::ValueKinds::Language()});
    for (auto& state : scratch.nodes) {
      state.resolved = true;
      state.result = FlowKindScratch::NodeState::Result::kCanonical;
    }
    for (auto& store : scratch.stores) {
      store.policy = FlowStoreState::Policy::kInitialization;
      store.Publish(true);
    }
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
    scratch.Pending().push_back({0});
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
using ArenaEquations = std::pmr::vector<FlowValueEquation>;
static_assert(std::is_constructible_v<ProjectionInputs, RecoveryProjection&,
    BindingInitializers&, FunctionTree&, ArenaEquations&, PrimitiveId, RecoveryCost&>);
static_assert(!std::is_constructible_v<ProjectionInputs, RecoveryProjection&,
    BindingInitializers&, FunctionTree&, ArenaEquations&&, PrimitiveId, RecoveryCost&>);
static_assert(!std::is_constructible_v<ProjectionInputs, RecoveryProjection&&,
    BindingInitializers&, FunctionTree&, BaseEquations&, PrimitiveId, RecoveryCost&>);
static_assert(!std::is_constructible_v<ProjectionInputs, RecoveryProjection&,
    BindingInitializers&, FunctionTree&, BaseEquations&&, PrimitiveId, RecoveryCost&>);

void CheckLivenessRetirement() {
  RecoveryProjection projection;
  auto& flow = projection.flow;
  flow.entry = {0};
  flow.events.resize(2);
  flow.bindings.resize(1);
  flow.bindings.front().kind = BindingKind::kLocal;
  flow.definitions.push_back({{0}, {0}, FlowDefinitionKind::kUndefined});
  flow.events[0].definition = FlowDefinitionId{0};
  flow.events[1].read = SymbolId{0};
  flow.edges.push_back({{0}, {1}});
  flow.events[0].outgoing = 0;
  flow.events[1].incoming = 0;
  const BindingInitializers plan{};
  const FunctionTree tree{};
  const BaseEquations equations;
  RecoveryCost cost{};
  FlowKindStorage rows;
  const ProjectionInputs inputs{projection, plan, tree, equations, {}, cost,
      FlowReadLayout::kPhysical, nullptr, &rows};
  ProjectionAnalyses first(inputs);
  const auto& live = first.Liveness();
  const auto& demand = first.Demand();
  Check(live.live_definitions[0] && demand.definitions[0] && live.reachable[1]);
  const auto* reached = live.reachable.data();
  const auto* all = live.live_definitions.data();
  const auto* observable = demand.definitions.data();
  Check(all != observable);
  {
    ProjectionAnalyses other(inputs);
    Check(other.Liveness().reachable.data() != reached);
    Check(other.Demand().definitions.data() != observable);
    first.Retain({});
    Check(rows.work_reached.empty() && rows.live_definitions.empty() &&
          rows.demanded_definitions.empty());
    Check(other.Liveness().reachable[1] && other.Demand().definitions[0]);
    Check(first.Liveness().reachable.data() == reached);
    Check(first.Liveness().live_definitions.data() == all);
    Check(first.Demand().definitions.data() == observable);
  }
  first.Retain({});
  flow.events[0].outgoing = {};
  flow.events[1].incoming = {};
  flow.edges.clear();
  ProjectionAnalyses next(inputs);
  Check(!next.Liveness().reachable[1] && !next.Liveness().live_definitions[0]);
  Check(!next.Demand().definitions[0]);
}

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
    BindingPathIndex spare;
    const ProjectionInputs inputs{projection, plan, tree, equations, {}, cost, FlowReadLayout::kPhysical, &spare};
    for (const bool live_first : {false,true}) {
      ProjectionAnalyses scope(inputs);
      Check(!scope.HasPaths() && !scope.HasLiveness());
      if (live_first) (void)scope.Liveness();
      else (void)scope.Demand();
      Check(scope.HasPaths()==(count>kDirectBindingFlowSize));
      Check(spare.states.empty() && spare.states.capacity() == 0);
      const auto& a=scope.Liveness();
      const auto& b=scope.Demand();
      Check(!scope.HasPaths() && &scope.Liveness()==&a && &scope.Demand()==&b);
      Check(spare.states.empty() && (spare.states.capacity() >= count) == (count > kDirectBindingFlowSize));
      Check(a.live_definitions==live.live_definitions && a.reachable==live.reachable);
      Check(a.live_in.size()==live.live_in.size() && a.unavailable.size()==live.unavailable.size());
      for (const auto fact:live.live_in) Check(a.live_in.Contains(fact));
      for (const auto fact:live.unavailable) Check(a.unavailable.Contains(fact));
      Check(b.owner==&flow && b.definitions==demand.definitions && b.retained==demand.retained);
    }
    if (count > kDirectBindingFlowSize) {
      {
        ProjectionAnalyses single(inputs);
        (void)single.Demand();
        Check(single.HasPaths() && !spare.states.capacity());
      }
      Check(spare.states.empty() && spare.states.capacity() >= count);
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

void CheckRefinedBindingPaths() {
  for (bool reverse : {false, true}) {
    Fixture f(24, reverse);
    analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
    auto input = f.Input();
    input.canonical_order = method.Order();
    input.method = &method;
    auto projection = f.Projection();
    projection.checked_inputs = &method.inputs;
    FlowKindScratch scratch;
    for (bool stale : {false, true, false}) {
      auto prepared = TryPrepareRecoveryProjection(f.tree, projection, input, &scratch);
      auto model = std::get<RecoveryProjection>(std::move(prepared));
      auto& flow = model.flow;
      Check(flow.retired_edges && model.binding_actions);
      if (stale) {
        ++flow.edge_activity_revision;
        Check(!model.TakeLivenessPaths());
      } else {
        const auto paths = model.TakeLivenessPaths();
        Check(paths && !model.TakeLivenessPaths());
        const BindingPaths cold(flow, BindingActions(flow));
        for (unsigned i = 0; i < flow.events.size(); ++i) {
          for (unsigned j = 0; j < flow.bindings.size(); ++j) {
            const LiveBinding fact{{i}, {j}};
            Check(paths->Source(fact, false) == cold.Source(fact, false));
          }
        }
      }
      scratch.Retire(model);
    }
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
      // The emission stream must cover every read once, in physical order.
      // Writes can be interleaved. Demand and all-reads still own different
      // root policies, regardless of which consumer runs first.
      std::size_t cursor = 0;
      const auto& graph = projected.flow;
      for (const auto& ref : graph.references) {
        if (ref.kind != FlowReferenceKind::kRead) continue;
        while (cursor < graph.events.size() && !graph.events[cursor].read) ++cursor;
        Check(cursor == ref.point.value && cursor < graph.events.size());
        Check(graph.events[cursor].read == ref.binding);
        ++cursor;
      }
      while (cursor < graph.events.size()) Check(!graph.events[cursor++].read);
      const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(sample.flow));
      const ProjectionInputs inputs{projected, f.plan, f.tree, f.equations, {}, cost,
                                    FlowReadLayout::kEmittedReferences};
      ProjectionAnalyses queries(inputs);
      if (reverse) {
        (void)queries.Demand();
        Check(projected.TakeReachability() == live.reachable);
      }
      const auto& indexed = queries.Liveness();
      Check(indexed.reachable == live.reachable && indexed.live_definitions == live.live_definitions);
      Check(indexed.live_in.size() == live.live_in.size() && indexed.unavailable.size() == live.unavailable.size());
      for (const auto fact : live.live_in) Check(indexed.live_in.Contains(fact));
      for (const auto fact : live.unavailable) Check(indexed.unavailable.Contains(fact));
      Check(queries.Demand().definitions == demand.definitions && queries.Demand().retained == demand.retained);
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
    Check(scope.Statements().rows.empty() && !scope.HasLiveness() && !scope.HasPaths());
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

void CheckWriteCoverage() {
  RecoveryFlow flow;
  flow.events.resize(4);
  flow.bindings.resize(3);
  flow.definitions.push_back({{1}, {0}, FlowDefinitionKind::kAssignment});
  flow.events[1].definition = FlowDefinitionId{0};
  flow.events[2].definition = FlowDefinitionId{0};  // Binding matches, point does not.
  flow.bindings[2].allocation = FlowPoint{1};
  const FlowReference matched{{1}, {0}, FlowReferenceKind::kWrite, ExprId{0}};
  const FlowReference unlinked{{2}, {0}, FlowReferenceKind::kWrite, ExprId{1}};
  const FlowReference other{{1}, {1}, FlowReferenceKind::kWrite, ExprId{2}};
  const FlowReference read{{3}, {0}, FlowReferenceKind::kRead, ExprId{3}};
  FlowWrites writes;
  BindingActions::Storage spare;
  const auto compare = [&](std::initializer_list<FlowReference> references, bool unique) {
    flow.references = references;
    unsigned reads = 0, definitions = 0;
    const auto tail = writes.Index(flow, [&](const FlowReference& ref) {
      Check(ref.kind == FlowReferenceKind::kRead && ref.point == read.point);
      ++reads;
    });
    Check(writes.SupportsKindSolver() == unique && reads == 1);
    BindingActions fused(tail, &spare, [&](const FlowDefinition& def) {
      Check(&def == &flow.definitions.front());
      ++definitions;
    }, nullptr);
    const BindingActions full(flow);
    Check(definitions == 1 && fused.Size() == full.Size());
    for (std::uint32_t i = 0; i < flow.events.size(); ++i)
      Check(std::ranges::equal(fused.ActionsAt({i}), full.ActionsAt({i})));
    std::move(fused).Retire(spare);
  };
  compare({matched, read, matched}, true);
  Check(!writes.ContainsAfterDefinition({1}, {0}));
  compare({matched, read, unlinked, unlinked}, true);
  Check(writes.ContainsAfterDefinition({2}, {0}));
  compare({matched, read, other}, false);
  compare({other, read, matched}, false);
  compare({other, read, other}, true);
  Check(writes.ContainsAfterDefinition({1}, {1}));
  compare({matched, read}, true);
  Check(!writes.ContainsAfterDefinition({1}, {1}) && !writes.ContainsAfterDefinition({1}, {0}));
}

void CheckCanonicalExtent() {
  RecoveryFlow flow;
  flow.events.resize(3);
  flow.bindings.resize(1);
  flow.edges.push_back({{0}, {1}, FlowCompletion::kNormal, {}, {}});
  flow.events[0].outgoing = 0;
  flow.events[1].incoming = 0;
  flow.references.push_back({{0}, {0}, FlowReferenceKind::kRead, {}});
  flow.references.push_back({{2}, {0}, FlowReferenceKind::kRead, {}});  // Unreachable.
  const auto build = [&](FlowValueStorage* spare) {
    return std::get<FlowValueStates>(
        BuildFlowValueStates(flow, nullptr, nullptr, nullptr, nullptr, nullptr, false, spare));
  };
  auto identity = build(nullptr);
  Check(identity.HasCanonicalLayout() && identity.canonical.empty() && identity.states.size() == 2);
  Check(identity.CanonicalPoint(0).value == 0 && identity.CanonicalPoint(1).value == 2);
  ++identity.identity_count;
  Check(!identity.HasCanonicalLayout());
  --identity.identity_count;
  // The root is already queued. The new query must still keep its own guard.
  flow.references.push_back({{1}, {0}, FlowReferenceKind::kRead, {}});
  auto mixed = build(&identity);
  Check(mixed.HasCanonicalLayout() && mixed.canonical.size() == 3);
  Check(mixed.CanonicalPoint(1).value == 0 && mixed.CanonicalPoint(2).value == 2);
  mixed.canonical.clear();
  Check(!mixed.HasCanonicalLayout());
  flow.references.pop_back();
  auto recycled = build(&mixed);
  Check(recycled.HasCanonicalLayout() && recycled.canonical.empty() && recycled.identity_count == 2);
}

void SharedActionsKeepSeparatePaths() {
  CheckWriteCoverage();
  CheckCanonicalExtent();
  // Compare both layouts with a dense oracle. The first ID at a point
  // need not be the smallest, and duplicates can span all three sources.
  for (bool reverse : {false, true}) {
    BindingActions::Storage storage;
    for (bool mixed : {false, true, false}) {
      RecoveryFlow graph;
      graph.events.resize(19);
      graph.bindings.resize(11);
      const auto point = [&](unsigned i) { return FlowPoint{reverse ? 17 - i : i}; };
      for (unsigned i : {1U, 4U, 7U, 13U}) {
        const SymbolId binding{i % 11};
        graph.definitions.push_back({point(i), binding, FlowDefinitionKind::kAssignment});
        graph.references.push_back({point(i), binding, FlowReferenceKind::kWrite, ExprId{0}});
        graph.bindings[binding.value].allocation = point(i);
      }
      if (mixed) {
        for (unsigned i : {13U, 4U, 1U, 4U, 7U, 13U})
          for (unsigned b : {9U, 0U, 7U, 2U, 9U})
            graph.references.push_back({point(i), {b}, FlowReferenceKind::kWrite, ExprId{0}});
      }
      BindingActions actions(graph, &storage);
      std::size_t count = 0;
      for (unsigned i = 0; i < graph.events.size(); ++i) {
        std::vector<unsigned> expected;
        for (const auto& d : graph.definitions) if (d.point.value == i) expected.push_back(d.binding.value);
        for (const auto& r : graph.references) if (r.point.value == i) expected.push_back(r.binding.value);
        for (unsigned b = 0; b < graph.bindings.size(); ++b)
          if (graph.bindings[b].allocation == FlowPoint{i}) expected.push_back(b);
        std::sort(expected.begin(), expected.end());
        expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
        Check(std::ranges::equal(actions.ActionsAt({i}), expected));
        count += expected.size();
      }
      Check(actions.Size() == count && actions.ActionsAt({UINT32_MAX}).empty());
      std::move(actions).Retire(storage);
      Check(storage.slots.empty() && storage.packed.empty());
      if (mixed) Check(storage.packed.capacity() >= count);
    }
  }
  {
    RecoveryFlow flow;
    flow.events.resize(2);
    flow.bindings.resize(2);
    flow.bindings[0].allocation = FlowPoint{0};
    flow.bindings[1].allocation = FlowPoint{0};
    flow.definitions.resize(1);
    flow.definitions[0].point = FlowPoint{0};
    flow.definitions[0].binding = SymbolId{0};
    flow.events[0].definition = FlowDefinitionId{0};
    flow.references.push_back({{0}, {0}, FlowReferenceKind::kWrite, {}});
    BindingActions first(flow);
    const auto row = first.ActionsAt({0});
    Check(row.size() == 2 && row[0] == 0 && row[1] == 1);
    BindingActions::Storage spare;
    std::move(first).Retire(spare);
    Check(spare.slots.empty() && spare.packed.empty());
    // A link to a definition at a different point cannot suppress an action.
    flow.bindings[0].allocation = FlowPoint{1};
    flow.bindings[1].allocation.reset();
    flow.events[1].definition = FlowDefinitionId{0};
    BindingActions next(flow, &spare);
    Check(next.Size() == 2 && next.ActionsAt({0}).size() == 1 && next.ActionsAt({1}).size() == 1);
  }
  // Uneven trees mix terminal and internal links. Branches must retain
  // their own versions, even when writes cover an entire binding range.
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
    for (auto& event : tree.events) event.effect = ExpressionEvaluation::kInert;
    tree.events[1].effect = ExpressionEvaluation::kRequired;
    for (unsigned i = 0; i < width; ++i) {
      tree.bindings[i].kind = BindingKind::kLocal;
      tree.bindings[i].allocation = FlowPoint{i % 2 ? 1U : 3U};
    }
    const BindingActions actions(tree);
    BindingPaths paths(tree, actions);
    for (unsigned i = 0; i < width; ++i) {
      Check(paths.Source({{2}, {i}}, false).point.value == (i % 2 ? 2U : 0U));
      Check(paths.Source({{4}, {i}}, false).point.value == (i % 2 ? 3U : 4U));
      Check(paths.Source({{2}, {i}}, true).point.value == 2);
      Check(paths.Source({{4}, {i}}, true).point.value == (i % 2 ? 3U : 4U));
    }
    auto index = std::move(paths).ReleaseReachable();
    // At most one copy per internal node on each of three writing edges.
    Check(index.maps.size() <= 3 * (width - 1));
    for (const auto& edge : tree.edges)
      Check(index.states[edge.from.value].rank < index.states[edge.to.value].rank);
    tree.events[3].effect = ExpressionEvaluation::kRequired;
    BindingPaths later(tree, actions, {}, {}, &index);
    for (unsigned i = 0; i < width; ++i) {
      Check(later.Source({{4}, {i}}, true).point.value == 4);
      Check(later.Source({{4}, {i}}, false).point.value == (i % 2 ? 3U : 4U));
    }

    // A full batch starts a new map at each sibling, with no branch rows.
    for (auto& binding : tree.bindings) binding.allocation = FlowPoint{1};
    BindingPaths full(tree, BindingActions(tree));
    for (unsigned i = 0; i < width; ++i) {
      Check(full.Source({{2}, {i}}, false).point.value == 2);
      Check(full.Source({{4}, {i}}, false).point.value == 3);
      Check(full.Source({{4}, {i}}, true).point.value == 4);
    }
    Check(std::move(full).ReleaseReachable().maps.capacity() == 0);
    // Equal cardinality alone must not admit an out-of-range binding.
    tree.bindings.back().allocation.reset();
    for (const auto invalid : {width, UINT32_MAX}) {
      tree.definitions.push_back({{1}, {invalid}, FlowDefinitionKind::kAssignment});
      bool rejected = false;
      try { (void)BindingPaths(tree, BindingActions(tree)); }
      catch (TreeStructureError error) { rejected = error == TreeStructureError::kBinding; }
      Check(rejected);
      tree.definitions.pop_back();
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
  std::array<SoleFlowEdge, 3> parents{};
  parents[2].Add(0);
  auto boundary = flow;
  boundary.events[2].kind = FlowEventKind::kEnterScope;
  const BindingActions boundary_actions(boundary);
  Check(BindingPaths(boundary, boundary_actions, reachable, parents).Source(join, false) == join);
  Check(parents[2].Only() == FlowLink{0});
  Check(BindingPaths(flow, actions, reachable, parents).Source(join, false).point == flow.entry);

  RecoveryFlow cycle;
  cycle.events.resize(3);
  cycle.bindings.resize(1);
  cycle.edges = {FlowEdge{{1}, {2}}, FlowEdge{{2}, {1}}};
  cycle.events[1].outgoing = cycle.events[2].incoming = 0;
  cycle.events[2].outgoing = cycle.events[1].incoming = 1;
  const BindingActions cycle_actions(cycle);
  const auto identity = BindingPaths(cycle, cycle_actions).ReleaseComplete();
  Check(identity && !identity->states[1].map && !identity->states[2].map);
  Check(identity->Lookup(cycle, join, false) == join);
}

void InitializationDemandSlice() {
  using Id = FlowInitializationId;
  using Literal = FlowInitializationValue;
  analysis::MethodAnalysisContext::Recovery::Grounded::InitializationPlan plan;
  const auto run = [&](unsigned root, bool second, bool conditional, bool prefix = false) {
    RecoveryFlow flow;
    FlowInitializationProgram program;
    program.states = 7;
    // 0 has a stable value. 1 and 2 form a guarded SCC with an optional
    // second input. The cycle 3 <-> 4 is unrelated, 5 <-> 6 is rootless.
    program.clauses = {
        {{0}, Literal::kInitialized, 0}, {{1}, Id{0}, 1}, {{1}, Id{2}, 2},
        {{2}, Id{1}, 3}, {{3}, Id{4}, 4}, {{4}, Id{3}, 5},
        {{3}, Literal::kInitialized, 6}, {{4}, Literal::kUninitialized, 7},
        {{5}, Id{6}, 8}, {{6}, Id{5}, 9}};
    if (second) program.clauses.push_back({{2}, Literal::kUninitialized, 10});
    if (!conditional) program.clauses[1].completion.reset();
    if (prefix) {
      // The omitted write must not prevent folding the first explicit read.
      flow.references.push_back({{0}, {0}, FlowReferenceKind::kWrite, ExprId{0}});
      program.initialized_prefix = 1;
    }
    for (unsigned id : {0U, root, root}) {
      flow.references.push_back({{id}, {0}, FlowReferenceKind::kRead, ExprId{id}});
      program.observations.emplace_back(Id{id});
    }
    plan.Compact(program, flow.references);
    Check(std::get<Literal>(program.observations[0]) == Literal::kInitialized);
    if (root == 1 && !second) {
      Check(!program.states && program.clauses.empty());
      Check(std::get<Literal>(program.observations[1]) == Literal::kInitialized);
      return;
    }
    Check(program.states == (root == 1 && !conditional ? 3U : 2U));
    Check(std::get<Id>(program.observations[1]).value == 0);
    Check(program.observations[1] == program.observations[2]);
    for (const auto& clause : program.clauses) {
      Check(clause.target.value < program.states);
      if (const auto* source = std::get_if<Id>(&clause.input)) Check(source->value < program.states);
    }
    if (root == 1 && conditional) {
      Check(program.clauses.size() == 4 && program.clauses[0].completion == 1);
      Check(std::get<Literal>(program.clauses[0].input) == Literal::kInitialized);
    }
    if (root == 3) Check(program.clauses.size() == 4 && program.clauses[0].completion == 4);
    if (root == 5) Check(program.clauses.size() == 2 && program.clauses[0].completion == 8);
  };
  run(1, true, true);
  run(1, true, true);
  run(1, true, true, true);
  run(1, false, true, true);
  run(3, true, true);
  run(5, true, true);
  run(1, true, false);
  run(1, true, true);
  run(1, false, true);
  run(1, true, true);
}

void InitializationSelfSupport() {
  using Id = FlowInitializationId;
  using Literal = FlowInitializationValue;
  analysis::MethodAnalysisContext::Recovery::Grounded::InitializationPlan plan;
  const auto run = [&](bool witness, bool guarded, FlowReferenceKind kind) {
    RecoveryFlow flow;
    flow.references.push_back({{0}, {0}, kind, ExprId{0}});
    FlowInitializationProgram program;
    program.states = 2;
    program.observations.emplace_back(Id{1});
    program.clauses.push_back({{1}, Id{1}, 0});
    if (!guarded) program.clauses.front().completion.reset();
    if (witness) program.clauses.push_back({{1}, Literal::kInitialized, 1});
    plan.Compact(program, flow.references);
    if (witness && kind == FlowReferenceKind::kRead) {
      Check(!program.states && program.clauses.empty());
      Check(std::get<Literal>(program.observations.front()) == Literal::kInitialized);
      return;
    }
    Check(program.states == 1 && program.clauses.size() == (witness ? 2U : 1U));
    Check(std::get<Id>(program.observations.front()).value == 0);
    const auto& self = program.clauses.front();
    Check(self.target.value == 0 && self.completion.has_value() == guarded);
    if (guarded) Check(*self.completion == 0);
    if (guarded && witness) Check(std::get<Literal>(self.input) == Literal::kInitialized);
    else Check(std::get<Id>(self.input).value == 0);
  };
  run(false, true, FlowReferenceKind::kRead);
  run(true, true, FlowReferenceKind::kWrite);
  run(false, true, FlowReferenceKind::kWrite);
  run(true, false, FlowReferenceKind::kWrite);
  run(true, true, FlowReferenceKind::kRead);
  run(false, true, FlowReferenceKind::kRead);
}

void InitializationSliceEdits() {
  using Plan = analysis::MethodAnalysisContext::Recovery::Grounded::InitializationPlan;
  using Id = FlowInitializationId;
  using Literal = FlowInitializationValue;
  Plan reused;
  // Demand expands from 0 and 1 to 2 and 3, then 4 and the 5/6 cycle.
  // Losing the input of 3 must keep pending 4 but discard 5 and 6.
  const auto compare = [&](std::initializer_list<unsigned> roots, bool cycle, bool mixed, bool unrelated,
                           unsigned expected) {
    RecoveryFlow flow;
    FlowInitializationProgram trial;
    trial.states = 9;
    for (const auto root : roots) {
      flow.references.push_back({{root}, {0}, FlowReferenceKind::kRead, ExprId{root}});
      trial.observations.emplace_back(Id{root});
    }
    for (unsigned i = 0; i < trial.states; ++i) {
      trial.clauses.push_back({{i}, Literal::kInitialized, 2 * i});
      if (i != 4 || mixed) trial.clauses.push_back({{i}, Literal::kUninitialized, 2 * i + 1});
    }
    trial.clauses.push_back({{0}, Id{2}, 18});
    trial.clauses.push_back({{1}, Id{3}, 19});
    trial.clauses.push_back({{2}, Id{4}, 20});
    if (cycle) trial.clauses.push_back({{3}, Id{5}, 21});
    trial.clauses.push_back({{5}, Id{6}, 22});
    trial.clauses.push_back({{6}, Id{5}, 23});
    if (unrelated) trial.clauses.push_back({{7}, Id{8}, 24});
    FlowInitializationProgram cold;
    cold.states = trial.states;
    cold.observations = trial.observations;
    cold.clauses = trial.clauses;
    Plan{}.Compact(cold, flow.references);
    reused.Compact(trial, flow.references);
    Check(trial.states == expected && trial.states == cold.states);
    Check(trial.observations == cold.observations && trial.clauses.size() == cold.clauses.size());
    for (std::size_t i = 0; i < cold.clauses.size(); ++i) {
      const auto& a = trial.clauses[i];
      const auto& b = cold.clauses[i];
      Check(a.target == b.target && a.input == b.input && a.completion == b.completion);
    }
  };
  compare({0, 1, 0}, true, true, false, 7);
  compare({0, 1, 0}, false, true, false, 5);
  compare({0, 1, 0}, false, true, true, 5);
  compare({0, 1, 0}, true, true, true, 7);
  // The consumer stays mixed when a producer becomes a folded literal.
  compare({0, 1, 0}, true, false, true, 6);
  compare({0, 1, 0}, true, true, true, 7);
  // Promote a pending producer to a root, drop a root, then reorder.
  compare({0, 0, 3, 1}, true, true, true, 7);
  compare({0, 0, 3}, true, true, true, 6);
  compare({3, 0, 0}, true, true, true, 6);
  compare({0, 1, 0}, true, true, false, 7);
}

// The middle of the chain owns both an action and a syntax parent. The
// effect at its successor depends on the action, not on the root expression.
// A replacement severs the old input while keeping the same numeric result.
void StructuralWithdrawalChain() {
  for (const unsigned depth : {200U, 201U, 4096U}) for (bool reverse : {false, true}) {
    Fixture f(0, false);
    const auto size = depth + 2;
    const auto id = [&](unsigned n) { return ExprId{reverse ? size - 1 - n : n}; };
    const auto other = id(0), leaf = id(1), middle = id(depth / 2 + 1), root = id(depth + 1);
    f.tree.expressions.resize(size);
    f.equations.resize(size, UnknownFlowValue{});
    for (unsigned i = 0; i < size; ++i) {
      f.order.push_back(id(i));
      if (i < 2) {
        f.tree.expressions[id(i).value] = {TreeLiteral{IntegerLiteral{7}}, {0}};
        f.equations[id(i).value] = FlowPrimitiveReference{{1}};
      } else {
        f.tree.expressions[id(i).value] = {UnaryExpr{TreeUnary::kPlus, id(i - 1)}, {0}};
      }
    }
    f.plan.read_sources.resize(size);
    f.plan.read_literals.resize(size);
    f.plan.replacements.resize(size);
    f.plan.transports.resize(size);
    analysis::MethodAnalysisContext::Recovery method(f.tree, nullptr, f.order, f.equations, f.plan.primitives);
    Check(method.Order() != nullptr);
    RecoveryFlow graph;
    graph.events.resize(4);
    for (auto& event : graph.events) event.provenance = FlowProvenance::kPreserved;
    graph.expressions.resize(size);
    graph.expressions[leaf.value] = {3};
    graph.statements.resize(f.tree.statements.size());
    graph.events[0].expression = middle;
    graph.events[1].expression = other;
    graph.events[2].expression = root;
    graph.actions.resize(size);
    graph.actions[middle.value] = FlowAction{{0}, {1}, {}};
    graph.edges.push_back({{0}, {1}, FlowCompletion::kNormal});
    graph.events[0].outgoing = 0;
    graph.events[1].incoming = 0;
    graph.original_effects.resize(size);
    graph.original_effects[root.value] = SourceEffects{};
    std::vector<ExpressionEvaluation> effects(size, ExpressionEvaluation::kRequired);
    std::vector<std::uint8_t> stores(size);
    const FlowEffectInput completion{effects, stores, effects, {}};
    const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(graph));
    const auto operand = id(depth / 2);
    enum class Cut { kNone, kOperand, kResult };
    const auto compare = [&](bool changed, Cut cut) {
      graph.events[3].provenance = changed ? FlowProvenance::kChanged : FlowProvenance::kPreserved;
      f.plan.replacements[operand.value].reset();
      f.plan.replacements[middle.value].reset();
      if (cut == Cut::kOperand) f.plan.replacements[operand.value] = other;
      if (cut == Cut::kResult) f.plan.replacements[middle.value] = other;
      auto input = f.Input();
      input.original = nullptr;
      const auto cold = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
      input.method = &method;
      input.canonical_order = method.Order();
      const auto warm = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
      Check(warm.expressions == cold.expressions && warm.truths == cold.truths);
      Check(warm.reached == cold.reached && warm.executable == cold.executable);
      Check(warm.original_effects == cold.original_effects && warm.executable.at(0));
      // Unary plus observes its operand independently of the result.
      // Replacing just the result protects the root, but the old operand
      // still withdraws the action and its executable successor.
      const bool action_valid = !changed || cut == Cut::kOperand;
      Check(bool(warm.original_effects.at(0)) == action_valid);
      Check(bool(warm.original_effects.at(1)) == action_valid);
      Check(bool(warm.original_effects.at(2)) == (!changed || cut != Cut::kNone));
      Check(method.transfers.at(leaf.value).dependencies.proof_parent == id(2));
    };
    compare(false, Cut::kNone);
    compare(true, Cut::kNone);
    compare(true, Cut::kResult);
    compare(true, Cut::kOperand);
    compare(true, Cut::kNone);
    compare(false, Cut::kNone);
  }
}

void SharedSyntaxProofs() {
  using Recovery = analysis::MethodAnalysisContext::Recovery;
  // Build the index with and without a live proof consumer on the first scan.
  for (bool reverse : {false, true}) for (bool observe_first : {false, true}) {
    Fixture f(2, reverse);
    const auto first = std::get<UnaryExpr>(f.tree.expressions[f.values[0].value].expression).operand;
    const auto second = std::get<UnaryExpr>(f.tree.expressions[f.values[1].value].expression).operand;
    const auto shared = std::get<CallExpr>(f.tree.expressions[first.value].expression).callee;
    std::get<CallExpr>(f.tree.expressions[second.value].expression).callee = shared;
    Recovery method(f.tree, nullptr, f.order, f.equations, f.plan.primitives);
    Check(method.Order() != nullptr);
    RecoveryFlow graph;
    graph.events.resize(1);
    graph.events[0].expression = f.values[1];
    graph.events[0].provenance = FlowProvenance::kPreserved;
    graph.expressions.resize(f.tree.expressions.size());
    graph.statements.resize(f.tree.statements.size());
    std::vector<ExpressionEvaluation> effects(graph.expressions.size(), ExpressionEvaluation::kRequired);
    std::vector<std::uint8_t> stores(graph.expressions.size());
    const FlowEffectInput completion{effects, stores, effects, {}};
    const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(graph));
    const auto literal = *std::get<DeclarationStmt>(f.tree.statements[f.declarations[0].value].statement).initializer;

    // A failed scan cannot publish a partial range for this parent.
    method.transfers.resize(f.equations.size());
    bool refused = false;
    try {
      method.IndexProofChildren(second, [&](auto append) {
        append(first);
        throw TreeStructureError::kOwnership;
      });
    } catch (TreeStructureError error) { refused = error == TreeStructureError::kOwnership; }
    Check(refused && !method.transfers[second.value].proof_children_indexed);
    Check(method.proofs.shared_children && method.proofs.shared_children->entries.empty());

    const auto compare = [&](bool observe, bool replace) {
      graph.original_effects.clear();
      if (observe) {
        graph.original_effects.resize(graph.expressions.size());
        graph.original_effects[f.values[1].value] = SourceEffects{};
      }
      if (replace) f.plan.replacements[second.value] = literal;
      else f.plan.replacements[second.value].reset();
      auto input = f.Input();
      input.original = nullptr;
      const auto cold = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
      input.canonical_order = method.Order();
      input.method = &method;
      const auto warm = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, graph, live, input, &completion));
      Check(warm.expressions == cold.expressions && warm.truths == cold.truths);
      Check(warm.original_effects == cold.original_effects);
      if (observe) Check(bool(warm.original_effects.at(0)) == replace);
      Check(method.transfers[shared.value].dependencies.proof_parent == first);
      Check(method.transfers[second.value].extra_proof_children);
      const auto& table = *method.proofs.shared_children;
      Check(table.ranges.size() == 1 && table.entries.size() == 1 && table.entries.front() == shared);
    };
    compare(observe_first, false);
    compare(true, false);
    compare(true, true);
    compare(true, false);
    compare(false, false);
    compare(true, false);
  }
}

void CandidateProofRoutes() {
  using Node = FlowKindScratch::NodeId;
  using Arc = std::pair<std::uint32_t, std::uint32_t>;
  FlowTraversal traversal;
  auto& routes = traversal.proof_routes;
  FlowKindScratch cold, active;
  const auto compare = [&](unsigned count, std::initializer_list<Arc> arcs, bool revoked) {
    cold.Reset(count, count);
    active.Reset(count, count);
    routes.Begin(count);
    for (const auto& [from, to] : arcs) {
      routes.Subscribe(from, to);
      cold.Proofs().Subscribe({from}, {to});
    }
    Check(routes.Finish() == (arcs.size() != 0));
    // A dormant commitment with the same target as a structural use must
    // remain independent, including when withdrawal precedes activation.
    FlowLink a, b;
    cold.Proofs().Append(a, {2});
    active.Proofs().Append(b, {2});
    std::vector<unsigned> expected, actual;
    const auto record = [&](Node n) { expected.push_back(n.value); };
    const auto notify = [&](Node n) { actual.push_back(n.value); };
    cold.Proofs().Activate(a, {1}, revoked, record);
    active.Proofs().Activate(b, {1}, revoked, notify);
    Check(expected == actual && expected.size() == (revoked ? 1U : 0U));
    for (unsigned from : {0U, 1U, 2U, 63U, 64U, 4096U}) {
      expected.clear();
      actual.clear();
      cold.Proofs().Withdraw({from}, record);
      active.Proofs().Withdraw({from}, notify);
      routes.Withdraw(from, [&](unsigned to) { actual.push_back(to); });
      Check(expected == actual);
      Check((active.Proofs().First({from}) || routes.Has(from)) == !expected.empty());
    }
  };
  compare(4097, {{1, 2}, {1, 2}, {63, 0}, {64, 1}, {1, 3}, {4096, 2}}, false);
  compare(4097, {{1, 2}, {1, 2}, {63, 0}, {64, 1}, {1, 3}, {4096, 2}}, true);
  // Rebind the first target to the value of a later one. That later
  // emission is now redundant, while the following distinct use survives.
  compare(4097, {{1, 3}, {63, 0}, {64, 1}, {1, 3}, {1, 4}, {4096, 2}}, false);
  compare(4097, {{1, 2}, {63, 0}, {1, 2}, {1, 4}, {64, 1}}, false);
  // Interleaving other sources does not end a duplicate run. A return
  // to the first target after a distinct use must still be delivered.
  compare(4097, {{63, 0}, {64, 1}, {1, 2}, {63, 0}, {64, 2}, {1, 0},
                 {63, 1}, {1, 2}, {64, 1}, {4096, 4096}, {63, 0}}, false);
  // Promote two interleaved pairs, including arc zero and a terminal
  // target of zero. A repeated head must leave a pair packed. The third
  // run can repeat the oldest target and still needs both notifications.
  for (bool revoked : {false, true}) {
    compare(4097, {{1, 0}, {63, 1}, {1, 2}, {63, 0}, {1, 2}, {63, 0}}, revoked);
    compare(4097, {{1, 0}, {63, 1}, {1, 2}, {63, 0}, {63, 1}, {1, 0},
                   {63, 2}, {1, 4}, {1, 4}, {1, 0}}, revoked);
    compare(4097, {}, revoked);
    Check(!routes.Has(1) && !routes.Has(63));
    compare(4097, {{1, 0}, {63, 1}, {1, 2}, {63, 0}}, revoked);
    compare(4097, {{1, 0}, {63, 1}, {1, 2}, {63, 0}, {1, 0}, {63, 1}}, revoked);
  }
  // Shift the overflow ordinals, demote one source and drop a whole page.
  compare(4097, {{1, 0}, {63, 1}, {1, 2}, {0, 2}, {63, 1}, {0, 1}}, true);
  compare(4097, {{64, 2}, {4096, 1}, {64, 0}, {4096, 2}}, false);
  compare(3, {{1, 2}}, true);
  routes.Begin(4097);
  routes.Subscribe(1, 2);
  routes.Subscribe(4096, 64);
  routes.Subscribe(4096, 0);
  routes.Subscribe(1, 3);
  routes.Subscribe(4096, 1);  // Abandon with one pair and one promoted chain.
  routes.Begin(4097);
  Check(!routes.Has(4096) && !routes.Has(1));
  routes.Subscribe(0, 1);
  Check(!routes.Has(1) && routes.Has(0));
  compare(3, {{1, 2}, {1, 0}}, false);
  compare(3, {}, true);
  compare(65, {{64, 0}, {1, 2}}, false);
  traversal.Clear();
  Check(!routes.Has(1) && !routes.Has(64));
}

void CandidateObserverIndex() {
  FlowTraversal traversal;
  auto& observers = traversal.observers;
  using Entry = std::pair<unsigned, unsigned>;
  const auto bind = [&](std::initializer_list<Entry> rows) {
    std::size_t n = 0;
    for (const auto& [state, reference] : rows) observers.Observe(n++, state, reference);
    observers.Finish(n);
    for (unsigned state = 0; state < 9; ++state) {
      auto item = observers.First(state);
      for (auto i = n; i > 0; --i) {
        const auto& [source, reference] = rows.begin()[i - 1];
        if (source != state) continue;
        Check(item && *item == i - 1 && observers.Reference(*item) == reference);
        item = observers.Next(*item);
      }
      Check(!item);
    }
  };
  bind({{2, 0}, {5, 2}, {2, 3}, {8, 7}});
  // Replacing the first observation touches two keys with later users.
  // The unrelated suffix must stay linked through an abandoned attempt.
  observers.Observe(0, 5, 1);
  Check(!observers.First(2) && observers.First(5) == FlowLink{0});
  Check(observers.First(8) == FlowLink{3} && observers.Reference(3) == 7);
  bind({{2, 0}, {5, 2}, {2, 3}, {8, 7}});
  // Same subscriptions, shifted physical references after literal folding.
  bind({{2, 1}, {5, 3}, {2, 6}, {8, 9}});
  bind({{2, 1}, {5, 3}});
  bind({{2, 1}, {2, 4}, {5, 6}});
  observers.Observe(0, 2, 0);
  observers.Observe(1, 8, 2);  // Abandoned before Finish.
  bind({{2, 3}, {5, 6}, {2, 7}});
  bind({});
  bind({});
  bind({{2, 0}, {5, 2}, {2, 4}});
  bind({});
  observers.Observe(0, 8, 1);
  observers.Observe(1, 2, 3);
  observers.Finish(2);  // Trim a detached row after its prior key changed.
  Check(observers.First(2) == FlowLink{1} && !observers.Next(1));
  bind({{2, 0}, {5, 2}, {2, 4}});
  observers.Observe(0, 8, 1);  // Abandon the resumed chain before trimming.
  bind({});
  bind({{8, 0}});
  traversal.Clear();
  Check(!observers.First(8));
}

void CandidateInputCounts() {
  static_assert(sizeof(FlowTraversal::Event) == 12);
  RecoveryFlow flow;
  flow.events.resize(130);
  flow.linked_edges = true;
  FlowTraversal traversal;
  traversal.Refresh(flow);
  const auto add = [&](unsigned point, unsigned count) {
    for (unsigned i = 0; i < count; ++i) traversal.AwaitInput(point);
  };
  const auto drain = [&](unsigned point, unsigned count) {
    while (count) {
      Check(traversal[point].missing != 0);
      traversal.ResolveInput(point);
      --count;
    }
    Check(!traversal[point].missing);
  };
  traversal.RegisterInput({64});
  traversal.RegisterInitializer({64});
  add(63, 30);
  add(64, 31);
  add(65, 32);
  add(129, 1025);
  drain(63, 30);
  traversal.ResolveInput(64);
  add(64, 3);
  drain(65, 32);
  drain(64, 33);
  Check(traversal[64].inputs && traversal[64].initializers);
  bool rejected = false;
  try { traversal.ResolveInput(64); }
  catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  Check(rejected);
  // Replay the same empty adjacency while a wide counter is still live.
  FlowTraversal::Replay replay(traversal, flow);
  replay.Seal(flow);
  traversal.Refresh(flow, &replay);
  Check(!traversal[129].missing && !traversal[64].inputs && !traversal[64].initializers);
  add(129, 31);
  drain(129, 31);
  add(129, 1025);
  drain(129, 1025);
}

void CandidateGuardIndex() {
  FlowTraversal::InitializationGuards guards;
  const auto bind = [&](std::initializer_list<FlowLink> edges) {
    guards.Begin(edges.size());
    std::size_t ordinal = 0;
    for (auto edge : edges) guards.Bind(ordinal++, edge);
    for (unsigned edge = 0; edge < 12; ++edge) {
      auto cursor = guards.First(edge);
      for (auto i = ordinal; i != 0; --i) {
        if (edges.begin()[i - 1] != FlowLink{edge}) continue;
        Check(cursor && *cursor == i - 1);
        cursor = guards.Next(*cursor);
      }
      Check(!cursor);
    }
  };
  bind({3, {}, 3, 8, 3});
  bind({3, {}, 3, 8, 3});
  // Remove and insert inside two interleaved chains. The two lower
  // ordinals are already certified. Key 8 is independent of both edits.
  bind({3, 4, 3, 8, 4, 8, 3});
  guards.Begin(7);
  guards.Bind(0, 3);
  guards.Bind(1, 4);
  guards.Bind(2, 4);
  Check(guards.First(3) == FlowLink{0});
  Check(guards.First(4) == FlowLink{2} && guards.Next(2) == FlowLink{1});
  Check(guards.First(8) == FlowLink{5} && guards.Next(5) == FlowLink{3});
  // Shortening after abandonment trims detached and retained rows alike.
  bind({3, 4, 4, 8});
  bind({{}, 4, 4, 8, 4, 8, 3});
  bind({4, {}, 3, 8, 4, 8, 3});
  bind({3, {}, 3, 8, 3});
  bind({3, {}, 3});
  bind({3, 8, 3, {}, 8});
  guards.Begin(4);
  guards.Bind(0, 7); // Abandon a partially rebound program.
  bind({3, {}, 3, 8, 3});
  bind({});
  bind({8, 8, 8});

  // Break a long chain near its base. A retry can truncate rows with
  // saved successors pointing at a slot now owned by a different key.
  bind({1, 1, 1, 1, 1, 1, 1, 1});
  guards.Begin(8);
  guards.Bind(0, 1);
  guards.Bind(1, 2);
  Check(guards.First(1) == FlowLink{0} && guards.First(2) == FlowLink{1});
  guards.Begin(4);
  Check(guards.First(1) == FlowLink{0} && guards.First(2) == FlowLink{1});
  guards.Bind(0, 1);
  guards.Bind(1, 2);
  guards.Bind(2, 1);
  Check(guards.First(1) == FlowLink{2} && guards.Next(2) == FlowLink{0});
  bind({});
  bind({1, 2, 1, 1});
  bind({1, 2, 1, 1, 1, 1, 1, 1});
  guards.Begin(8);
  guards.Bind(0, {});
  guards.Bind(1, 1);
  guards.Bind(2, 2);
  guards.Bind(3, 1);
  Check(guards.First(1) == FlowLink{3} && guards.Next(3) == FlowLink{1});
  bind({2, 2, 1, 1, 1, 1, 1, 1});
  bind({1, {}, 1, 2, 2, 1, 2, {}});

  // The first physical edge can have a high ordinal. Exercise inline
  // ownership, growth across page boundaries and detaching both chains.
  guards.Clear();
  const auto sparse = [&](std::initializer_list<FlowLink> keys) {
    guards.Begin(keys.size());
    std::size_t index = 0;
    for (auto key : keys) guards.Bind(index++, key);
    for (const auto key : {0U, 63U, 64U, 127U, 128U, 8193U, 65537U}) {
      auto head = guards.First(key);
      for (auto i = keys.size(); i; --i) {
        if (keys.begin()[i - 1] != FlowLink{key}) continue;
        Check(head && *head == i - 1);
        head = guards.Next(*head);
      }
      Check(!head);
    }
  };
  sparse({8193, 8193, {}, 8193});
  sparse({});
  sparse({8193, 8193, {}, 8193});
  sparse({0, 63, 64, 8193, 64, 65537, 8193});
  sparse({64, 8193, 0, 63, 8193, 128, 127});
  sparse({});
  guards.Begin(7);
  guards.Bind(0, 65537);
  guards.Bind(1, 63);
  sparse({});
  sparse({8193, 0});
  sparse({{}, {}, {}});
  sparse({0, 8193, 65537, 0});
  guards.Clear();
  Check(!guards.First(8193) && !guards.First(0) && !guards.First(65537));

  RecoveryFlow flow;
  flow.events.resize(5);
  flow.expressions = {{2}, {3}, {4}};
  FlowTraversal traversal;
  traversal.Refresh(flow);
  traversal.BindResult({{0}, {2}, {4}});
  traversal.BindResult({{0}, {2}, {4}});
  traversal.BindResult({{2}, {4}, {4}});
  Check(traversal.IndexedResults() && traversal.ResultUser(2) == ExprId{0});
  Check(!traversal.ResultUser(3) && traversal.ResultUser(4) == ExprId{2});
  // A conflicting physical mapping must disable prior partial matches.
  traversal.BindResult({{1}, {2}, {4}});
  Check(!traversal.IndexedResults() && !traversal.ResultUser(2));
  traversal.Refresh(flow);
  Check(traversal.IndexedResults() && !traversal.ResultUser(4));
}

void DirectCommitProofs() {
  using Node = FlowKindScratch::NodeId;
  FlowTraversal index;
  FlowKindScratch warm, cold;
  const Node source{5};
  using Use = std::pair<unsigned, unsigned>;
  const auto compare = [&](bool fork, bool revoked, std::initializer_list<Use> targets,
                           std::initializer_list<unsigned> activation) {
    RecoveryFlow flow;
    flow.events.resize(3);
    flow.linked_edges = true;
    FlowTraversal::Replay replay(index, flow);
    const auto add = [&](unsigned to, FlowCompletion completion) {
      auto& prior = flow.events[0].outgoing;
      auto& incoming = flow.events[to].incoming;
      const FlowLink edge{flow.edges.size()};
      replay.Link({0}, {to}, completion, edge, prior);
      flow.edges.emplace_back(FlowPoint{0}, FlowPoint{to}, completion, incoming, prior);
      prior = incoming = edge;
    };
    add(1, FlowCompletion::kNormal);
    if (fork) add(2, FlowCompletion::kThrow);
    replay.Seal(flow);
    index.Refresh(flow, &replay);
    Check(!index.DirectCommit(0) && !index.ActiveCommit(0));
    warm.Reset(8, 5);
    cold.Reset(8, 5);
    std::array<FlowLink, 2> slots{}, lists{};
    const auto slot_for = [&](std::uint32_t edge) -> FlowLink& { return slots.at(edge); };
    bool single = targets.size() != 0;
    for (const auto& use : targets) {
      const auto [edge, target] = use;
      single &= use == *targets.begin();
      warm.Proofs().BindCommit(index, 0, FlowLink{edge}, slot_for, {target});
      cold.Proofs().Append(lists[edge], {target});
    }
    Check(index.DirectCommit(0) == (single ? FlowLink{targets.begin()->first} : FlowLink{}));
    Check(!index.ActiveCommit(0) && !warm.Proofs().First(source));
    std::vector<unsigned> actual, expected;
    const auto record = [&](Node node) { actual.push_back(node.value); };
    const auto reference = [&](Node node) { expected.push_back(node.value); };
    bool opened = false;
    for (auto edge : activation) {
      warm.Proofs().ActivateCommit(index, 0, slots[edge], source, revoked, record);
      cold.Proofs().Activate(lists[edge], source, revoked, reference);
      opened |= single && edge == targets.begin()->first;
      Check(index.ActiveCommit(0).has_value() == (opened && !revoked));
      Check(actual == expected);
    }
    if (const auto active = index.ActiveCommit(0)) {
      Check(*active == targets.begin()->first && slots[*active] && !warm.Proofs().First(source));
      record(Node{*slots[*active]});
    } else warm.Proofs().Withdraw(source, record);
    cold.Proofs().Withdraw(source, reference);
    Check(actual == expected);
  };
  for (bool revoked : {false, true, false}) {
    compare(false, revoked, {{0, 0}, {0, 0}}, {0});
    compare(false, revoked, {{0, 3}}, {0});
    compare(false, revoked, {{0, 1}, {0, 1}, {0, 2}, {0, 2}, {0, 3}}, {0});
    compare(true, revoked, {{0, 4}}, {1});
    compare(true, revoked, {{1, 4}}, {0, 1});
    compare(true, revoked, {{0, 4}, {0, 4}}, {1, 0});
    // The second guard promotes the first, even with equal targets.
    compare(true, revoked, {{0, 4}, {1, 4}}, {0, 1});
    compare(true, revoked, {{1, 4}, {0, 2}, {1, 3}}, {1, 0});
    compare(true, revoked, {{0, 4}, {0, 2}, {1, 1}}, {1});
    compare(false, revoked, {{0, 2}}, {0});
  }
}

void CandidateAdjacencyReplay() {
  FlowTraversal index;
  const auto project = [&](unsigned target, FlowCompletion second, bool remove,
                           bool extra, bool abandon, bool skip_links, bool capture = false) {
    RecoveryFlow flow;
    flow.events.resize(extra ? 5 : 4);
    flow.events[0].expression = ExprId{0};
    flow.events[0].kind = FlowEventKind::kEvaluation;
    if (capture) {
      flow.events[0].input = FlowInputId{0};
      flow.captured_inputs.push_back({FlowPoint{0}, {FlowPoint{0}, SymbolId{0}}});
    }
    flow.linked_edges = true;
    FlowTraversal::Replay replay(index, flow);
    const auto link = [&](unsigned from, unsigned to, FlowCompletion completion) {
      auto& prior = flow.events[from].outgoing;
      auto& input = flow.events[to].incoming;
      const FlowLink id{flow.edges.size()};
      if (!skip_links) replay.Link({from}, {to}, completion, id, prior);
      flow.edges.emplace_back(FlowPoint{from}, FlowPoint{to}, completion, input, prior);
      prior = input = id;
    };
    link(0, 1, FlowCompletion::kNormal);
    link(1, 3, FlowCompletion::kNormal);
    if (!remove) link(0, target, second);
    if (extra) link(4, 1, FlowCompletion::kNormal);
    if (abandon) return;
    replay.Seal(flow);
    index.Refresh(flow, &replay);
    FlowTraversal cold;
    cold.Refresh(flow);
    Check(index.Size() == cold.Size());
    for (std::size_t i = 0; i < index.Size(); ++i) {
      Check(std::ranges::equal(index.Out(i), cold.Out(i)));
      Check(index[i].demand == cold[i].demand);
      Check(!index[i].inputs && !index[i].initializers && !index[i].callbacks);
      Check(index.ReadCompletion(i) == FlowReadCompletion::kUnproved);
      index.SetReadCompletion(i, FlowReadCompletion::kInitialized);
      Check(index.ReadCompletion(i) == FlowReadCompletion::kInitialized);
      Check(index[i].demand == cold[i].demand && std::ranges::equal(index.Out(i), cold.Out(i)));
      // Leave the proof set across the next identical or patched replay.
    }
    Check(index[0].resume_blocked == capture);
    Check(!index[1].patched && !index[1].constant_kinds);
    index.IgnoreKindWidening(1);
    Check(index.CoversAllEdges());
    index.RegisterInput({0});
    index.RegisterInitializer({1});
    Check(index[0].inputs && !index[0].initializers && !index[1].inputs && index[1].initializers);
    index.RegisterInput({1});
    index.RegisterCallback(FlowEdge{{1}, {3}, FlowCompletion::kConservativeCleanup});
    Check(index[1].callbacks && !index[1].demand);
    index.RegisterCallback(flow.edges[1]);
    Check(index[1].demand);  // Dynamic demand cannot survive a proposal.
  };
  const auto normal = FlowCompletion::kNormal;
  const auto throwing = FlowCompletion::kThrow;
  project(2, throwing, false, false, false, false);
  // An unchanged adjacency row must still acquire and drop its capture guard.
  project(2, throwing, false, false, false, false, true);
  Check(!index[0].patched);
  project(2, throwing, false, false, false, false);
  Check(!index[0].patched && index[0].demand);
  project(1, throwing, false, false, false, false);
  Check(index[0].patched && index.Out(0).size() == 2);
  project(2, normal, false, false, false, false);
  Check(index[0].patched && !index[0].demand);
  project(2, normal, true, true, false, false);
  Check(index[0].patched && index[4].patched);
  project(2, normal, true, true, false, false);
  Check(index[0].patched && index[4].patched);
  project(2, throwing, false, false, false, false);
  Check(!index[0].patched && index[0].demand);
  project(1, normal, false, false, true, false);
  Check(index.Size() == 0);
  // A changed row after abandonment is still relative to the first CSR.
  project(1, normal, false, false, false, false);
  Check(index[0].patched && !index[0].demand);
  project(2, throwing, false, false, true, false);
  Check(index.Size() == 0);
  project(1, normal, false, false, false, false);
  Check(index[0].patched && !index[0].demand);
  project(2, throwing, false, false, false, false);
  Check(!index[0].patched && index[0].demand);
  project(1, normal, false, false, false, true);
  Check(!index[0].patched && !index[0].demand);

  // An independent query can expose only one of two physical routes.
  // Subscriptions on the omitted edge do not identify the visible one.
  RecoveryFlow partial;
  partial.events.resize(3);
  partial.edges.emplace_back(FlowPoint{0}, FlowPoint{1}, FlowCompletion::kNormal);
  partial.edges.emplace_back(FlowPoint{0}, FlowPoint{2}, FlowCompletion::kNormal);
  partial.events[0].outgoing = FlowLink{0};
  index.Refresh(partial);
  Check(!index.CoversAllEdges() && index.Out(0).size() == 1);
  index.RegisterInitializer(partial.edges[1].from);
  Check(index[0].initializers && !index[0].inputs && !index[0].callbacks);
  index.Refresh(partial);
  Check(!index[0].initializers);
}

void RepeatedAdjacencyPatches() {
  FlowTraversal warm;
  const auto project = [&](bool first, bool middle, bool last, unsigned extra, bool expression) {
    RecoveryFlow flow;
    flow.events.resize(6);
    flow.linked_edges = true;
    if (expression) flow.events[2].expression = ExprId{0};
    FlowTraversal::Replay replay(warm, flow);
    const auto add = [&](unsigned from, unsigned to, FlowCompletion kind) {
      auto& head = flow.events[from].outgoing;
      auto& incoming = flow.events[to].incoming;
      const FlowLink id{flow.edges.size()};
      replay.Link({from}, {to}, kind, id, head);
      flow.edges.emplace_back(FlowPoint{from}, FlowPoint{to}, kind, incoming, head);
      incoming = head = id;
    };
    // Keep all later edge ordinals stable while growing the first row.
    add(0, first ? 4 : 1, FlowCompletion::kNormal);
    add(1, middle ? 5 : 2, FlowCompletion::kNormal);
    add(2, 3, FlowCompletion::kNormal);
    add(2, 3, last ? FlowCompletion::kThrow : FlowCompletion::kNormal);
    for (unsigned i = 0; i < extra; ++i) add(0, 5, FlowCompletion::kNormal);
    replay.Seal(flow);
    warm.Refresh(flow, &replay);
    FlowTraversal cold;
    cold.Refresh(flow);
    Check(warm.CoversAllEdges());
    for (unsigned i = 0; i < flow.events.size(); ++i) {
      Check(std::ranges::equal(warm.Out(i), cold.Out(i)));
      Check(warm[i].demand == cold[i].demand);
      Check(!warm[i].inputs && !warm[i].callbacks && !warm[i].initializers);
    }
    Check(warm[0].patched == (first || extra != 0));
    Check(warm[1].patched == middle && warm[2].patched == last);
    warm.RegisterInput({2});
    warm.RegisterCallback(flow.edges[2]);
  };
  project(false, false, false, 0, true);
  project(false, true, true, 0, true);
  project(false, true, true, 0, false);
  project(false, true, true, 0, true);
  project(true, true, true, 0, true);   // Overwrite an unread descriptor.
  project(true, true, true, 4, true);   // Overwrite only later payloads.
  project(true, true, true, 4, false);  // Reuse a grown patch in place.
  project(false, true, true, 0, true);  // Compact two surviving patches.
  project(false, false, true, 0, true); // Left shift overlaps its source.
  project(false, false, false, 0, true);

  // A short candidate drops comparison cursors for its missing rows.
  // The immutable base must still recognize them on regrowth.
  {
    RecoveryFlow short_flow;
    short_flow.events.resize(2);
    short_flow.linked_edges = true;
    FlowTraversal::Replay replay(warm, short_flow);
    replay.Seal(short_flow);
    warm.Refresh(short_flow, &replay);
    Check(warm.Size() == 2 && warm.Out(0).empty() && warm.Out(1).empty());
  }
  project(false, false, false, 0, true);

  // Reject a corrupt physical chain after writing a changed row. The
  // next candidate must ignore partial patches but keep the original CSR.
  bool rejected = false;
  try {
    RecoveryFlow broken;
    broken.events.resize(6);
    broken.linked_edges = true;
    FlowTraversal::Replay replay(warm, broken);
    replay.Link({0}, {4}, FlowCompletion::kNormal, FlowLink{0}, {});
    broken.edges.emplace_back(FlowPoint{0}, FlowPoint{4}, FlowCompletion::kNormal);
    broken.events[0].outgoing = FlowLink{0};
    replay.Link({1}, {5}, FlowCompletion::kNormal, FlowLink{1}, {});
    broken.edges.emplace_back(FlowPoint{1}, FlowPoint{5}, FlowCompletion::kNormal);
    broken.events[1].outgoing = FlowLink{1};
    broken.edges.back().outgoing = FlowLink{2};
    replay.Seal(broken);
    warm.Refresh(broken, &replay);
  } catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  Check(rejected && !warm.Size() && !warm.CoversAllEdges());
  project(false, true, true, 0, true);
  project(false, false, false, 0, true);

  // Reusing a patch cannot validate an endpoint removed by a shrink.
  project(true, false, false, 0, true);
  bool refused = false;
  try {
    RecoveryFlow smaller;
    smaller.events.resize(4);
    smaller.linked_edges = true;
    FlowTraversal::Replay replay(warm, smaller);
    replay.Link({0}, {4}, FlowCompletion::kNormal, FlowLink{0}, {});
    smaller.edges.emplace_back(FlowPoint{0}, FlowPoint{4}, FlowCompletion::kNormal);
    smaller.events[0].outgoing = FlowLink{0};
    replay.Seal(smaller);
    warm.Refresh(smaller, &replay);
  } catch (TreeStructureError error) { refused = error == TreeStructureError::kTarget; }
  Check(refused && warm.Size() == 0);
  project(false, false, false, 0, true);
}

void IncrementalSeedColumns() {
  FlowInitializationClause clause{{0}, FlowInitializationValue::kInitialized, 0};
  Check(clause.completion.has_value() && *clause.completion == 0);
  clause.completion.reset();
  Check(!clause.completion);
  clause.completion = FlowLink{UINT32_MAX - 1U};
  Check(*clause.completion == UINT32_MAX - 1U);

  using Grounded = analysis::MethodAnalysisContext::Recovery::Grounded;
  GroundedJoins<Grounded::Initialization> joins;
  joins.Begin(33);
  bool rejected_padding = false;
  try { joins.Seed(33, {1}); }
  catch (TreeStructureError error) { rejected_padding = error == TreeStructureError::kOwnership; }
  Check(rejected_padding);
  // Independent byte-per-state reference. Cover both lanes at each word
  // boundary, duplicate witnesses, removal and a partially filled last word.
  std::array<unsigned, 97> prior{};
  const auto trial = [&](unsigned count, unsigned shift) {
    joins.Begin(count);
    std::array<unsigned, 97> cold{};
    for (unsigned id = 0; id < count; ++id) {
      const auto bits = (id + shift) % 4;
      for (const auto bit : {2U, 1U, 2U}) {
        if (!(bits & bit)) continue;
        joins.Seed(id, {static_cast<std::uint8_t>(bit)});
        cold[id] |= bit;
      }
    }
    joins.Solve();
    for (unsigned id = 0; id < count; ++id) Check(joins.Value(id).bits == cold[id]);
    prior = cold;
  };
  for (const auto count : {97U, 96U, 65U, 64U, 33U, 32U, 31U, 1U, 0U, 97U}) {
    trial(count, 0);
    trial(count, 1);
    // Discard a partial trial. Neither its seed nor its high padding
    // bits can become witnesses for the next solve.
    joins.Begin(97);
    joins.Seed(95, {3});
    joins.Begin(count);
    for (unsigned id = 0; id < count; ++id) {
      if (id == 31 || id == 32 || id == 63 || id == 96) prior[id] ^= 3;
      joins.Seed(id, {static_cast<std::uint8_t>(prior[id])});
    }
    joins.Solve();
    for (unsigned id = 0; id < count; ++id) {
      Check(joins.Value(id).bits == prior[id]);
      Check(joins.Recomputed(id) == (id == 31 || id == 32 || id == 63 || id == 96));
    }
  }
  // Move the data/directory boundary in both directions. Newly
  // appended unsupported rows are dirty even without seed changes.
  {
    GroundedJoins<Grounded::Initialization> resized;
    unsigned before = 0;
    for (unsigned count : {4096U, 4097U, 8192U, 8193U, 4095U, 16385U, 64U, 4097U}) {
      resized.Begin(count);
      resized.Seed(1, {1});
      resized.Solve();
      for (unsigned id = 0; id < count; ++id) {
        Check(resized.Value(id).bits == (id == 1 ? 1 : 0));
        Check(resized.Recomputed(id) == (id >= before));
      }
      before = count;
    }
  }
  // A simultaneous edge replacement and seed change must not obscure
  // either dirty source. Keep a disjoint component untouched.
  for (const auto source : {31U, 32U, 31U}) {
    joins.Begin(97);
    joins.Seed(source, {1});
    joins.Seed(64, {2});
    joins.Connect(source, 63);
    joins.Connect(63, 95);
    joins.Connect(64, 96);
    joins.Solve();
    Check(joins.Value(63).bits == 1 && joins.Value(95).bits == 1);
    Check(joins.Value(96).bits == 2);
    if (source == 32) {
      Check(joins.Recomputed(31) && joins.Recomputed(32) && joins.Recomputed(63));
      Check(!joins.Recomputed(95) && !joins.Recomputed(96));
    }
  }

  // A matching edge prefix is not a certificate for vertex extent. Even
  // an isolated new producer needs its current seed, and removing its row
  // cannot leave a stale subscriber behind.
  GroundedJoins<Grounded::Origin> growing;
  const auto resize = [&](unsigned extent, bool connect, bool abandon = false) {
    growing.BeginGrowing();
    Check(growing.AddVertex() == 0);
    Check(growing.AddVertex() == 1);
    growing.Seed(0, {1});
    growing.Connect(0, 1);
    for (unsigned id = 2; id < extent; ++id) {
      Check(growing.AddVertex() == id);
      growing.Seed(id, {id + 1});
    }
    if (connect) growing.Connect(2, 1);
    if (abandon) return;
    growing.Solve();
    Check(growing.Value(1).id == (connect ? UINT32_MAX : 1U));
    for (unsigned id = 2; id < extent; ++id) Check(growing.Value(id).id == id + 1);
  };
  resize(2, false);
  resize(65, false);
  resize(3, true);
  resize(67, true, true);
  resize(2, false);
  resize(3, true);
  resize(3, false);

  // Producer identities are full-width. Two sources that share their
  // low bits must still become mixed, then narrow after withdrawal.
  GroundedJoins<Grounded::Origin> origins;
  for (const bool mixed : {false, true, false}) {
    origins.Begin(3);
    origins.Seed(0, {1});
    origins.Seed(1, {mixed ? 0x80000001U : 1U});
    origins.Connect(0, 2);
    origins.Connect(1, 2);
    origins.Solve();
    Check(origins.Value(2).id == (mixed ? UINT32_MAX : 1U));
  }
}

void CheckMonotoneJoinRanks() {
  // An ascending rank edge between disjoint chains changes the order but
  // does not merge the endpoints. Subsequent changes must travel one way.
  for (bool mirror : {false, true}) {
    GroundedJoins<GroundedInitialization> dag;
    const auto id = [&](unsigned i) { return mirror ? 160U - i : i; };
    const auto update = [&](bool bridge, unsigned early, unsigned late) {
      dag.Begin(161);
      dag.Seed(id(10), {static_cast<std::uint8_t>(early)});
      dag.Seed(id(100), {static_cast<std::uint8_t>(late)});
      dag.Connect(id(10), id(30));
      if (bridge) dag.Connect(id(120), id(30));
      dag.Connect(id(30), id(60));
      dag.Connect(id(100), id(120));
      dag.Connect(id(120), id(150));
      dag.Solve();
      Check(dag.Value(id(10)).bits == early);
      for (auto i : {30U, 60U}) Check(dag.Value(id(i)).bits == (early | (bridge ? late : 0U)));
      for (auto i : {100U, 120U, 150U}) Check(dag.Value(id(i)).bits == late);
    };
    update(false, 1, 2);
    update(true, 1, 2);
    update(true, 0, 2);
    Check(!dag.Recomputed(id(120)));
    update(true, 2, 1);
    update(false, 2, 1);
  }
  GroundedJoins<GroundedInitialization> graph;
  // Cross both packed seed and dirty-word boundaries. The two shortcuts
  // span the source column, forcing a CSR rebuild with a borrowed partition.
  constexpr unsigned last = 130;
  const auto run = [&](bool descending, bool shortcuts, bool cycle, bool linked, bool seeded) {
    const auto id = [&](unsigned i) { return descending ? last - i : i; };
    graph.Begin(last + 1);
    if (seeded) graph.Seed(id(0), {1});
    graph.Seed(id(95), {2});
    for (unsigned i = 0; i < last; ++i) {
      if (i != 63 || linked) graph.Connect(id(i), id(i + 1));
    }
    graph.Connect(id(64), id(64));
    if (shortcuts) {
      graph.Connect(id(0), id(129));
      graph.Connect(id(127), id(last));
    }
    if (cycle) graph.Connect(id(96), id(64));
    graph.Solve();
    for (unsigned i = 0; i <= last; ++i) {
      const bool first = seeded && (i < 64 || linked || (shortcuts && i >= 129));
      const bool second = i >= (cycle ? 64U : 95U);
      Check(graph.Value(id(i)).bits == ((first ? 1U : 0U) | (second ? 2U : 0U)));
    }
  };
  for (bool descending : {true, false, true}) {
    run(descending, false, false, true, true);
    run(descending, true, false, true, true);
    run(descending, true, false, true, false);
    Check(graph.Recomputed(descending ? 0 : last));
    run(descending, true, false, false, true);
    run(descending, false, false, false, true);
    run(descending, false, true, true, true);
    run(descending, false, true, false, true);
    run(descending, false, false, false, true);
    run(descending, false, false, true, false);
  }
}

void IncrementalJoinGrowth() {
  CheckMonotoneJoinRanks();
  using Cell = GroundedInitialization;
  // Two external arms feed the same cycle. Swap their growth/withdrawal
  // order, change a local seed concurrently, and remove all support.
  for (bool cyclic : {false, true}) {
    GroundedJoins<Cell> graph;
    const auto run = [&](unsigned code) {
      const auto a = code & 3U, b = (code >> 2) & 3U, local = (code >> 4) & 3U;
      graph.Begin(7);
      graph.Seed(0, {static_cast<std::uint8_t>(a)});
      graph.Seed(1, {static_cast<std::uint8_t>(b)});
      graph.Seed(2, {static_cast<std::uint8_t>(local)});
      graph.Seed(5, {2});
      graph.Connect(0, 2);
      graph.Connect(1, 2);
      graph.Connect(2, 3);
      if (cyclic) graph.Connect(3, 2);
      graph.Connect(3, 4);
      graph.Connect(5, 4);
      graph.Connect(4, 6);
      const auto merged = a | b | local;
      const std::array<unsigned, 7> expected{a, b, merged, merged, merged | 2U, 2U, merged | 2U};
      graph.Solve();
      for (unsigned i = 0; i < expected.size(); ++i) Check(graph.Value(i).bits == expected[i]);
    };
    for (unsigned before = 0; before < 64; ++before) {
      for (unsigned after = 0; after < 64; ++after) {
        run(before);
        run(after);
      }
    }
  }

  // Count joins without timing assumptions. A strictly growing producer
  // must not cause a second scan of the unchanged fan-in. The producer's
  // classification still changes even when its consumer absorbs the growth.
  struct Counted {
    unsigned bits{};
    unsigned* calls{};
    bool operator==(const Counted& other) const { return bits == other.bits; }
    bool Saturated() const { return bits == 3; }
    Counted Join(Counted other) const {
      auto* counter = calls ? calls : other.calls;
      if (counter) ++*counter;
      return {bits | other.bits, counter};
    }
  };
  unsigned calls = 0;
  GroundedJoins<Counted> wide;
  const auto fan_in = [&](unsigned extra, bool check_growth, unsigned local = 0) {
    wide.Begin(131);
    for (unsigned i = 0; i < 129; ++i) {
      if (i != 128 || extra) wide.Seed(i, {i == 128 ? extra : 1U, &calls});
      wide.Connect(i, 129);
    }
    if (local) wide.Seed(130, {local, &calls});
    wide.Connect(129, 130);
    wide.Connect(130, 129);
    calls = 0;
    bool invalidated = false;
    wide.Solve([](Counted a, Counted b) { return a.bits == b.bits; },
               [&](unsigned id) { if (id == 129) invalidated = true; });
    Check(wide.Value(129).bits == (1U | extra | local) && wide.Value(130).bits == (1U | extra | local));
    if (local) Check(invalidated && calls < 128);
    if (check_growth) {
      Check(invalidated && calls < 128);
      Check(wide.Recomputed(129) == (extra == 3));
      Check(wide.Recomputed(130) == (extra == 3));
    }
  };
  fan_in(0, false);
  fan_in(1, true);
  fan_in(3, true);
  fan_in(0, false);
  // The high fan-in belongs to the first member, while the new local
  // seed belongs to the second. A full scan would merge 128 inputs.
  fan_in(0, false, 2);
  fan_in(0, false);

  // Insert before the wide row so a cold reverse-CSR scan would have
  // to visit all 128 original producers before seeing the new witness.
  GroundedJoins<Counted> inserted;
  const auto extend = [&](unsigned extra, unsigned seed, bool check_work, bool scheduled) {
    inserted.Begin(132);
    inserted.Seed(128, {seed, &calls});
    inserted.Seed(129, {2, &calls});
    for (unsigned i = 0; i < extra; ++i) inserted.Connect(128 + i % 2, 130);
    for (unsigned i = 0; i < 128; ++i) {
      inserted.Seed(i, {1, &calls});
      inserted.Connect(i, 130);
    }
    inserted.Connect(130, 131);
    calls = 0;
    unsigned notifications = 0;
    inserted.Solve([](Counted, Counted) { return true; },
                   [&](unsigned id) { if (id == 130) ++notifications; });
    const auto expected = 1U | (extra ? seed : 0U) | (extra > 1 ? 2U : 0U);
    Check(inserted.Value(130).bits == expected && inserted.Value(131).bits == expected);
    if (check_work) {
      Check(notifications == 1 && calls < 128);
      Check(inserted.Recomputed(130) == scheduled);
    }
  };
  extend(0, 2, false, false);
  extend(1, 2, true, true);
  extend(3, 2, true, false);
  extend(0, 2, false, false);
  extend(2, 2, true, true);
  extend(0, 2, false, false);
  extend(1, 0, false, false);  // Withdraw the tentative input before publication.
  extend(0, 0, false, false);
  extend(1, 2, true, true);    // New input becomes supported in the same wave.
  extend(135, 2, true, false); // Dense insertion replaces both CSR columns.
  extend(0, 2, false, false);
  extend(135, 2, true, true);
  unsigned seen = 0;
  inserted.VisitInputs(130, [&](unsigned id) {
    Check(id == (seen < 128 ? 127 - seen : 128 + (262 - seen) % 2));
    ++seen;
  });
  Check(seen == 263);

  // The receiving cycle is discovered before the producers. Its old
  // rank remains valid for both inserted edges, but the same-wave
  // retraction upstream must cancel any tentative support in the cycle.
  GroundedJoins<Cell> receiver;
  const auto incoming = [&](unsigned seed, unsigned arms, bool close) {
    GroundedJoins<Cell> cold;
    for (auto* graph : {&receiver, &cold}) {
      graph->Begin(16);
      graph->Seed(2, {static_cast<std::uint8_t>(seed)});
      graph->Connect(0, 1);
      graph->Connect(1, 0);
      if (arms) graph->Connect(3, 0);
      if (arms >= 2) {
        graph->Connect(3, 0);
        graph->Connect(2, 1);
      }
      if (close) graph->Connect(4, 0);
      graph->Connect(1, 4);
      graph->Connect(2, 3);
      graph->Solve();
    }
    for (unsigned id = 0; id < 16; ++id) {
      Check(receiver.Value(id) == cold.Value(id));
      std::vector<unsigned> actual, expected;
      receiver.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
      cold.VisitInputs(id, [&](unsigned from) { expected.push_back(from); });
      Check(actual == expected);
    }
    for (auto id : {0U, 1U, 4U}) Check(receiver.Value(id).bits == (arms ? seed : 0U));
  };
  incoming(2, 0, false);
  incoming(0, 1, false);
  incoming(2, 0, false);
  incoming(1, 2, false);
  incoming(3, 2, true);
  incoming(0, 0, true);
  incoming(2, 2, false);
  incoming(2, 0, false);

  // Enter at 95, not at the least ID. Simultaneous changes cover two
  // lanes of one packed word and both sides of a word boundary.
  GroundedJoins<Cell> packed;
  const auto lanes = [&](unsigned a, unsigned b, unsigned c, unsigned d) {
    packed.Begin(97);
    packed.Connect(0, 95);
    packed.Connect(95, 31);
    packed.Connect(31, 32);
    packed.Connect(32, 63);
    packed.Connect(63, 95);
    packed.Connect(95, 96);
    packed.Seed(31, {static_cast<std::uint8_t>(a)});
    packed.Seed(32, {static_cast<std::uint8_t>(b)});
    packed.Seed(63, {static_cast<std::uint8_t>(c)});
    packed.Seed(95, {static_cast<std::uint8_t>(d)});
    packed.Solve();
    for (unsigned id : {31U, 32U, 63U, 95U, 96U})
      Check(packed.Value(id).bits == (a | b | c | d));
  };
  lanes(0, 0, 0, 2);
  lanes(1, 1, 1, 0);
  lanes(0, 0, 0, 2);
  lanes(0, 1, 1, 2);
  lanes(0, 0, 0, 0);
  lanes(1, 2, 0, 0);
  lanes(0, 0, 0, 0);

  // Local growth and an external contribution can both be absorbed by
  // the settled cycle. Removing its former witness must still force a
  // rebuild from the current inputs, including the newly attached seed.
  GroundedJoins<Cell> cycle;
  const auto change = [&](unsigned upstream, unsigned left, unsigned right, bool scheduled) {
    cycle.Begin(5);
    cycle.Seed(0, {static_cast<std::uint8_t>(upstream)});
    cycle.Seed(1, {static_cast<std::uint8_t>(left)});
    cycle.Seed(2, {static_cast<std::uint8_t>(right)});
    cycle.Connect(0, 1);
    cycle.Connect(1, 2);
    cycle.Connect(2, 1);
    cycle.Connect(2, 3);
    cycle.Connect(3, 4);
    cycle.Solve();
    for (unsigned id : {1U, 2U, 3U, 4U})
      Check(cycle.Value(id).bits == (upstream | left | right));
    Check(cycle.Recomputed(1) == scheduled && cycle.Recomputed(2) == scheduled);
  };
  change(0, 3, 0, true);
  change(1, 3, 1, false);
  change(3, 3, 3, false);
  change(0, 3, 0, true);
  change(1, 0, 1, true);
  change(0, 0, 1, true);
  change(0, 0, 0, true);

  // Sink-first ranks 193 -> 64 -> 63 -> 0. Propagation must lower the
  // occupied interval across empty words, including on withdrawal.
  GroundedJoins<Cell> sparse;
  for (unsigned seed : {0U, 1U, 3U, 0U}) {
    sparse.Begin(194);
    sparse.Seed(0, {static_cast<std::uint8_t>(seed)});
    sparse.Connect(0, 129);
    sparse.Connect(129, 130);
    sparse.Connect(130, 193);
    sparse.Solve();
    for (unsigned id : {0U, 129U, 130U, 193U}) Check(sparse.Value(id).bits == seed);
    Check(sparse.Value(128).bits == 0);
  }
}
void CheckInternalArcDetours() {
  using Cell = GroundedInitialization;
  for (const bool extra_exits : {false, true}) {
    GroundedJoins<Cell> incremental;
    const auto run = [&](unsigned target, bool shortcut, unsigned seed, bool scheduled) {
      const auto build = [&](GroundedJoins<Cell>& graph) {
        graph.Begin(70);
        graph.Seed(0, {static_cast<std::uint8_t>(seed)});
        graph.Connect(0, 1);
        if (target) graph.Connect(1, target);
        graph.Connect(2, 3);
        graph.Connect(3, 2);
        graph.Connect(3, 65);
        graph.Connect(65, 1);
        if (extra_exits) {
          graph.Connect(1, 66);
          graph.Connect(1, 67);
        }
        if (shortcut) graph.Connect(1, 65);
      };
      GroundedJoins<Cell> cold;
      build(cold);
      cold.Solve();
      build(incremental);
      std::array<bool, 70> notified{};
      incremental.Solve([](Cell, Cell) { return true; },
                        [&](unsigned id) { notified[id] = true; });
      Check(incremental.Recomputed(3) == scheduled);
      for (unsigned id = 0; id < 70; ++id) {
        Check(incremental.Value(id) == cold.Value(id));
        std::vector<unsigned> actual, expected;
        incremental.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
        cold.VisitInputs(id, [&](unsigned from) { expected.push_back(from); });
        Check(actual == expected);
      }
      return notified;
    };
    run(2, true, 3, true);
    // 1 -> 2 -> 3 -> 65 survives removal of the shortcut.
    Check(run(2, false, 3, false)[65]);
    // Only the newly inserted edge provides a path from 1 to 2.
    const auto changed = run(3, false, 3, false);
    Check(changed[2] && changed[3]);
    run(3, false, 1, true);
    // The 2 <-> 3 cycle loses its only entrance. External exits and
    // the retiring edge must not serve as a replacement path.
    Check(run(0, false, 1, true)[3]);
    Check(incremental.Value(1).bits == 1 && incremental.Value(2).bits == 0);
    run(2, false, 1, true);
    run(2, false, 0, true);
    Check(incremental.Value(65).bits == 0);
  }
}

void IncrementalJoinRetraction() {
  CheckInternalArcDetours();
  using Cell = analysis::MethodAnalysisContext::Recovery::Grounded::Initialization;
  GroundedJoins<Cell> joins;
  {
    // Member zero saturates immediately. A merge must publish to the
    // former chain even when zero itself keeps its old value. Removing
    // a redundant ingress still invalidates its target's subscription.
    GroundedJoins<Cell> evolving;
    const auto check = [&](bool cycle, bool ingress, bool seed, bool absorbed = false) {
      GroundedJoins<Cell> cold;
      const auto build = [&](GroundedJoins<Cell>& graph) {
        graph.Begin(131);
        if (seed) graph.Seed(0, {3});
        graph.Seed(130, {1});
        for (unsigned i = 1; i <= 128; ++i) graph.Connect(i, i - 1);
        graph.Connect(128, 129);
        if (cycle) graph.Connect(0, 128);
        if (ingress) graph.Connect(130, 64);
      };
      build(cold);
      cold.Solve();
      build(evolving);
      std::array<bool, 131> notified{};
      evolving.Solve([](Cell a, Cell b) { return a == b; },
                     [&](unsigned id) { notified[id] = true; });
      for (unsigned i = 0; i <= 130; ++i) {
        const unsigned expected = i == 130 ? 1U : seed && (cycle || i == 0) ? 3U :
                                  ingress && (cycle || i <= 64) ? 1U : 0U;
        Check(evolving.Value(i).bits == expected && evolving.Value(i) == cold.Value(i));
        if (absorbed) Check(notified[i] == (i == 64));
      }
      if (absorbed) Check(evolving.Recomputed(0) && !evolving.Recomputed(129));
    };
    check(false, false, true);
    check(true, false, true);
    check(true, true, true);
    check(true, false, true, true);
    check(true, false, false);
    check(true, true, false);
    check(false, true, false);
    check(true, true, true);
  }
  {
    GroundedJoins<Cell> evolving;
    const auto compare = [&](unsigned count, bool transfers, bool witness) {
      GroundedJoins<Cell> cold;
      for (auto* graph : {&evolving, &cold}) {
        graph->Begin(count);
        graph->Seed(31, {1});
        if (witness) graph->Seed(63, {2});
        if (transfers) {
          graph->Connect(31, 64);
          graph->Connect(63, 64);
        }
        graph->Solve();
      }
      for (unsigned i = 0; i < count; ++i) Check(evolving.Value(i) == cold.Value(i));
      unsigned inputs = 0;
      evolving.VisitInputs(64, [&](std::uint32_t) { ++inputs; });
      Check(inputs == (transfers ? 2U : 0U));
      Check(evolving.Value(64).bits == (transfers ? (witness ? 3 : 1) : 0));
    };
    compare(96, false, true);
    compare(96, true, true);
    Check(!evolving.Recomputed(31) && evolving.Recomputed(64));
    compare(96, false, false);
    Check(!evolving.Recomputed(31) && evolving.Recomputed(64));
    compare(96, false, true);
    Check(evolving.Recomputed(63) && !evolving.Recomputed(64));
    compare(65, true, false);
    compare(129, false, true);
    compare(129, false, true);
    Check(!evolving.Recomputed(31));
  }
  {
    // Resize inside a packed word. The removed witness at 70 must never
    // reappear in the worklist or be reported as a surviving subscription.
    GroundedJoins<Cell> graph;
    const auto resize = [&](unsigned count, unsigned prior, unsigned seed) {
      graph.Begin(count);
      graph.Seed(31, {static_cast<std::uint8_t>(seed)});
      if (count > 70) graph.Seed(70, {2});
      auto next = prior;
      graph.Solve([](Cell, Cell) { return true; }, [&](unsigned id) {
        Check(id == next);
        ++next;
      });
      Check(next == std::max(count, prior));
      Check(graph.Value(31).bits == seed);
      for (unsigned i = 0; i < count; ++i)
        Check(graph.Recomputed(i) == (i >= prior || i == 31));
    };
    resize(71, 0, 1);
    resize(65, 71, 2);
    resize(71, 65, 1);
    resize(64, 71, 2);
    resize(128, 64, 1);
    resize(63, 128, 2);
    resize(64, 63, 1);
  }
  for (bool indexed : {false, true}) {
    // The first change wakes lower words during descending propagation.
    // Repeat with empty directory pages between all three vertices.
    const unsigned root = indexed ? 16384 : 512;
    const unsigned middle = indexed ? 8192 : 129;
    const unsigned side = indexed ? 12287 : 320;
    const unsigned extent = root + 1;
    const unsigned expanded = 2 * root + 128;
    // An exact replay must hide but not forget the previous dirty interval.
    GroundedJoins<Cell> graph;
    const auto prepare = [&](unsigned count, unsigned source, bool edges, bool extra) {
      graph.Begin(count);
      if (source) graph.Seed(root, {static_cast<std::uint8_t>(source)});
      if (extra) graph.Seed(side, {1});
      if (edges) {
        graph.Connect(root, middle);
        graph.Connect(middle, 1);
        graph.Connect(root, middle);
      }
    };
    prepare(extent, 1, true, false);
    graph.Solve();
    prepare(extent, 2, true, false);
    graph.Solve();
    Check(graph.Recomputed(root) && graph.Recomputed(middle) && graph.Recomputed(1));
    prepare(extent, 2, true, false);
    graph.Solve();
    Check(!graph.Recomputed(1));
    prepare(extent, 2, true, true);
    graph.Solve();
    for (unsigned i = 0; i < extent; ++i) Check(graph.Recomputed(i) == (i == side));
    Check(graph.Value(1).bits == 2);

    // Removing all transfers uses the separate target column. Parallel
    // inputs invalidate their row once. Grow the graph into that column
    // without changing any of the existing seeds.
    prepare(extent, 2, false, true);
    unsigned changed = 0;
    graph.Solve([](Cell, Cell) { return true; }, [&](unsigned id) {
      Check(id == (changed == 0 ? 1U : middle));
      ++changed;
    });
    Check(changed == 2 && !graph.Value(1).bits && !graph.Value(middle).bits);
    prepare(expanded, 2, false, true);
    graph.Solve();
    for (unsigned i = 0; i < expanded; ++i) Check(graph.Recomputed(i) == (i >= extent));
    prepare(extent, 2, false, true);
    graph.Solve();
    for (unsigned i = 0; i < extent; ++i) Check(!graph.Recomputed(i));

    // Abandon comparison before the later target word has been drained.
    struct Interrupted {};
    prepare(extent, 2, true, true);
    bool failed = false;
    try {
      graph.Solve([](Cell, Cell) { return true; }, [](unsigned) { throw Interrupted{}; });
    } catch (const Interrupted&) { failed = true; }
    Check(failed);
    prepare(extent, 2, false, true);
    graph.Solve();
    prepare(extent, 2, true, true);
    graph.Solve();
    Check(graph.Value(1).bits == 2 && graph.Value(middle).bits == 2);
    prepare(extent, 0, true, true);
    graph.Solve();
    Check(!graph.Value(1).bits && !graph.Value(middle).bits && !graph.Recomputed(side));
  }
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

  // A surviving duplicate may be adjacent only in the outgoing column
  // (0 -> 2) or only in the incoming column (3 -> 2). The ordered input
  // changes either way. Neither duplicate is the last external witness.
  GroundedJoins<Cell> edited;
  const auto rewire = [&](bool outer, bool inner, unsigned from, unsigned seed, bool scheduled) {
    GroundedJoins<Cell> cold;
    const auto build = [&](GroundedJoins<Cell>& graph) {
      graph.Begin(5);
      graph.Seed(0, {1});
      graph.Seed(1, {static_cast<std::uint8_t>(seed)});
      if (outer) graph.Connect(0, 2);
      graph.Connect(3, 2);
      graph.Connect(3, 4);
      if (inner) graph.Connect(3, 2);
      graph.Connect(from, 2);
      graph.Connect(2, 3);
    };
    build(cold);
    cold.Solve();
    build(edited);
    unsigned notifications = 0;
    edited.Solve([](Cell, Cell) { return true; },
                 [&](unsigned id) { if (id == 2) ++notifications; });
    Check(notifications == 1);
    Check(edited.Recomputed(2) == scheduled && edited.Recomputed(3) == scheduled);
    for (unsigned id = 0; id < 5; ++id) {
      Check(edited.Value(id) == cold.Value(id));
      std::vector<unsigned> actual, expected;
      edited.VisitInputs(id, [&](unsigned source) { actual.push_back(source); });
      cold.VisitInputs(id, [&](unsigned source) { expected.push_back(source); });
      Check(actual == expected);
    }
    const auto expected = from == 0 ? 1U : from == 1 ? seed : 0U;
    for (unsigned id : {2U, 3U, 4U}) Check(edited.Value(id).bits == expected);
  };
  rewire(true, true, 0, 1, true);
  rewire(false, true, 0, 1, false);
  rewire(false, false, 0, 1, false);
  rewire(false, false, 1, 1, false); // Equal external contribution.
  rewire(false, false, 0, 3, false);
  rewire(false, false, 1, 3, true);  // New producer adds a bit.
  rewire(false, false, 0, 1, true);
  rewire(false, false, 1, 0, true);  // Replacement loses support this wave.
  rewire(false, false, 0, 1, true);
  rewire(false, false, 3, 1, true);  // An internal edge cannot support itself.
  rewire(false, false, 2, 1, false); // Remaining backedge preserves the SCC.

  // An independent seed absorbs a changed external contribution. Rebuild
  // the cycle, but do not wake its successor if the exported value is equal.
  for (const auto seed : {1U, 2U}) {
    joins.Begin(4);
    joins.Seed(0, {static_cast<std::uint8_t>(seed)});
    joins.Seed(1, {3});
    joins.Connect(0, 1);
    joins.Connect(1, 2);
    joins.Connect(2, 1);
    joins.Connect(2, 3);
    joins.Solve();
    Check(joins.Value(3).bits == 3);
    Check(joins.Recomputed(1) && joins.Recomputed(2));
    if (seed == 2) Check(!joins.Recomputed(3));
  }
  joins.Begin(4);
  joins.Seed(1, {3});
  joins.Solve();
  Check(joins.Value(2).bits == 0 && joins.Value(3).bits == 0);

  // Wake within a word, across bit 63/64 and across a cyclic component.
  // An independent component must not be visited on later seed changes.
  const auto chain = [&](unsigned seed, bool cycle, bool compatible) {
    joins.Begin(196);
    joins.Seed(0, {static_cast<std::uint8_t>(seed)});
    joins.Seed(194, {2});
    for (unsigned i = 1; i < 194; ++i) joins.Connect(i - 1, i);
    if (cycle) joins.Connect(130, 60);
    joins.Connect(194, 195);
    bool unchanged_expansions = true;
    joins.Solve([](Cell a, Cell b) {
      return (a.bits == 1 || a.bits == 2) == (b.bits == 1 || b.bits == 2);
    }, [&](unsigned) { unchanged_expansions = false; });
    Check(unchanged_expansions == compatible);
    for (unsigned i = 0; i < 194; ++i) Check(joins.Value(i).bits == seed);
    Check(joins.Value(195).bits == 2);
  };
  chain(1, false, false);
  chain(2, false, true);
  Check(joins.Recomputed(193) && !joins.Recomputed(195));
  chain(2, true, false);
  chain(0, true, false);
  Check(joins.Recomputed(60) && joins.Recomputed(130) && !joins.Recomputed(195));
  chain(1, true, false);
  chain(2, true, true);
  chain(2, true, true);
  Check(!joins.Recomputed(0));
  chain(0, false, false);

  // Preserve exact input order through head, interior and tail splices.
  // Keep parallel edges on both sides of the edit, then perturb seeds on
  // the unchanged topology to exercise the reverse (successor) column.
  using Arc = std::pair<std::uint32_t, std::uint32_t>;
  const std::vector<Arc> base{{0, 2}, {1, 2}, {1, 3}, {0, 2}, {2, 4}, {3, 4}, {4, 5}};
  const auto verify = [&](const std::vector<Arc>& arcs, unsigned seed) {
    joins.Begin(6);
    joins.Seed(0, {static_cast<std::uint8_t>(seed)});
    joins.Seed(1, {2});
    for (const auto& [from, to] : arcs) joins.Connect(from, to);
    joins.Solve();
    unsigned cold[] = {seed, 2, 0, 0, 0, 0};
    for (unsigned pass = 0; pass < 6; ++pass)
      for (const auto& [from, to] : arcs) cold[to] |= cold[from];
    for (unsigned id = 0; id < 6; ++id) {
      std::vector<unsigned> expected, actual;
      for (auto it = arcs.rbegin(); it != arcs.rend(); ++it)
        if (it->second == id) expected.push_back(it->first);
      joins.VisitInputs(id, [&](unsigned source) { actual.push_back(source); });
      Check(expected == actual && joins.Value(id).bits == cold[id]);
    }
  };
  verify(base, 1);
  for (std::size_t pos = 0; pos <= base.size(); ++pos) {
    auto trial = base;
    trial.insert(trial.begin() + pos, Arc{0, 3});
    verify(trial, 1);
    verify(trial, 0);
    trial[pos] = {1, 2};
    verify(trial, 1);
    trial[pos] = {2, 5};
    verify(trial, 0);
    verify(base, 1);
  }

  // Alternate missing CSR, implicit singleton ranks, and explicit SCCs.
  // Two simultaneous external edits reuse the explicit partition. Removing
  // the only ingress must then retract support through the entire cycle.
  verify({}, 0);
  verify({{0, 2}, {2, 2}, {2, 3}, {3, 4}, {4, 5}}, 1);
  verify({{0, 2}, {2, 2}, {2, 3}, {3, 4}, {4, 5}, {4, 2}}, 1);
  verify({{1, 3}, {1, 4}, {2, 3}, {3, 4}, {4, 5}, {4, 2}}, 1);
  verify({{1, 4}, {2, 3}, {3, 4}, {4, 5}, {4, 2}}, 1);
  verify({{2, 3}, {3, 4}, {4, 5}, {4, 2}}, 1);
  verify({{2, 3}, {3, 4}, {4, 5}}, 1);
  verify({}, 2);
  verify({}, 1);

  // A forward DAG keeps the implicit SCC order for every batch. Exercise
  // nonempty tails in both CSR directions and then change only seeds so
  // that a stale successor or offset cannot hide behind an input edit.
  {
    GroundedJoins<Cell> incremental;
    const auto batch = [&](const std::vector<Arc>& edits, bool overlap, bool reverse) {
      std::vector<Arc> arcs{{0, 1}, {11, 12}};
      if (overlap) arcs.insert(arcs.end(), {{3, 7}, {3, 7}, {4, 9}});
      arcs.insert(arcs.end(), edits.begin(), edits.end());
      if (overlap) arcs.insert(arcs.end(), {{4, 7}, {3, 8}, {4, 7}});
      arcs.insert(arcs.end(), {{7, 13}, {8, 14}, {9, 15}, {12, 16}});
      // Exchange the short and long sides without reversing any edge.
      // Both sides contain parallel edges and survive the middle edit.
      if (reverse) std::reverse(arcs.begin(), arcs.end());
      for (unsigned seed : {1U, 0U, 2U}) {
        GroundedJoins<Cell> cold;
        for (auto* graph : {&incremental, &cold}) {
          graph->Begin(32);
          graph->Seed(3, {static_cast<std::uint8_t>(seed)});
          graph->Seed(4, {1});
          graph->Seed(11, {static_cast<std::uint8_t>(seed)});
          for (auto [from, to] : arcs) graph->Connect(from, to);
          graph->Solve();
        }
        for (unsigned id = 0; id < 32; ++id) {
          Check(incremental.Value(id) == cold.Value(id));
          std::vector<unsigned> actual, expected;
          incremental.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
          for (auto it = arcs.rbegin(); it != arcs.rend(); ++it)
            if (it->second == id) expected.push_back(it->first);
          Check(actual == expected);
        }
      }
    };
    for (bool reverse : {false, true}) {
      for (bool overlap : {false, true}) {
        batch({}, overlap, reverse);
        batch({{3, 7}, {4, 8}, {3, 9}}, overlap, reverse);
        batch({{4, 7}, {3, 7}, {4, 9}}, overlap, reverse);
        batch({{3, 8}, {3, 8}}, overlap, reverse);
        batch({}, overlap, reverse);
      }
    }
  }

  // Multiple backedges change together. Their successor window excludes
  // the unchanged rows used to return to the edited origins. Compare a
  // cold solve and an independent edge relaxation, including after an
  // abandoned candidate and when an old SCC loses both ingress paths.
  for (bool reverse : {false, true}) {
    GroundedJoins<Cell> local;
    constexpr unsigned count = 260;
    bool first = true;
    const auto run = [&](std::vector<Arc> edits, unsigned seed, bool discard = false) {
      std::vector<Arc> arcs{{0, 1}, {31, 32}, {32, 63}, {63, 64}, {64, 65}};
      arcs.insert(arcs.end(), edits.begin(), edits.end());
      arcs.insert(arcs.end(), {{65, 96}, {96, 97}, {97, 98}, {98, 129}, {64, 140},
                               {98, 141}, {201, 202}, {202, 201}});
      if (reverse) std::reverse(arcs.begin(), arcs.end());
      std::array<unsigned, count> expected{};
      expected[31] = seed & 1U;
      expected[97] = seed & 2U;
      expected[201] = 2;
      GroundedJoins<Cell> cold;
      for (auto* graph : {&local, &cold}) {
        graph->Begin(count);
        for (unsigned id : {31U, 97U, 201U})
          graph->Seed(id, {static_cast<std::uint8_t>(expected[id])});
        for (const auto& [from, to] : arcs) graph->Connect(from, to);
        if (discard) return;
        graph->Solve();
      }
      for (unsigned pass = 0; pass < count; ++pass)
        for (const auto& [from, to] : arcs) expected[to] |= expected[from];
      for (unsigned id = 0; id < count; ++id) {
        Check(local.Value(id).bits == expected[id] && local.Value(id) == cold.Value(id));
        std::vector<unsigned> actual, inputs;
        local.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
        for (auto it = arcs.rbegin(); it != arcs.rend(); ++it)
          if (it->second == id) inputs.push_back(it->first);
        Check(actual == inputs);
      }
      if (!first) Check(!local.Recomputed(201) && !local.Recomputed(202));
      first = false;
    };
    run({}, 3);
    run({{64, 32}, {98, 65}}, 3);
    run({{98, 32}, {97, 63}, {98, 32}}, 0, true);
    run({{98, 32}, {97, 63}, {98, 32}}, 2);
    run({{64, 32}, {98, 65}}, 1);
    run({{64, 32}, {98, 65}}, 0);
    run({}, 2);
    run({{97, 32}, {98, 63}}, 1);
    run({}, 0);
  }

  // CSR endpoints span the graph, while only the middle cycle changes.
  // The trial indexes new columns and repairs a proper subrange of the
  // old explicit partition. Exercise its next seed wave after publication.
  {
    GroundedJoins<Cell> local;
    const auto build = [&](GroundedJoins<Cell>& graph, bool cycle, unsigned seed) {
      graph.Begin(260);
      graph.Seed(0, {1});
      graph.Seed(80, {static_cast<std::uint8_t>(seed)});
      graph.Seed(220, {2});
      graph.Connect(0, 1);
      graph.Connect(1, 0);
      graph.Connect(32, 64);
      if (cycle) {
        graph.Connect(3, 1);
        graph.Connect(80, 32);
        graph.Connect(255, 1);
      }
      graph.Connect(64, 80);
      graph.Connect(64, 95);
      graph.Connect(220, 221);
      graph.Connect(221, 220);
    };
    const auto compare = [&](bool cycle, unsigned seed, bool unaffected) {
      GroundedJoins<Cell> cold;
      build(cold, cycle, seed);
      build(local, cycle, seed);
      cold.Solve();
      local.Solve();
      Check(local.Value(95).bits == (cycle ? seed : 0U));
      if (unaffected) Check(!local.Recomputed(220) && !local.Recomputed(221));
      for (unsigned id = 0; id < 260; ++id) {
        Check(local.Value(id) == cold.Value(id));
        std::vector<unsigned> actual, expected;
        local.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
        cold.VisitInputs(id, [&](unsigned from) { expected.push_back(from); });
        Check(actual == expected);
      }
    };
    compare(false, 1, false);
    compare(true, 3, true);
    compare(true, 2, true);
    compare(false, 2, true);
    compare(true, 1, true);
    // Abort after the seed swap and the first changed value. Replaying
    // identical input must not return a partially published solution.
    struct Interrupted {};
    bool interrupted = false;
    build(local, true, 2);
    try {
      local.Solve([](Cell, Cell) { return false; }, [](unsigned) { throw Interrupted{}; });
    } catch (const Interrupted&) { interrupted = true; }
    Check(interrupted);
    compare(true, 2, false);
    compare(false, 0, true);
    // An exception while invalidating the edited rows can occur before
    // propagation, after an interval has already acquired its new ranks.
    interrupted = false;
    build(local, true, 3);
    try {
      local.Solve([](Cell, Cell) { return true; }, [](unsigned) { throw Interrupted{}; });
    } catch (const Interrupted&) { interrupted = true; }
    Check(interrupted);
    compare(false, 1, false);
    compare(true, 2, true);
  }

  // Discard a materialized tail. Then delete the whole tail, restore
  // it and force a full SCC rebuild with the same borrowed prefix.
  {
    GroundedJoins<Cell> incremental;
    const auto candidate = [&](unsigned count, bool cycle, bool discard = false) {
      incremental.Begin(48);
      incremental.Seed(0, {1});
      for (unsigned i = 0; i < 30; ++i) incremental.Connect(i, i + 1);
      for (unsigned i = 0; i < count; ++i) incremental.Connect(30 + i, 31 + i);
      if (cycle) incremental.Connect(33, 30);
      if (discard) return;
      incremental.Solve();
      for (unsigned i = 0; i < 48; ++i) {
        Check(incremental.Value(i).bits == static_cast<unsigned>(i <= 30 + count));
        std::vector<unsigned> inputs;
        incremental.VisitInputs(i, [&](unsigned id) { inputs.push_back(id); });
        std::vector<unsigned> expected;
        if (cycle && i == 30) expected.push_back(33);
        if (i && i <= 30 + count) expected.push_back(i - 1);
        Check(inputs == expected);
      }
    };
    candidate(3, false);
    candidate(6, false, true);
    candidate(3, false);
    Check(!incremental.Recomputed(33));
    candidate(0, false);
    candidate(3, false);
    candidate(5, true);
    candidate(0, false);
  }

  // Sparse edits cross bitmap words and touch both members of an SCC.
  // The intervening parallel inputs retain their order. A seed outside
  // the edit window changes independently of the predecessor delta.
  {
    GroundedJoins<Cell> incremental;
    const auto candidate = [&](unsigned stage) {
      GroundedJoins<Cell> cold;
      const auto build = [&](GroundedJoins<Cell>& graph) {
        graph.Begin(132);
        graph.Seed(0, {1});
        graph.Seed(1, {2});
        graph.Seed(129, {static_cast<std::uint8_t>(stage == 1 ? 2 : 1)});
        graph.Connect(129, 131);
        if (stage != 2) graph.Connect(stage == 1 ? 1 : 0, 63);
        graph.Connect(0, 65);
        graph.Connect(0, 65);
        if (stage != 2) graph.Connect(stage == 1 ? 0 : 1, 64);
        graph.Connect(63, 64);
        graph.Connect(64, 63);
        graph.Connect(64, 130);
      };
      build(cold);
      cold.Solve();
      build(incremental);
      std::array<unsigned, 132> invalidations{};
      incremental.Solve([](Cell, Cell) { return true; }, [&](unsigned id) { ++invalidations.at(id); });
      for (unsigned id = 0; id < invalidations.size(); ++id) {
        Check(incremental.Value(id) == cold.Value(id));
        if (stage) Check(invalidations[id] == static_cast<unsigned>(id == 63 || id == 64));
      }
      if (stage) Check(!incremental.Recomputed(65) && incremental.Recomputed(131));
      if (stage == 1) Check(!incremental.Recomputed(130));
      if (stage == 2) Check(incremental.Value(130).bits == 0);
    };
    candidate(0);
    candidate(1);
    candidate(2);
  }

  // An alternating suffix fits insertion and deletion until its length
  // disambiguates them. A second, late edit must recover every prior arc.
  const std::vector<Arc> alternating{{0, 2}, {1, 2}, {0, 2}, {1, 2}, {0, 2}, {1, 2}};
  verify(alternating, 1);
  auto longer = alternating;
  longer.insert(longer.begin(), Arc{1, 2});
  verify(longer, 1);
  verify(alternating, 2);
  longer.back() = {2, 3};
  verify(longer, 1);
  verify(alternating, 1);
  verify({{1, 2}, {0, 2}, {1, 2}}, 0);
  verify(alternating, 1);
  joins.Begin(6);
  joins.Connect(1, 2);
  joins.Connect(0, 2);
  joins.Connect(1, 2);
  verify(alternating, 1);  // Discard the unfinished candidate.
  Check(!joins.Recomputed(2));

  // After both seed columns are warm, replacing an external arc in
  // this DAG needs neither a second arc array nor new adjacency storage.
  struct Counter final : std::pmr::memory_resource {
    std::size_t allocations = 0, requested = 0;
    bool fail = false;
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
      if (fail) throw std::bad_alloc{};
      ++allocations;
      requested += bytes;
      return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
      std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
      return this == &other;
    }
  } counter;
  GroundedJoins<Cell> compact(&counter);
  const auto replace = [&](unsigned from) {
    compact.Begin(6);
    compact.Seed(0, {1});
    compact.Seed(1, {2});
    compact.Connect(0, 3);
    compact.Connect(from, 2);
    compact.Connect(2, 4);
    compact.Connect(4, 5);
    compact.Solve();
    Check(compact.Value(5).bits == from + 1);
  };
  replace(0);
  replace(0);
  const auto warmed = counter.allocations;
  replace(1);
  replace(0);
  Check(counter.allocations == warmed);

  // Every vertex visits a different word of the retired rank bitmap.
  // Verify that neither an exact hit nor the inline/tail transition
  // leaks search marks into the next propagation.
  for (bool reverse : {false, true}) for (unsigned length : {2U, 16U, 17U, 65U}) {
    Counter memory;
    GroundedJoins<Cell> local(&memory);
    const auto point = [](unsigned i) { return 64 * i + 1; };
    const auto build = [&](GroundedJoins<Cell>& graph, bool shortcut, unsigned seed) {
      graph.Begin(point(length) + 1);
      graph.Seed(point(0), {static_cast<std::uint8_t>(seed)});
      for (unsigned i = 0; i < length; ++i) {
        graph.Connect(point(i), point(i + 1));
        graph.Connect(point(i), point(i));
      }
      graph.Connect(point(length), point(length));
      graph.Connect(point(length), point(0));
      // With the shortcut, both endpoint degrees are three. An extra
      // exit makes the incoming column the shorter search direction.
      if (reverse) graph.Connect(point(0), 0);
      if (shortcut) graph.Connect(point(0), point(length));
    };
    const auto check = [&](bool shortcut, unsigned seed) {
      GroundedJoins<Cell> cold;
      build(cold, shortcut, seed);
      cold.Solve();
      build(local, shortcut, seed);
      local.Solve();
      for (unsigned i = 0; i <= length; ++i) {
        Check(local.Value(point(i)).bits == seed);
        Check(cold.Value(point(i)) == local.Value(point(i)));
      }
    };
    check(true, 3);
    check(true, 3);
    if (length == 17) {
      // Interrupt the first queue spill after marking the stack prefix.
      build(local, false, 3);
      memory.fail = true;
      bool interrupted = false;
      try { local.Solve(); }
      catch (const std::bad_alloc&) { interrupted = true; }
      memory.fail = false;
      Check(interrupted);
      check(true, 3);
      check(true, 3);
    }
    const auto ready = memory.allocations;
    const auto bytes = memory.requested;
    check(false, 3);
    for (unsigned i = 0; i <= point(length); ++i) Check(!local.Recomputed(i));
    if (length <= 16) Check(memory.allocations == ready);
    // A single spill entry must not allocate a full-graph visited map.
    if (length == 17) Check(memory.requested - bytes < point(length) / 8);
    check(true, 1);
    check(false, 0);
  }

  // Only the two ends of this cycle need an equation graph. Independent
  // joins and their direct users between those ends must still be classified
  // but must not grow the method-owned SCC storage.
  const auto binding_bytes = [](unsigned gap) {
    Counter memory;
    analysis::MethodAnalysisContext::Recovery::Grounded owner(&memory);
    FlowKindScratch scratch;
    const auto last = gap + 2;
    FlowKindScratch::BindingReplay pass(scratch, 0, last + 1);
    pass.FinishReads();
    for (unsigned j = 1; j <= last; ++j) {
      const auto start = pass.Size();
      const unsigned input = j == 1 ? last : j == last ? 1 : j == 2 ? 0 : j - 1;
      pass.Append({input}, {j}, {}, false);
      pass.Append({0}, {j}, {}, false);
      pass.Group(start);
    }
    Check(pass.NeedsSolve());
    owner.ClassifyBindings(scratch, 0);
    Check(owner.mixed.empty() && scratch.forwards.size() == 2 * last);
    for (const auto& arm : scratch.forwards)
      Check(arm.common && !arm.mixed && !arm.pending_origin);
    return memory.requested;
  };
  const auto pair_bytes = binding_bytes(0);
  Check(pair_bytes && binding_bytes(513) == pair_bytes);

  // A forward reference cannot alter a conflict between two direct
  // producers. Keep every guard but do not build an SCC for this cycle.
  // Removing the conflict must restore the pending edge and its support.
  for (bool late : {false, true}) {
    Counter memory;
    analysis::MethodAnalysisContext::Recovery::Grounded owner(&memory);
    owner.mixed.reserve(2);
    const auto before = memory.allocations;
    FlowKindScratch scratch;
    const auto classify = [&](bool conflict, bool rebuild) {
      FlowKindScratch::BindingReplay pass(scratch, 0, 4);
      pass.FinishReads();
      if (!late) pass.Append({3}, {2}, {}, false);
      pass.Append({0}, {2}, {}, false);
      if (!late) pass.Append({3}, {2}, {}, false);
      pass.Append({conflict ? 1U : 0U}, {2}, {}, false);
      if (late) {
        pass.Append({3}, {2}, {}, false);
        pass.Append({3}, {2}, {}, false);
      }
      pass.Group(0);
      pass.Append({2}, {3}, {}, false);
      pass.Append({2}, {3}, {}, false);
      pass.Group(4);
      const bool solve = pass.NeedsSolve();
      Check(solve == rebuild);
      if (solve) owner.ClassifyBindings(scratch, 0);
      pass.Publish(owner.mixed.size());
      Check(owner.mixed.size() == (conflict ? 2U : 0U));
      Check(scratch.forwards.size() == 6);
      for (const auto& arm : scratch.forwards)
        Check(!arm.pending_origin && arm.mixed == conflict && arm.common != conflict);
    };
    classify(true, true);
    classify(true, false);
    Check(memory.allocations == before);
    classify(false, true);
    Check(memory.allocations > before);
    classify(false, false);
    classify(true, true);
  }

  // Split a small component in the middle of a larger graph, leaving
  // ranks on both sides intact. Replacing the sole outgoing edge of 130
  // by 97 -> 64 leaves a smaller cycle with a different minimum member.
  // Neither the full CSR nor a second method-owned rank map is needed.
  {
    GroundedJoins<Cell> local(&counter);
    const auto build = [&](GroundedJoins<Cell>& graph, bool split, unsigned low, unsigned high) {
      graph.Begin(260);
      graph.Seed(31, {static_cast<std::uint8_t>(low)});
      graph.Seed(130, {static_cast<std::uint8_t>(high)});
      graph.Seed(201, {1});
      graph.Connect(0, 1);
      graph.Connect(1, 0);
      graph.Connect(31, 64);
      graph.Connect(64, 97);
      graph.Connect(97, 130);
      if (split) graph.Connect(97, 64);
      else graph.Connect(130, 31);
      graph.Connect(97, 150);
      graph.Connect(201, 202);
      graph.Connect(202, 201);
      graph.Solve();
    };
    build(local, false, 1, 2);
    build(local, false, 1, 2);
    const auto before_split = counter.allocations;
    for (const unsigned bits : {9U, 6U, 4U, 0U, 2U}) {
      GroundedJoins<Cell> cold;
      build(cold, true, bits & 3U, bits >> 2);
      build(local, true, bits & 3U, bits >> 2);
      Check(counter.allocations == before_split);
      Check(!local.Recomputed(0) && !local.Recomputed(201));
      for (unsigned id = 0; id < 260; ++id) {
        Check(local.Value(id) == cold.Value(id));
        std::vector<unsigned> actual, expected;
        local.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
        cold.VisitInputs(id, [&](unsigned from) { expected.push_back(from); });
        Check(actual == expected);
      }
      for (unsigned id : {31U, 64U, 97U, 150U}) Check(local.Value(id).bits == (bits & 3U));
      Check(local.Value(130).bits == ((bits & 3U) | (bits >> 2)));
    }
  }

  // A single replacement splits one SCC and creates another. Before the
  // merge its sources have different values. Afterward only current seeds
  // may support the cycle, including when its two bits vanish separately.
  {
    GroundedJoins<Cell> local(&counter);
    const auto build = [&](GroundedJoins<Cell>& graph, bool merge, unsigned bits) {
      graph.Begin(260);
      graph.Seed(9, {1});
      graph.Seed(32, {static_cast<std::uint8_t>(bits & 1U)});
      graph.Seed(97, {static_cast<std::uint8_t>(bits & 2U)});
      graph.Seed(201, {2});
      graph.Connect(8, 9);
      graph.Connect(32, 64);
      graph.Connect(64, 97);
      if (merge) graph.Connect(130, 32);
      else graph.Connect(9, 8);
      graph.Connect(97, 130);
      graph.Connect(64, 140);
      graph.Connect(201, 202);
      graph.Connect(202, 201);
      graph.Solve();
    };
    build(local, false, 3);
    build(local, false, 3);
    const auto before_edit = counter.allocations;
    for (bool merge : {true, false, true}) {
      for (unsigned bits : {3U, 2U, 0U, 1U, 3U}) {
        GroundedJoins<Cell> cold;
        build(cold, merge, bits);
        build(local, merge, bits);
        Check(counter.allocations == before_edit);
        Check(!local.Recomputed(201) && !local.Recomputed(202));
        Check(local.Value(8).bits == (merge ? 0U : 1U));
        Check(local.Value(140).bits == (merge ? bits : (bits & 1U)));
        for (unsigned id = 0; id < 260; ++id) {
          Check(local.Value(id) == cold.Value(id));
          std::vector<unsigned> actual, expected;
          local.VisitInputs(id, [&](unsigned from) { actual.push_back(from); });
          cold.VisitInputs(id, [&](unsigned from) { expected.push_back(from); });
          Check(actual == expected);
        }
      }
    }
  }

  // Exhaust all edge sets on three vertices, including self loops. Change
  // one edge at a time and compare to independent cold path propagation.
  unsigned prior_edges = 0;
  unsigned prior_values[3]{};
  bool have_prior = false;
  const auto singleton = [](unsigned bits) { return bits == 1 || bits == 2; };
  for (unsigned seeds : {1U, 3U, 0U, 2U}) {
    for (unsigned n = 0; n < 512; ++n) {
      const auto edges = n ^ (n >> 1);
      unsigned cold[] = {seeds & 1U, 0U, seeds & 2U};
      joins.Begin(3);
      for (unsigned i = 0; i < 3; ++i)
        joins.Seed(i, {static_cast<std::uint8_t>(cold[i])});
      for (unsigned e = 0; e < 9; ++e)
        if (edges & (1U << e)) joins.Connect(e / 3, e % 3);
      bool invalidated[3]{};
      joins.Solve([&](Cell a, Cell b) { return singleton(a.bits) == singleton(b.bits); },
                  [&](unsigned id) { Check(id < 3); invalidated[id] = true; });
      for (unsigned pass = 0; pass < 3; ++pass)
        for (unsigned e = 0; e < 9; ++e)
          if (edges & (1U << e)) cold[e % 3] |= cold[e / 3];
      for (unsigned i = 0; i < 3; ++i) {
        Check(joins.Value(i).bits == cold[i]);
        if (have_prior) {
          // Compare actual expansion inputs, including internal SCC edges
          // and a changed producer feeding a still-mixed consumer.
          bool changed = false;
          for (unsigned from = 0; from < 3; ++from) {
            const auto mask = 1U << (from * 3 + i);
            changed |= ((prior_edges ^ edges) & mask) != 0;
            changed |= (edges & mask) && singleton(prior_values[from]) != singleton(cold[from]);
          }
          Check(invalidated[i] == changed);
        }
        unsigned expected = 3;
        joins.VisitInputs(i, [&](unsigned from) {
          while (expected && !(edges & (1U << ((expected - 1) * 3 + i)))) --expected;
          Check(expected && from == expected - 1);
          --expected;
        });
        while (expected) {
          --expected;
          Check(!(edges & (1U << (expected * 3 + i))));
        }
      }
      prior_edges = edges;
      for (unsigned i = 0; i < 3; ++i) prior_values[i] = cold[i];
      have_prior = true;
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
      Check(states.read_sources.empty());  // The join is its own source.
      Check(std::ranges::count(states.states, LiveBinding{{3},{1}}) == (project ? 0 : 1));
      return std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(f.tree, flow, states, input, &completion));
    };
    const auto cold = run(false);
    const auto compact = run(true);
    Check(cold.truths == compact.truths && cold.expressions == compact.expressions);
    Check(cold.executable == compact.executable && cold.reached == compact.reached);
    Check(cold.reached[3]);
    Check((cold.truths[f.reads.front().value] == TruthDomains::One(TruthDomain::kUndefined)) != late);
    {
      auto mixed = flow;
      mixed.references.push_back({{0}, {1}, FlowReferenceKind::kWrite, f.reads.front()});
      mixed.references.push_back({{3}, {1}, FlowReferenceKind::kRead, f.reads.front()});
      mixed.references.push_back(flow.references.front());
      auto projected = std::get<FlowValueStates>(
          BuildFlowValueStates(mixed, nullptr, &f.tree, &completion, nullptr, nullptr, true));
      Check(projected.read_sources.size() == 4);
      Check(projected.read_sources[0].value == 4 && projected.read_sources[2].value == 1 &&
            projected.read_sources[3].value == 4);
      const auto identity = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true, &projected));
      Check(identity.read_sources.empty());
    }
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
      // With consumer-owned guards the last value may arrive after
      // reachability. Its normal successor must still admit both arms
      // when grounding widens a previously settled selector.
      FlowKindScratch scratch;
      RecoveryFlow::BindingTransfers units(flow, scratch.binding_units);
      ProjectionEquations equations(f.tree, warm_input, scratch);
      FlowTraversal::Replay replay(method.candidate.traversal, flow);
      SolvedEventProofs proofs;
      const auto projected = std::get<FlowNormalKinds>(SolveProjectionDomains(
          f.tree, flow, states, completion, program, equations, units, proofs, ResultCoverage::kMethodIndex, &replay));
      Check(projected.reached == reference.reached && projected.executable == reference.executable);
      Check(projected.activated_edges == reference.activated_edges);
      Check(projected.truths == reference.truths && projected.expressions == reference.expressions);
      Check(projected.initialized_reads == reference.initialized_reads);
    }
  }
}

// Both arms are private forwarding paths, with distinct definitions behind
// them. Delete the second ingress, change its definition and restore it.
void LinearProofWithdrawal() {
  Fixture f(1, false);
  const auto site = *std::get<DeclarationStmt>(
      f.tree.statements[f.declarations.front().value].statement).initializer;
  f.original.values.push_back({analysis::OpResult{{0}}, analysis::ValueKinds::Number(), {}});
  f.original.operations.push_back({{0}, {0}, 0, analysis::ValueId{0}, analysis::LanguageEffect::kNone,
      analysis::LanguageEffect::kNone, analysis::ExceptionalCompletion::kImpossible,
      analysis::ValueLife::kLive, {0}, site, {}, site, site});
  auto input = f.Input();
  analysis::MethodAnalysisContext::Recovery method(f.tree, &f.original, f.order, f.equations, f.plan.primitives);
  auto warm = input;
  warm.method = &method;
  warm.canonical_order = method.Order();
  std::vector<ExpressionEvaluation> effects(f.equations.size(), ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(f.equations.size());
  FlowEffectInput completion{effects, stores, effects, {}};
  FlowKindScratch scratch;
  constexpr unsigned last = 4096;
  enum class Consumer { kShared, kAtPort, kAtEntry };
  for (bool cycle : {false, true}) for (bool reverse : {false, true}) {
    for (auto consumer : {Consumer::kShared, Consumer::kAtPort, Consumer::kAtEntry})
    for (bool changed : {false, true, false}) {
      RecoveryFlow flow;
      flow.events.resize(last + 1);
      flow.bindings.resize(f.tree.symbols.size());
      flow.statements.resize(f.tree.statements.size());
      flow.expressions.resize(f.equations.size());
      flow.original_effects.resize(f.equations.size());
      // A literal has no binding proof of its own to lose. Only the
      // incoming control path can withdraw this event's certificate.
      // A result port in the middle of the chain also feeds an observer
      // outside the cycle. Only the expression can notify that observer.
      flow.original = &f.original;
      const FlowPoint port{last / 2};
      flow.expressions[site.value] = port;
      flow.original_results.push_back(FlowOriginalResult{site, port, port});
      const bool shared = consumer == Consumer::kShared;
      const FlowPoint action = consumer == Consumer::kAtPort ? port : FlowPoint{0};
      flow.events[action.value].expression = site;
      if (shared) {
        flow.events[last].expression = site;
      } else {
        // A sole action at the port is already revoked on withdrawal.
        // An action at entry is still live and must receive the same
        // withdrawal even though the literal's value is fixed.
        flow.actions.resize(f.equations.size());
        flow.actions[site.value] = FlowAction{action, {action.value + 1}, {}};
      }
      flow.original_effects[site.value] = SourceEffects{};
      for (auto& event : flow.events) event.provenance = FlowProvenance::kPreserved;
      if (changed) flow.events[1].provenance = FlowProvenance::kChanged;
      const auto link = [&](unsigned from, unsigned to) {
        const auto edge = flow.edges.size();
        flow.edges.push_back({{from}, {to}, FlowCompletion::kNormal,
                              flow.events[to].incoming, flow.events[from].outgoing});
        flow.events[to].incoming = edge;
        flow.events[from].outgoing = edge;
      };
      // The changed arm reaches the shared chain before or after it
      // settles. Neither the backedge nor a rejected trial may sustain it.
      link(0, reverse ? 1 : 2);
      link(0, reverse ? 2 : 1);
      for (unsigned i = 1; i < last; ++i) link(i, i + 1);
      if (cycle) link(last, 2);
      FlowInitializationProgram program;
      program.owner = &flow;
      program.topology = flow.TopologyStamp();
      program.events = flow.events.size();
      program.completions = flow.edges.size();
      const auto cold_states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion));
      const auto cold = std::get<FlowNormalKinds>(
          AnalyzeFlowNormalKinds(f.tree, flow, cold_states, input, &completion, &program));
      RecoveryFlow::BindingTransfers units(flow, scratch.binding_units);
      const auto states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true, nullptr, nullptr, &units));
      ProjectionEquations equations(f.tree, warm, scratch);
      FlowTraversal::Replay replay(method.candidate.traversal, flow);
      SolvedEventProofs proofs;
      const auto delta = std::get<FlowNormalKinds>(SolveProjectionDomains(
          f.tree, flow, states, completion, program, equations, units, proofs, ResultCoverage::kMethodIndex, &replay));
      Check(delta.reached == cold.reached && delta.executable == cold.executable);
      Check(delta.expressions == cold.expressions && delta.truths == cold.truths);
      Check(method.candidate.traversal.ResultUser(port.value) == site);
      Check(proofs.Matches(flow));
      Check(bool(cold.original_effects[action.value]) == !changed);
      Check(bool(cold.original_effects[last]) == (shared && !changed));
      Check(scratch.nodes[site.value].changed == changed);
      Check(scratch.nodes[scratch.nodes.size() - flow.events.size() + action.value].changed == changed);
      for (unsigned i = 0; i <= last; ++i)
        Check(proofs.Get(i).original_effect_valid == bool(cold.original_effects[i]));
    }
  }
}

void ActiveBindingRetraction() {
  using Grounded = analysis::MethodAnalysisContext::Recovery::Grounded;
  using K = analysis::ValueKinds;
  PhaseArena memory;
  Grounded owner(&memory);
  FlowKindScratch scratch;
  owner.mixed.resize(4);
  scratch.aliases.Reset(4);
  for (unsigned i = 0; i < 4; ++i) {
    scratch.aliases.SetMixed(i, i);
    scratch.joins.push_back({i, i + 1});
  }
  const auto compare = [&](bool ingress, bool back, bool widen, bool exact) {
    scratch.forwards.clear();
    scratch.forward_heads.assign(4, {});
    scratch.work_values = {K::Boolean(), {}, widen ? K::String() : K{}, K::Number()};
    std::array<TruthDomains, 4> truth{TruthDomains::Truthy(), {},
        widen ? TruthDomains::One(TruthDomain::kFalsy) : TruthDomains{}, TruthDomains::Truthy()};
    // First four rows carry the current slot identities. Actual adjacency
    // comes exclusively from the subscribed rows below.
    for (unsigned i = 0; i < 4; ++i) {
      scratch.forwards.push_back({{0}, {i}, {}});
      scratch.forwards.back().mixed = true;
    }
    const auto link = [&](unsigned from, unsigned to) {
      const FlowLink edge{scratch.forwards.size()};
      scratch.forwards.push_back({{from}, {to}, scratch.forward_heads[from]});
      scratch.forwards.back().mixed = true;
      scratch.forward_heads[from] = edge;
    };
    if (ingress) link(0, 1);
    link(1, 2);
    if (back) link(2, 1);
    const auto& graph = owner.CloseBindings(scratch, 0, truth);
    std::array<NormalValueDomain, 4> cold;
    for (unsigned i = 0; i < 4; ++i) cold[i] = {scratch.work_values[i], truth[i]};
    for (unsigned pass = 0; pass < cold.size(); ++pass) {
      if (ingress) cold[1] = cold[1].Join(cold[0]);
      cold[2] = cold[2].Join(cold[1]);
      if (back) cold[1] = cold[1].Join(cold[2]);
    }
    for (unsigned i = 0; i < 4; ++i) {
      Check(graph.Value(i).value == cold[i]);
      if (exact) Check(!graph.Recomputed(i));
    }
  };
  compare(true, true, true, false);
  compare(true, true, true, true);
  compare(true, true, false, false);
  compare(false, true, false, false);
  compare(false, false, true, false);
  compare(true, true, true, false);
}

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
  // Keep the candidate workspace across edits, just like the planner.
  // The independent reference still constructs a new workspace every time.
  FlowKindScratch scratch;
  enum class SeedOrder { kGuarded, kCycle, kEarly, kEarlyThenWiden, kSaturate, kPending, kPendingThenWiden };
  const auto run = [&](bool second, bool defined, bool seeded = true,
                       SeedOrder order = SeedOrder::kGuarded, unsigned gap = 0) {
    RecoveryFlow flow;
    flow.events.resize(5 + gap);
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
    link(0,1); link(1,4);
    // Move the shared guard onto a distant physical page without adding
    // executable inputs. Each padding event belongs to a disconnected ring.
    for (unsigned i = 0; i < gap; ++i) link(5 + i, 5 + ((i + 1) % gap));
    link(1,2); link(2,3);
    if (second) link(3,4);
    FlowInitializationProgram program;
    program.owner = &flow;
    program.topology = flow.TopologyStamp();
    program.events = flow.events.size();
    program.completions = flow.edges.size();
    // A guarded cycle has one initialized ingress and an optional second
    // witness. Keep the same guards while changing only that witness.
    using Init = FlowInitializationId;
    using Literal = FlowInitializationValue;
    program.states = 4;
    program.observations.emplace_back(Init{1});
    const bool pending = order == SeedOrder::kPending || order == SeedOrder::kPendingThenWiden;
    if (order == SeedOrder::kCycle) {
      // Subscribe the cycle before a real edge supplies its first witness.
      program.clauses.push_back({{1}, Init{0}, {}});
      program.clauses.push_back({{2}, Init{1}, {}});
      program.clauses.push_back({{1}, Init{2}, {}});
      if (seeded) program.clauses.push_back({{0}, Literal::kInitialized, 0});
    } else if (order == SeedOrder::kGuarded) {
      if (seeded) program.clauses.push_back({{0}, Literal::kInitialized, 0});
      program.clauses.push_back({{1}, Init{0}, 1});
    } else {
      // An older subscriber queues state 0 before two newer ones sample it.
      // A second widening must invalidate the whole prefix before dispatch.
      if (pending) program.clauses.push_back({{3}, Init{0}, {}});
      program.clauses.push_back({{0}, Literal::kInitialized, {}});
      if (order == SeedOrder::kSaturate) {
        program.clauses.push_back({{0}, Init{0}, {}});
        program.clauses.push_back({{1}, Literal::kUninitialized, {}});
      }
      program.clauses.push_back({{1}, Init{0}, {}});
      if (pending) program.clauses.push_back({{2}, Init{0}, {}});
      if (order == SeedOrder::kPendingThenWiden)
        program.clauses.push_back({{0}, Literal::kUninitialized, {}});
      if (order == SeedOrder::kEarlyThenWiden) {
        // The live chain must keep both consumers of the same source.
        program.clauses.push_back({{3}, Init{0}, {}});
        program.clauses.push_back({{0}, Literal::kUninitialized, {}});
      }
    }
    program.clauses.push_back({{2}, Init{1}, gap + 2});
    // Same physical guard, different targets. Linking one active clause
    // must not disturb traversal of the remaining guard subscribers.
    program.clauses.push_back({{3}, Init{1}, gap + 2});
    program.clauses.push_back({{1}, Init{2}, gap + 3});
    if (second)
      program.clauses.push_back({{2}, defined ? Literal::kUninitialized : Literal::kInitialized, gap + 4});
    const auto solve = [&](bool warm) {
      const auto states = std::get<FlowValueStates>(
          BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, warm));
      return std::get<FlowNormalKinds>(AnalyzeFlowNormalKinds(
          f.tree, flow, states, warm ? warm_input : input, &completion, &program));
    };
    const auto reference = solve(false);
    const auto actual = solve(true);
    Check(program.owner == &flow);
    Check(actual.expressions == reference.expressions && actual.truths == reference.truths);
    Check(actual.executable == reference.executable && actual.reached == reference.reached);
    RecoveryFlow::BindingTransfers units(flow, scratch.binding_units);
    const auto states = std::get<FlowValueStates>(
        BuildFlowValueStates(flow, nullptr, &f.tree, &completion, nullptr, nullptr, true, nullptr, nullptr, &units));
    ProjectionEquations equations(f.tree, warm_input, scratch);
    FlowTraversal::Replay replay(method.candidate.traversal, flow);
    SolvedEventProofs event_proofs;
    const auto delta = std::get<FlowNormalKinds>(SolveProjectionDomains(
        f.tree, flow, states, completion, program, equations, units, event_proofs, ResultCoverage::kMethodIndex, &replay));
    Check(delta.initialized_reads == reference.initialized_reads);
    Check(delta.executable == reference.executable && delta.reached == reference.reached);
    Check(delta.expressions == reference.expressions && delta.truths == reference.truths);
    Check(!program.owner);
    Check(scratch.initialization_states[3] == scratch.initialization_states[1]);
    if (pending) {
      for (const auto i : {2, 3})
        Check(std::get<FlowInitializationFrontier>(program.clauses[i].input).first == FlowLink{0});
      Check(scratch.initialization_states[2] == scratch.initialization_states[0]);
    }
    const bool mixed_seed = order == SeedOrder::kEarlyThenWiden || order == SeedOrder::kSaturate ||
                            order == SeedOrder::kPendingThenWiden;
    const bool initialized = seeded && !(second && defined) && !mixed_seed;
    Check(bool(delta.initialized_reads[f.reads.front().value]) == initialized);
    if (mixed_seed)
      Check(scratch.initialization_states[1] == FlowKindScratch::InitializationState::kMixed);
    if (order == SeedOrder::kSaturate) {
      // Neither a self edge nor a newly saturated consumer needs a link.
      Check(!scratch.initialization_heads[0]);
      Check(scratch.initialization_states[0] == FlowKindScratch::InitializationState::kInitialized);
      Check(scratch.initialization_states[2] == FlowKindScratch::InitializationState::kMixed);
    }
    if (!seeded && !second) {
      for (const auto state : scratch.initialization_states)
        Check(state == FlowKindScratch::InitializationState::kUnreachable);
    }
    Check(event_proofs.Matches(flow));
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      const auto proof = event_proofs.Get(i);
      Check(proof.read_completion == reference.read_completions[i]);
      Check(proof.original_effect_valid == bool(reference.original_effects[i]));
    }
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
  run(true, true, true, SeedOrder::kGuarded, 512);
  run(false, true, true, SeedOrder::kGuarded, 512);
  run(false, true, false); // Remove the last seed without removing the cycle.
  run(false, true, true, SeedOrder::kCycle);
  Check(method.grounded && method.grounded->active && method.grounded->active->Value(2).bits == 2);
  run(false, true, true, SeedOrder::kCycle);
  Check(!method.grounded->active->Recomputed(2));
  run(false, true, false, SeedOrder::kCycle);
  run(true, true, true, SeedOrder::kCycle);
  run(false, true, true, SeedOrder::kCycle);
  run(false, true, true, SeedOrder::kEarly);
  run(false, true, true, SeedOrder::kEarlyThenWiden);
  run(false, true, true, SeedOrder::kSaturate);
  run(false, true, true, SeedOrder::kPending);
  run(false, true, true, SeedOrder::kPendingThenWiden);
  run(false, true, true, SeedOrder::kEarly);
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
      return result.CanonicalPoint(at - result.states.begin()).value;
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
    Check(!adjacency.Points()[length]);
    Check(adjacency.Incoming()[1].Only() == FlowLink{0});
    Check(!adjacency.Incoming()[2].Only());
    Check(adjacency.Incoming()[3].Only() == FlowLink{2});

    Check(!initialization.reachability.Available());
    // The first projection and subsequent matches pin the same immutable
    // predecessor column. A local boundary must not reset that column.
    std::weak_ptr<const FlowTopologyIndex> lifetime;
    {
      RecoveryTopology topology;
      const auto build = [&] {
        return std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow, nullptr, &topology));
      };
      auto first = build();
      auto next = build();
      lifetime = topology.Index();
      const auto a = first.reachability.Take(flow);
      const auto b = next.reachability.Take(flow);
      Check(a.Incoming().data() == topology.Index()->incoming.data());
      Check(b.Incoming().data() == a.Incoming().data());
      Check(a.Points().data() == topology.Index()->reachable.data());
      Check(b.Points().data() == a.Points().data());
      Check(a.owned_points.empty() && b.owned_points.empty());
      Check(std::ranges::equal(a.Points(), adjacency.Points()));
      Check(a.Incoming()[1].Only() == FlowLink{0} && !a.Incoming()[2].Only());
      initialization = build();
    }
    Check(!lifetime.expired() && initialization.reachability.Available());
    {
      const auto shared = std::get<FlowValueStates>(BuildFlowValueStates(flow, &initialization.reachability));
      Check(!lifetime.expired() && !initialization.reachability.Available());
      Check(shared.Reachable().data() == lifetime.lock()->reachable.data());
      const auto independent = std::get<FlowValueStates>(BuildFlowValueStates(flow));
      Check(std::ranges::equal(shared.Reachable(), independent.Reachable()) &&
          shared.states == independent.states && shared.canonical == independent.canonical);
    }
    Check(lifetime.expired());

    // Connect the formerly dead predecessor. The physical heads now
    // describe the reachable graph, including both completions of 1 -> 2.
    add({0}, {length}, FlowCompletion::kNormal);
    const auto direct_program = [&] {
      return std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    };
    auto full = direct_program();
    const auto direct = full.reachability.Take(flow);
    const auto* heads = std::get_if<FlowReachability::PhysicalHeads>(&direct.incoming);
    Check(heads && heads->Matches(flow) && direct.Incoming().empty());
    Check(std::ranges::all_of(direct.Points(), [](auto flag) { return flag == 1; }));
    Check(!heads->Only(0) && !heads->Only(1) && !heads->Only(2));
    Check(heads->Only(3) == FlowLink{2});
    auto candidate = direct_program();
    const auto borrowed = std::get<FlowValueStates>(BuildFlowValueStates(flow, &candidate.reachability));
    const auto cold = std::get<FlowValueStates>(BuildFlowValueStates(flow));
    Check(borrowed.states == cold.states && borrowed.canonical == cold.canonical);
    Check(std::ranges::equal(borrowed.Reachable(), cold.Reachable()));

    // Capture detaches the verified physical heads while recording them.
    // Poison every retained slot, including the root with no predecessor.
    RecoveryTopology topology;
    FlowInitializationBuffers buffers;
    buffers.incoming.resize(flow.events.size());
    for (auto& slot : buffers.incoming) slot.Add(0);
    const auto* spare = buffers.incoming.data();
    auto cached = std::get<FlowInitializationProgram>(
        BuildFlowInitializationProgram(flow, nullptr, &topology, nullptr, &buffers));
    const auto indexed = cached.reachability.Take(flow);
    Check(indexed.Incoming().size() == flow.events.size());
    Check(indexed.Incoming().data() == spare && buffers.incoming.empty());
    Check(topology.VerifiedLinks() && indexed.Incoming().data() == topology.Index()->incoming.data());
    Check(std::ranges::equal(indexed.Points(), direct.Points()));
    for (std::size_t i = 0; i < flow.events.size(); ++i)
      Check(indexed.Incoming()[i].Only() == heads->Only(i));

    // A stale dominance result or an incomplete incoming chain cannot
    // certify the shortcut, even though outgoing reachability is intact.
    const auto prior = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    ++flow.edge_activity_revision;
    Check(!heads->Matches(flow) && !FlowReachability::PhysicalHeads::Check(flow, prior));
    flow.events[3].incoming.reset();
    auto fallback = direct_program();
    const auto reconstructed = fallback.reachability.Take(flow);
    Check(reconstructed.Incoming().size() == flow.events.size());
    Check(reconstructed.Incoming()[3].Only() == FlowLink{2});
    Check(indexed.Incoming()[3].Only() == FlowLink{2} && !topology.Matches(flow));
    RecoveryTopology incomplete;
    auto repaired = std::get<FlowInitializationProgram>(
        BuildFlowInitializationProgram(flow, nullptr, &incomplete));
    const auto filtered = repaired.reachability.Take(flow);
    Check(!incomplete.VerifiedLinks() && incomplete.Matches(flow));
    for (std::size_t i = 0; i < flow.events.size(); ++i)
      Check(filtered.Incoming()[i].Only() == reconstructed.Incoming()[i].Only());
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
  const std::array<FlowLink, 1> sources{FlowLink{0}};
  const FlowCapturedDomains stale_capture{sources, solved.captured_inputs};
  auto stale=completion;stale.captures=&stale_capture;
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
    Check(oracle.expressions==model.flow.normal_kinds);
    Check(oracle.captured_inputs.size() == model.flow.captured_inputs.size());
    for (std::size_t i = 0; i < oracle.captured_inputs.size(); ++i)
      Check(oracle.captured_inputs[i] == model.flow.captured_inputs[i].kinds);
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
  Check(model.flow.normal_kinds==final.expressions);
  Check(model.flow.normal_kinds[result.value].IsNumber()==known);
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
  Check(model.flow.normal_kinds==final.expressions);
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
    Check(unknown.flow.normal_kinds[caught_read.value].IsNumber()&&!unknown.flow.normal_kinds[caught_read.value].IsFiniteNumber());
    const auto unknown_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(unknown.flow));
    const auto independently=std::get<FlowNormalKinds>(CheckedFlowNormalKinds(t,unknown.flow,unknown_live,incomplete));
    Check(independently.expressions==unknown.flow.normal_kinds);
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
  Check(model.flow.normal_kinds[result.value].IsNumber());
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
  Check(model.flow.normal_kinds[f.reads[0].value].IsNumber());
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
    Check(model.flow.normal_kinds[f.reads[i].value].IsNumber());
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
    PhaseArena arena;
    std::pmr::vector<std::uint8_t> retained{&arena};
    IndexRetainedRecoverySubtrees(tree, input, flow, retained);
    Check(retained[fixture.values[0].value] && retained[fixture.stores[0].value]);
    Check(!retained[fixture.values[1].value] && retained[fixture.stores[1].value]);
    Check(!retained[fixture.reads[0].value] && !retained[fixture.results[1].value]);
    for (const auto i : {2U, 3U, 4U}) Check(retained[fixture.results[i].value]);

    // Replacing an earlier expression with a later source subtree uses the
    // current dependency order. A primitive transport executes no subtree.
    fixture.plan.replacements[fixture.values[2].value] = fixture.results[4];
    Check(!order->For(tree, input));
    IndexRetainedRecoverySubtrees(tree, input, flow, retained);
    Check(retained[fixture.values[2].value] && retained[fixture.stores[2].value]);
    fixture.plan.transports[fixture.values[2].value] = ExpressionTransport{fixture.results[4], PrimitiveId{0}};
    IndexRetainedRecoverySubtrees(tree, input, flow, retained);
    Check(!retained[fixture.values[2].value] && !retained[fixture.stores[2].value]);
    Check(retained[fixture.results[4].value]);
    // Reusing the allocation must never keep marks from an earlier flow.
    flow.original_evaluation_demand.clear();
    flow.stage_boundaries.clear();
    flow.result_stage_boundaries.clear();
    IndexRetainedRecoverySubtrees(tree, input, flow, retained);
    Check(retained.size() == tree.expressions.size());
    Check(std::ranges::all_of(retained, [](auto value) { return value == 0; }));
  }
}
}  // namespace
int main(int argc,char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--initialized-capture") {
    InitializedCaptureReference();
    return 0;
  }
  if (argc == 1) {
    NativeLoopPlanOrder();
    InitializedCaptureReference();
  }
  YieldRelayProjection();
  RetainedRecoverySubtrees();
  if (argc == 2 && std::string_view(argv[1]) == "--stage-retention") return 0;
  CallbackTransport();
  manager_test::CheckLifetime();
  manager_test::CheckLivenessRetirement();
  manager_test::CheckProjectionQueries();
  manager_test::CheckCompetingDefinitions();
  manager_test::CheckRefinedBindingPaths();
  manager_test::CheckSolvedReachability();
  manager_test::CheckTransitiveQueries();
  manager_test::CheckEffectInvalidation();
  SharedActionsKeepSeparatePaths();
  InitializationDemandSlice();
  InitializationSelfSupport();
  InitializationSliceEdits();
  StructuralWithdrawalChain();
  SharedSyntaxProofs();
  CandidateProofRoutes();
  CandidateObserverIndex();
  CandidateInputCounts();
  CandidateGuardIndex();
  DirectCommitProofs();
  CandidateAdjacencyReplay();
  RepeatedAdjacencyPatches();
  IncrementalSeedColumns();
  IncrementalJoinGrowth();
  IncrementalJoinRetraction();
  LinearProofWithdrawal();
  ActiveBindingRetraction();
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
      CheckControlCompletions(form,reverse,split,0,original,true);
    for(unsigned form:{4U,5U})for(bool reverse:{false,true})CheckControlCompletions(form,reverse,false,1,false,true);
    for(unsigned copies:{200U,201U,400U,800U})for(bool reverse:{false,true})
      CheckControlCompletions(0,reverse,false,copies,false,true);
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
    CheckControlCompletions(form,reverse,split,0,original);
  for(unsigned form:{4U,5U})for(bool reverse:{false,true})CheckControlCompletions(form,reverse,false,1,false);
  std::pair<std::uint64_t,std::size_t> control_cost{};
  for(unsigned copies:{200U,201U,400U,800U}) {
    const auto cost=CheckControlCompletions(0,false,false,copies,false);Check(cost==CheckControlCompletions(0,true,false,copies,false));
    if(control_cost.first){const double ratio=copies==201?1.1:2.5;Check(cost.first<control_cost.first*ratio);Check(cost.second<control_cost.second*ratio);}
    control_cost=cost;std::cout<<"control copies="<<copies<<" work="<<cost.first<<" bytes="<<cost.second<<'\n';
  }
  FixedRecoveryInputs();
  SharedSourceScopeLayout();
  SharedSpellingOrder();
  PackedLiveness();
  CheckIntrinsicEffectsIndex();
  CheckScopeBufferOwnership();
  OverlappingProjectionBuffers();
  CheckTruthBufferOwnership();
  CheckPhysicalRetention();
  CheckJointStoreEffects();
  BindingPlanReplay();
  CheckCatchIndex();
  CheckCandidateDeltas();
  CheckGuardedEdgeRows();
  CheckWorkerRows();
  CheckPackedColumns();
  CheckPhaseArena();
  SuspendedDefinitionContributions();
  SharedExpressionDeltas();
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
