// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/capture_plan.h"
#include "../../../src/source/module_capture_prefix.h"
#include "abcd/analysis/exception_locals.h"
#include "analysis/ssa_fixture.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/cell_lifetime.h"
#include "../../../src/source/cell_evaluation.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/carried_declarations.h"

#include <iostream>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
struct Input {
  abc::MethodBody body;
  ExceptionFlow flow;
  EnvironmentFlow environments;
  InstructionId creation;
  ExceptionNodeId before;
};
Input Make(unsigned width, bool copies, bool reset = false, bool extra = false,
           bool repeat = false, bool handler_store = false, bool siblings = false) {
  std::vector<std::uint8_t> code;
  const auto op = [&](abc::Opcode x) { const auto n = static_cast<unsigned>(x);
    code.push_back(n & 255); if (n > 255) code.push_back(n >> 8); };
  op(abc::Opcode::kNEWLEXENV_IMM8); code.push_back(siblings ? 2 : 1);
  // Split normal paths before the capture without relying on physical layout.
  for (unsigned i = 0; i < width; ++i) {
    op(abc::Opcode::kJMP_IMM8); code.push_back(2);
    if (copies) { op(abc::Opcode::kLDA_V8); code.push_back(0); op(abc::Opcode::kSTA_V8); code.push_back(1); }
  }
  if (extra) { op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8); code.insert(code.end(), {0, 0, 0, 0}); }
  const auto header = code.size();
  if (repeat) { op(abc::Opcode::kLDA_V8); code.push_back(0); op(abc::Opcode::kJEQZ_IMM8); code.push_back(0); }
  const auto start = static_cast<std::uint32_t>(code.size());
  op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8); code.insert(code.end(), {0, 0, 0, 0});
  if (reset) { op(abc::Opcode::kLDUNDEFINED); op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); code.push_back(0); }
  op(abc::Opcode::kCALLARG0_IMM8); code.push_back(0);
  op(abc::Opcode::kLDUNDEFINED); op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); code.push_back(0);
  if (siblings) { op(abc::Opcode::kLDTRUE); op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); code.push_back(0x10); }
  const auto end = static_cast<std::uint32_t>(code.size());
  if (repeat) {
    const auto back = code.size(); op(abc::Opcode::kJMP_IMM8);
    code.push_back(static_cast<std::uint8_t>(static_cast<int>(header) - static_cast<int>(back)));
    code[header + 3] = static_cast<std::uint8_t>(code.size() - (header + 2));
  }
  op(abc::Opcode::kRETURNUNDEFINED);
  const auto handler = static_cast<std::uint32_t>(code.size());
  if (handler_store) {
    op(abc::Opcode::kLDTRUE); op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); code.push_back(0);
  }
  op(abc::Opcode::kRETURNUNDEFINED);
  auto body = test::Body(code);
  body.tries.push_back({{start}, end - start, 0, 1});
  body.handlers.push_back({{}, {handler}, static_cast<std::uint32_t>(code.size() - handler)});
  auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 3));
  auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
    const auto& node = flow.nodes[i];
    if (node.phase == ExceptionPhase::kBefore && flow.instructions[node.instruction.value].pc.value == start)
      return {std::move(body), std::move(flow), std::move(env), node.instruction, {static_cast<std::uint32_t>(i)}};
  }
  throw std::runtime_error("missing creation");
}
void PrivateGetterInputs() {
  using O = abc::Opcode;
  const auto op = [](O code) { return static_cast<std::uint8_t>(code); };
  for (bool escape : {false, true}) {
    std::vector<std::uint8_t> code{op(O::kNEWLEXENV_IMM8), 1,
        op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0, op(O::kSTA_V8), 0,
        op(O::kLDA_V8), 2, op(O::kJEQZ_IMM8), 5};
    if (escape) {
      ++code.back();
      code.insert(code.end(), {op(O::kLDA_V8), 0});
    } else code.push_back(op(O::kCREATEEMPTYOBJECT));
    code.insert(code.end(), {op(O::kSTA_V8), 2, op(O::kLDA_V8), 2});
    const auto get = static_cast<std::uint32_t>(code.size());
    code.insert(code.end(), {op(O::kLDOBJBYNAME_IMM8_ID16), 0, 1, 0,
        op(O::kSTLEXVAR_IMM4_IMM4), 0, op(O::kRETURNUNDEFINED)});
    const auto handler = static_cast<std::uint32_t>(code.size());
    // This receiver is the catch payload, never the committed getter result.
    code.insert(code.end(), {op(O::kLDOBJBYNAME_IMM8_ID16), 2, 2, 0, op(O::kRETURNUNDEFINED)});
    auto body = test::Body(code);
    body.tries.push_back({{get}, 4, 0, 1});
    body.handlers.push_back({{}, {handler}, 5});
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 3));
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 3));
    const auto reads = PrivatePhaseReads(flow, ssa);
    unsigned getters = 0;
    for (unsigned i = 0; i < flow.instructions.size(); ++i) {
      const auto& instruction = flow.instructions[i];
      if (!std::holds_alternative<NamedRead>(instruction.operation)) continue;
      ++getters;
      test::Check(reads[i] == (!escape && instruction.pc.value == get));
    }
    test::Check(getters == 2);
  }
}

