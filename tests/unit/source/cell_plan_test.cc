// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/cell_plan.h"
#include "../../../src/source/cell_lifetime.h"
#include "../../../src/source/cell_initialization.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/evaluation_aliases.h"
#include "../../../src/source/evaluation_liveness.h"
#include "../../../src/source/expression_forest.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/value_simplify.h"
#include "abcd/analysis/value_import.h"
#include "analysis/ssa_fixture.h"
#include <iostream>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
std::uint64_t Run(std::uint32_t count) {
  // Pinned v7: each push creates fresh slot zero; two writes intentionally share
  // that cell. Equal slots across allocations must not be merged.
  constexpr std::uint8_t kPush = 0x09, kLoad = 0x60, kStore = 0x3d,
      kRead = 0x3c, kPop = 0x69, kReturnUndefined = 0x65;
  std::vector<std::uint8_t> code;
  for (std::uint32_t i = 0; i < count; ++i)
    code.insert(code.end(), {kPush, 1, kLoad, 0, kStore, 0, kStore, 0, kRead, 0, kPop});
  code.push_back(kReturnUndefined);
  const auto body = test::Body(code);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto planned = BuildCellPlan(graph, environments);
  const auto* plan = std::get_if<CellPlan>(&planned);
  test::Check(plan && plan->cells.size() == count && plan->operations.size() == graph.ops.size());
  if (count != 0 && count <= 2) {
    const auto evaluated = BuildEvaluationPlan(graph);
    const auto* evaluation = std::get_if<EvaluationPlan>(&evaluated);
    test::Check(evaluation && evaluation->cells);
    std::vector<ExpressionConstant> constants(graph.ops.size());
    const auto expressions = std::get<ExpressionForest>(BuildExpressionForest(
        graph, *evaluation, frame.parameters, {0}, {constants, 0}));
    test::Check(expressions.bindings.cells.size() == count && !expressions.operations[0]);
    for (std::size_t c = 0; c < plan->cells.size(); ++c) {
      const auto symbol = expressions.bindings.cells[c];
      test::Check(std::get<CellBinding>(expressions.bindings.symbols[symbol.value]).cell == CellId{static_cast<std::uint32_t>(c)});
      const auto& cell = plan->cells[c];
      for (std::uint32_t i = 0; i < cell.count; ++i) {
        const auto access = plan->accesses[cell.first + i];
        // An unused, initialized read may be proved pure and omitted. Never
        // dereference its absent expression; the evaluation verifier below
        // independently checks the elision proof.
        if (!expressions.operations[access.operation.value]) {
          test::Check(access.kind == CellAccessKind::kLoad);
          test::Check(evaluation->operations[access.operation.value].kind == EvaluationKind::kElidedPure);
          continue;
        }
        const auto expression = *expressions.operations[access.operation.value];
        const auto& node = expressions.expressions[expression.value];
        test::Check(node.origin.value == graph.ops[access.operation.value].origin.value);
        if (access.kind == CellAccessKind::kLoad)
          test::Check(std::get<SymbolExpr>(node.expression).symbol == symbol);
        else test::Check(std::get<SymbolTarget>(std::get<AssignmentExpr>(node.expression).target).symbol == symbol);
      }
    }
    test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, *evaluation)));
    test::Check(evaluation->operations[0].kind == EvaluationKind::kEnvironment);
    auto forged = *evaluation; forged.cells.reset();
    test::Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)) == EvaluationError::kOwnership);
    forged = *evaluation; forged.operations[0].kind = EvaluationKind::kRoot;
    test::Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)) == EvaluationError::kOwnership);
    auto observed = graph;
    // A fabricated Language tag on the otherwise unused environment result
    // must not allow it to become a printable source value.
    observed.values[observed.ops[0].result->value].domain = ValueKinds::Language();
    test::Check(std::get<CellEvaluationError>(BuildCellEvaluation(observed)) == CellEvaluationError::kInternalIdentity);
    EvaluationInputSite site;
    test::Check(std::get<CellEvaluationError>(BuildCellEvaluation(observed, {}, IncomingCells::kReject,
        ClosureWrites::kUnknown, {}, {}, &site)) == CellEvaluationError::kInternalIdentity);
    test::Check(site.check == EvaluationInputCheck::kCellIdentity && site.operation == OpId{0});
    auto verified_cells = std::get<CellEvaluation>(BuildCellEvaluation(graph));
    test::Check(std::get<CellEvaluationError>(VerifyCellEvaluation(observed, verified_cells, {}, &site)) == CellEvaluationError::kInternalIdentity);
    test::Check(site.check == EvaluationInputCheck::kCellIdentity && site.operation == OpId{0});

  }
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph, environments, *plan)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto initialized = std::get<CellInitializations>(BuildCellInitializations(graph, environments, *plan));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCellInitializations(
      graph, environments, *plan, ClosureWrites::kUnknown, initialized)));
  SemanticBudget initialization_budget; initialization_budget.work = initialized.work;
  test::Check(std::holds_alternative<CellInitializations>(BuildCellInitializations(
      graph, environments, *plan, ClosureWrites::kUnknown, initialization_budget)));
  --initialization_budget.work;
  test::Check(std::get<CellInitializationError>(BuildCellInitializations(
      graph, environments, *plan, ClosureWrites::kUnknown, initialization_budget)) == CellInitializationError::kWorkLimit);
  for (const auto& cell : plan->cells) {
    const auto& last_store = plan->accesses[cell.first + 1];
    const auto& load = plan->accesses[cell.first + 2];
    test::Check(std::get<StoredInitialization>(initialized.reads[load.operation.value]).store == last_store.operation);
    auto forged = initialized;
    forged.reads[load.operation.value] = StoredInitialization{load.operation};
    test::Check(std::get<CellInitializationError>(VerifyCellInitializations(
        graph, environments, *plan, ClosureWrites::kUnknown, forged)) == CellInitializationError::kWitness);
    // Another dominating store is a valid initialization witness, even though
    // it is NOT the reaching value. The independent verifier must allow this.
    forged.reads[load.operation.value] = StoredInitialization{plan->accesses[cell.first].operation};
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCellInitializations(
        graph, environments, *plan, ClosureWrites::kUnknown, forged)));
    break;
  }
  const auto lifetime = std::get<CellLifetimes>(BuildCellLifetimes(graph, environments, *plan, control));
  test::Check(lifetime.scopes.size() == 1 && std::holds_alternative<CellBodyScope>(lifetime.scopes[0].origin));
  for (const auto& cell : lifetime.cells) test::Check(std::get<CellScopeId>(cell) == CellScopeId{0});
  // Normal and phased routes share the same deferred lifetime proof. Exercise
  // its indexed cell/access pass at the existing 200/201/geometric sizes.
  std::vector<std::optional<OpId>> deferred(plan->cells.size());
  for (std::size_t i = 0; i < plan->cells.size(); ++i)
    deferred[i] = plan->accesses[plan->cells[i].first].operation;
  const auto narrowed = std::get<CellLifetimes>(BuildCellLifetimes(
      graph, environments, *plan, control, {}, deferred));
  test::Check(std::holds_alternative<CellLifetimes>(BuildCellLifetimes(
      graph, environments, *plan, control, {SemanticBudget{}.bytes, narrowed.work}, deferred)));
  test::Check(std::get<CellLifetimeError>(BuildCellLifetimes(
      graph, environments, *plan, control, {SemanticBudget{}.bytes, narrowed.work - 1}, deferred)) == CellLifetimeError::kWorkLimit);
  if (count) {
    auto invalid = deferred; invalid[0] = std::get<AllocatedCell>(plan->cells[0].storage).allocation;
    test::Check(std::get<CellLifetimeError>(BuildCellLifetimes(
        graph, environments, *plan, control, {}, invalid)) == CellLifetimeError::kCells);
  }
  SemanticBudget lifetime_budget; lifetime_budget.work = lifetime.work;
  test::Check(std::holds_alternative<CellLifetimes>(BuildCellLifetimes(graph, environments, *plan, control, lifetime_budget)));
  --lifetime_budget.work;
  test::Check(std::get<CellLifetimeError>(BuildCellLifetimes(graph, environments, *plan, control, lifetime_budget)) == CellLifetimeError::kWorkLimit);
  for (std::size_t i = 0; i < plan->cells.size(); ++i) {
    const auto& cell = plan->cells[i];
    test::Check(cell.count == 3 && std::get<AllocatedCell>(cell.storage).slot.value == 0);
    test::Check(plan->accesses[cell.first].kind == CellAccessKind::kStore &&
        plan->accesses[cell.first + 1].kind == CellAccessKind::kStore &&
        plan->accesses[cell.first + 2].kind == CellAccessKind::kLoad);
    if (i) test::Check(std::get<AllocatedCell>(cell.storage).allocation !=
        std::get<AllocatedCell>(plan->cells[i - 1].storage).allocation);
  }
  auto forged = *plan; ++forged.revision.value;
  test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kRevision);
  if (count) {
    test::Check(FindCell(*plan, plan->cells.front().storage) == CellId{0});
    test::Check(!FindCell(*plan, IncomingCell{{0}, {0}}));
    forged = *plan; ++forged.allocations[0].value;
    test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kStorage);
    forged = *plan; forged.accesses[0].kind = CellAccessKind::kLoad;
    test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kAccess);
    forged = *plan; ++std::get<AllocatedCell>(forged.cells[0].storage).slot.value;
    test::Check(std::holds_alternative<CellError>(VerifyCellPlan(graph, environments, forged)));
    forged = *plan; forged.operations[0] = CellId{0};
    test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kCoverage);
    forged = *plan; forged.accesses[1] = forged.accesses[0];
    test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kAccess);
  }
  SemanticBudget budget; budget.work = plan->work;
  test::Check(std::holds_alternative<CellPlan>(BuildCellPlan(graph, environments, budget)));
  --budget.work;
  test::Check(std::get<CellError>(BuildCellPlan(graph, environments, budget)) == CellError::kWorkLimit);
  budget = {}; budget.bytes = 0;
  test::Check(std::get<CellError>(BuildCellPlan(graph, environments, budget)) == CellError::kResourceLimit);
  std::cout << count << " normal deferred work=" << narrowed.work << " bytes=" << narrowed.allocated_bytes << '\n';
  return narrowed.work;
}
void DeferredScope(bool repeat) {
  std::vector<std::uint8_t> code;
  const auto emit = [&](abc::Opcode op) { code.push_back(static_cast<std::uint8_t>(op)); };
  const auto creation = [&] { emit(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8); code.insert(code.end(), {0, 0, 0, 0}); };
  emit(abc::Opcode::kNEWLEXENV_IMM8); code.push_back(1);
  creation();
  const auto header = code.size();
  emit(abc::Opcode::kLDA_V8); code.push_back(0);
  const auto branch = code.size(); emit(abc::Opcode::kJEQZ_IMM8); code.push_back(0);
  creation();
  emit(abc::Opcode::kLDUNDEFINED); emit(abc::Opcode::kSTLEXVAR_IMM4_IMM4); code.push_back(0);
  if (repeat) {
    const auto back = code.size(); emit(abc::Opcode::kJMP_IMM8);
    code.push_back(static_cast<std::uint8_t>(static_cast<int>(header) - static_cast<int>(back)));
  } else emit(abc::Opcode::kRETURNUNDEFINED);
  code[branch + 1] = static_cast<std::uint8_t>(code.size() - branch);
  emit(abc::Opcode::kRETURNUNDEFINED);
  const auto body = test::Body(code);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false,false,false,false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers,
      frame.locals, {}, CapturedValues::kReject, {}, ClosureWrites::kLanguage));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  const auto env = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  std::vector<OpId> creations; OpId store{};
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    if (std::holds_alternative<ValueFunctionCreation>(graph.ops[i].operation)) creations.push_back({i});
    if (std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation)) store = {i};
  }
  test::Check(creations.size() == 2);
  const CellDemand demand{creations[1], {{0},{0}}, CaptureDomain::kSourceAccess};
  const auto cells = std::get<CellPlan>(BuildDemandedCellPlan(graph, env, {&demand,1}));
  const std::vector<std::optional<OpId>> deferred{store};
  const auto build = [&](const CellPlan& plan, SemanticBudget budget = {}) {
    return BuildCellLifetimes(graph, env, plan, control, budget, deferred);
  };
  // A loop would introduce new lexical cells for one original allocation.
  if (repeat) { test::Check(std::get<CellLifetimeError>(build(cells)) == CellLifetimeError::kScopeEscape); return; }
  const auto scopes = std::get<CellLifetimes>(build(cells));
  const auto declared = std::get<CellScopeId>(scopes.cells[0]);
  const auto allocation = std::get<AllocatedCell>(cells.cells[0].storage).allocation;
  test::Check(scopes.blocks[graph.ops[allocation.value].block.value] != declared);
  test::Check(scopes.blocks[graph.ops[store.value].block.value] == declared);
  auto escape = cells; escape.demands[0].creation = creations[0];
  test::Check(std::get<CellLifetimeError>(build(escape)) == CellLifetimeError::kScopeEscape);
  std::size_t lo = 0, hi = SemanticBudget{}.bytes;
  while (lo < hi) { const auto mid = lo + (hi-lo)/2;
    if (std::holds_alternative<CellLifetimes>(build(cells,{mid}))) hi=mid; else lo=mid+1; }
  test::Check(std::holds_alternative<CellLifetimes>(build(cells,{lo,scopes.work})));
  test::Check(std::get<CellLifetimeError>(build(cells,{lo-1,scopes.work})) == CellLifetimeError::kResourceLimit);
  test::Check(std::get<CellLifetimeError>(build(cells,{lo,scopes.work-1})) == CellLifetimeError::kWorkLimit);
}
void Incoming() {
  constexpr std::uint8_t kLoadCell = 0x3c, kReturn = 0x64;
  const auto body = test::Body({kLoadCell, 0, kReturn});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals, {}, CapturedValues::kLanguage));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto plan = std::get<CellPlan>(BuildCellPlan(graph, environments));
  const auto initialized = std::get<CellInitializations>(BuildCellInitializations(graph, environments, plan));
  test::Check(std::holds_alternative<IncomingInitialization>(initialized.reads[0]));
  test::Check(plan.cells.size() == 1 && std::get<IncomingCell>(plan.cells[0].storage).depth.value == 0);
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto lifetime = std::get<CellLifetimes>(BuildCellLifetimes(graph, environments, plan, control));
  test::Check(std::holds_alternative<IncomingLifetime>(lifetime.cells[0]));
}
void Iteration() {
  // Allocation and accesses repeat inside the loop; pop restores the entry
  // environment before the backedge. A function-body declaration is invalid.
  constexpr std::uint8_t kPush = 0x09, kLoad = 0x60, kStore = 0x3d,
      kRead = 0x3c, kPop = 0x69, kJumpNonzero = 0x51, kReturnUndefined = 0x65;
  constexpr std::int8_t kBackedgeDelta = -11;
  const auto body = test::Body({kPush, 1, kLoad, 0, kStore, 0, kRead, 0,
      kPop, kLoad, 0, kJumpNonzero, static_cast<std::uint8_t>(kBackedgeDelta), kReturnUndefined});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto cells = std::get<CellPlan>(BuildCellPlan(graph, environments));
  const auto initialized = std::get<CellInitializations>(BuildCellInitializations(graph, environments, cells));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCellInitializations(
      graph, environments, cells, ClosureWrites::kUnknown, initialized)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto lifetime = std::get<CellLifetimes>(BuildCellLifetimes(graph, environments, cells, control));
  const auto scope = std::get<CellScopeId>(lifetime.cells[0]);
  test::Check(scope != CellScopeId{0} && std::holds_alternative<CellLoopScope>(lifetime.scopes[scope.value].origin));
}
void ClosurePremise() {
  constexpr std::uint8_t kPush = 0x09, kLoad = 0x60, kStore = 0x3d,
      kRead = 0x3c, kPop = 0x69, kFunction = 0x33, kReturn = 0x64;
  for (const bool class_creation : {false, true}) {
    std::vector<std::uint8_t> bytes{kPush, 1, kLoad, 0, kStore, 0};
    if (class_creation) {
      // IC, constructor, member buffer, length, parent register from pinned ISA.
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(
          abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8),
          0, 0, 0, 0, 0, 0, 0, 0});
    } else bytes.insert(bytes.end(), {kFunction, 0, 0, 0, 0});
    bytes.insert(bytes.end(), {kRead, 0, kPop, kReturn});
    const auto body = test::Body(bytes);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
    const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
    // Conditional input proof is not a validated child or publication permission.
    const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers,
        frame.locals, {}, CapturedValues::kReject, {}, ClosureWrites::kLanguage));
    const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
    const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
    const auto cells = std::get<CellPlan>(BuildCellPlan(graph, environments));
    test::Check(std::get<CellInitializationError>(BuildCellInitializations(graph, environments, cells)) == CellInitializationError::kClosure);
    const auto initialized = std::get<CellInitializations>(BuildCellInitializations(graph, environments, cells, ClosureWrites::kLanguage));
    test::Check(std::get<CellInitializationError>(VerifyCellInitializations(
        graph, environments, cells, ClosureWrites::kUnknown, initialized)) == CellInitializationError::kWitness);
  }
}
void ReadSnapshot() {
  // Read a cell, retain its value, mutate the cell, return the old value.
  // A scalar SSA snapshot must never be rebound to the mutable cell symbol.
  constexpr std::uint8_t kPush = 0x09, kLoad = 0x60, kSave = 0x61,
      kStoreCell = 0x3d, kReadCell = 0x3c, kInteger = 0x62, kPop = 0x69, kReturn = 0x64;
  const auto body = test::Body({kPush, 1, kLoad, 0, kStoreCell, 0, kReadCell, 0,
      kSave, 1, kInteger, 2, 0, 0, 0, kStoreCell, 0, kPop, kLoad, 1, kReturn});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 2, {false, false, false, false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  std::vector<ExpressionConstant> constants(graph.ops.size());
  const auto expressions = std::get<ExpressionForest>(BuildExpressionForest(
      graph, evaluation, frame.parameters, {0}, {constants, 0}));
  constexpr std::size_t kCellReadOperation = 3;
  const auto& load = graph.ops[kCellReadOperation];
  test::Check(evaluation.operations[kCellReadOperation].kind == EvaluationKind::kRoot &&
      evaluation.operations[kCellReadOperation].temporary.has_value());
  const auto snapshot = std::get<SymbolId>(expressions.bindings.values[load.result->value]);
  const auto cell = expressions.bindings.cells[0];
  test::Check(snapshot != cell && std::holds_alternative<SnapshotBinding>(expressions.bindings.symbols[snapshot.value]));
  const auto syntax = *expressions.operations[kCellReadOperation];
  test::Check(std::get<SymbolExpr>(expressions.expressions[syntax.value].expression).symbol == cell);
}
enum class FieldFlow { kNormal, kPhased };
std::uint64_t FieldReceiverSnapshots(std::uint32_t count, bool split, bool overwrite, bool expose,
    FieldFlow flow_kind) {
  const auto wire = [](abc::Opcode op) { return static_cast<std::uint8_t>(op); };
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 3,
      {.this_slot = true, .new_target_slot = true, .function_slot = true}));
  std::vector<std::uint8_t> bytes{wire(abc::Opcode::kNEWLEXENV_IMM8), 1,
      wire(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(frame.this_value->value),
      wire(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0};
  if (overwrite) bytes.insert(bytes.end(), {wire(abc::Opcode::kLDUNDEFINED),
      wire(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
  if (expose) bytes.insert(bytes.end(), {wire(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0});
  for (std::uint32_t i = 0; i < count; ++i) {
    if (split) bytes.insert(bytes.end(), {wire(abc::Opcode::kJMP_IMM8), 2});
    bytes.insert(bytes.end(), {wire(abc::Opcode::kLDLEXVAR_IMM4_IMM4), 0,
        wire(abc::Opcode::kSTA_V8), 1, wire(abc::Opcode::kLDA_V8), 1,
        wire(abc::Opcode::kSTA_V8), 0, wire(abc::Opcode::kLDUNDEFINED),
        wire(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8), 0, 0, 0, 0});
  }
  bytes.push_back(wire(abc::Opcode::kRETURNUNDEFINED));
  const auto body = test::Body(bytes);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto graph = [&]() {
    if (flow_kind == FieldFlow::kNormal) {
      const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, frame.registers));
      const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers,
          frame.locals, {}, CapturedValues::kReject, {}, ClosureWrites::kLanguage));
      return std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
    }
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));
    IdfQuota ssa_work{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, ssa_work));
    const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    const auto locals = std::get<ExceptionLocals>(
        ProveExceptionLocals(flow, env, {}, {}, ClosureWrites::kLanguage));
    std::vector<EntryValueFact> entries;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
      const auto& value = ssa.Values()[i];
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (std::holds_alternative<MethodEntry>(value.origin) && reg && *reg == *frame.this_value)
        entries.push_back({{i}, ValueKinds::Language()});
    }
    IdfQuota value_work{kDefaultSemanticWork};
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
        flow, ssa, entries, value_work, {}, PendingExceptionValues::kLanguage, locals.loads));
    const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
    return std::get<ValueProgram>(ImportPhasedValues({flow, ssa, env, values, proof, frame}));
  }();
  EvaluationPlan plan{graph.revision, graph.cfg_revision};
  plan.operations.resize(graph.ops.size());
  plan.cells = std::make_shared<const CellEvaluation>(std::get<CellEvaluation>(flow_kind == FieldFlow::kPhased
      ? BuildPhasedCellEvaluation(graph, {}, IncomingCells::kReject, ClosureWrites::kLanguage)
      : BuildCellEvaluation(graph, {}, IncomingCells::kReject, ClosureWrites::kLanguage)));
  const auto build = [&](SemanticBudget budget) {
    auto candidate = plan;
    return BuildEvaluationAliases(graph, candidate, budget);
  };
  const auto cost = std::get<EvaluationAliasCost>(BuildEvaluationAliases(graph, plan, {}));
  std::uint32_t fields = 0;
  for (const auto& op : graph.ops) {
    if (!std::holds_alternative<ValueOwnWrite>(op.operation)) continue;
    ++fields;
    test::Check(IsReceiverField(graph, op, plan.aliases) == (!overwrite && !expose));
  }
  test::Check(fields == count);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(graph, plan, {})));
  const auto verified = std::get<VerifiedCellEvaluation>(VerifiedCellEvaluation::Check(graph, *plan.cells, {}));
  test::Check(verified.Identities(graph, *plan.cells) == &plan.cells->identities);
  test::Check(std::holds_alternative<std::uint64_t>(
      VerifyEvaluationAliases(graph, plan, {}, nullptr, nullptr, &verified)));
  auto forged = plan;
  auto wrong_identity = std::make_shared<CellEvaluation>(*forged.cells);
  wrong_identity->identities.canonical.front() = ValueId{static_cast<std::uint32_t>(graph.values.size())};
  forged.cells = std::move(wrong_identity);
  test::Check(std::get<CellEvaluationError>(VerifiedCellEvaluation::Check(graph, *forged.cells, {})) ==
      CellEvaluationError::kInternalIdentity);
  test::Check(std::get<EvaluationFailure>(VerifyEvaluationAliases(graph, forged, {}, nullptr, nullptr, &verified)) ==
      EvaluationError::kOwnership);
  if (overwrite || expose) {
    std::optional<ValueId> receiver;
    for (std::uint32_t i = 0; i < graph.values.size(); ++i)
      if (IsReceiverOperand(graph, ValueOperand{ValueId{i}})) receiver = ValueId{i};
    test::Check(receiver.has_value());
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (!std::holds_alternative<ValueLexicalLoad>(op.operation)) continue;
      for (auto& root : plan.aliases) if (root == op.result) root = *receiver;
      plan.operations[i].kind = EvaluationKind::kAlias;
    }
    test::Check(std::get<EvaluationFailure>(VerifyEvaluationAliases(graph, plan, {})) == EvaluationError::kOwnership);
    test::Check(std::get<EvaluationFailure>(VerifyEvaluationAliases(graph, plan, {}, nullptr, nullptr, &verified)) ==
        EvaluationError::kOwnership);
  } else {
    // Exact quota includes one exposure fixed point and a single access census.
    auto fresh = plan;
    fresh.aliases.clear();
    fresh.operations.assign(graph.ops.size(), {});
    test::Check(std::holds_alternative<EvaluationAliasCost>(BuildEvaluationAliases(graph, fresh, {cost.bytes, cost.work})));
    fresh.aliases.clear();
    fresh.operations.assign(graph.ops.size(), {});
    test::Check(std::get<EvaluationFailure>(BuildEvaluationAliases(graph, fresh, {cost.bytes, cost.work - 1})) == EvaluationError::kWorkLimit);
    fresh.aliases.clear();
    fresh.operations.assign(graph.ops.size(), {});
    test::Check(std::get<EvaluationFailure>(BuildEvaluationAliases(graph, fresh, {cost.bytes - 1, cost.work})) == EvaluationError::kResourceLimit);
  }
  return cost.work;
}
void ForwardedStorage() {
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  const auto body = test::Body({op(abc::Opcode::kNEWLEXENV_IMM8), 1,
      op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0,
      op(abc::Opcode::kPOPLEXENV), op(abc::Opcode::kRETURN)});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals));
  const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
  const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto direct = std::get<CellPlan>(BuildCellPlan(graph, environments));
  test::Check(direct.cells.empty());
  const CellDemand demand{{1}, {{1}, {0}}};
  const auto plan = std::get<CellPlan>(BuildDemandedCellPlan(graph, environments, {&demand, 1}));
  test::Check(plan.cells.size() == 1 && plan.cells[0].count == 0 && plan.accesses.empty());
  const auto storage = std::get<IncomingCell>(plan.cells[0].storage);
  test::Check(storage.depth.value == 0 && storage.slot.value == 0);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph, environments, plan)));
  auto forged = plan; forged.demands.clear();
  test::Check(std::get<CellError>(VerifyCellPlan(graph, environments, forged)) == CellError::kCoverage);
  forged = plan; forged.demands[0].creation = {0};
  test::Check(std::holds_alternative<CellError>(VerifyCellPlan(graph, environments, forged)));
  forged = plan; std::get<IncomingCell>(forged.cells[0].storage).depth = {1};
  test::Check(std::holds_alternative<CellError>(VerifyCellPlan(graph, environments, forged)));
  for (const auto count : {0U, 1U, 2U, 200U, 201U, 400U, 800U}) {
    std::vector<CellDemand> demands;
    for (std::uint16_t slot = 0; slot < count; ++slot) {
      demands.push_back({{1}, {{1}, {slot}}});
      demands.push_back({{1}, {{1}, {slot}}});  // Two descendant uses share storage.
    }
    std::vector<IncomingCell> entries;
    for (std::uint16_t slot = 0; slot < count; ++slot) {
      entries.push_back({{0},{slot}}); entries.push_back({{0},{slot}});
    }
    std::vector<CellStorage> bindings{AllocatedCell{{0},{0}}};
    for(std::uint16_t slot=0;slot<count;++slot) {
      bindings.push_back(IncomingCell{{0},{slot}});bindings.push_back(IncomingCell{{0},{slot}});
    }
    const auto declared=std::get<CellPlan>(BuildDemandedCellPlan(graph,environments,{}, {},{},bindings));
    test::Check(declared.cells.size()==count+1&&declared.accesses.empty());
    test::Check(std::all_of(declared.operations.begin(),declared.operations.end(),[](const auto& op){return !op;}));
    const auto checked=VerifyCellPlan(graph,environments,declared);test::Check(std::holds_alternative<std::uint64_t>(checked));
    SemanticBudget exact;exact.work=std::get<std::uint64_t>(checked);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph,environments,declared,exact)));
    --exact.work;test::Check(std::get<CellError>(VerifyCellPlan(graph,environments,declared,exact))==CellError::kWorkLimit);
    auto missing=declared;missing.binding_demands.clear();
    test::Check(std::get<CellError>(VerifyCellPlan(graph,environments,missing))==CellError::kCoverage);
    missing=declared;std::get<AllocatedCell>(missing.binding_demands[0]).slot.value=1;
    test::Check(std::get<CellError>(VerifyCellPlan(graph,environments,missing))==CellError::kStorage);
    missing=declared;std::get<AllocatedCell>(missing.binding_demands[0]).allocation={1};
    test::Check(std::get<CellError>(VerifyCellPlan(graph,environments,missing))==CellError::kStorage);
    SemanticBudget empty;empty.bytes=0;
    test::Check(std::get<CellError>(BuildDemandedCellPlan(graph,environments,{},empty,{},bindings))==CellError::kResourceLimit);
    const auto entry_only = std::get<CellPlan>(BuildDemandedCellPlan(graph, environments, {}, {}, entries));
    test::Check(entry_only.cells.size() == count && entry_only.accesses.empty());
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph, environments, entry_only)));
    const auto shared = std::get<CellPlan>(BuildDemandedCellPlan(graph, environments, demands, {}, entries));
    test::Check(shared.cells.size() == count && shared.accesses.empty());
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph, environments, shared)));
    const auto many = std::get<CellPlan>(BuildDemandedCellPlan(graph, environments, demands));
    test::Check(many.cells.size() == count && many.accesses.empty());
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(graph, environments, many)));
    for (std::size_t i = 0; i < many.cells.size(); ++i) {
      test::Check(many.cells[i].count == 0);
      const auto incoming = std::get<IncomingCell>(many.cells[i].storage);
      test::Check(incoming.depth.value == 0 && incoming.slot.value == i);
    }
  }
}
void UnobservedCallableStore() {
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(1, 1, {false, false, false, true}));
  for (const bool copied : {false, true}) {
    for (const bool observed : {false, true}) {
      std::vector<std::uint8_t> code{op(abc::Opcode::kNEWLEXENV_IMM8), 1};
      if (copied) code.insert(code.end(), {op(abc::Opcode::kMOV_V4_V4), 0x10});
      code.insert(code.end(), {op(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(copied ? 0 : 1),
          op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
      if (observed) code.insert(code.end(), {op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), 0});
      code.insert(code.end(), {op(abc::Opcode::kPOPLEXENV), op(observed ? abc::Opcode::kRETURN : abc::Opcode::kRETURNUNDEFINED)});
      const auto body = test::Body(code);
      const auto input = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, frame.registers));
      const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, input, frame.registers, frame.locals));
      const auto graph = std::get<ValueProgram>(ImportNormalValues(body, input, proof, frame));
      const auto raw = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
      const auto& cells = raw.cells->cells;
      test::Check(cells.cells.size() == 1 && cells.cells.front().observed == observed);
      const auto store = cells.accesses.front().operation;
      test::Check(!CanElideEvaluation(graph, raw, store));
      auto family = raw;
      family.cell_coverage = EvaluationPlan::CellCoverage::kFamily;
      test::Check(CanElideEvaluation(graph, family, store) == !observed);
      if (!observed)
        test::Check(std::holds_alternative<EvaluationLivenessCost>(ElidePureEvaluations(graph, family, {})) &&
            family.operations[store.value].kind == EvaluationKind::kElidedPure);
      const CellStorage demand = cells.cells.front().storage;
      auto demanded = std::get<EvaluationPlan>(BuildEvaluationPlan(
          graph, {}, IncomingCells::kReject, {}, {}, {}, {}, ClosureWrites::kUnknown,
          {}, {}, {}, nullptr, {}, {}, nullptr, {}, {}, {&demand, 1},
          EvaluationPlan::CellCoverage::kFamily));
      test::Check(demanded.cells->cells.cells.front().observed &&
          !CanElideEvaluation(graph, demanded, store));
      auto unobserved = std::make_shared<CellEvaluation>(*demanded.cells);
      unobserved->cells.cells.front().observed = false;
      demanded.cells = std::move(unobserved);
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, demanded)));
    }
  }
}
}  // namespace
int main() {
  std::uint64_t previous = 0;
  for (const auto count : {0U, 1U, 2U, 200U, 201U, 400U, 800U}) {
    const auto work = Run(count); if (count >= 400) test::Check(work < 3 * previous); previous = work;
  }
  for (const auto flow : {FieldFlow::kNormal, FieldFlow::kPhased}) {
    previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = FieldReceiverSnapshots(count, true, false, false, flow);
      if (count >= 400) test::Check(work < 3 * previous);
      previous = work;
    }
    FieldReceiverSnapshots(2, false, true, false, flow);
    FieldReceiverSnapshots(2, true, false, true, flow);
  }
  DeferredScope(false); DeferredScope(true); Incoming(); Iteration(); ClosurePremise(); ReadSnapshot(); ForwardedStorage();
  UnobservedCallableStore();
}
