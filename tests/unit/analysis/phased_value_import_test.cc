// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/frame_entry.h"
#include "../../../src/analysis/value_flow.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>

#include "../../../src/analysis/phased_method_import.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
enum class SnapshotShape { kSeparateReturns, kHandlerJoin, kLexicalPrelude, kDeadCode, kDeadHandler, kDeadLoop };
void Snapshot(std::uint32_t parameters, abc::ProfileId profile,
              SnapshotShape shape = SnapshotShape::kSeparateReturns) {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(
      0, parameters, {false, false, true, false}));
  auto body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  abc::CodeOffset snapshot_pc{0};
  abc::CodeOffset handler_pc{2};
  std::size_t snapshot_index = 0;
  if (shape == SnapshotShape::kHandlerJoin) {
    body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2,
        static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    handler_pc = {3};
  } else if (shape == SnapshotShape::kLexicalPrelude) {
    body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kNEWLEXENV_IMM8), 1,
        static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kPOPLEXENV),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    snapshot_pc = {2}; handler_pc = {5}; snapshot_index = 1;
  } else if (shape == SnapshotShape::kDeadHandler) {
    body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN),
        static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    handler_pc = {3};
  } else if (shape == SnapshotShape::kDeadLoop) {
    body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN),
        static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 0,
        static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    handler_pc = {4};
  } else if (shape == SnapshotShape::kDeadCode) {
    // Dead reads/writes and a dead predecessor of the live handler must not
    // acquire SSA definitions, operands, edges or catch payloads.
    std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS),
        static_cast<std::uint8_t>(abc::Opcode::kRETURN)};
    for (std::uint32_t i = 0; i < parameters; ++i) {
      bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kLDA_V8)); bytes.push_back(0);
      bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kSTA_V8)); bytes.push_back(0);
      bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS));
    }
    bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8)); bytes.push_back(2);
    handler_pc = {static_cast<std::uint32_t>(bytes.size())};
    bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
    body = test::Body(bytes);
  }
  abc::TryRegion region;
  region.offset = snapshot_pc;
  if (shape == SnapshotShape::kDeadHandler) region.offset = {2};
  region.length = 1;
  region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = handler_pc;
  handler.length = 1;
  body.handlers.push_back(handler);
  const auto built = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
  test::Check(std::holds_alternative<ExceptionFlow>(built));
  const auto& flow = std::get<ExceptionFlow>(built);

  auto renamed = ExceptionSsa::Build(flow, frame.registers);
  const auto& ssa = std::get<ExceptionSsa>(renamed);
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  const auto bound = AnalyzeExceptionEnvironments(flow);
  const auto& environments = std::get<EnvironmentFlow>(bound);

  auto propagated = ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage);
  const auto& values = std::get<ExceptionValueFlow>(propagated);
  const ArgumentFrameFact owner{frame};
  const auto checked = VerifyExceptionInputs(flow, ssa, environments, values, &owner);
  const auto& proof = std::get<ExceptionInputProof>(checked);
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  const auto imported = ImportPhasedValues(input);
  test::Check(std::holds_alternative<ValueProgram>(imported));
  const auto& graph = std::get<ValueProgram>(imported);
  test::Check(graph.ops.size() == body.instructions.size());
  test::Check(graph.phases.size() == flow.nodes.size());
  test::Check(graph.arguments == owner);
  const auto& snapshot = graph.ops[snapshot_index];
  test::Check(std::holds_alternative<ValueArgumentSnapshot>(snapshot.operation));
  test::Check(snapshot.use_count == parameters);
  auto missing_environment = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  missing_environment.before[snapshot.block.value].reset();
  const PhasedValueInput missing{flow, ssa, missing_environment, values, proof, frame};
  test::Check(std::get<ValueImportFailure>(ImportPhasedValues(missing)).kind == ValueImportError::kInputMismatch);
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(graph, missing)));
  test::Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(graph)));
  const auto verified = VerifyImportedPhases(graph, input);
  test::Check(std::holds_alternative<PhasedImportProof>(verified));
  const auto work = std::get<PhasedImportProof>(verified).work;
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(
      graph, input)));
  std::size_t catches = 0;
  for (const auto& value : graph.values) {
    if (const auto* result = std::get_if<OpResult>(&value.origin)) {
      test::Check(result->commit.has_value());
      test::Check(graph.phases[result->commit->value].phase == ExceptionPhase::kCommit);
    } else if (const auto* caught = std::get_if<CatchDefinition>(&value.origin)) {
      ++catches;
      test::Check(graph.phases[caught->block.value].phase == ExceptionPhase::kCatch);
    }
  }
  if (shape == SnapshotShape::kDeadHandler) {
    test::Check(catches == 0 && graph.phases.back().phase == ExceptionPhase::kCatch &&
        graph.phases.back().reachability == PhaseReachability::kUnreachable &&
        graph.blocks.back().edge_count == 0 && graph.ops[2].life == ValueLife::kRemoved);
    auto changed = graph; changed.phases.back().reachability = PhaseReachability::kReachable;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
    return;
  }
  test::Check(catches == 1);
  if (shape == SnapshotShape::kDeadLoop)
    test::Check(graph.ops[2].life == ValueLife::kRemoved && graph.blocks[graph.ops[2].block.value].edge_count == 0);
  if (shape == SnapshotShape::kDeadCode) {
    test::Check(graph.ops[2].life == ValueLife::kRemoved && graph.ops[2].use_count == 0 &&
        !graph.ops[2].result && graph.ops[3].life == ValueLife::kRemoved);
    auto changed = graph;
    changed.phases[graph.ops[2].block.value].reachability = PhaseReachability::kReachable;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
    changed = graph; changed.ops[2].normal = LanguageEffect::kHeapWrite;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
    changed = graph; changed.ops[0].life = ValueLife::kRemoved;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
    changed = graph;
    const auto value = *graph.ops[0].result;
    changed.values[value.value].origin = OpResult{{2}, WorkBlockId{graph.ops[2].block.value + 1}};
    changed.ops[2].result = value;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
    {
      analysis::detail::PhasedMethodImport attempt(input);
      test::Check(!attempt.Failure());
      const auto& active = attempt.Values().graph;
      const auto tree = PhasedAvailabilityScope::ShareDominators(active);
      test::Check(tree && MethodAnalysisContext::ActiveFor(active));
      test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(active, input)));
      test::Check(PhasedAvailabilityScope::ShareDominators(active) == tree);
      auto invalid = active;
      invalid.input.sites.clear();
      test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(invalid, input)));
      const auto detached = std::move(attempt).TakeGraph();
      test::Check(!MethodAnalysisContext::ActiveFor(active));
      test::Check(!PhasedAvailabilityScope::Verified(active));
      test::Check(!PhasedAvailabilityScope::Verified(detached));
    }
    const auto built = std::get<ImportedPhases>(BuildPhasedValues(input));
    const auto capacity_bytes = []<class T>(const std::vector<T>& arena) {
      return arena.capacity() * sizeof(T);
    };
    const auto& retained = built.graph;
    static std::uint64_t previous_work = 0;
    static std::size_t previous_bytes = 0;
    if (parameters >= 200) {
      if (previous_work) {
      }
      previous_work = built.work; previous_bytes = built.allocated_bytes;
    }
    // Upstream dominators may reserve a conservative admission ceiling larger
    // than the consumed charge. Find the exact composed admission boundary.
  }
  if (shape == SnapshotShape::kHandlerJoin) {
    test::Check(!ssa.AllInputs().empty());
    const auto& returned = graph.ops.back();
    const auto result = std::get<ValueId>(graph.uses[returned.first_use.value].operand);
    test::Check(std::holds_alternative<PhiDefinition>(graph.values[result.value].origin));
  }
  if (shape == SnapshotShape::kLexicalPrelude) {
    test::Check(std::holds_alternative<ValueEnvironmentPush>(graph.ops.front().operation));
    test::Check(std::holds_alternative<ValueEnvironmentPop>(graph.ops[2].operation));
    test::Check(std::holds_alternative<EnvironmentId>(*environments.before[snapshot.block.value]));
    test::Check(graph.phases[snapshot.block.value].instruction.value == snapshot_index);
    for (std::size_t i = 0; i < snapshot.use_count; ++i)
      test::Check(graph.uses[snapshot.first_use.value + i].input->site.value == snapshot_index);
  }
  auto changed = graph;
  changed.phases.back().input = {0};
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.origins[0].pc = {1};
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.origins[0].original = abc::CodeOffset{1};
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.ops[0].before_throw = LanguageEffect::kNone;
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  const auto exit = std::find_if(graph.exceptional_exits.begin(), graph.exceptional_exits.end(),
      [](const auto& value) { return value.handler.has_value(); });
  test::Check(exit != graph.exceptional_exits.end());
  const auto exit_index = static_cast<std::size_t>(exit - graph.exceptional_exits.begin());
  changed = graph;
  ++changed.exceptional_exits[exit_index].handler->dispatch.region.value;
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.exceptional_exits[exit_index].handler->entry = {0};
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.exceptional_exits[exit_index].handler.reset();
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  changed = graph;
  changed.values.back().domain = ValueKinds::Hole();
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  if (parameters != 0) {
    changed = graph;
    ++changed.uses[snapshot.first_use.value].input->ordinal;
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  }
}
void ReadOldLocal() {
  // r0 = parameter; try { r0 = parameter.field; return r0; }
  // catch { return r0; } must read the pre-throw r0, not the normal store.
  auto body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 1,
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  abc::TryRegion region;
  region.offset = {4}; region.length = 4; region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = {11}; handler.length = 3;
  body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 1, {}));
  auto built = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers, {}, &frame);
  const auto& flow = std::get<ExceptionFlow>(built);

  auto renamed = ExceptionSsa::Build(flow, frame.registers);
  const auto& ssa = std::get<ExceptionSsa>(renamed);
  std::vector<EntryValueFact> entries;
  for (std::size_t v = 0; v < ssa.Values().size(); ++v) {
    const auto& value = ssa.Values()[v];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (std::holds_alternative<MethodEntry>(value.origin) && reg && *reg == frame.first_parameter)
      entries.push_back({{static_cast<std::uint32_t>(v)}, ValueKinds::Language()});
  }
  auto bound = AnalyzeExceptionEnvironments(flow);
  const auto& environments = std::get<EnvironmentFlow>(bound);

  auto propagated = ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage);
  const auto& values = std::get<ExceptionValueFlow>(propagated);
  auto checked = VerifyExceptionInputs(flow, ssa, environments, values);
  const auto& proof = std::get<ExceptionInputProof>(checked);
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  const auto imported = ImportPhasedValues(input);
  test::Check(std::holds_alternative<ValueProgram>(imported));
  const auto& graph = std::get<ValueProgram>(imported);
  test::Check(!graph.arguments);
  test::Check(std::holds_alternative<ValueNamedRead>(graph.ops[2].operation));
  const auto old_local = graph.ops[1].result;
  const auto new_local = graph.ops[3].result;
  test::Check(old_local && new_local && old_local != new_local);
  const auto caught_load = std::get<ValueId>(graph.uses[graph.ops[5].first_use.value].operand);
  test::Check(caught_load == *old_local);
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, input)));
  auto changed = graph;
  changed.exceptional_exits.clear();
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
  auto wrong_frame = frame;
  ++wrong_frame.locals;
  const PhasedValueInput mismatch{flow, ssa, environments, values, proof, wrong_frame};
  test::Check(std::get<ValueImportFailure>(ImportPhasedValues(mismatch)).kind ==
      ValueImportError::kInputMismatch);
}
void ReadFreshLocal(abc::ProfileId profile, bool copy) {
  // The store commits only after the getter returns. The catch observes the
  // invocation's original slot, optionally through a register copy.
  constexpr auto wire = [](abc::Opcode op) { return static_cast<std::uint8_t>(op); };
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 1, {}));
  std::vector<std::uint8_t> code{wire(abc::Opcode::kLDA_V8), 2,
      wire(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      wire(abc::Opcode::kSTA_V8), 0, wire(abc::Opcode::kRETURN)};
  const auto handler = static_cast<std::uint32_t>(code.size());
  if (copy) code.insert(code.end(), {wire(abc::Opcode::kMOV_V8_V8), 1, 0});
  code.insert(code.end(), {wire(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(copy),
      wire(abc::Opcode::kRETURN)});
  auto body = test::Body(code);
  abc::TryRegion region;
  region.offset = {2}; region.length = 4; region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler caught;
  caught.offset = {handler}; caught.length = static_cast<std::uint32_t>(code.size()) - handler;
  body.handlers.push_back(caught);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers, {}, &frame));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto solve = [&](FrameLocalInitialization initialization) {
    const auto entry = FrameEntryFacts(ssa.Values(), frame.locals, initialization);
    return std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entry));
  };
  const auto unproved = solve(FrameLocalInitialization::kUnproved);
  const auto refused = VerifyExceptionInputs(flow, ssa, environments, unproved);
  test::Check(std::get<ExceptionInputFailure>(refused).kind == ExceptionInputError::kInternalValue);
  const auto initialization = FreshFrameLocals(profile);
  const auto values = solve(initialization);
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments, values));
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame, initialization};
  auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, input)));
  const auto& handler_op = graph.ops[4];
  const auto local_value = std::get<ValueId>(graph.uses[handler_op.first_use.value].operand);
  auto& entry = std::get<EntryDefinition>(graph.values[local_value.value].origin);
  test::Check(std::get<UndefinedLocalEntry>(entry).reg == abc::RegisterId{0});
  const auto parameter_value = std::get<ValueId>(graph.uses[graph.ops[0].first_use.value].operand);
  test::Check(std::get<ParameterEntry>(std::get<EntryDefinition>(
      graph.values[parameter_value.value].origin)).index == 0);
  entry = UnknownEntry{abc::RegisterId{0}};
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(graph, input)));
  const PhasedValueInput wrong_policy{flow, ssa, environments, unproved, proof, frame, initialization};
  test::Check(std::holds_alternative<ValueImportFailure>(ImportPhasedValues(wrong_policy)));

  const auto accumulator = test::Body({wire(abc::Opcode::kRETURN)});
  const auto raw = std::get<ExceptionFlow>(BuildExceptionFlow(accumulator, profile, frame.registers, {}, &frame));
  const auto raw_ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(raw, frame.registers));
  const auto raw_env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(raw));
  const auto raw_seeds = FrameEntryFacts(raw_ssa.Values(), frame.locals, initialization);
  const auto raw_values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(raw, raw_ssa, raw_seeds));
  test::Check(std::get<ExceptionInputFailure>(
      VerifyExceptionInputs(raw, raw_ssa, raw_env, raw_values)).kind == ExceptionInputError::kInternalValue);
}
}  // namespace
int main() {
  for (const auto profile : {abcd::abc::ProfileId::kDynamic1202,
      abcd::abc::ProfileId::kDynamic1206, abcd::abc::ProfileId::kDynamic1301})
    for (const std::uint32_t count : {0U, 1U, 200U, 201U, 402U}) Snapshot(count, profile);
  Snapshot(1, abcd::abc::ProfileId::kDynamic1301, SnapshotShape::kHandlerJoin);
  Snapshot(1, abcd::abc::ProfileId::kDynamic1301, SnapshotShape::kLexicalPrelude);
  Snapshot(1, abcd::abc::ProfileId::kDynamic1301, SnapshotShape::kDeadHandler);
  Snapshot(1, abcd::abc::ProfileId::kDynamic1301, SnapshotShape::kDeadLoop);
  for (const auto count : {1U, 200U, 201U, 400U, 800U})
    Snapshot(count, abcd::abc::ProfileId::kDynamic1301, SnapshotShape::kDeadCode);
  ReadOldLocal();
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1301, abc::ProfileId::kDynamic2400})
    for (const bool copy : {false, true}) ReadFreshLocal(profile, copy);
  test::Check(FreshFrameLocals(abc::ProfileId::kUnknown) == FrameLocalInitialization::kUnproved);
}
