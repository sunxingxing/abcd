// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "analysis/guarded_fixture.h"
#include "source/action_regions.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/phase_composition.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/guarded_call_json.h"
#include "../../../src/source/expression_forest.h"
#include "../../../src/source/capture_tree.h"

using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
void CarriedArgument(const ValueProgram& graph, const EvaluationPlan& plan,
                     const GuardedRead& pair, const std::vector<ExpressionConstant>& ordinary,
                     const ExceptionTreeInput& exceptions, FunctionSyntax syntax) {
  constexpr FunctionOwnerId owner{2};
  auto constants = ordinary;
  const auto slot = *std::get<ValueGuard>(graph.ops[pair.guard.value].operation).name;
  constants[pair.guard.value] = std::make_shared<const NamedTdzConstant>(
      NamedTdzConstant{slot, {0}, std::make_shared<const std::u16string>(u"capture")});
  const std::u16string names[]{u"capture", u"method", u"0"};
  const CellId cells[]{*plan.cells->cells.operations[pair.read.value]};
  ExpressionConstants resolved{constants, std::size(names), 1};
  const auto build = [&] { return BuildPhasedExpressionForest(graph, plan, 0, owner, resolved,
      {}, {}, RecoveryMode::kCompleteOnly, names); };
  const auto ordinary_forest = std::get<ExpressionForest>(build());
  test::Check(ordinary_forest.released_bytes >=
      graph.ops.size() * sizeof(std::optional<std::size_t>));
  test::Check(ordinary_forest.released_bytes < ordinary_forest.allocated_bytes);
  test::Check(std::holds_alternative<SymbolExpr>(
      ordinary_forest.expressions[ordinary_forest.operations[pair.read.value]->value].expression));
  resolved.carried_cells = CarriedExpressionCells{owner, graph.revision, graph.cfg_revision, cells, {2}};
  const auto forest = std::get<ExpressionForest>(build());
  const auto guarded = *forest.operations[pair.read.value];
  test::Check(forest.operations[pair.guard.value] == guarded);
  const auto& node = forest.expressions[guarded.value];
  const auto& branches = std::get<ConditionalExpr>(node.expression);
  const auto& success = std::get<MemberExpr>(forest.expressions[branches.alternate.value].expression);
  test::Check(std::get<SymbolExpr>(forest.expressions[success.base.value].expression).symbol ==
      forest.bindings.cells[cells[0].value] && success.key == MemberKey{NameId{2}});
  const auto& failure = forest.expressions[branches.consequent.value];
  test::Check(std::get<NamedTdzExpr>(failure.expression).name == TextId{0} &&
      failure.origin.value == graph.ops[pair.guard.value].origin.value);
  const auto& origin = std::get<CombinedOrigin>(forest.origins[node.origin.value]);
  test::Check(origin.part_count == 2 && forest.origin_parts[origin.first_part].value == graph.ops[pair.read.value].origin.value &&
      forest.origin_parts[origin.first_part + 1] == failure.origin);
  const auto use = *plan.operations[pair.read.value].consumer;
  const auto call = std::get<OpId>(graph.uses[use.value].owner);
  const auto& invoke = std::get<CallExpr>(forest.expressions[forest.operations[call.value]->value].expression);
  test::Check(invoke.reference == CallReference::kMember &&
      std::find(forest.arguments.begin() + invoke.arguments.first,
          forest.arguments.begin() + invoke.arguments.first + invoke.arguments.count, guarded) !=
          forest.arguments.begin() + invoke.arguments.first + invoke.arguments.count);
  resolved.carried_cells->owner = {3};
  test::Check(std::get<ExpressionFailure>(build()) == ExpressionError::kBinding);
  resolved.carried_cells->owner = owner;
  resolved.carried_cells->value_key = {1};
  test::Check(std::get<ExpressionFailure>(build()) == ExpressionError::kConstant);
  resolved.carried_cells->value_key = {2};
  constants[pair.guard.value] = std::monostate{};
  test::Check(std::get<ExpressionFailure>(build()) == ExpressionError::kConstant);
  constants[pair.guard.value] = std::make_shared<const NamedTdzConstant>(
      NamedTdzConstant{slot, {0}, std::make_shared<const std::u16string>(u"capture")});
  // The parent physical carrier is an explicit fixture premise. This unit
  // tests child construction and fresh verification, not family publication.
  const auto target = syntax.captures.front().target;
  CarriedCapture captures[]{{cells[0], target, {target, {0}, {0}, {0}}}};
  resolved.carried_cells->captures = captures;
  syntax.names.assign(std::begin(names), std::end(names));
  syntax.texts = {u"capture"};
  const auto drafted = BuildExceptionFunctionDraft(graph, exceptions, plan, syntax, resolved);
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(drafted));
  const auto& draft = std::get<ExceptionFunctionDraft>(drafted);
  const auto& original = *draft.flow->original;
  const auto& retained_load = *original.carried_accesses[pair.read.value];
  const auto& retained_guard = *original.carried_accesses[pair.guard.value];
  test::Check(retained_load.kind == OriginalCarriedAccessKind::kLoad &&
      retained_guard.kind == OriginalCarriedAccessKind::kGuard &&
      retained_guard.load == pair.read && retained_guard.expression == retained_load.expression &&
      retained_guard.name && *retained_guard.name->spelling == u"capture");
  const auto* region = FindOriginalActionRegion(original, pair.guard);
  test::Check(region && region->kind == OriginalReadKind::kCarriedCapture && region->entry == pair.read &&
      region->exit == pair.guard && region->expression == retained_guard.expression && region->commit);
  const auto& checked_branches = std::get<ConditionalExpr>(
      draft.tree.expressions[retained_guard.expression.value].expression);
  const auto reject = [&](const FunctionTree& edited, ExpressionConstants context) {
    test::Check(std::holds_alternative<TreeSemanticError>(
        VerifyExceptionTreeSemantics(graph, exceptions, plan, edited, context)));
  };
  auto edited = draft.tree;
  edited.texts[0] = u"forged";
  reject(edited, resolved);
  edited = draft.tree;
  edited.expressions[checked_branches.consequent.value].origin = {graph.ops[pair.read.value].origin.value};
  reject(edited, resolved);
  edited = draft.tree;
  std::get<MemberExpr>(edited.expressions[checked_branches.alternate.value].expression).key = NameId{1};
  reject(edited, resolved);
  auto no_proof = resolved;
  no_proof.carried_cells.reset();
  reject(draft.tree, no_proof);
  ++captures[0].target.symbol.value;
  reject(draft.tree, resolved);
}
auto Run(std::size_t count, bool copies = false, bool split = false,
         test::GuardedCallCase variant = test::GuardedCallCase::kPlain) {
  return test::WithGuardedGraph(count, copies, split, false, [&](auto& graph, const auto& body, const auto& input) {
    const auto reads = std::get<GuardedReads>(ProveGuardedReads(graph));
    test::Check(reads.reads.size() == count);
    const auto build = [&](SemanticBudget budget = {}) {
      return BuildPhasedEvaluationPlan(graph, budget, IncomingCells::kConditional,
          {}, {}, {}, {}, ClosureWrites::kLanguage, {}, reads.reads);
    };
    const auto built = build();
    if (const auto* e = std::get_if<EvaluationFailure>(&built)) std::cerr << "build " << count << " copies=" << copies << " split=" << split << " error=" << unsigned(e->kind) << "\n";
    test::Check(std::holds_alternative<EvaluationPlan>(built));
    const auto& plan = std::get<EvaluationPlan>(built);
    for (const auto& pair : reads.reads) {
      if (plan.operations[pair.read.value].kind != EvaluationKind::kInline) std::cerr << "not inline count="<<count<<" copy="<<copies<<" split="<<split<<" read="<<pair.read.value<<"\n";
      test::Check(plan.operations[pair.read.value].kind == EvaluationKind::kInline);
      test::Check(plan.operations[pair.guard.value].kind == EvaluationKind::kGuardedCellRead);
    }
    test::Check(plan.checked_compositions.size() == count);
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
    const auto rejected = [&](const auto& changed) { test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed))); };
    const auto& pair = reads.reads.front();
    auto changed = plan; changed.checked_compositions.clear(); rejected(changed);
    changed.phase_references.resize(graph.ops.size());
    changed.phase_references[pair.read.value] = plan.operations[pair.read.value].consumer;
    rejected(changed);  // A Reference operand still needs its original selection proof.
    changed = plan; changed.phase_compositions = plan.checked_compositions; rejected(changed);
    changed = plan; changed.checked_compositions.push_back(changed.checked_compositions.front()); rejected(changed);
    changed = plan; changed.guarded_reads.clear(); rejected(changed);
    changed = plan; changed.guarded_reads.push_back(pair); rejected(changed);
    changed = plan; changed.guarded_reads.front().success = graph.ops[pair.read.value].block; rejected(changed);
    changed = plan; changed.operations[pair.guard.value].kind = EvaluationKind::kCellGuard; rejected(changed);
    changed = plan; changed.operations[pair.read.value].consumer = graph.ops[pair.guard.value].first_use; rejected(changed);
    if (count == 1) {
      // A valid operation ID inside the tree cannot claim its own replay.
      changed = plan; changed.phase_reference_replays = {pair.read}; rejected(changed);
      const auto root = plan.checked_compositions.front();
      changed = plan; changed.phase_reference_replays = {root, root}; rejected(changed);
      changed = plan;
      changed.phase_compositions = {root};
      changed.phase_reference_replays = {root};
      bool ambiguous = false;
      try {
        // Root classification precedes the coverage allocation. Giving both
        // proof domains the same mark fails even without allocation space.
        TreeCheckBudget no_storage({0});
        (void)VerifyPhaseCompositions(graph, changed, no_storage, nullptr);
      } catch (EvaluationError error) { ambiguous = error == EvaluationError::kOrder; }
      test::Check(ambiguous);
    }
    auto wrong = graph;
    for (auto& exit : wrong.exceptional_exits) if (exit.op == pair.guard) exit.handler.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(wrong, plan)));
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!std::holds_alternative<ValueInvoke>(graph.ops[i].operation)) continue;
      auto wrong_receiver = graph;
      wrong_receiver.uses[graph.ops[i].first_use.value + 1].operand = pair.value;
      test::Check(std::holds_alternative<CallPlanFailure>(BuildPhasedCallPlan(wrong_receiver, plan)));
      break;
    }
    if (count == 1) {
      const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
      const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
      const ExceptionTreeInput exceptions{body, input, regions, control};
      FunctionSyntax syntax{}; syntax.owner = {2}; syntax.callable = CallableKind::kFunction;
      syntax.strictness = Strictness::kStrict; syntax.names = {u"capture", u"method"};
      syntax.captures.push_back({CellId{0}, {{1}, {0}}, {0}});
      std::vector<ExpressionConstant> constants(graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i)
        if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{1};
      if (variant == test::GuardedCallCase::kPlain) CarriedArgument(graph, plan, pair, constants, exceptions, syntax);
      const auto built_tree = BuildExceptionFunctionDraft(graph, exceptions, plan, syntax, {constants, 2});
      test::Check(std::holds_alternative<ExceptionFunctionDraft>(built_tree));
      const auto& tree = std::get<ExceptionFunctionDraft>(built_tree);
      test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, plan, tree.tree, {constants, 2})));
      test::CheckActionRegions(tree.tree, *tree.flow->original);
      auto changed_tree = tree.tree;
      const auto expr = *tree.flow->expressions[pair.read.value];
      changed_tree.expressions[expr.value].expression = TreeLiteral{UndefinedLiteral{}};
      test::Check(std::holds_alternative<TreeSemanticError>(VerifyExceptionTreeSemantics(graph, exceptions, plan, changed_tree, {constants, 2})));
    }
    test::Check(std::holds_alternative<EvaluationPlan>(build({SemanticBudget{}.bytes, plan.work})));
    test::Check(std::get<EvaluationFailure>(build({SemanticBudget{}.bytes, plan.work - 1})) == EvaluationError::kWorkLimit);
    std::size_t low = 0, high = SemanticBudget{}.bytes;
    while (low + 1 < high) {
      const auto mid = low + (high - low) / 2;
      if (std::holds_alternative<EvaluationPlan>(build({mid, SemanticBudget{}.work}))) high = mid; else low = mid;
    }
    test::Check(std::get<EvaluationFailure>(build({high - 1, SemanticBudget{}.work})) == EvaluationError::kResourceLimit);
    return std::pair{plan.work, high};
  }, false, true, variant);
}
void Negative(test::GuardedCallCase variant, bool pure_wrapper = false) {
  test::WithGuardedGraph(1, false, false, false, [&](auto& graph, const auto&, const auto&) {
    const auto reads = std::get<GuardedReads>(ProveGuardedReads(graph));
    const auto built = BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kConditional,
        {}, {}, {}, {}, ClosureWrites::kLanguage, {}, reads.reads);
    test::Check(std::holds_alternative<EvaluationPlan>(built));
    const auto& plan = std::get<EvaluationPlan>(built);
    if (variant == test::GuardedCallCase::kSatisfied) {
      test::Check(plan.checked_compositions.empty());
      test::Check(plan.operations[reads.reads.front().read.value].kind == EvaluationKind::kRoot);
      test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
      auto unchanged = plan; TreeCheckBudget budget(SemanticBudget{});
      ComposeCheckedCalls(graph, unchanged, budget);
      test::Check(unchanged.checked_compositions.empty() && unchanged.checked_failures.empty());
      for (std::size_t i = 0; i < plan.operations.size(); ++i) {
        test::Check(unchanged.operations[i].kind == plan.operations[i].kind &&
            unchanged.operations[i].consumer == plan.operations[i].consumer &&
            unchanged.operations[i].temporary == plan.operations[i].temporary);
      }
      return;
    }
    if (variant == test::GuardedCallCase::kTwoReads || variant == test::GuardedCallCase::kPureWrapper) {
      test::Check(reads.reads.size() == (variant == test::GuardedCallCase::kTwoReads ? 2U : 1U));
      test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
      return;
    }
    test::Check(plan.checked_compositions.empty());
    const auto result = BuildPhasedCallPlan(graph, plan);
    const bool catch_boundary = variant == test::GuardedCallCase::kCatchState ||
        variant == test::GuardedCallCase::kOutsideCatch;
    if (const auto* calls = std::get_if<CallPlan>(&result)) {
      // Keep the guard independent when the call can already prove a
      // Reference. A saved argument also lets two operands use the result
      // of a single guarded read without moving or repeating that read.
      test::Check(catch_boundary || (variant == test::GuardedCallCase::kExtraUse && pure_wrapper));
      test::Check(plan.operations[reads.reads.front().guard.value].kind == EvaluationKind::kGuardedCellRead);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedCallPlan(graph, plan, *calls)));
      test::Check(std::ranges::count_if(calls->operations, [](const auto& call) {
        return std::holds_alternative<MemberCall>(call);
      }) == 1);
    } else if (catch_boundary) {
      const auto& detail = std::get<CallPlanFailure>(result);
      test::Check(detail.reference && detail.reference->checked && detail.reference->checked->kind == GuardedCallError::kCatchState);
      auto replayed = plan;
      TreeCheckBudget budget(SemanticBudget{});
      ComposeCheckedCalls(graph, replayed, budget);
      test::Check(replayed.checked_compositions.empty() && !replayed.checked_failures.empty());
      // Rejected checked-call candidates still publish their failure sites,
      // but the phased indexes used to find those sites have been destroyed.
      test::Check(budget.ActiveBytes() >= replayed.checked_failures.capacity() * sizeof(GuardedCallFailure));
      test::Check(budget.ActiveBytes() < budget.Bytes());
    }
    auto changed = plan;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const OpId call{static_cast<std::uint32_t>(i)};
      if (const auto property = MemberProperty(graph, plan, call)) {
        changed.checked_compositions.push_back(call);
        changed.operations[property->value] = {EvaluationKind::kInline, graph.ops[i].first_use, {}};
        changed.operations[reads.reads.front().read.value] = {EvaluationKind::kInline,
            UseId{graph.ops[i].first_use.value + 2}, {}};
      }
    }
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
  }, false, true, variant, pure_wrapper);
}

}
int main() {
  std::pair<std::uint64_t, std::size_t> previous{};
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto cost = Run(count);
    if (count > 200) test::Check(cost.first <= 3 * previous.first && cost.second <= 3 * previous.second);
    previous = cost;
  }
  Run(1, true); Run(1, true, true);
  previous = {};
  for (const auto count : {200U, 201U, 400U, 800U}) {
    const auto cost = Run(count, false, false, test::GuardedCallCase::kPureWrapper);
    if (count > 200) test::Check(cost.first <= 3 * previous.first && cost.second <= 3 * previous.second);
    previous = cost;
    std::cout << "guarded-pure " << count << " work=" << cost.first << " bytes=" << cost.second << '\n';
  }
  Run(1, true, true, test::GuardedCallCase::kPureWrapper);
  for (const auto variant : {test::GuardedCallCase::kForeign, test::GuardedCallCase::kCatchState,
      test::GuardedCallCase::kOutsideCatch, test::GuardedCallCase::kPureWrapper,
      test::GuardedCallCase::kTwoReads, test::GuardedCallCase::kExtraUse, test::GuardedCallCase::kSatisfied}) Negative(variant);
  for (const auto variant : {test::GuardedCallCase::kForeign,
      test::GuardedCallCase::kExtraUse}) Negative(variant, true);
  GuardedCallFailure failure{GuardedCallError::kCatchState, {0}, {1}, {2}, {3}};
  failure.read_pc = abc::CodeOffset{0}; failure.guard_pc = abc::CodeOffset{9}; failure.guard_working_pc = abc::CodeOffset{6};
  test::Check(ParseGuardedCall(nlohmann::json::parse(GuardedCallJson(failure).dump())) == failure);
  auto wrong = GuardedCallJson(failure); wrong["kind"] = 255U;
  test::Check(!ParseGuardedCall(wrong));
}