void GuardedSlots(unsigned width, bool copies) {
  const auto input = Make(width, copies, false, false, false, true);
  const auto& flow = input.flow;
  const auto& environment = input.environments;
  const auto writes = ClosureWrites::kLanguage;
  auto locals = std::get<ExceptionLocals>(ProveExceptionLocals(flow, environment, {}, writes));
  test::Check(locals.deferred_initializations.empty() && locals.guarded_activations.size() == 1);
  test::Check(locals.plan.stores.size() == 2);
  const auto checked = VerifyExceptionDeferredInitializations(flow, environment, locals, {}, writes);
  test::Check(std::holds_alternative<std::uint64_t>(checked));
  const auto& operation = std::get<FunctionCreation>(flow.instructions[input.creation.value].operation);
  const CreationBinding creation{flow.instructions[input.creation.value].pc, operation, {{0}, {}},
      OrdinaryCapture{*environment.before[input.before.value]}};
  auto use = std::array{CaptureUse{{{0}, {0}}, CaptureDomain::kGuarded}};
  const ScopeFacts scope(ExceptionScopeFacts{flow, environment, locals, input.before, true});
  auto plan = std::get<CapturePlan>(BuildCapturePlan(scope, input.creation, creation, use));
  test::Check(!plan.bindings.front().deferred &&
      plan.bindings.front().storage == CaptureStorageForm::kGuardedSlot);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCapturePlan(scope, input.creation, creation, use, plan)));
  plan.bindings.front().storage = CaptureStorageForm::kNative;
  test::Check(std::get<CaptureFailure>(VerifyCapturePlan(scope, input.creation, creation, use, plan)) ==
      CaptureError::kBinding);
  for (const auto domain : {CaptureDomain::kLanguage, CaptureDomain::kDefined, CaptureDomain::kSourceAccess}) {
    use.front().domain = domain;
    test::Check(std::get<CaptureFailure>(BuildCapturePlan(scope, input.creation, creation, use)) ==
        CaptureError::kScope);
  }
  use.front().read_guard = CaptureReadGuard::kNamedTdz;
  const auto explicit_plan = std::get<CapturePlan>(BuildCapturePlan(scope, input.creation, creation, use));
  test::Check(explicit_plan.bindings.front().storage == CaptureStorageForm::kGuardedSlot);
  locals.guarded_activations.front().cell.value++;
  test::Check(std::get<ExceptionLocalFailure>(VerifyExceptionDeferredInitializations(
      flow, environment, locals, {}, writes)).kind == ExceptionLocalError::kInvalidEnvironment);
  const auto open = std::get<ExceptionLocals>(ProveExceptionLocals(flow, environment));
  test::Check(open.guarded_activations.empty());
}
void Run(unsigned width, bool copies) {
  auto input = Make(width, copies);
  auto& flow = input.flow; auto& env = input.environments;
  const auto build = [&]() {
    return ProveExceptionLocals(flow, env, {}, ClosureWrites::kLanguage);
  };
  auto locals = std::get<ExceptionLocals>(build());
  test::Check(locals.deferred_initializations.size() == 1);
  const auto verified = VerifyExceptionDeferredInitializations(flow, env, locals, {}, ClosureWrites::kLanguage);
  test::Check(std::holds_alternative<std::uint64_t>(verified));
  const auto& operation = std::get<FunctionCreation>(flow.instructions[input.creation.value].operation);
  const CreationBinding creation{flow.instructions[input.creation.value].pc, operation, {{0}, {}},
      OrdinaryCapture{*env.before[input.before.value]}};
  std::vector<CaptureUse> uses(width, CaptureUse{{{0}, {0}}, CaptureDomain::kSourceAccess});
  const ScopeFacts scope(ExceptionScopeFacts{flow, env, locals, input.before, true});
  auto plan = std::get<CapturePlan>(BuildCapturePlan(scope, input.creation, creation, uses));
  test::Check(plan.bindings.front().deferred == locals.deferred_initializations.front().store);
  // A retry must re-derive the guarded activation from its working store.
  const auto store = locals.deferred_initializations.front().store;
  const std::uint32_t retry[]{flow.instructions[store.value].pc.value};
  const auto guarded = std::get<ExceptionLocals>(ProveExceptionLocals(flow, env, {},
      ClosureWrites::kLanguage, SendableStoreScopes::kOmit, retry));
  test::Check(guarded.guarded_activations.size() == 1 && guarded.deferred_initializations.empty());
  test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionDeferredInitializations(
      flow, env, guarded, {}, ClosureWrites::kLanguage, SendableStoreScopes::kOmit, retry)));
  test::Check(std::holds_alternative<ExceptionLocalFailure>(VerifyExceptionDeferredInitializations(
      flow, env, guarded, {}, ClosureWrites::kLanguage)));
  const ScopeFacts replay(ExceptionScopeFacts{flow, env, guarded, input.before, true});
  test::Check(std::get<CaptureFailure>(BuildCapturePlan(replay, input.creation, creation, uses)) == CaptureError::kScope);
  auto checked_uses = uses;
  for (auto& use : checked_uses) use.read_guard = CaptureReadGuard::kNamedTdz;
  const auto placed = std::get<CapturePlan>(BuildCapturePlan(replay, input.creation, creation, checked_uses));
  test::Check(placed.bindings.front().storage == CaptureStorageForm::kGuardedSlot);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCapturePlan(scope, input.creation, creation, uses, plan)));
  test::Check(std::holds_alternative<CapturePlan>(BuildCapturePlan(scope, input.creation, creation, uses)));
  const ScopeFacts previous(ExceptionScopeFacts{flow, env, locals, input.before, false});
  test::Check(std::get<CaptureFailure>(BuildCapturePlan(previous, input.creation, creation, uses)) == CaptureError::kScope);
  for (auto domain : {CaptureDomain::kLanguage, CaptureDomain::kDefined}) {
    auto wrong = uses; for (auto& use : wrong) use.domain = domain;
    test::Check(std::get<CaptureFailure>(BuildCapturePlan(scope, input.creation, creation, wrong)) == CaptureError::kScope);
  }
  for (auto mutate : {0, 1, 2, 3, 4, 5}) {
    auto bad = locals;
    auto& fact = bad.deferred_initializations.front();
    switch (mutate) {
      case 0: ++fact.cell.value; break;
      case 1: fact.store = input.creation; break;
      case 2: ++fact.begin; break;
      case 3: bad.plan.cells.front().slot.value++; break;
      case 4: bad.plan.cells.front().environment.value++; break;
      case 5: bad.plan.allocations.front() = input.creation; break;
    }
    test::Check(std::get<ExceptionLocalFailure>(VerifyExceptionDeferredInitializations(
        flow, env, bad, {}, ClosureWrites::kLanguage)).kind == ExceptionLocalError::kInvalidEnvironment);
  }
  auto forged = plan; forged.bindings.front().deferred = input.creation;
  test::Check(std::get<CaptureFailure>(VerifyCapturePlan(scope, input.creation, creation, uses, forged)) == CaptureError::kBinding);
  auto unknown = std::get<ExceptionLocals>(ProveExceptionLocals(flow, env));
  test::Check(unknown.deferred_initializations.empty());
  test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionDeferredInitializations(flow, env, locals, {}, ClosureWrites::kLanguage)));
}
void Native(unsigned width, bool copies, bool repeat = false, bool siblings = false) {
  auto raw = Make(width, copies, false, true, repeat, false, siblings);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 0, {}));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(raw.flow, frame.registers));
  const auto locals = std::get<ExceptionLocals>(ProveExceptionLocals(raw.flow, raw.environments, {}, ClosureWrites::kLanguage));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t i = 0; i < ssa.Values().size(); ++i)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot)) entries.push_back({{i}, ValueKinds::Language()});
  auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw.flow, ssa, entries, PendingExceptionValues::kLanguage, locals.loads, {}, CallResultValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(raw.flow, ssa, raw.environments, values));
  const PhasedValueInput input{raw.flow, ssa, raw.environments, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(raw.body, graph, input));
  const auto control = std::get<ExceptionControl>(BuildExceptionControl(raw.body, graph, input, regions));
  const ExceptionTreeInput exceptions{raw.body, input, regions, control};
  OpId creation{}, outside{};
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (!std::holds_alternative<ValueFunctionCreation>(op.operation)) continue;
    if (graph.origins[op.origin.value].site.value == raw.creation.value) creation = {i};
    else outside = {i};
  }
  const CellDemand demand{creation, {{0}, {0}}, CaptureDomain::kSourceAccess};
  if (siblings) {
    // Both stores are private to the protected arm. Whichever binding the
    // closure enumerates first, retry at the earliest escaping declaration.
    // With the first store captured inside its own arm, only the second
    // store can be nominated. No ordering can move the outer creation in.
    std::vector<DeferredCellInitialization> stores;
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation))
        stores.push_back({{static_cast<std::uint32_t>(stores.size())}, {i}});
    test::Check(stores.size() == 2);
    for (const bool reverse : {false, true}) for (const bool local : {false, true}) {
      CellDemand demands[]{{local ? creation : outside, {{0}, {0}}, CaptureDomain::kSourceAccess},
                           {outside, {{0}, {1}}, CaptureDomain::kSourceAccess}};
      if (reverse) std::swap(demands[0], demands[1]);
      auto paired = std::get<CellEvaluation>(BuildPhasedCellEvaluation(
          graph, IncomingCells::kReject, ClosureWrites::kLanguage, demands));
      test::Check(MarkDeferredCells(graph, paired, stores));
      std::optional<CellScopeEscape> escape;
      auto built = BuildPhasedCellLifetimes(graph, *paired.environments, paired.cells, exceptions,
          nullptr, nullptr, paired.deferred, &escape);
      test::Check(std::get<CellLifetimeError>(built) == CellLifetimeError::kScopeEscape);
      const auto* selected = escape ? std::get_if<DeferredCaptureScopeEscape>(&*escape) : nullptr;
      test::Check(selected && selected->declaration == stores[local ? 1 : 0].store &&
                  selected->creation == outside);
    }
    return;
  }
  auto evaluation = std::get<CellEvaluation>(BuildPhasedCellEvaluation(graph, IncomingCells::kReject,
      ClosureWrites::kLanguage, {&demand, 1}));
  OpId store{};
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation)) store = {i};
  const DeferredCellInitialization deferred{{0}, store};
  const DeferredCellInitialization conflicting{{0}, creation};
  const DeferredCellInitialization requests[] = {deferred, conflicting};
  test::Check(evaluation.deferred.empty());
  std::optional<std::size_t> rejected;
  auto carried = evaluation;
  carried.cells.renewals.push_back({{0}, {0}, {0}, CarriedCellBinding{{0}}});
  // Defer-to-store is valid for the input cell but cannot stand in for a
  // generation that inherits a value. Rejection leaves the plan unchanged.
  test::Check(!MarkDeferredCells(graph, carried, {&deferred, 1}, &rejected));
  test::Check(rejected == 0 && carried.deferred.empty());
  test::Check(std::get<CellError>(VerifyPhasedCellPlan(
      graph, *evaluation.environments, carried.cells)) == CellError::kCoverage);
  test::Check(!MarkDeferredCells(graph, evaluation, requests, &rejected));
  test::Check(rejected == 1 && evaluation.deferred.empty());
  test::Check(MarkDeferredCells(graph, evaluation, {&deferred, 1}));
  test::Check(evaluation.deferred.size() == evaluation.cells.cells.size() && evaluation.deferred[0] == store);
  test::Check(MarkDeferredCells(graph, evaluation, {&deferred, 1}));
  test::Check(!MarkDeferredCells(graph, evaluation, requests, &rejected));
  test::Check(rejected == 1 && evaluation.deferred[0] == store);
  test::Check(VerifyDeferredCells(graph, evaluation));
  std::optional<CellScopeEscape> capture_escape;
  const auto build = [&](const CellPlan& cells) {
    return BuildPhasedCellLifetimes(graph, *evaluation.environments, cells, exceptions,
        nullptr, nullptr, evaluation.deferred, &capture_escape);
  };
  if (repeat) {
    test::Check(std::get<CellLifetimeError>(build(evaluation.cells)) == CellLifetimeError::kScopeEscape);
    test::Check(!capture_escape);
    return;
  }
  const auto mark = [&]() {
    auto trial = evaluation;
    std::vector<std::optional<OpId>>{}.swap(trial.deferred);
    return MarkDeferredCells(graph, trial, {&deferred, 1});
  };
  test::Check(mark());
  test::Check(VerifyDeferredCells(graph, evaluation));
  const auto scopes = std::get<CellLifetimes>(build(evaluation.cells));
  const auto declared = std::get<CellScopeId>(scopes.cells[0]);
  const auto allocation = std::get<AllocatedCell>(evaluation.cells.cells[0].storage).allocation;
  test::Check(scopes.blocks[graph.ops[allocation.value].block.value] != declared);
  test::Check(scopes.blocks[graph.ops[store.value].block.value] == declared);
  test::Check(scopes.blocks[graph.ops[creation.value].block.value] == declared);
  auto broken = control;
  test::Check(broken.regions[0].has_value());
  broken.regions[0]->handler = broken.regions[0]->body;
  test::Check(std::get<CellLifetimeError>(BuildPhasedCellLifetimes(graph, *evaluation.environments,
      evaluation.cells, {raw.body, input, regions, broken}, nullptr, nullptr, evaluation.deferred)) == CellLifetimeError::kControl);
  auto external = evaluation.cells; external.demands[0].creation = outside;
  test::Check(std::get<CellLifetimeError>(build(external)) == CellLifetimeError::kScopeEscape);
  const auto* witness = capture_escape ? std::get_if<DeferredCaptureScopeEscape>(&*capture_escape) : nullptr;
  test::Check(witness && witness->declaration == store && witness->creation == outside &&
              witness->captures == std::vector{graph.ops[outside.value].block});
  // An outer creation cannot see a declaration private to a protected arm.
  const auto rejected_scope = BuildExceptionControl(raw.body, graph, input, regions,
      nullptr, {}, {}, TryExitMode::kLexical,
      ForwardCaptureScopeDemand{graph.ops[store.value].block, witness->captures});
  test::Check(std::get<ExceptionControlError>(rejected_scope) == ExceptionControlError::kCrossEntry);
  test::Check(std::holds_alternative<CellLifetimes>(build(evaluation.cells)) && !capture_escape);
  auto wrong = evaluation; wrong.deferred[0] = creation;
  test::Check(!VerifyDeferredCells(graph, wrong));
  // A native initializer on a different storage/store must never be accepted.
  wrong = evaluation; wrong.cells.cells[0].storage = IncomingCell{{0}, {0}};
  test::Check(!VerifyDeferredCells(graph, wrong));
}

void CarriedDeclarations() {
  const SymbolId pending{0}, state{1};
  const ScopeId loop_scope{2};
  const TreeOriginId binding_origin{0}, allocation{1}, loop_origin{2}, restore{3};
  const StmtId pending_decl{0}, seed{1}, declaration{2}, block{3}, loop{4};
  FunctionTree tree;
  tree.body_scope = {1};
  tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}},
      {ScopeKind::kBlock, tree.body_scope}};
  tree.symbols = {{tree.body_scope, {0}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
          NameEvidence::kSynthesized, TemporaryReason::kEnvironmentCarry},
      {loop_scope, {1}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}}};
  tree.origins = {BindingOrigin{pending}, OriginalSite{}, LoopOrigin{{5}}, OriginalSite{}};
  const auto emit = [&](TreeExpression expression, TreeOriginId origin) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(expression), origin});
    return id;
  };
  tree.statements.push_back({DeclarationStmt{pending, {}}, binding_origin});
  tree.statements.push_back({ExpressionStmt{EmitCarriedSeed(pending, allocation, emit)}, allocation});
  tree.statements.push_back({EmitCarriedDeclaration(state, pending, loop_origin, emit), loop_origin});
  tree.statements.push_back({BlockStmt{loop_scope, 0, 1}, loop_origin});
  tree.statements.push_back({LoopStmt{block}, loop_origin});
  tree.children.push_back(declaration);
  test::Check(VerifyCarriedPending(tree, pending_decl, pending));
  test::Check(VerifyCarriedSeed(tree, seed, pending, allocation));
  test::Check(VerifyCarriedDeclaration(tree, loop, 0, declaration, state, pending));
  test::Check(!VerifyCarriedDeclaration(tree, loop, 1, declaration, state, pending));
  test::Check(!VerifyCarriedSeed(tree, seed, pending, restore));
  auto bad = tree;
  bad.symbols[state.value].scope = tree.body_scope;
  test::Check(!VerifyCarriedDeclaration(bad, loop, 0, declaration, state, pending));
  bad = tree;
  const auto& decl = std::get<DeclarationStmt>(bad.statements[declaration.value].statement);
  bad.expressions[decl.initializer->value].expression = SymbolExpr{state};
  test::Check(!VerifyCarriedDeclaration(bad, loop, 0, declaration, state, pending));
  const auto saved = emit(SymbolExpr{state}, allocation);
  const auto copy = emit(AssignmentExpr{SymbolTarget{pending}, saved}, restore);
  test::Check(CarriedRestoreInput(tree, copy, pending, restore) == saved);
  test::Check(!CarriedRestoreInput(tree, copy, state, restore));
  test::Check(!CarriedRestoreInput(tree, copy, pending, allocation));
}

}
int main() {
  PrivateGetterInputs();
  CarriedDeclarations();
  for (auto n : {1U, 200U, 201U, 400U, 800U}) { Run(n, false); Run(n, true); Native(n, false); Native(n, true); }
  GuardedSlots(1, false); GuardedSlots(201, true);
  Native(1, false, true); Native(1, true, true);
  Native(1, false, false, true); Native(201, true, false, true);
  auto reset = Make(1, false, true);
  const auto locals = std::get<ExceptionLocals>(ProveExceptionLocals(reset.flow, reset.environments, {}, ClosureWrites::kLanguage));
  // Two direct stores: the first dominates the second, so it is the
  // declaring store and the later one is an assignment (Language writes, no
  // reset to Hole). Before 2026-10-23 a unique store was required.
  test::Check(locals.deferred_initializations.size() == 1);
  const auto& deferred = locals.deferred_initializations[0];
  std::uint32_t first_store = UINT32_MAX;
  for (const auto& store : locals.plan.stores)
    if (store.cell.value == deferred.cell.value) first_store = std::min(first_store, store.instruction.value);
  test::Check(deferred.store.value == first_store);
}
