// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include "../../../src/analysis/capture_flow.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/value_operand_correspondence.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/environment_frame_routes.h"
#include "abcd/analysis/environment_layout_projection.h"
#include "abcd/analysis/environment_renewal.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/value_environment.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
enum class Exit { kReturn, kThrow };

void CheckPairedCatchPayloads() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto kPrefix = static_cast<std::uint8_t>(kThrow);
  constexpr auto kExtension = static_cast<std::uint8_t>(kThrow >> 8);
  // The first handler receives either an explicit throw of v4 or an implicit
  // exception from a user call. It rethrows into the second handler.
  auto body = test::Body({byte(Op::kLDA_V8), 3, byte(Op::kJEQZ_IMM8), 6,
      byte(Op::kLDA_V8), 4, kPrefix, kExtension, byte(Op::kLDA_V8), 5,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED),
      kPrefix, kExtension, byte(Op::kRETURN)});
  body.tries = {{{0}, 13, 0, 1}, {{13}, 2, 1, 1}};
  body.handlers = {{std::nullopt, {13}, 2}, {std::nullopt, {15}, 1}};
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 6, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
  const auto frames = std::make_shared<const EnvironmentFrames>(
      std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow)));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  const auto facts = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, {}));
  const auto imported = std::get<FramedValueProgram>(BuildFramedValues({flow, ssa, facts, frame, frames}));
  const auto& graph = imported.Graph();
  const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
  const ValueOperandLayout layout{graph, identities.canonical};
  const auto block = [&](std::uint32_t pc) {
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i)
      if (flow.nodes[i].phase == ExceptionPhase::kCatch && flow.instructions[flow.nodes[i].instruction.value].pc.value == pc)
        return WorkBlockId{i};
    std::abort();
  };
  const auto first = block(13), second = block(15);
  std::vector<ValueArrivalCase> first_cases, second_cases;
  std::optional<UseId> explicit_throw;
  for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
    const auto& edge = graph.edges[i];
    if (edge.target == second) second_cases.push_back({EdgeId{i}, 0});
    if (edge.target != first) continue;
    const auto& op = graph.ops[graph.phases[edge.source.value].operation->value];
    if (std::holds_alternative<ValueThrow>(op.operation)) {
      first_cases.push_back({EdgeId{i}, 0});
      explicit_throw = op.first_use;
    } else first_cases.push_back({EdgeId{i}, 1, true});
  }
  test::Check(first_cases.size() == 2 && second_cases.size() == 1 && explicit_throw.has_value());
  const auto thrown = std::get<ValueId>(graph.uses[explicit_throw->value].operand);
  const ValueSourcePair sources[]{{thrown, thrown}};
  const auto caught = ValueId{ssa.Write({second.value})->value};
  const ValueOperandPair results[]{{caught, caught}};
  const auto verify = [&](const ValueProgram& other, std::span<const ValueArrivalCase> lowered) {
    const ValueJoinPair joins[]{{first, first, first_cases, lowered, 2},
                              {second, second, second_cases, second_cases, 1}};
    return VerifyValueOperandCorrespondence(layout, {other, identities.canonical}, results, sources, joins);
  };
  using Error = ValueOperandCorrespondenceError;
  auto reordered = first_cases;
  std::ranges::reverse(reordered);
  test::Check(std::holds_alternative<std::uint64_t>(verify(graph, reordered)));
  const ValueOperandPair forwarded[]{{ValueId{ssa.Write({first.value})->value}, caught}};
  const ValueJoinPair just_the_origin[]{{first, first, first_cases, reordered, 2}};
  test::Check(std::holds_alternative<std::uint64_t>(VerifyValueOperandCorrespondence(
      layout, layout, forwarded, sources, just_the_origin)));
  auto changed = graph;
  test::Check(!ReplaceLiteralUse(changed, *explicit_throw, IntegerLiteral{27}));
  test::Check(std::get<ValueOperandCorrespondenceFailure>(verify(changed, reordered)).kind == Error::kValue);
  for (auto& edge : reordered) edge.paired_pending_exception = false;
  test::Check(std::get<ValueOperandCorrespondenceFailure>(verify(graph, reordered)).kind == Error::kUnpairedSource);
  for (auto& edge : reordered) edge.paired_pending_exception = true;
  test::Check(std::get<ValueOperandCorrespondenceFailure>(verify(graph, reordered)).kind == Error::kInput);
}
void Run(abc::ProfileId profile, std::size_t count = 1, Exit exit = Exit::kReturn) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kParameter = 3;
  const std::vector<std::uint8_t> sequence{op(abc::Opcode::kNEWLEXENV_IMM8), 1,
      op(abc::Opcode::kLDA_V8), kParameter, op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0,
      op(abc::Opcode::kPOPLEXENV)};
  std::vector<std::uint8_t> bytes;
  for (std::size_t i = 0; i < count; ++i) bytes.insert(bytes.end(), sequence.begin(), sequence.end());
  if (exit == Exit::kReturn) bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
  else {
    constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
    bytes.push_back(static_cast<std::uint8_t>(kThrow));
    bytes.push_back(static_cast<std::uint8_t>(kThrow >> 8));
  }
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion region; region.length = 2; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {catch_pc}; handler.length = 1;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 4, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const auto graph = std::get<ValueProgram>(ImportPhasedValues({flow, ssa, env, values, proof, frame}));
  auto built = BuildPhasedValueEnvironments(graph);
  test::Check(std::holds_alternative<ValueEnvironments>(built));
  auto& result = std::get<ValueEnvironments>(built);
  const EnvironmentRef captured{CapturedDepth{0}};
  const EnvironmentRef local{EnvironmentId{0}};
  test::Check(result.phase_entries.size() == graph.blocks.size());
  test::Check(result.flow.allocations.size() == count && result.flow.bindings.size() == count);
  test::Check(result.flow.before[0] == captured && result.flow.before[2] == local &&
      result.flow.before[3] == local && result.flow.before.back() == captured);
  test::Check(result.flow.allocations[0].instruction == 0 && result.flow.bindings[0].instruction == 2);
  test::Check(result.flow.bindings[0].binding.environment == local);
  const auto verify = [&] { return VerifyPhasedValueEnvironments(graph, result); };
  const auto checked = verify();
  test::Check(std::holds_alternative<std::uint64_t>(checked));
  test::Check(std::holds_alternative<ValueEnvironmentError>(BuildValueEnvironments(graph)));
  test::Check(std::holds_alternative<ValueEnvironmentError>(VerifyValueEnvironments(graph, result)));
  test::Check(std::holds_alternative<ValueEnvironments>(BuildPhasedValueEnvironments(graph)));



  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedValueEnvironments(graph, result)));

  // Deliberately corrupt independently supplied certificates, not the input CFG.
  ++result.revision.value;
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kRevision);
  --result.revision.value;
  ++result.cfg_revision.value;
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kRevision);
  --result.cfg_revision.value;
  auto phases = std::move(result.phase_entries);
  result.phase_entries.clear();
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kState);
  result.phase_entries = std::move(phases);
  result.flow.before[2] = captured;
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kState);
  result.flow.before[2] = local;
  result.flow.bindings[0].binding.slot.value = 1;
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kBinding);
  result.flow.bindings[0].binding.slot.value = 0;
  result.flow.allocations[0].instruction = 1;
  test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kAllocation);
  result.flow.allocations[0].instruction = 0;
  for (std::size_t b = 0; b < graph.phases.size(); ++b) {
    const auto& phase = graph.phases[b];
    if (phase.phase != ExceptionPhase::kCatch &&
        !(phase.phase == ExceptionPhase::kCommit && phase.operation == OpId{0})) continue;
    test::Check(result.phase_entries[b] == captured);
    result.phase_entries[b] = local;
    test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kState);
    result.phase_entries[b] = captured;
  }
  test::Check(std::holds_alternative<std::uint64_t>(verify()));
  for (std::size_t b = 0; b < graph.phases.size(); ++b) {
    const auto& phase = graph.phases[b];
    if (phase.phase != ExceptionPhase::kCommit || !phase.operation ||
        !std::holds_alternative<ValueThrow>(graph.ops[phase.operation->value].operation)) continue;
    test::Check(!result.phase_entries[b]);
    result.phase_entries[b] = captured;
    test::Check(std::get<ValueEnvironmentError>(verify()) == ValueEnvironmentError::kState);
    result.phase_entries[b].reset();
  }
}
enum class HandlerEnvironment { kCleanup, kNeutralCycle, kRead, kDebugger, kTooManyPops, kPopCycle };
void CheckFrameAlternatives(const ExceptionFlow& flow, abc::CodeOffset catch_pc,
                            bool handler_loop) {
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase kind) {
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      const auto& node = flow.nodes[n];
      if (flow.instructions[node.instruction.value].pc.value == pc && node.phase == kind)
        return ExceptionNodeId{n};
    }
    std::abort();
  };
  const auto outer_push = phase(0, ExceptionPhase::kCommit);
  const auto inner_push = phase(6, ExceptionPhase::kCommit);
  const auto outer = *frames.After(outer_push);
  const auto inner = *frames.After(inner_push);
  test::Check(std::get<EnvironmentFramePush>(frames.Definition(inner)).parent == outer);
  test::Check(std::holds_alternative<EnvironmentFrameEntry>(
      frames.Definition(*frames.Before(outer_push))));
  const auto handler = phase(catch_pc.value, ExceptionPhase::kCatch);
  const auto joined = *frames.Before(handler);
  test::Check(std::get<EnvironmentFramePhi>(frames.Definition(joined)).phase == handler);
  const auto inputs = frames.Inputs(joined);
  test::Check(inputs.size() == 2);
  for (const auto& input : inputs) {
    const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
    const auto& origin = flow.nodes[edge.source.value];
    const auto& arc = origin.successors[edge.ordinal];
    test::Check(arc.kind == ExceptionArcKind::kException && arc.target == handler);
    const auto pc = flow.instructions[origin.instruction.value].pc.value;
    test::Check((pc == 10 && input.value == inner) || (pc == 14 && input.value == outer));
    test::Check(!frames.After(phase(pc, ExceptionPhase::kCommit)));
  }
  std::size_t scoped_pops = 0;
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    if (node.phase != ExceptionPhase::kCommit ||
        !std::holds_alternative<PopEnvironment>(flow.instructions[node.instruction.value].operation))
      continue;
    const auto before = *frames.Before({n});
    const auto parent = *frames.After({n});
    const auto& departure = std::get<EnvironmentFramePop>(frames.Definition(parent));
    test::Check(departure.phase == ExceptionNodeId{n} && departure.frame == before);
    if (before == joined) ++scoped_pops;
    if (handler_loop && std::holds_alternative<EnvironmentFramePhi>(frames.Definition(before))) {
      for (const auto& input : frames.Inputs(before))
        if (input.value == parent) ++scoped_pops;
    }
  }
  test::Check(scoped_pops >= 1);
  if (!handler_loop) {
    const auto references = frames.Observations();
    test::Check(references.size() == 3);
    const auto& cell = std::get<EnvironmentFrameCellAccess>(references[0].operation);
    test::Check(cell.kind == EnvironmentFrameAccessKind::kRead &&
        cell.address.depth.value == 0 && cell.address.slot.value == 0);
    test::Check(references[0].ancestor.frame == joined &&
        references[0].ancestor.depth.value == 1);
    const auto& write = std::get<EnvironmentFrameCellAccess>(references[1].operation);
    test::Check(write.kind == EnvironmentFrameAccessKind::kWrite && write.address.slot.value == 0);
    test::Check(std::get<EnvironmentFrameObserver>(references[2].operation) ==
        EnvironmentFrameObserver::kCreateFunction);
    test::Check(references[1].ancestor == references[0].ancestor);
    test::Check(references[2].ancestor == references[0].ancestor);
    const auto captured = frames.ResolveCell(references[2].ancestor, {2}, {0});
    test::Check(std::get<EnvironmentFrameAncestor>(captured) == EnvironmentFrameAncestor{joined, {3}});
    test::Check(std::get<EnvironmentFrameError>(
        frames.ResolveCell({{UINT32_MAX}, {}}, {0}, {0})) == EnvironmentFrameError::kBinding);
  }
  test::Check(std::holds_alternative<std::uint64_t>(frames.Verify(flow)));
  auto wrong = flow;
  const auto& edge = std::get<EnvironmentFrameEdge>(inputs[0].edge);
  wrong.nodes[edge.source.value].successors[edge.ordinal].kind = ExceptionArcKind::kNormal;
  test::Check(std::holds_alternative<EnvironmentFrameError>(frames.Verify(wrong)));
  wrong = flow;
  auto& allocation = wrong.instructions[wrong.nodes[inner_push.value].instruction.value];
  allocation.operation = NoOperation{};
  allocation.effects = {};
  test::Check(std::holds_alternative<EnvironmentFrameError>(frames.Verify(wrong)));
  wrong = flow;
  auto& layout = std::get<PushEnvironment>(wrong.instructions[wrong.nodes[inner_push.value].instruction.value].operation);
  ++layout.slots;
  test::Check(std::holds_alternative<EnvironmentFrameError>(frames.Verify(wrong)));
  if (!handler_loop) {
    wrong = flow;
    const auto read = frames.Observations().front().phase;
    auto& load = std::get<LexicalLoad>(wrong.instructions[wrong.nodes[read.value].instruction.value].operation);
    ++load.address.depth.value;
    test::Check(std::holds_alternative<EnvironmentFrameError>(frames.Verify(wrong)));
  }
  const auto work = std::get<std::uint64_t>(frames.Verify(flow));


  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto renewal = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded);
  const auto& failed = std::get<EnvironmentRenewalFailure>(renewal);
  test::Check(failed.kind == EnvironmentRenewalError::kException && failed.frame_join &&
      failed.frame_join->phase == handler);
  const auto& evidence = *failed.frame_join->frames;
  test::Check(std::holds_alternative<std::uint64_t>(evidence.Verify(flow)) &&
      evidence.Inputs(*evidence.Before(handler)).size() == 2);
  const auto frame_layout = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(1, 4, {true, true, false, true}));

  const auto facts = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, {}));
  const FramedValueInput input{flow, ssa, facts, frame_layout, failed.frame_join->frames};
  const auto working = std::get<FramedValueProgram>(BuildFramedValues(input));
  const auto& graph = working.Graph();
  test::Check(graph.phases[handler.value].phase == ExceptionPhase::kCatch &&
      graph.phases[handler.value].input == handler && working.Frames() == failed.frame_join->frames);
  const FramedValueInput stale{wrong, ssa, facts, frame_layout, failed.frame_join->frames};
  test::Check(std::get<ValueImportFailure>(BuildFramedValues(stale)).kind ==
      ValueImportError::kInputMismatch);
  // The same input object can change between standalone calls. Its old
  // reachability and environment proof must not survive the call boundary.
  wrong = flow;
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, stale)));
  const auto first = graph.ops.front().block.value;
  const auto later = graph.ops[1].block.value;
  test::Check(graph.phases[first].reachability == PhaseReachability::kReachable &&
              graph.phases[later].reachability == PhaseReachability::kReachable);
  wrong.nodes[first].instruction = wrong.nodes[later].instruction;
  test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(graph, stale)));
  // An invalid operation order must not hide a malformed operand. Operand
  // admission has diagnostic priority even when assembly fails earlier.
  auto& bad = wrong.instructions[wrong.nodes[later].instruction.value];
  bad.operation = NoOperation{};
  bad.effects.normal_registers.read_count = UINT8_MAX;
  const auto rejected = std::get<ValueImportFailure>(BuildFramedValues(stale));
  test::Check(rejected.kind == ValueImportError::kOperandMismatch && rejected.pc == bad.pc);
  wrong = flow;
  test::Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, stale)));
  if (!handler_loop) {
    std::array<EnvironmentFrameEdge, 2> alternatives{
        std::get<EnvironmentFrameEdge>(inputs[0].edge),
        std::get<EnvironmentFrameEdge>(inputs[1].edge)};
    std::ranges::sort(alternatives);
    const auto bind = [&](auto arrivals) { return ExceptionBindingView::Build(flow, frames, arrivals); };
    const auto selected = bind(std::span(alternatives).last(1));
    const auto& source_bindings = std::get<ExceptionBindingView>(selected);
    test::Check(source_bindings.CaptureAncestry() == EnvironmentCaptureAncestry::kPreserveChain);
    test::Check(source_bindings.Before()[handler.value] == EnvironmentRef{EnvironmentId{1}});
    test::Check(source_bindings.Bindings().size() == 2 && source_bindings.Allocations().size() == 2);
    for (const auto& binding : source_bindings.Bindings()) {
      test::Check(binding.binding.environment == EnvironmentRef{EnvironmentId{0}});
      const auto& site = graph.phases[binding.instruction];
      test::Check(site.phase == ExceptionPhase::kBefore && site.input.value == binding.instruction);
    }
    const auto other = bind(std::span(alternatives).first(1));
    const auto& other_bindings = std::get<ExceptionBindingView>(other);
    test::Check(other_bindings.CaptureAncestry() == EnvironmentCaptureAncestry::kPreserveChain);
    test::Check(other_bindings.Bindings()[0].binding.environment ==
        EnvironmentRef{CapturedDepth{0}});
    test::Check(std::get<EnvironmentFlowFailure>(bind(alternatives)).kind == EnvironmentFlowError::kInvalidGraph);
    auto duplicate = alternatives;
    duplicate[1] = duplicate[0];
    test::Check(std::get<EnvironmentFlowFailure>(bind(duplicate)).kind == EnvironmentFlowError::kInvalidGraph);
    auto wrong_kind = alternatives[1];
    wrong_kind.kind = ExceptionArcKind::kNormal;
    test::Check(std::get<EnvironmentFlowFailure>(bind(std::span(&wrong_kind, 1))).kind ==
        EnvironmentFlowError::kInvalidGraph);
    auto draft_graph = graph;
    auto demand = std::make_shared<EnvironmentDemand>();
    demand->alternative_arrivals.resize(graph.phases.size());
    const auto& alternative = alternatives.back();
    demand->alternative_arrivals[alternative.source.value] = std::uint8_t{1} << alternative.ordinal;
    draft_graph.environment_demand = demand;
    const auto lexical = std::get<ValueEnvironments>(BuildPhasedValueEnvironments(draft_graph));
    test::Check(lexical.flow.bindings.size() == source_bindings.Bindings().size());
    for (std::size_t i = 0; i < lexical.flow.bindings.size(); ++i) {
      const auto& site = lexical.flow.bindings[i];
      const auto& raw = source_bindings.Bindings()[i];
      test::Check(draft_graph.phases[raw.instruction].operation == OpId{site.instruction});
      test::Check(site.binding.environment == raw.binding.environment &&
          site.binding.slot.value == raw.binding.slot.value);
    }
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedValueEnvironments(draft_graph, lexical)));
    demand->alternative_arrivals[alternative.source.value] = 0;
    test::Check(std::holds_alternative<ValueEnvironmentError>(VerifyPhasedValueEnvironments(draft_graph, lexical)));
    demand->alternative_arrivals[alternative.source.value] = std::uint8_t{1} <<
        graph.blocks[alternative.source.value].edge_count;
    test::Check(std::get<ValueEnvironmentError>(BuildPhasedValueEnvironments(draft_graph)) ==
        ValueEnvironmentError::kOrigin);
    // Both original catch edges still appear in the working graph. A binding
    // candidate does not upgrade even the read at the same original phase.
    for (const auto& edge : alternatives) {
      const auto& block = graph.blocks[edge.source.value];
      const auto& arc = graph.edges[block.first_edge.value + edge.ordinal];
      test::Check(arc.kind == FlowEdgeKind::kException && arc.target.value == handler.value);
    }
    const auto& access = working.Frames()->Observations().front();
    const auto operation = *graph.phases[access.phase.value].operation;
    test::Check(graph.ops[operation.value].block == WorkBlockId{access.phase.value} &&
        std::holds_alternative<ValueLexicalLoad>(graph.ops[operation.value].operation));
    test::Check(graph.values[graph.ops[operation.value].result->value].domain == ValueKinds::Unknown());
    test::Check(working.SlotWrites().uses.empty());
  }
}

void CheckFrameAncestorIndex(std::uint16_t count) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto wide = static_cast<std::uint16_t>(Op::kWIDE_LDLEXVAR_PREF_IMM16_IMM16);
  std::vector<std::uint8_t> bytes;
  for (std::uint16_t i = 0; i < count; ++i)
    bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  const auto depth = static_cast<std::uint16_t>(count - 1);
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(wide), static_cast<std::uint8_t>(wide >> 8),
      static_cast<std::uint8_t>(depth), static_cast<std::uint8_t>(depth >> 8), 0, 0});
  for (std::uint16_t i = 0; i < count; ++i) bytes.push_back(byte(Op::kPOPLEXENV));
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  const auto body = test::Body(bytes);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto observations = frames.Observations();
  test::Check(observations.size() == 2);
  const auto outer = *frames.After({1});
  const auto entry = *frames.Before({0});
  test::Check(observations[0].ancestor == EnvironmentFrameAncestor{outer, {}});
  test::Check(observations[1].ancestor == EnvironmentFrameAncestor{entry, {}});
  const auto last = *frames.Before(observations[0].phase);
  test::Check(std::get<EnvironmentFrameAncestor>(frames.ResolveCell({last, {}}, {count}, {0})) ==
      EnvironmentFrameAncestor{entry, {}});
  test::Check(std::get<EnvironmentFrameError>(frames.ResolveCell({last, {}}, {depth}, {1})) ==
      EnvironmentFrameError::kBinding);
}

void CheckEnvironmentLayoutProjection(std::size_t padding, bool accumulator_live = false,
                                      bool observer = false, bool outer_popped = false,
                                      bool independent = false) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto local = byte(Op::kNEWLEXENV_IMM8);
  const auto load = byte(Op::kLDA_V8);
  const auto store = byte(Op::kSTLEXVAR_IMM4_IMM4);
  const auto pop = byte(Op::kPOPLEXENV);
  constexpr std::uint8_t kParameter = 3;
  std::vector<std::uint8_t> bytes;
  if (independent)
    bytes = {load, kParameter, byte(Op::kJEQZ_IMM8), 5, local, 1, byte(Op::kRETURNUNDEFINED)};
  const auto outer = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {local, 1});
  if (accumulator_live) bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 0});
  const auto outer_store = static_cast<std::uint32_t>(bytes.size() + 2);
  bytes.insert(bytes.end(), {load, kParameter, store, 0, local, 1, load, kParameter, store, 0});
  bytes.insert(bytes.end(), padding, byte(Op::kNOP));
  if (observer) bytes.push_back(byte(Op::kDEBUGGER));
  const auto creation = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0});
  const auto external_read = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 2, pop});
  if (outer_popped) bytes.push_back(pop);
  bytes.push_back(byte(Op::kRETURN));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto nominal = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase kind) {
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n)
      if (flow.nodes[n].phase == kind && flow.instructions[flow.nodes[n].instruction.value].pc.value == pc)
        return ExceptionNodeId{n};
    std::abort();
  };
  const EnvironmentLayoutBindings view{nominal.environments, nominal.before, nominal.allocations};
  const CapturedSlot cells[]{{{0}, {0}}, {{2}, {0}}};
  const auto created = phase(creation, ExceptionPhase::kBefore);
  const EnvironmentCreationCaptures captures[]{{created, cells}};
  const auto project = [&](EnvironmentRenewalResources resources) {
    return ProjectEnvironmentLayout(flow, frames, ssa, view, captures, resources);
  };
  const auto checked = project(EnvironmentRenewalResources::kExcluded);
  if (observer) {
    test::Check(std::get<EnvironmentFrameError>(checked) == EnvironmentFrameError::kCorrespondence);
    return;
  }
  const auto& proof = std::get<EnvironmentLayoutProjection>(checked);
  if (accumulator_live || outer_popped) {
    test::Check(proof.erased_allocations.empty());
    return;
  }
  const auto allocate_outer = phase(outer, ExceptionPhase::kCommit);
  auto erased = proof.erased_allocations;
  std::ranges::sort(erased);
  test::Check(erased == (independent ? std::vector{phase(4, ExceptionPhase::kCommit), allocate_outer}
                                    : std::vector{allocate_outer}));
  test::Check(proof.erased_stores == std::vector{phase(outer_store, ExceptionPhase::kBefore)});
  test::Check(proof.lexical_depths.size() == 1 && proof.lexical_depths[0].projected == CapturedDepth{1} &&
      proof.lexical_depths[0].phase == phase(external_read, ExceptionPhase::kBefore));
  test::Check(proof.capture_depths.size() == 1 && proof.capture_depths[0].phase == created &&
      proof.capture_depths[0].original.depth == CapturedDepth{2} && proof.capture_depths[0].projected == CapturedDepth{1});
  test::Check(proof.unresolved_pops.empty());
  const EnvironmentCreationCaptures preserves_chain[]{
      {created, cells, EnvironmentCaptureAncestry::kPreserveChain}};
  const auto preserved = ProjectEnvironmentLayout(flow, frames, ssa, view, preserves_chain,
      EnvironmentRenewalResources::kExcluded);
  const auto& retained = std::get<EnvironmentLayoutProjection>(preserved);
  test::Check(retained.erased_allocations == (independent
      ? std::vector{phase(4, ExceptionPhase::kCommit)} : std::vector<ExceptionNodeId>{}));
  test::Check(retained.erased_stores.empty() && retained.lexical_depths.empty() &&
      retained.capture_depths.empty() && retained.unresolved_pops.empty());
  test::Check(std::get<EnvironmentLayoutProjection>(project(EnvironmentRenewalResources::kObservable)).erased_allocations.empty());
  test::Check(std::get<EnvironmentFrameError>(ProjectEnvironmentLayout(flow, frames, ssa, view, {},
      EnvironmentRenewalResources::kExcluded)) == EnvironmentFrameError::kBinding);
  const CapturedSlot observes_outer[]{{{0}, {0}}, {{1}, {0}}};
  const EnvironmentCreationCaptures keeps_outer[]{{created, observes_outer}};
  test::Check(std::get<EnvironmentLayoutProjection>(ProjectEnvironmentLayout(flow, frames, ssa, view,
      keeps_outer, EnvironmentRenewalResources::kExcluded)).erased_allocations == retained.erased_allocations);
  auto wrong_before = nominal.before;
  wrong_before[phase(external_read, ExceptionPhase::kBefore).value] = CapturedDepth{};
  const EnvironmentLayoutBindings wrong{nominal.environments, wrong_before, nominal.allocations};
  test::Check(std::get<EnvironmentFrameError>(ProjectEnvironmentLayout(flow, frames, ssa, wrong,
      captures, EnvironmentRenewalResources::kExcluded)) == EnvironmentFrameError::kCorrespondence);
}

std::uint64_t CheckSendableClassAncestry(std::size_t count) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto load = static_cast<std::uint16_t>(Op::kCALLRUNTIME_LDSENDABLECLASS_PREF_IMM16);
  const auto allocation = byte(Op::kNEWLEXENV_IMM8);
  constexpr std::uint8_t kArgument = 3;
  // The early return needs no lexical frame. On the other arm, the class
  // getter steps through two frames whose slots are otherwise unused.
  std::vector<std::uint8_t> bytes{byte(Op::kLDA_V8), kArgument, byte(Op::kJEQZ_IMM8), 5,
      allocation, 1, byte(Op::kRETURNUNDEFINED), allocation, 1, allocation, 1};
  for (std::size_t i = 0; i < count; ++i)
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(load), static_cast<std::uint8_t>(load >> 8), 2, 0});
  bytes.push_back(byte(Op::kRETURN));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto nominal = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const EnvironmentLayoutBindings view{nominal.environments, nominal.before, nominal.allocations};
  const auto projected = ProjectEnvironmentLayout(flow, frames, ssa, view, {},
      EnvironmentRenewalResources::kExcluded);
  test::Check(std::holds_alternative<EnvironmentLayoutProjection>(projected));
  const auto& proof = std::get<EnvironmentLayoutProjection>(projected);
  test::Check(proof.erased_allocations.size() == 1 && proof.lexical_depths.empty());
  const auto& removed = flow.nodes[proof.erased_allocations[0].value];
  test::Check(flow.instructions[removed.instruction.value].pc == abc::CodeOffset{4});
  test::Check(frames.Observations().size() == count);
  for (const auto& observation : frames.Observations()) {
    test::Check(std::get<SendableClassLoad>(observation.operation).depth == LexicalDepth{2});
    test::Check(observation.ancestor.depth == CapturedDepth{} &&
        std::holds_alternative<EnvironmentFrameEntry>(frames.Definition(observation.ancestor.frame)));
  }
  auto changed = flow;
  const auto first = frames.Observations().front().phase;
  std::get<SendableClassLoad>(changed.instructions[flow.nodes[first.value].instruction.value].operation).depth = {1};
  test::Check(std::get<EnvironmentFrameError>(frames.Verify(changed)) == EnvironmentFrameError::kCorrespondence);
  return flow.nodes.size();
}

enum class FrameObserver { kClosureCreation, kSendableClass };
std::uint64_t CheckSharedObserverAncestry(
    std::size_t count, bool pop_before_observation, FrameObserver observer) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto allocation = byte(Op::kNEWLEXENV_IMM8);
  constexpr std::uint8_t kArgument = 3;
  // An independent early exit and two incoming frames sharing one parent.
  std::vector<std::uint8_t> bytes{byte(Op::kLDA_V8), kArgument, byte(Op::kJEQZ_IMM8), 5,
      allocation, 1, byte(Op::kRETURNUNDEFINED), allocation, 1,
      byte(Op::kLDA_V8), kArgument, byte(Op::kJEQZ_IMM8), 6,
      allocation, 1, byte(Op::kJMP_IMM8), 4, allocation, 2};
  if (pop_before_observation) bytes.push_back(byte(Op::kPOPLEXENV));
  for (std::size_t i = 0; i < count; ++i) {
    if (observer == FrameObserver::kClosureCreation) {
      bytes.insert(bytes.end(), {byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0});
    } else {
      constexpr auto load = static_cast<std::uint16_t>(Op::kCALLRUNTIME_LDSENDABLECLASS_PREF_IMM16);
      const auto depth = static_cast<std::uint8_t>(pop_before_observation ? 1 : 2);
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(load), static_cast<std::uint8_t>(load >> 8), depth, 0});
    }
  }
  bytes.push_back(byte(Op::kRETURN));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  std::vector<EnvironmentDefinition> definitions;
  std::vector<EnvironmentAllocation> allocations;
  std::vector<std::optional<EnvironmentRef>> before(flow.nodes.size());
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    if (node.phase != ExceptionPhase::kCommit) continue;
    const auto& instruction = flow.instructions[node.instruction.value];
    if (const auto* push = std::get_if<PushEnvironment>(&instruction.operation)) {
      const EnvironmentRef parent = instruction.pc.value <= 7
          ? EnvironmentRef{CapturedDepth{}} : EnvironmentRef{EnvironmentId{1}};
      allocations.push_back({n, {static_cast<std::uint32_t>(definitions.size())}});
      definitions.push_back({parent, *push});
    }
  }
  const auto environments = std::get<EnvironmentIndex>(EnvironmentIndex::Build(definitions));
  const EnvironmentLayoutBindings view{environments, before, allocations};
  std::vector<EnvironmentCreationCaptures> captures;
  std::vector<EnvironmentFrameAncestor> class_reads;
  for (const auto& observation : frames.Observations()) {
    if (observer == FrameObserver::kClosureCreation)
      captures.push_back({observation.phase, {}, EnvironmentCaptureAncestry::kPreserveChain});
    else {
      test::Check(std::holds_alternative<SendableClassLoad>(observation.operation));
      class_reads.push_back(observation.ancestor);
    }
  }
  if (!class_reads.empty()) {
    test::Check(std::holds_alternative<std::uint64_t>(frames.VerifyEntryAncestors(class_reads, {})));
    test::Check(std::get<EnvironmentFrameError>(frames.VerifyEntryAncestors(class_reads, {1})) ==
        EnvironmentFrameError::kBinding);
    for (auto& selection : class_reads) ++selection.depth.value;
    test::Check(std::holds_alternative<std::uint64_t>(frames.VerifyEntryAncestors(class_reads, {1})));
  }
  test::Check(frames.Observations().size() == count && allocations.size() == 4);
  const auto projected = ProjectEnvironmentLayout(flow, frames, ssa, view, captures,
      EnvironmentRenewalResources::kExcluded);
  const auto& proof = std::get<EnvironmentLayoutProjection>(projected);
  test::Check(proof.erased_allocations == std::vector{ExceptionNodeId{allocations[0].instruction}});
  test::Check(proof.unresolved_pops.empty());
  return flow.nodes.size();
}

std::vector<std::uint32_t> UnresolvedProjectedPopOffsets(const abc::MethodBody& body) {
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  // The fixture's two arms have independent local scopes and its only cell
  // accesses address the entry frame before any loop pop.
  std::vector<EnvironmentDefinition> definitions;
  std::vector<EnvironmentAllocation> allocations;
  std::vector<std::optional<EnvironmentRef>> before(flow.nodes.size());
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& phase = flow.nodes[n];
    const auto& op = flow.instructions[phase.instruction.value].operation;
    if (phase.phase == ExceptionPhase::kBefore && std::holds_alternative<LexicalLoad>(op)) before[n] = CapturedDepth{};
    if (phase.phase != ExceptionPhase::kCommit) continue;
    if (const auto* push = std::get_if<PushEnvironment>(&op)) {
      allocations.push_back({n, {static_cast<std::uint32_t>(definitions.size())}});
      definitions.push_back({CapturedDepth{}, *push});
    }
  }
  const auto environments = std::get<EnvironmentIndex>(EnvironmentIndex::Build(definitions));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const EnvironmentLayoutBindings view{environments, before, allocations};
  const auto projected = ProjectEnvironmentLayout(flow, frames, ssa, view, {},
      EnvironmentRenewalResources::kExcluded);
  const auto& proof = std::get<EnvironmentLayoutProjection>(projected);
  test::Check(proof.erased_allocations.size() == 1);
  std::vector<std::uint32_t> unresolved;
  for (const auto phase : proof.unresolved_pops)
    unresolved.push_back(flow.instructions[flow.nodes[phase.value].instruction.value].pc.value);
  return unresolved;
}

void CheckProjectedCallerPops(bool bypass_access) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kCondition = 3;
  // The first arm has an erasable allocation. The other arm pops caller
  // frames, whose existence is proved only after a successful depth-1 load.
  const auto body = test::Body({byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 5,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kRETURNUNDEFINED),
      bypass_access ? byte(Op::kJEQZ_IMM8) : byte(Op::kNOP),
      bypass_access ? std::uint8_t{4} : byte(Op::kNOP),
      byte(Op::kLDLEXVAR_IMM4_IMM4), 1, byte(Op::kPOPLEXENV), byte(Op::kPOPLEXENV),
      byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
  test::Check(UnresolvedProjectedPopOffsets(body) ==
      (bypass_access ? std::vector{11U, 12U, 13U} : std::vector{13U}));
}

void CheckProjectedLoopPops(bool decreases) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kCondition = 3;
  const auto body = test::Body({byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 5,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kRETURNUNDEFINED),
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 7,
      decreases ? byte(Op::kPOPLEXENV) : byte(Op::kNEWLEXENV_IMM8),
      decreases ? byte(Op::kNOP) : std::uint8_t{1},
      decreases ? byte(Op::kNOP) : byte(Op::kPOPLEXENV),
      byte(Op::kJMP_IMM8), static_cast<std::uint8_t>(-7),
      byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
  test::Check(UnresolvedProjectedPopOffsets(body) ==
      (decreases ? std::vector{13U, 18U} : std::vector<std::uint32_t>{}));
}

void CheckManyBindingArrivals(std::uint32_t count, bool reenter = false) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
  const auto protected_start = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  const auto allocation = bytes.size();
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  const auto inner_start = static_cast<std::uint32_t>(bytes.size());
  for (std::uint32_t i = 0; i < count; ++i)
    bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  bytes.push_back(byte(Op::kRETURNUNDEFINED));
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0});
  if (reenter) {
    const auto delta = static_cast<std::uint16_t>(static_cast<std::int64_t>(allocation) - bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), static_cast<std::uint8_t>(delta), static_cast<std::uint8_t>(delta >> 8)});
  } else bytes.push_back(byte(Op::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {protected_start};
  region.length = catch_pc - protected_start;
  region.handler_count = 1;
  abc::CatchHandler handler;
  handler.offset = {catch_pc};
  handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc;
  body.tries.push_back(region);
  body.handlers.push_back(handler);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  std::vector<EnvironmentFrameEdge> alternatives;
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    const auto pc = flow.instructions[node.instruction.value].pc.value;
    if (pc < inner_start || pc >= catch_pc) continue;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      const auto& arc = node.successors[e];
      if (arc.kind == ExceptionArcKind::kException) alternatives.push_back({{n}, e, arc.kind});
    }
  }
  test::Check(alternatives.size() == count);
  const auto built = ExceptionBindingView::Build(flow, frames, alternatives);
  const auto& view = std::get<ExceptionBindingView>(built);
  test::Check(view.Bindings().size() == 1 && view.Bindings()[0].binding.environment ==
      EnvironmentRef{EnvironmentId{0}});
  if (reenter) {
    const auto replay = AnalyzeEnvironmentBindingTransitions(flow, view, alternatives, {});
    const auto& checked = std::get<EnvironmentBindingTransitions>(replay);
    test::Check(checked.later_allocations == std::vector<std::uint8_t>{0, 1});
    return;
  }
  const auto first = alternatives.front();
  const auto handler_phase = flow.nodes[first.source.value].successors[first.ordinal].target;
  const auto grouped = frames.NestedExceptionArrivals(flow, handler_phase);
  const auto& partition = std::get<EnvironmentFramePartition>(grouped);
  test::Check(partition.nested == alternatives);
  const ExceptionNodeId reads[]{ExceptionNodeId{view.Bindings().front().instruction}};
  const auto replay = AnalyzeEnvironmentBindingTransitions(flow, view, partition.nested, reads);
  const auto& checked = std::get<EnvironmentBindingTransitions>(replay);
  test::Check(checked.initial_allocations == std::vector<std::uint8_t>{1, 0});
  test::Check(checked.later_allocations == std::vector<std::uint8_t>{0, 0});
  test::Check(checked.sites.size() == 1 && checked.sites[0].before == EnvironmentRef{EnvironmentId{0}} &&
      checked.sites[0].after == EnvironmentRef{EnvironmentId{1}});
  auto redirected = flow;
  redirected.nodes[first.source.value].successors[first.ordinal].target = first.source;
  test::Check(std::get<EnvironmentFrameError>(frames.NestedExceptionArrivals(redirected, handler_phase)) ==
      EnvironmentFrameError::kCorrespondence);
  alternatives.pop_back();
  test::Check(std::get<EnvironmentFlowFailure>(ExceptionBindingView::Build(
      flow, frames, alternatives)).kind == EnvironmentFlowError::kAmbiguousJoin);
}

enum class LoopFrames { kBalanced, kRetainedInner, kReplacedOuter };

std::uint64_t CheckLoopFramePartition(std::uint32_t calls, LoopFrames variant) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  // The backedge pops the loop-local frame. Its incoming frame value still
  // needs a phi, whose shallow input comes from the invocation allocation.
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 2};
  const auto first_call = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  const auto loop = static_cast<std::uint32_t>(bytes.size());
  for (std::uint32_t i = 0; i < calls; ++i)
    bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  const auto deep_call = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  const auto protected_end = static_cast<std::uint32_t>(bytes.size());
  bytes.push_back(byte(variant == LoopFrames::kRetainedInner ? Op::kNOP : Op::kPOPLEXENV));
  if (variant == LoopFrames::kReplacedOuter)
    bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kNEWLEXENV_IMM8), 2});
  const auto backedge = static_cast<std::uint16_t>(loop - bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), static_cast<std::uint8_t>(backedge),
      static_cast<std::uint8_t>(backedge >> 8)});
  const auto handler = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0x10, byte(Op::kRETURN)});
  auto body = test::Body(bytes);
  body.tries = {{{first_call}, protected_end - first_call, 0, 1}};
  body.handlers = {{std::nullopt, {handler}, 3}};
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  EnvironmentFrameEdge alternate{};
  std::optional<ExceptionNodeId> entry;
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    if (flow.instructions[node.instruction.value].pc.value != deep_call) continue;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      const auto& arc = node.successors[e];
      if (arc.kind != ExceptionArcKind::kException) continue;
      alternate = {{n}, e, arc.kind};
      entry = arc.target;
    }
  }
  test::Check(entry.has_value());
  const auto grouped = frames.NestedExceptionArrivals(flow, *entry);
  if (variant == LoopFrames::kRetainedInner) {
    test::Check(std::get<EnvironmentFrameError>(grouped) == EnvironmentFrameError::kCorrespondence);
    return 0;
  }
  const auto* partition = std::get_if<EnvironmentFramePartition>(&grouped);
  test::Check(partition && partition->nested == std::vector{alternate});
  const auto view = ExceptionBindingView::Build(flow, frames, partition->nested);
  if (variant == LoopFrames::kReplacedOuter) {
    // Equal slot capacities and equal depths at the backedge do not make
    // a new allocation the same declaration as the original frame.
    const auto* error = std::get_if<EnvironmentFlowFailure>(&view);
    test::Check(error && error->kind == EnvironmentFlowError::kAmbiguousJoin);
    return flow.nodes.size();
  }
  const auto& binding = std::get<ExceptionBindingView>(view);
  const std::array reads{frames.Observations().back().phase};
  const auto replay = AnalyzeEnvironmentBindingTransitions(flow, binding, partition->nested, reads);
  const auto& site = std::get<EnvironmentBindingTransitions>(replay).sites.front();
  test::Check(site.before == EnvironmentRef{EnvironmentId{0}} &&
      site.after == EnvironmentRef{EnvironmentId{1}});
  return flow.nodes.size();
}

void CheckPoppedRethrowRepresentative() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto kPrefix = static_cast<std::uint8_t>(kThrow);
  constexpr auto kExtension = static_cast<std::uint8_t>(kThrow >> 8);
  constexpr abc::CodeOffset kAllocation{2}, kProtectedStart{4}, kShallowThrow{15};
  constexpr abc::CodeOffset kFirstCatch{17}, kSecondCatch{24};
  auto body = test::Body({byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), 3, byte(Op::kJEQZ_IMM8), 6,
      byte(Op::kLDA_V8), 3, kPrefix, kExtension,
      byte(Op::kPOPLEXENV), byte(Op::kLDA_V8), 3, kPrefix, kExtension,
      byte(Op::kSTA_V8), 0, byte(Op::kPOPLEXENV), byte(Op::kLDA_V8), 0, kPrefix, kExtension,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  body.tries = {{kAllocation, 2, 0, 1},
                {kProtectedStart, kFirstCatch.value - kProtectedStart.value, 1, 1},
                {kFirstCatch, kSecondCatch.value - kFirstCatch.value, 2, 1}};
  body.handlers = {{std::nullopt, kSecondCatch, 3},
                   {std::nullopt, kFirstCatch, 7},
                   {std::nullopt, kSecondCatch, 3}};
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto phase = [&](abc::CodeOffset pc, ExceptionPhase kind) {
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
      const auto& node = flow.nodes[i];
      if (node.phase == kind && flow.instructions[node.instruction.value].pc == pc)
        return ExceptionNodeId{i};
    }
    std::abort();
  };
  const auto join = phase(kFirstCatch, ExceptionPhase::kCatch);
  const auto partition = std::get<EnvironmentFramePartition>(frames.NestedExceptionArrivals(flow, join));
  test::Check(partition.nested.size() == 1);
  const auto shallow = phase(kShallowThrow, ExceptionPhase::kBefore);
  const auto inputs = frames.Inputs(*frames.Before(join));
  const auto alternatives = std::ranges::find_if(inputs,
      [&](const auto& input) { return std::get<EnvironmentFrameEdge>(input.edge).source == shallow; });
  test::Check(alternatives != inputs.end());
  const std::array edges{std::get<EnvironmentFrameEdge>(alternatives->edge)};
  // Both entries to the second catch select the outer allocation only with
  // the deeper representative. The shallower route still selects the caller.
  const auto initial = ExceptionBindingView::Build(flow, frames, partition.nested);
  const auto& refusal = std::get<EnvironmentFlowFailure>(initial);
  test::Check(refusal.kind == EnvironmentFlowError::kAmbiguousJoin && refusal.offset == kSecondCatch);
  const auto representative = ExceptionBindingView::Build(flow, frames, edges);
  const auto& binding = std::get<ExceptionBindingView>(representative);
  const std::array reads{phase(kSecondCatch, ExceptionPhase::kBefore)};
  const auto replay = AnalyzeEnvironmentBindingTransitions(flow, binding, edges, reads);
  const auto& observation = std::get<EnvironmentBindingTransitions>(replay).sites.front();
  test::Check(observation.before == EnvironmentRef{EnvironmentId{0}} &&
      observation.after == EnvironmentRef{CapturedDepth{0}});


  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto unresolved = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded);
  test::Check(std::get<EnvironmentRenewalFailure>(unresolved).kind == EnvironmentRenewalError::kException);
  // This fixture has no renewed allocation. The valid declaration view
  // gets through the frame join and must still reject the missing renewal.
  const auto projected = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded, {}, edges);
  test::Check(std::get<EnvironmentRenewalFailure>(projected).kind == EnvironmentRenewalError::kSourceScope);
  const std::array duplicate{edges.front(), edges.front()};
  const auto invalid = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded, {}, duplicate);
  test::Check(std::get<EnvironmentRenewalFailure>(invalid).kind == EnvironmentRenewalError::kInput);
}

void CheckRethrownFrameSelection(std::uint8_t inner_slots) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kArgument = 3;
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto kPrefix = static_cast<std::uint8_t>(kThrow);
  constexpr auto kExtension = static_cast<std::uint8_t>(kThrow >> 8);
  constexpr abc::CodeOffset kProtectedStart{2}, kDeepThrow{10}, kShallowThrow{14};
  constexpr abc::CodeOffset kRethrow{16}, kRead{18};
  constexpr std::uint8_t kOuterSlots = 2;
  // The first handler only rethrows. The outer handler sees the same physical
  // frame as the original throw. Slot 1 is valid on either arrival only if
  // the inner frame has it, and still identifies different bindings if it does.
  auto body = test::Body({byte(Op::kNEWLEXENV_IMM8), kOuterSlots,
      byte(Op::kLDA_V8), kArgument, byte(Op::kJEQZ_IMM8), 8,
      byte(Op::kNEWLEXENV_IMM8), inner_slots, byte(Op::kLDA_V8), kArgument,
      kPrefix, kExtension, byte(Op::kLDA_V8), kArgument, kPrefix, kExtension,
      kPrefix, kExtension, byte(Op::kLDLEXVAR_IMM4_IMM4), 0x10, byte(Op::kRETURN)});
  body.tries = {{kProtectedStart, kRethrow.value - kProtectedStart.value, 0, 1},
                {kRethrow, kRead.value - kRethrow.value, 1, 1}};
  body.handlers = {{std::nullopt, kRethrow, 2}, {std::nullopt, kRead, 3}};
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto renewed = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded);
  const auto& failure = std::get<EnvironmentRenewalFailure>(renewed);
  test::Check(failure.kind == EnvironmentRenewalError::kException && failure.pc == kRethrow &&
      failure.frame_join && failure.frame_join->frames);
  const auto& join = *failure.frame_join;
  const auto& frames = *join.frames;
  const auto find_phase = [&](abc::CodeOffset pc, ExceptionPhase phase) {
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i)
      if (flow.nodes[i].phase == phase && flow.instructions[flow.nodes[i].instruction.value].pc == pc)
        return ExceptionNodeId{i};
    std::abort();
  };
  const auto pair = std::get<EnvironmentFramePartition>(frames.NestedExceptionArrivals(flow, join.phase));
  test::Check(pair.nested.size() == 1);
  const auto deep = pair.nested.front().source;
  const auto shallow = find_phase(kShallowThrow, ExceptionPhase::kBefore);
  test::Check(flow.instructions[flow.nodes[deep.value].instruction.value].pc == kDeepThrow &&
      frames.Before(deep) != frames.Before(shallow));
  const auto representative = ExceptionBindingView::Build(flow, frames, pair.nested);
  const auto& bindings = std::get<ExceptionBindingView>(representative);
  const ExceptionNodeId reads[]{find_phase(kRead, ExceptionPhase::kBefore)};
  const auto replay = AnalyzeEnvironmentBindingTransitions(flow, bindings, pair.nested, reads);
  const auto& sites = std::get<EnvironmentBindingTransitions>(replay).sites;
  test::Check(sites.size() == 1 && sites.front().before && sites.front().after &&
      sites.front().before != sites.front().after);
  const auto& observation = frames.Observations().front();
  const auto address = std::get<EnvironmentFrameCellAccess>(observation.operation).address;
  test::Check(observation.phase == reads[0] && address.depth.value == 0 && address.slot.value == 1);
  const auto ordinary = bindings.Environments().Resolve(*sites.front().before, address);
  const auto nested = bindings.Environments().Resolve(*sites.front().after, address);
  test::Check(std::holds_alternative<LexicalBinding>(ordinary));
  if (inner_slots < kOuterSlots) {
    test::Check(std::get<EnvironmentError>(nested) == EnvironmentError::kSlotRange);
  } else {
    test::Check(std::get<LexicalBinding>(ordinary).environment != std::get<LexicalBinding>(nested).environment);
  }
}

void CheckCaptureRouteCycle(std::size_t padding, int delta) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kArgument = 3;
  const auto nop = byte(Op::kNOP);
  const auto push = byte(Op::kNEWLEXENV_IMM8);
  const auto pop = byte(Op::kPOPLEXENV);
  std::vector<std::uint8_t> bytes{byte(Op::kLDA_V8), kArgument, byte(Op::kJEQZ_IMM8), 7,
      delta < 0 ? nop : push, delta < 0 ? nop : std::uint8_t{1},
      delta > 0 ? nop : pop, byte(Op::kJMP_IMM8), static_cast<std::uint8_t>(-7)};
  bytes.insert(bytes.end(), padding, nop);
  const auto read_pc = bytes.size();
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto phase = std::ranges::find_if(flow.nodes, [&](const auto& node) {
    return node.phase == ExceptionPhase::kBefore && flow.instructions[node.instruction.value].pc.value == read_pc;
  });
  test::Check(phase != flow.nodes.end());
  const BoundLexicalSite bindings[]{{static_cast<std::uint32_t>(phase - flow.nodes.begin()),
                                    {CapturedDepth{}, {0}}}};
  const auto checked = AnalyzeEnvironmentCaptureRoutes(flow, bindings);
  const auto& proof = std::get<EnvironmentCaptureRoutes>(checked);
  test::Check(proof.ancestry == (delta == 0 ? EnvironmentCaptureAncestry::kRebaseCells
                                         : EnvironmentCaptureAncestry::kPreserveChain));
  const auto arrivals = ProposeEnvironmentFrameArrivals(flow);
  if (delta != 0) {
    test::Check(std::get<EnvironmentFrameError>(arrivals) == EnvironmentFrameError::kCorrespondence);
    return;
  }
  test::Check(std::get<RepresentativeFrameArrivals>(arrivals).alternatives.empty());
}

void CheckCapturePastEntry() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto body = test::Body({byte(Op::kPOPLEXENV), byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto phase = std::ranges::find_if(flow.nodes, [&](const auto& node) {
    return node.phase == ExceptionPhase::kBefore && flow.instructions[node.instruction.value].pc.value == 1;
  });
  test::Check(phase != flow.nodes.end());
  BoundLexicalSite binding{static_cast<std::uint32_t>(phase - flow.nodes.begin()), {CapturedDepth{1}, {0}}};
  const auto check = [&] {
    return std::get<EnvironmentCaptureRoutes>(AnalyzeEnvironmentCaptureRoutes(flow, std::span(&binding, 1))).ancestry;
  };
  test::Check(check() == EnvironmentCaptureAncestry::kRebaseCells);
  binding.binding.environment = CapturedDepth{0};
  test::Check(check() == EnvironmentCaptureAncestry::kPreserveChain);
}

void CheckCaptureAfterReplacingEntry() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto body = test::Body({byte(Op::kPOPLEXENV), byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kLDLEXVAR_IMM4_IMM4), 1, byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto observations = frames.Observations();
  test::Check(observations.size() == 2);
  BoundLexicalSite bindings[]{{observations[0].phase.value, {EnvironmentId{0}, {0}}},
                            {observations[1].phase.value, {CapturedDepth{1}, {0}}}};
  const auto check = [&] {
    return std::get<EnvironmentCaptureRoutes>(AnalyzeEnvironmentCaptureRoutes(flow, bindings)).ancestry;
  };
  test::Check(check() == EnvironmentCaptureAncestry::kRebaseCells);
  bindings[0].binding.environment = CapturedDepth{0};
  test::Check(check() == EnvironmentCaptureAncestry::kPreserveChain);
}

std::uint64_t CheckCaptureTransition(std::size_t padding, bool pop = true) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes(padding, byte(Op::kNOP));
  const auto read = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0});
  const auto gate = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
  const auto call = static_cast<std::uint32_t>(bytes.size());
  constexpr std::uint32_t kCallBytes = 2;
  bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED)});
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  if (!pop) bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  bytes.push_back(byte(Op::kPOPLEXENV));
  const auto back = static_cast<std::uint16_t>(0 - bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), static_cast<std::uint8_t>(back),
      static_cast<std::uint8_t>(back >> 8)});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {call};
  region.length = 2 * kCallBytes;
  region.handler_count = 1;
  abc::CatchHandler handler;
  handler.offset = {catch_pc};
  handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc;
  body.tries.push_back(region);
  body.handlers.push_back(handler);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase kind) {
    const auto found = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == kind && flow.instructions[node.instruction.value].pc.value == pc;
    });
    test::Check(found != flow.nodes.end());
    return ExceptionNodeId{static_cast<std::uint32_t>(found - flow.nodes.begin())};
  };
  const auto on_throw = [&](std::uint32_t pc) {
    const auto throwing = phase(pc, ExceptionPhase::kBefore);
    const auto& node = flow.nodes[throwing.value];
    const auto edges = std::span(node.successors).first(node.successor_count);
    const auto handler_edge = std::ranges::find(edges, ExceptionArcKind::kException, &ExceptionArc::kind);
    test::Check(handler_edge != edges.end());
    return EnvironmentFrameEdge{throwing, static_cast<std::uint8_t>(handler_edge - edges.begin()),
        ExceptionArcKind::kException};
  };
  const EnvironmentFrameEdge transitions[]{on_throw(call), on_throw(call + kCallBytes)};
  const ExceptionNodeId commits[]{phase(gate, ExceptionPhase::kCommit)};
  const ExceptionNodeId sites[]{phase(read, ExceptionPhase::kBefore), transitions[0].source};
  if (!pop) {
    // Re-entering the loop can encounter the same two throwing operations
    // arbitrarily often without changing the captured chain.
    const auto replayed = AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites);
    const auto* repeated = std::get_if<EnvironmentCaptureTransitions>(&replayed);
    test::Check(repeated && repeated->exact && repeated->sites.size() == 2);
    for (const auto& site : repeated->sites) {
      const auto* before = site.before_transition.Fixed();
      const auto* after = site.after_transition.Fixed();
      test::Check(before && after && before->locals == 0 && after->locals == 0 &&
          before->outer == CapturedDepth{0} && after->outer == CapturedDepth{0});
    }
    return flow.nodes.size();
  }
  const auto result = AnalyzeEnvironmentCaptureTransitions(flow, transitions, commits, sites);
  const auto& proof = std::get<EnvironmentCaptureTransitions>(result);
  test::Check(proof.exact && proof.sites.size() == 2 && proof.sites[0].phase == sites[0]);
  const auto* before = proof.sites[0].before_transition.Fixed();
  const auto* after = proof.sites[0].after_transition.Fixed();
  test::Check(before && before->outer == CapturedDepth{0});
  test::Check(after && after->outer == CapturedDepth{1});
  test::Check(proof.sites[1].before_transition.Fixed() && !proof.sites[1].after_transition.Witness());

  const auto repeated = AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites);
  const auto& varying = std::get<EnvironmentCaptureTransitions>(repeated);
  test::Check(!varying.exact && !varying.sites[0].after_transition.Fixed());
  const auto* witness = varying.sites[0].after_transition.Witness();
  // Even after widening, this first path still crosses the handler's pop.
  test::Check(witness && witness->locals == 0 && witness->outer == CapturedDepth{1});
  test::Check(varying.sites[0].after_transition.hops < varying.sites[1].after_transition.hops);

  const auto without_second = AnalyzeEnvironmentCaptureTransitions(flow,
      std::span(transitions).first(1), commits, sites);
  const auto& unclassified_edge = std::get<EnvironmentCaptureTransitions>(without_second);
  test::Check(!unclassified_edge.exact && !unclassified_edge.sites[0].before_transition.Fixed());
  const auto* first = unclassified_edge.sites[0].before_transition.Witness();
  test::Check(first && first->locals == 0 && first->outer == CapturedDepth{0});
  const auto one = std::span(transitions).first(1);
  const auto inactive = std::span(transitions).last(1);
  const auto filtered = AnalyzeEnvironmentCaptureTransitions(flow, one, commits, sites, inactive);
  const auto& filtered_proof = std::get<EnvironmentCaptureTransitions>(filtered);
  const auto& selected = filtered_proof.sites[0];
  before = selected.before_transition.Fixed();
  after = selected.after_transition.Fixed();
  test::Check(filtered_proof.exact && before && before->outer == CapturedDepth{0} &&
      after && after->outer == CapturedDepth{1});
  test::Check(std::get<EnvironmentFrameError>(AnalyzeEnvironmentCaptureTransitions(flow,
      transitions, commits, sites, inactive)) == EnvironmentFrameError::kInput);
  const ExceptionNodeId not_commit[]{sites[0]};
  test::Check(std::get<EnvironmentFrameError>(AnalyzeEnvironmentCaptureTransitions(flow, transitions, not_commit, sites)) ==
      EnvironmentFrameError::kInput);
  return flow.nodes.size();
}

void CheckUnobservedEntryPop(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  enum class Handler { kProperty, kLexicalRead, kClosure, kSecondPop, kLocalEntry };
  for (const auto kind : {Handler::kProperty, Handler::kLexicalRead, Handler::kClosure,
                          Handler::kSecondPop, Handler::kLocalEntry}) {
    constexpr std::uint8_t kError = 3;
    std::vector<std::uint8_t> bytes;
    if (kind == Handler::kLocalEntry) bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
    const auto call = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED)});
    const auto handler = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kSTA_V8), kError, byte(Op::kPOPLEXENV)});
    bytes.insert(bytes.end(), padding, byte(Op::kNOP));
    switch (kind) {
      case Handler::kProperty: case Handler::kLocalEntry:
        bytes.insert(bytes.end(), {byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
        break;
      case Handler::kLexicalRead:
        bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0});
        break;
      case Handler::kClosure:
        bytes.insert(bytes.end(), {byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0});
        break;
      case Handler::kSecondPop: bytes.push_back(byte(Op::kPOPLEXENV)); break;
    }
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), kError, byte(Op::kTHROW_PREF_NONE), 0});
    auto body = test::Body(bytes);
    body.tries = {{{call}, 2, 0, 1}};
    body.handlers = {{std::nullopt, {handler}, static_cast<std::uint32_t>(bytes.size()) - handler}};
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
    std::vector<EnvironmentFrameEdge> transitions;
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      const auto& node = flow.nodes[n];
      if (flow.instructions[node.instruction.value].pc != abc::CodeOffset{call}) continue;
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        if (node.successors[e].kind == ExceptionArcKind::kException)
          transitions.push_back({{n}, e, ExceptionArcKind::kException});
      }
    }
    test::Check(transitions.size() == 1);
    const auto result = AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, {},
        {}, nullptr, EnvironmentCaptureCheck::kUnobservedEntryPop);
    const auto& checked = std::get<EnvironmentCaptureTransitions>(result);
    test::Check(checked.entry_pop_unobserved == (kind == Handler::kProperty));
  }
}

void CheckConditionalFrameRoutes(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto make = [&](bool debugger, bool pop) {
    std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
    const abc::CodeOffset access{static_cast<std::uint32_t>(bytes.size())};
    bytes.insert(bytes.end(), {byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    if (debugger) bytes.push_back(byte(Op::kDEBUGGER));
    bytes.push_back(byte(Op::kRETURNUNDEFINED));
    const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), padding, byte(Op::kNOP));
    bytes.push_back(byte(pop ? Op::kPOPLEXENV : Op::kNOP));
    bytes.push_back(byte(Op::kRETURNUNDEFINED));
    auto body = test::Body(bytes);
    abc::TryRegion region;
    region.offset = access;
    region.length = catch_pc - access.value;
    region.handler_count = 1;
    abc::CatchHandler handler;
    handler.offset = {catch_pc};
    handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc;
    body.tries.push_back(region);
    body.handlers.push_back(handler);
    auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
    const auto commit = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == ExceptionPhase::kCommit && flow.instructions[node.instruction.value].pc == access;
    });
    test::Check(commit != flow.nodes.end());
    const ExceptionNodeId id{static_cast<std::uint32_t>(commit - flow.nodes.begin())};
    const auto before = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == ExceptionPhase::kBefore && flow.instructions[node.instruction.value].pc == access;
    });
    test::Check(before != flow.nodes.end());
    const ExceptionNodeId event{static_cast<std::uint32_t>(before - flow.nodes.begin())};
    return std::tuple{std::move(flow), id, event};
  };
  const auto [original, original_commit, original_event] = make(false, true);
  const auto [candidate, candidate_commit, candidate_event] = make(true, true);
  const auto [lost_pop, lost_pop_commit, lost_pop_event] = make(true, false);
  const auto [changed_handler, handler_commit, handler_event] = make(false, false);
  const auto prove = [&](const ExceptionFlow& target, EnvironmentFrameRouteConditions conditions = {}) {
    const EnvironmentFrameEventMatch match = [&](ExceptionNodeId a, ExceptionNodeId b)
        -> std::optional<EnvironmentFrameBranchOrder> {
      const auto& left = original.nodes[a.value];
      const auto& right = target.nodes[b.value];
      if (original.instructions[left.instruction.value].operation.index() !=
          target.instructions[right.instruction.value].operation.index()) return {};
      return EnvironmentFrameBranchOrder::kSame;
    };
    return ProveEnvironmentFrameRoutes(original, target, std::span<const EnvironmentFrameRouteAnchor>{},
        match, conditions);
  };
  const auto original_block = std::span(&original_commit, 1);
  const auto candidate_block = std::span(&candidate_commit, 1);
  const EnvironmentFrameRouteConditions conditions{original_block, candidate_block};
  const auto matched = prove(candidate, conditions);
  const auto& proof = std::get<EnvironmentFrameRouteProof>(matched);
  test::Check(std::holds_alternative<std::uint64_t>(
      VerifyEnvironmentFrameRoutes(original, candidate, proof.anchors, conditions)));
  test::Check(std::get<EnvironmentFrameError>(prove(candidate)) == EnvironmentFrameError::kCorrespondence);
  test::Check(std::get<EnvironmentFrameError>(prove(candidate, {{}, candidate_block})) ==
      EnvironmentFrameError::kCorrespondence);
  test::Check(std::get<EnvironmentFrameError>(prove(lost_pop, {original_block, std::span(&lost_pop_commit, 1)})) ==
      EnvironmentFrameError::kCorrespondence);
  const ExceptionNodeId not_commit[]{ExceptionNodeId{0}};
  test::Check(std::get<EnvironmentFrameError>(prove(candidate, {not_commit, candidate_block})) ==
      EnvironmentFrameError::kInput);
  const auto original_nonthrowing = std::span(&original_event, 1);
  const auto handler_nonthrowing = std::span(&handler_event, 1);
  const EnvironmentFrameRouteConditions succeeds{{}, {}, original_nonthrowing, handler_nonthrowing};
  const auto normal = prove(changed_handler, succeeds);
  test::Check(std::holds_alternative<EnvironmentFrameRouteProof>(normal));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(original, changed_handler,
      std::get<EnvironmentFrameRouteProof>(normal).anchors, succeeds)));
  test::Check(std::get<EnvironmentFrameError>(prove(changed_handler)) == EnvironmentFrameError::kCorrespondence);
  test::Check(std::get<EnvironmentFrameError>(prove(candidate, {original_block, candidate_block,
      original_nonthrowing, std::span(&candidate_event, 1)})) == EnvironmentFrameError::kInput);
}

void CheckFrameEntryAndParallelEdges() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto profile = abc::ProfileId::kDynamic1301;
  constexpr std::uint8_t kCondition = 3;
  auto loop = test::Body({
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 5,
      byte(Op::kPOPLEXENV), byte(Op::kJMP_IMM8), static_cast<std::uint8_t>(-5),
      byte(Op::kRETURNUNDEFINED)});
  const auto loop_flow = std::get<ExceptionFlow>(BuildExceptionFlow(loop, profile, 5));
  const auto loop_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(loop_flow));
  const auto start = *loop_frames.Before({0});
  test::Check(std::get<EnvironmentFramePhi>(loop_frames.Definition(start)).phase == ExceptionNodeId{0});
  const auto entry_inputs = loop_frames.Inputs(start);
  test::Check(entry_inputs.size() == 2);
  std::size_t fresh_entry = 0;
  for (const auto& input : entry_inputs) {
    if (std::holds_alternative<EnvironmentFrameEntry>(input.edge)) {
      test::Check(std::holds_alternative<EnvironmentFrameEntry>(loop_frames.Definition(input.value)));
      ++fresh_entry;
    } else {
      const auto& pop = std::get<EnvironmentFramePop>(loop_frames.Definition(input.value));
      test::Check(pop.frame == start);
    }
  }
  test::Check(fresh_entry == 1);
  const ExceptionNodeId entry_phase[]{{0}};
  test::Check(std::get<EnvironmentFrameError>(loop_frames.VerifyEntryFrames(entry_phase)) ==
      EnvironmentFrameError::kBinding);
  const auto balanced = test::Body({
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 7,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kPOPLEXENV),
      byte(Op::kJMP_IMM8), static_cast<std::uint8_t>(-7), byte(Op::kRETURNUNDEFINED)});
  const auto balanced_flow = std::get<ExceptionFlow>(BuildExceptionFlow(balanced, profile, 5));
  const auto balanced_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(balanced_flow));
  test::Check(std::holds_alternative<std::uint64_t>(balanced_frames.VerifyEntryFrames(entry_phase)));

  auto body = test::Body({
      byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 4,
      byte(Op::kJMP_IMM8), 8, byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 2,
      byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto terminal = flow.nodes.end() - 4;  // Pop Before, Commit, Return Before, Commit
  test::Check(terminal->phase == ExceptionPhase::kBefore &&
      flow.instructions[terminal->instruction.value].pc == abc::CodeOffset{14});
  const auto join = *frames.Before({static_cast<std::uint32_t>(terminal - flow.nodes.begin())});
  const auto inputs = frames.Inputs(join);
  test::Check(inputs.size() == 3);
  std::size_t parallel = 0;
  for (const auto& input : inputs) {
    const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
    if (flow.instructions[flow.nodes[edge.source.value].instruction.value].pc == abc::CodeOffset{12})
      ++parallel;
  }
  test::Check(parallel == 2);
}

void CheckRebasedFrameSelection(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr std::uint8_t kCondition = 3;
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 2,
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM16), 0, 0,
      byte(Op::kNEWLEXENV_IMM8), 1};
  bytes.insert(bytes.end(), padding, byte(Op::kNOP));
  const auto read = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 2,
      byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0,
      byte(Op::kLDA_V8), kCondition});
  const auto branch = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kJEQZ_IMM16), 0, 0,
      byte(Op::kPOPLEXENV), byte(Op::kLDA_V8), kCondition});
  const auto throws = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  const auto cleanup = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kJMP_IMM16), 0, 0,
      byte(Op::kRETURNUNDEFINED)});
  const auto done = static_cast<std::uint32_t>(bytes.size() - 1);
  const auto target = [&](std::uint32_t pc, std::uint32_t destination) {
    const auto displacement = static_cast<std::uint16_t>(destination - pc);
    bytes[pc + 1] = static_cast<std::uint8_t>(displacement);
    bytes[pc + 2] = static_cast<std::uint8_t>(displacement >> 8);
  };
  target(4, done);
  target(branch, cleanup);
  target(cleanup + 1, 2);
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {throws}; region.length = 2; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {cleanup}; handler.length = done - cleanup;
  body.tries.push_back(region); body.handlers.push_back(handler);
  auto lifted = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5);
  test::Check(std::holds_alternative<ExceptionFlow>(lifted));
  const auto& flow = std::get<ExceptionFlow>(lifted);
  const auto original = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  test::Check(original.Observations().size() == 2);
  auto rewritten = flow;
  rewritten.instructions[0].operation = NoOperation{};
  rewritten.instructions[0].effects = {};
  auto access = std::find_if(rewritten.instructions.begin(), rewritten.instructions.end(),
      [&](const auto& instruction) { return instruction.pc == abc::CodeOffset{read}; });
  std::get<LexicalLoad>(access->operation).address.depth.value = 1;
  const auto projected = std::get<EnvironmentFrames>(EnvironmentFrames::Build(rewritten));
  const auto capture = [](const EnvironmentFrames& frames) {
    const auto& creation = frames.Observations().back();
    test::Check(std::get<EnvironmentFrameObserver>(creation.operation) == EnvironmentFrameObserver::kCreateFunction);
    return std::get<EnvironmentFrameAncestor>(frames.ResolveCell(creation.ancestor, {}, {0}));
  };
  const auto local = capture(original);
  const auto owner = std::get<EnvironmentFramePush>(original.Definition(local.frame)).phase;
  const auto read_owner = original.Observations().front().ancestor;
  const auto absent = original.VerifyAllocationAbsent(owner, std::span(&read_owner, 1));
  test::Check(std::holds_alternative<std::uint64_t>(absent));
  test::Check(std::get<EnvironmentFrameError>(original.VerifyAllocationAbsent(owner, std::span(&local, 1))) ==
      EnvironmentFrameError::kCorrespondence);
  const auto selections = [&](const EnvironmentFrames& other) {
    return std::array<EnvironmentFrameSelectionPair, 2>{{
        {original.Observations().front().ancestor, other.Observations().front().ancestor},
        {capture(original), capture(other)}}};
  };
  const auto check = [&](const EnvironmentFrames& other) {
    return original.VerifySelectionProjection(other, selections(other));
  };
  // A return-close analogue can pop twice before entering the next iteration.
  // The incoming normal and exceptional frames are not statically uniform.
  // Erasing the entry allocation and compensating every selected ancestor
  // still denotes the same cell, even after repeated exceptional arrivals.
  const auto comparison = check(projected);
  test::Check(std::holds_alternative<std::uint64_t>(comparison));
  const auto work = std::get<std::uint64_t>(comparison);
  test::Check(std::get<std::uint64_t>(check(projected)) == work);

  std::get<LexicalLoad>(access->operation).address.depth.value = 2;
  const auto wrong_depth = std::get<EnvironmentFrames>(EnvironmentFrames::Build(rewritten));
  test::Check(std::get<EnvironmentFrameError>(check(wrong_depth)) == EnvironmentFrameError::kCorrespondence);
  std::get<LexicalLoad>(access->operation).address.depth.value = 1;
  auto wrong_edge = rewritten;
  const auto input = projected.Inputs(projected.Observations().front().ancestor.frame).front();
  const auto edge = std::get<EnvironmentFrameEdge>(input.edge);
  wrong_edge.nodes[edge.source.value].successors[edge.ordinal].kind =
      edge.kind == ExceptionArcKind::kNormal ? ExceptionArcKind::kTaken : ExceptionArcKind::kNormal;
  const auto different_edge = std::get<EnvironmentFrames>(EnvironmentFrames::Build(wrong_edge));
  test::Check(std::get<EnvironmentFrameError>(check(different_edge)) == EnvironmentFrameError::kCorrespondence);
  // The same lexical offsets cannot authorize erasing a pop on one path.
  auto premature = std::find_if(rewritten.instructions.begin(), rewritten.instructions.end(),
      [&](const auto& instruction) { return instruction.pc == abc::CodeOffset{branch + 3}; });
  premature->operation = NoOperation{};
  premature->effects = {};
  const auto missing_pop = std::get<EnvironmentFrames>(EnvironmentFrames::Build(rewritten));
  test::Check(std::get<EnvironmentFrameError>(check(missing_pop)) == EnvironmentFrameError::kCorrespondence);

  // Split the backedge using a scalar test with two routes to the same join.
  // Both routes select the same frame. The initial route owns a different case.
  bytes[0] = bytes[1] = byte(Op::kNOP);
  bytes[read + 1] = 1;
  const std::array split{byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM16),
      std::uint8_t{0}, std::uint8_t{0}};
  bytes.insert(bytes.begin() + cleanup + 1, split.begin(), split.end());
  target(4, done + split.size());
  target(cleanup + 3, 2);
  target(cleanup + 1 + split.size(), 2);
  auto split_body = test::Body(bytes);
  split_body.tries = body.tries;
  split_body.handlers = body.handlers;
  split_body.handlers.front().length += split.size();
  const auto split_flow = std::get<ExceptionFlow>(BuildExceptionFlow(split_body, abc::ProfileId::kDynamic1301, 5));
  const auto split_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(split_flow));
  const auto paired = selections(split_frames);
  const auto push_phase = [](const EnvironmentFrames& frames, EnvironmentFrameAncestor selected) {
    return std::get<EnvironmentFramePush>(frames.Definition(selected.frame)).phase;
  };
  const EnvironmentFrameAllocationPair allocations[]{
      {push_phase(original, paired[1].original), push_phase(split_frames, paired[1].projected)}};
  const auto incoming_cases = [](const ExceptionFlow& layout, const EnvironmentFrames& frames,
      EnvironmentFrameId join) {
    std::vector<std::uint32_t> cases;
    for (const auto& input : frames.Inputs(join)) {
      const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
      const auto pc = layout.instructions[layout.nodes[edge.source.value].instruction.value].pc;
      cases.push_back(pc.value < 2 ? 0 : 1);
    }
    return cases;
  };
  const auto first_join = paired[0].original.frame;
  const auto second_join = paired[0].projected.frame;
  const auto original_cases = incoming_cases(flow, original, first_join);
  auto split_cases = incoming_cases(split_flow, split_frames, second_join);
  test::Check(original_cases.size() == 2 && split_cases.size() == 3);
  const auto cleanup_join = [&](const ExceptionFlow& layout, const EnvironmentFrames& frames) {
    for (std::uint32_t n = 0; n < layout.nodes.size(); ++n) {
      const auto& node = layout.nodes[n];
      if (node.phase == ExceptionPhase::kBefore &&
          layout.instructions[node.instruction.value].pc == abc::CodeOffset{cleanup})
        return *frames.Before({n});
    }
    std::abort();
  };
  const auto cleanup_cases = [](const ExceptionFlow& layout, const EnvironmentFrames& frames, EnvironmentFrameId join) {
    std::vector<std::uint32_t> cases;
    for (const auto& input : frames.Inputs(join)) {
      const auto& edge = std::get<EnvironmentFrameEdge>(input.edge);
      cases.push_back(layout.nodes[edge.source.value].phase == ExceptionPhase::kCatch);
    }
    return cases;
  };
  const auto first_cleanup = cleanup_join(flow, original);
  const auto second_cleanup = cleanup_join(split_flow, split_frames);
  const auto original_cleanup = cleanup_cases(flow, original, first_cleanup);
  const auto split_cleanup = cleanup_cases(split_flow, split_frames, second_cleanup);
  std::array joins{EnvironmentFrameJoinPair{first_join, second_join, 2, original_cases, split_cases},
      EnvironmentFrameJoinPair{first_cleanup, second_cleanup, 2, original_cleanup, split_cleanup}};
  std::sort(joins.begin(), joins.end(), [](auto a, auto b) { return a.original < b.original; });
  const EnvironmentFrameSelectionAlignment alignment{allocations, joins};
  const auto aligned = original.VerifyAlignedSelections(split_frames, paired, alignment);
  test::Check(std::holds_alternative<std::uint64_t>(aligned));
  test::Check(std::get<EnvironmentFrameError>(original.VerifyAlignedAncestorChains(
      split_frames, std::span(paired).last(1), alignment)) == EnvironmentFrameError::kCorrespondence);
  const EnvironmentFrameSelectionPair creators[]{{local, local}};
  const EnvironmentFrameAllocationPair creator_allocations[]{{{1}, {1}}, {owner, owner}};
  std::array creator_joins{
      EnvironmentFrameJoinPair{first_join, first_join, 2, original_cases, original_cases},
      EnvironmentFrameJoinPair{first_cleanup, first_cleanup, 2, original_cleanup, original_cleanup}};
  std::ranges::sort(creator_joins, {}, &EnvironmentFrameJoinPair::original);
  const EnvironmentFrameSelectionAlignment creator_alignment{creator_allocations, creator_joins};
  const auto ancestry = original.VerifyAlignedAncestorChains(original, creators, creator_alignment);
  test::Check(std::holds_alternative<std::uint64_t>(ancestry));

  auto enlarged = flow;
  ++std::get<PushEnvironment>(enlarged.instructions.front().operation).slots;
  const auto different_parent = std::get<EnvironmentFrames>(EnvironmentFrames::Build(enlarged));
  const EnvironmentFrameSelectionPair changed[]{{local, capture(different_parent)}};
  test::Check(std::holds_alternative<std::uint64_t>(original.VerifyAlignedSelections(
      different_parent, changed, creator_alignment)));
  test::Check(std::get<EnvironmentFrameError>(original.VerifyAlignedAncestorChains(
      different_parent, changed, creator_alignment)) == EnvironmentFrameError::kCorrespondence);
  // Corrupt one split edge's case. It can no longer denote the same frame as
  // the initial arrival even though the other split edge remains covered.
  *std::find(split_cases.begin(), split_cases.end(), 1) = 0;
  test::Check(std::get<EnvironmentFrameError>(original.VerifyAlignedSelections(split_frames, paired, alignment)) ==
      EnvironmentFrameError::kCorrespondence);
}

void CheckCaptureDistanceToAllocation() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes;
  const auto push = [&] { bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1}); };
  const auto function = [&] {
    bytes.insert(bytes.end(), {byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0});
  };
  push();
  function();
  push();
  function();
  bytes.push_back(byte(Op::kPOPLEXENV));
  function();
  bytes.push_back(byte(Op::kPOPLEXENV));
  push();
  function();
  bytes.push_back(byte(Op::kRETURNUNDEFINED));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  std::vector<ExceptionNodeId> captures;
  for (const auto& observation : frames.Observations()) {
    const auto* kind = std::get_if<EnvironmentFrameObserver>(&observation.operation);
    if (kind && *kind == EnvironmentFrameObserver::kCreateFunction) captures.push_back(observation.phase);
  }
  test::Check(captures.size() == 4);
  const auto outer = frames.AllocationBefore(captures.front());
  const auto inner = frames.AllocationBefore(captures[1]);
  const auto sibling = frames.AllocationBefore(captures[3]);
  test::Check(outer && inner && sibling && outer != inner && outer != sibling);
  test::Check(frames.DistanceToAllocation(captures[0], *outer) == CapturedDepth{0});
  test::Check(frames.DistanceToAllocation(captures[1], *outer) == CapturedDepth{1});
  test::Check(frames.DistanceToAllocation(captures[1], *inner) == CapturedDepth{0});
  test::Check(frames.DistanceToAllocation(captures[2], *outer) == CapturedDepth{0});
  test::Check(!frames.DistanceToAllocation(captures[2], *inner));
  test::Check(!frames.DistanceToAllocation(captures[3], *outer));
  test::Check(frames.DistanceToAllocation(captures[3], *sibling) == CapturedDepth{0});
  test::Check(!frames.DistanceToAllocation(captures[0], captures[0]));
}

void CheckAllocationAbsenceAtJoin() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto body = test::Body({byte(Op::kLDA_V8), 3, byte(Op::kJEQZ_IMM8), 4,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto target = std::ranges::find_if(flow.nodes, [&](const auto& node) {
    return node.phase == ExceptionPhase::kCommit &&
        std::holds_alternative<PushEnvironment>(flow.instructions[node.instruction.value].operation);
  });
  test::Check(target != flow.nodes.end());
  const ExceptionNodeId allocation{static_cast<std::uint32_t>(target - flow.nodes.begin())};
  const auto selected = frames.Observations().front().ancestor;
  test::Check(std::holds_alternative<EnvironmentFramePhi>(frames.Definition(selected.frame)));
  test::Check(!frames.DistanceToAllocation(frames.Observations().front().phase, allocation));
  const EnvironmentFrameAncestor tail{selected.frame, {1}};
  test::Check(std::holds_alternative<std::uint64_t>(frames.VerifyAllocationAbsent(allocation, std::span(&tail, 1))));
  // Excluding the local frame does not identify the same invocation ancestor.
  // One arrival selects entry; the other selects its parent.
  test::Check(std::get<EnvironmentFrameError>(frames.VerifyEntryAncestors(std::span(&tail, 1), {})) ==
      EnvironmentFrameError::kBinding);
  test::Check(std::get<EnvironmentFrameError>(frames.VerifyEntryAncestors(std::span(&tail, 1), {1})) ==
      EnvironmentFrameError::kBinding);
  const EnvironmentFrameAncestor mixed[]{tail, selected};
  test::Check(std::get<EnvironmentFrameError>(frames.VerifyAllocationAbsent(allocation, mixed)) ==
      EnvironmentFrameError::kCorrespondence);
}

void CheckSlotOverwrites(std::size_t count, bool throws) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto wide = [](Op op, std::uint16_t slot) {
    const auto opcode = static_cast<std::uint16_t>(op);
    return std::array{static_cast<std::uint8_t>(opcode), static_cast<std::uint8_t>(opcode >> 8),
        std::uint8_t{}, std::uint8_t{}, static_cast<std::uint8_t>(slot), static_cast<std::uint8_t>(slot >> 8)};
  };
  constexpr std::uint8_t kCondition = 3;
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  const auto allocation = static_cast<std::uint16_t>(Op::kWIDE_NEWLEXENV_PREF_IMM16);
  const auto slots = static_cast<std::uint16_t>(count + 1);
  std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(allocation), static_cast<std::uint8_t>(allocation >> 8),
      static_cast<std::uint8_t>(slots), static_cast<std::uint8_t>(slots >> 8),
      byte(Op::kLDA_V8), kCondition};
  const auto branch = bytes.size();
  bytes.insert(bytes.end(), {byte(Op::kJEQZ_IMM16), 0, 0});
  const auto stores = [&] {
    for (std::uint16_t c = 0; c < count; ++c) {
      const auto store = wide(Op::kWIDE_STLEXVAR_PREF_IMM16_IMM16, c);
      bytes.insert(bytes.end(), store.begin(), store.end());
    }
  };
  stores();
  const auto jump = bytes.size();
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), 0, 0});
  const auto other = bytes.size();
  if (throws) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  else stores();
  const auto join = bytes.size();
  const auto target = [&](std::size_t from, std::size_t to) {
    const auto displacement = static_cast<std::uint16_t>(to - from);
    bytes[from + 1] = static_cast<std::uint8_t>(displacement);
    bytes[from + 2] = static_cast<std::uint8_t>(displacement >> 8);
  };
  target(branch, other);
  target(jump, join);
  for (std::uint16_t c = 0; c < count; ++c) {
    const auto load = wide(Op::kWIDE_LDLEXVAR_PREF_IMM16_IMM16, c);
    bytes.insert(bytes.end(), load.begin(), load.end());
  }
  bytes.insert(bytes.end(), {byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0, byte(Op::kRETURN)});
  auto body = test::Body(bytes);
  if (throws) {
    abc::TryRegion region;
    region.offset = {static_cast<std::uint32_t>(other)}; region.length = 2; region.handler_count = 1;
    abc::CatchHandler handler;
    handler.offset = {static_cast<std::uint32_t>(join)};
    handler.length = static_cast<std::uint32_t>(bytes.size() - join);
    body.tries.push_back(region); body.handlers.push_back(handler);
  }
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto creation = frames.Observations().back().phase;
  const EnvironmentCaptureSlot captures[]{{creation, {}, {0}}, {creation, {}, {static_cast<std::uint16_t>(count)}}};
  const auto checked = AnalyzeEnvironmentSlotWrites(flow, frames, captures);
  test::Check(std::holds_alternative<EnvironmentSlotWrites>(checked));
  const auto& facts = std::get<EnvironmentSlotWrites>(checked);
  test::Check(facts.uses.size() == count + 2);
  for (const auto& use : facts.uses)
    test::Check(use.overwritten == (!throws && use.slot.value < count));
  test::Check(facts.uses.back().use == EnvironmentSlotUse::kCapture);
  const EnvironmentSlotCheck checks[]{{creation, {}, {0}},
      {creation, {}, {static_cast<std::uint16_t>(count)}}};
  const auto classified = AnalyzeEnvironmentSlotWrites(flow, frames, captures, {}, checks);
  const auto& checked_uses = std::get<EnvironmentSlotWrites>(classified).uses;
  test::Check(checked_uses.size() == facts.uses.size() + std::size(checks));
  test::Check(checked_uses[count + 1].use == EnvironmentSlotUse::kCheck);
  test::Check(checked_uses[count + 1].writer ==
      (throws ? EnvironmentSlotWriter::kUnproved : EnvironmentSlotWriter::kOther));
  test::Check(checked_uses.back().use == EnvironmentSlotUse::kCheck);
  test::Check(checked_uses.back().writer == EnvironmentSlotWriter::kAllocation);
  test::Check(!checked_uses.back().overwritten);
  const EnvironmentSlotCheck invalid[]{{{creation.value + 1}, {}, {0}}};
  test::Check(std::get<EnvironmentFrameError>(AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, invalid)) ==
      EnvironmentFrameError::kInput);
}

void CheckSlotWriterProvenance(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto store = byte(Op::kSTLEXVAR_IMM4_IMM4);
  const auto read = byte(Op::kLDLEXVAR_IMM4_IMM4);
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDUNDEFINED), store, 0, read, 0};
  bytes.insert(bytes.end(), padding, byte(Op::kNOP));
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 3, byte(Op::kJEQZ_IMM8), 5,
      byte(Op::kLDTRUE), store, 0, read, 0, byte(Op::kLDA_V8), 3, store, 0, read, 0,
      byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0, byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase expected) {
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i)
      if (flow.nodes[i].phase == expected && flow.instructions[flow.nodes[i].instruction.value].pc.value == pc)
        return ExceptionNodeId{i};
    std::abort();
  };
  const EnvironmentCaptureSlot capture[]{{frames.Observations().back().phase, {}, {0}}};
  const auto result = AnalyzeEnvironmentSlotWrites(flow, frames, capture, phase(3, ExceptionPhase::kCommit));
  const auto& writes = std::get<EnvironmentSlotWrites>(result).uses;
  test::Check(writes.size() == 4);
  test::Check(writes[0].writer == EnvironmentSlotWriter::kSelected);
  test::Check(writes[1].writer == EnvironmentSlotWriter::kUnproved && writes[1].overwritten);
  test::Check(writes[2].writer == EnvironmentSlotWriter::kOther && writes[3].writer == EnvironmentSlotWriter::kOther);
  test::Check(writes[3].use == EnvironmentSlotUse::kCapture);
  const auto single = phase(3, ExceptionPhase::kCommit);
  const auto later = phase(static_cast<std::uint32_t>(padding + 18), ExceptionPhase::kCommit);
  const EnvironmentSlotCheck exact[]{
      {frames.Observations()[2].phase, {}, {0}},
      {frames.Observations()[4].phase, {}, {0}},
      {frames.Observations()[6].phase, {}, {0}}};
  const auto identified = AnalyzeEnvironmentSlotWrites(flow, frames, capture, single, exact);
  const auto& uses = std::get<EnvironmentSlotWrites>(identified).uses;
  std::vector<std::optional<ExceptionNodeId>> writers;
  for (const auto& use : uses) {
    if (use.use == EnvironmentSlotUse::kCheck) writers.push_back(use.unique_write);
    else test::Check(!use.unique_write);
  }
  test::Check(writers == decltype(writers){single, std::nullopt, later});
  test::Check(std::get<EnvironmentFrameError>(AnalyzeEnvironmentSlotWrites(flow, frames, capture,
      phase(3, ExceptionPhase::kBefore))) == EnvironmentFrameError::kInput);
}

enum class FrameCleanup { kSeparate, kShared, kMissing, kLate, kInverted };
EnvironmentFrameEventMatch MatchFrameFixtureEvents(const ExceptionFlow& left, const ExceptionFlow& right,
    bool allow_inverted = false) {
  return [&left, &right, allow_inverted](ExceptionNodeId a, ExceptionNodeId b)
      -> std::optional<EnvironmentFrameBranchOrder> {
    if (left.nodes[a.value].phase != right.nodes[b.value].phase) return {};
    if (left.nodes[a.value].phase == ExceptionPhase::kCatch) return EnvironmentFrameBranchOrder::kSame;
    const auto& l = left.instructions[left.nodes[a.value].instruction.value].operation;
    const auto& r = right.instructions[right.nodes[b.value].instruction.value].operation;
    if (l.index() != r.index()) return {};
    if (const auto* read = std::get_if<LexicalLoad>(&l)) {
      const auto& address = std::get<LexicalLoad>(r).address;
      if (read->address.depth.value != address.depth.value || read->address.slot.value != address.slot.value)
        return {};
    }
    if (const auto* branch = std::get_if<BranchOperation>(&l);
        branch && branch->predicate.op != std::get<BranchOperation>(r).predicate.op) {
      // The paired test reads the same Boolean parameter on the two arms.
      if (!allow_inverted) return {};
      return EnvironmentFrameBranchOrder::kInverted;
    }
    return EnvironmentFrameBranchOrder::kSame;
  };
}
void CheckFrameCleanupRoutes(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto build = [&](FrameCleanup cleanup) {
    constexpr std::uint8_t kCondition = 3;
    std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), kCondition};
    const auto branch = bytes.size();
    bytes.insert(bytes.end(), {byte(cleanup == FrameCleanup::kInverted ? Op::kJNEZ_IMM16 : Op::kJEQZ_IMM16), 0, 0});
    bytes.insert(bytes.end(), padding, byte(Op::kNOP));
    if (cleanup == FrameCleanup::kSeparate || cleanup == FrameCleanup::kMissing)
      bytes.push_back(byte(Op::kPOPLEXENV));
    const auto jump = bytes.size();
    bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), 0, 0});
    const auto other = bytes.size();
    bytes.insert(bytes.end(), padding, byte(Op::kNOP));
    if (cleanup == FrameCleanup::kSeparate || cleanup == FrameCleanup::kInverted)
      bytes.push_back(byte(Op::kPOPLEXENV));
    const auto join = bytes.size();
    if (cleanup == FrameCleanup::kShared) bytes.push_back(byte(Op::kPOPLEXENV));
    const auto exit = bytes.size();
    bytes.push_back(byte(Op::kNOP));
    const auto read = bytes.size();
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0});
    if (cleanup == FrameCleanup::kLate) bytes.push_back(byte(Op::kPOPLEXENV));
    bytes.push_back(byte(Op::kRETURN));
    const auto target = [&](std::size_t from, std::size_t to) {
      const auto displacement = static_cast<std::uint16_t>(to - from);
      bytes[from + 1] = static_cast<std::uint8_t>(displacement);
      bytes[from + 2] = static_cast<std::uint8_t>(displacement >> 8);
    };
    target(branch, other);
    target(jump, join);
    auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
    const auto phase = [&](std::size_t pc, ExceptionPhase kind) {
      for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
        const auto& node = flow.nodes[n];
        if (flow.instructions[node.instruction.value].pc.value == pc && node.phase == kind) return ExceptionNodeId{n};
      }
      std::abort();
    };
    const std::array cuts{phase(0, ExceptionPhase::kBefore), phase(0, ExceptionPhase::kCommit),
        phase(branch, ExceptionPhase::kCommit), phase(read, ExceptionPhase::kBefore),
        phase(exit, ExceptionPhase::kCommit)};
    return std::pair{std::move(flow), cuts};
  };
  const auto [original, raw] = build(FrameCleanup::kSeparate);
  const auto check = [&](FrameCleanup form, bool invert = false) {
    const auto [lowered, projection] = build(form);
    std::vector<EnvironmentFrameRouteAnchor> anchors;
    for (std::size_t i = 0; i + 1 < raw.size(); ++i)
      anchors.push_back({raw[i], projection[i], invert && i == 2});
    return VerifyEnvironmentFrameRoutes(original, lowered, anchors);
  };
  const auto shared = check(FrameCleanup::kShared);
  test::Check(std::holds_alternative<std::uint64_t>(shared));
  const auto work = std::get<std::uint64_t>(shared);
  test::Check(std::get<std::uint64_t>(check(FrameCleanup::kShared, false)) == work);
  for (const auto bad : {FrameCleanup::kLate, FrameCleanup::kMissing, FrameCleanup::kInverted})
    test::Check(std::get<EnvironmentFrameError>(check(bad)) == EnvironmentFrameError::kCorrespondence);

  const auto [asymmetric, first] = build(FrameCleanup::kMissing);
  const auto [inverted, second] = build(FrameCleanup::kInverted);
  std::vector<EnvironmentFrameRouteAnchor> anchors;
  for (std::size_t i = 0; i + 1 < first.size(); ++i)
    anchors.push_back({first[i], second[i], i == 2});
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(asymmetric, inverted, anchors)));
  anchors[2].inverted_branch = false;
  test::Check(std::get<EnvironmentFrameError>(VerifyEnvironmentFrameRoutes(asymmetric, inverted, anchors)) ==
      EnvironmentFrameError::kCorrespondence);

  const auto bounded = [&](FrameCleanup form) {
    using Position = EnvironmentFrameRoutePosition;
    const auto [projection, to] = build(form);
    const EnvironmentFrameRouteAnchor bounds[]{
        {raw[2], to[2], false, Position::kEntry}, {raw[3], to[4], false, Position::kExit}};
    return VerifyEnvironmentFrameRoutes(original, projection, bounds);
  };
  test::Check(std::holds_alternative<std::uint64_t>(bounded(FrameCleanup::kShared)));
  test::Check(std::get<EnvironmentFrameError>(bounded(FrameCleanup::kLate)) == EnvironmentFrameError::kCorrespondence);

  const auto derive = [&](FrameCleanup form) {
    const auto [target, to] = build(form);
    auto proof = ProveEnvironmentFrameRoutes(original, target, {}, MatchFrameFixtureEvents(original, target));
    if (const auto* routes = std::get_if<EnvironmentFrameRouteProof>(&proof)) {
      test::Check(std::ranges::none_of(routes->anchors, [&](const auto& anchor) { return anchor.original == raw[2]; }));
      test::Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(original, target, routes->anchors)));
    }
    return proof;
  };
  const auto automatic = derive(FrameCleanup::kShared);
  for (const auto bad : {FrameCleanup::kLate, FrameCleanup::kMissing})
    test::Check(std::get<EnvironmentFrameError>(derive(bad)) == EnvironmentFrameError::kCorrespondence);
  const auto automatic_inversion = ProveEnvironmentFrameRoutes(asymmetric, inverted, {},
      MatchFrameFixtureEvents(asymmetric, inverted, true));
  const auto& inversion = std::get<EnvironmentFrameRouteProof>(automatic_inversion);
  test::Check(std::ranges::any_of(inversion.anchors, [&](const auto& anchor) {
    return anchor.inverted_branch && anchor.original == first[2] && anchor.lowered == second[2];
  }));
  test::Check(std::holds_alternative<std::uint64_t>(
      VerifyEnvironmentFrameRoutes(asymmetric, inverted, inversion.anchors)));
  test::Check(std::get<EnvironmentFrameError>(ProveEnvironmentFrameRoutes(asymmetric, inverted, {},
      MatchFrameFixtureEvents(asymmetric, inverted))) == EnvironmentFrameError::kCorrespondence);
}

void CheckFrameExceptionRoutes() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto build = [&](FrameCleanup cleanup) {
    constexpr std::uint8_t kCondition = 3;
    constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
    std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), kCondition,
        byte(Op::kJEQZ_IMM8), 0};
    if (cleanup != FrameCleanup::kShared) bytes.push_back(byte(Op::kPOPLEXENV));
    const auto jump = bytes.size();
    bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), 0});
    const auto raising = bytes.size();
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
    const auto handler = bytes.size();
    bytes.push_back(byte(cleanup == FrameCleanup::kSeparate ? Op::kPOPLEXENV : Op::kNOP));
    const auto join = bytes.size();
    if (cleanup == FrameCleanup::kShared) bytes.push_back(byte(Op::kPOPLEXENV));
    const auto read = bytes.size();
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
    bytes[5] = static_cast<std::uint8_t>(raising - 4);
    bytes[jump + 1] = static_cast<std::uint8_t>(join - jump);
    auto body = test::Body(bytes);
    abc::TryRegion region;
    region.offset = {static_cast<std::uint32_t>(raising)}; region.length = 2; region.handler_count = 1;
    abc::CatchHandler catcher; catcher.offset = {static_cast<std::uint32_t>(handler)}; catcher.length = 1;
    body.tries.push_back(region); body.handlers.push_back(catcher);
    auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
    const auto phase = [&](std::size_t pc, ExceptionPhase kind) {
      for (std::uint32_t n = 0; n < flow.nodes.size(); ++n)
        if (flow.instructions[flow.nodes[n].instruction.value].pc.value == pc && flow.nodes[n].phase == kind)
          return ExceptionNodeId{n};
      std::abort();
    };
    const std::array cuts{phase(0, ExceptionPhase::kBefore), phase(0, ExceptionPhase::kCommit),
        phase(4, ExceptionPhase::kCommit), phase(raising, ExceptionPhase::kBefore),
        phase(handler, ExceptionPhase::kCatch), phase(read, ExceptionPhase::kBefore)};
    return std::pair{std::move(flow), cuts};
  };
  const auto [original, from] = build(FrameCleanup::kSeparate);
  for (const auto cleanup : {FrameCleanup::kSeparate, FrameCleanup::kShared, FrameCleanup::kMissing}) {
    const auto [flow, sites] = build(cleanup);
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto& read = frames.Observations().back();
    test::Check(read.phase == sites.back());
    const auto selected = frames.VerifyEntryAncestors(std::span(&read.ancestor, 1), {});
    test::Check(std::holds_alternative<std::uint64_t>(selected) == (cleanup != FrameCleanup::kMissing));
  }
  const auto check = [&](FrameCleanup cleanup, bool include_read = true,
      bool bounded = false, bool multiple_entries = false) {
    using Position = EnvironmentFrameRoutePosition;
    const auto [projected, to] = build(cleanup);
    std::vector<EnvironmentFrameRouteAnchor> anchors;
    const std::size_t first = bounded ? 2 : 0;
    for (std::size_t i = first; i < from.size() - !include_read; ++i)
      anchors.push_back({from[i], to[i]});
    if (bounded) {
      anchors.front().position = Position::kEntry;
      if (multiple_entries) anchors[2].position = Position::kEntry;
      if (include_read) anchors.back().position = Position::kExit;
    }
    return VerifyEnvironmentFrameRoutes(original, projected, anchors);
  };
  test::Check(std::holds_alternative<std::uint64_t>(check(FrameCleanup::kShared)));
  test::Check(std::get<EnvironmentFrameError>(check(FrameCleanup::kMissing)) == EnvironmentFrameError::kCorrespondence);
  test::Check(std::get<EnvironmentFrameError>(check(FrameCleanup::kShared, false)) ==
      EnvironmentFrameError::kCorrespondence);
  for (const bool multiple_entries : {false, true}) {
    test::Check(std::holds_alternative<std::uint64_t>(
        check(FrameCleanup::kShared, true, true, multiple_entries)));
    test::Check(std::get<EnvironmentFrameError>(
        check(FrameCleanup::kMissing, true, true, multiple_entries)) == EnvironmentFrameError::kCorrespondence);
    test::Check(std::get<EnvironmentFrameError>(
        check(FrameCleanup::kShared, false, true, multiple_entries)) == EnvironmentFrameError::kCorrespondence);
  }
  const auto derive = [&](FrameCleanup cleanup) {
    using Position = EnvironmentFrameRoutePosition;
    const auto [target, to] = build(cleanup);
    const EnvironmentFrameRouteAnchor boundaries[]{
        {from[2], to[2], false, Position::kEntry},
        {from[4], to[4], false, Position::kEntry},
        {from[5], to[5], false, Position::kExit}};
    auto proof = ProveEnvironmentFrameRoutes(original, target, boundaries, MatchFrameFixtureEvents(original, target));
    if (const auto* routes = std::get_if<EnvironmentFrameRouteProof>(&proof)) {
      test::Check(std::ranges::any_of(routes->anchors, [&](const auto& anchor) {
        return anchor.position == Position::kEvent && anchor.original == from[3] && anchor.lowered == to[3];
      }));
      test::Check(std::holds_alternative<std::uint64_t>(
          VerifyEnvironmentFrameRoutes(original, target, routes->anchors)));
    }
    return proof;
  };
  test::Check(std::holds_alternative<EnvironmentFrameRouteProof>(derive(FrameCleanup::kShared)));
  test::Check(std::get<EnvironmentFrameError>(derive(FrameCleanup::kMissing)) == EnvironmentFrameError::kCorrespondence);
}

void CheckHandlerEnvironment(HandlerEnvironment handler, std::size_t copies,
                             EntryFrameCount entry_frames = {}, bool pop_at_entry = false) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr std::uint8_t kThrowPrefix = kThrow & 0xff;
  constexpr std::uint8_t kThrowInstruction = kThrow >> 8;
  constexpr std::uint8_t kCondition = 3;
  // Both throws target the same handler. The taken path retains the outer
  // activation while the fallthrough path adds another local environment.
  std::vector<std::uint8_t> bytes{
      byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), kCondition, byte(Op::kJEQZ_IMM8), 8,
      byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), kCondition, kThrowPrefix, kThrowInstruction,
      byte(Op::kLDA_V8), kCondition, kThrowPrefix, kThrowInstruction};
  if (pop_at_entry) bytes.insert(bytes.begin(), byte(Op::kPOPLEXENV));
  const abc::CodeOffset catch_pc{static_cast<std::uint32_t>(bytes.size())};
  for (std::size_t i = 0; i < copies; ++i) {
    bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 0, byte(Op::kLDA_V8), 0});
  }
  if (handler == HandlerEnvironment::kNeutralCycle || handler == HandlerEnvironment::kPopCycle) {
    constexpr std::uint8_t kBranchAndJump = 4;
    const bool pop = handler == HandlerEnvironment::kPopCycle;
    const auto skip = static_cast<std::uint8_t>(kBranchAndJump + pop);
    const auto back = static_cast<std::uint8_t>(-skip);
    bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 0, byte(Op::kLDA_V8), 0,
                               byte(Op::kJEQZ_IMM8), skip});
    if (pop) bytes.push_back(byte(Op::kPOPLEXENV));
    bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), back});
  }
  bytes.push_back(byte(Op::kPOPLEXENV));
  if (handler == HandlerEnvironment::kRead)
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
        byte(Op::kSTLEXVAR_IMM4_IMM4), 0,
        byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0});
  if (handler == HandlerEnvironment::kDebugger)
    bytes.push_back(byte(Op::kDEBUGGER));
  if (handler == HandlerEnvironment::kTooManyPops)
    bytes.push_back(byte(Op::kPOPLEXENV));
  bytes.insert(bytes.end(), {kThrowPrefix, kThrowInstruction});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {8U + pop_at_entry};
  region.length = catch_pc.value - region.offset.value;
  region.handler_count = 1;
  abc::CatchHandler caught;
  caught.offset = catch_pc;
  caught.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc.value;
  body.tries.push_back(region);
  body.handlers.push_back(caught);
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(1, 4, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
  if (handler == HandlerEnvironment::kRead || handler == HandlerEnvironment::kPopCycle)
    CheckFrameAlternatives(flow, catch_pc, handler == HandlerEnvironment::kPopCycle);
  const auto result = AnalyzeExceptionEnvironments(flow, ExceptionEnvironmentUse::kSource, entry_frames);
  if (handler == HandlerEnvironment::kTooManyPops || handler == HandlerEnvironment::kRead ||
      handler == HandlerEnvironment::kDebugger) {
    auto capture = AnalyzeCaptureEnvironmentBindings(flow);
    if (handler == HandlerEnvironment::kTooManyPops) {
      const auto& view = std::get<CaptureEnvironmentBindings>(capture);
      test::Check(view.bindings.empty());
      for (std::size_t n = 0; n < flow.nodes.size(); ++n)
        if (flow.nodes[n].phase == ExceptionPhase::kCatch) test::Check(!view.before[n]);
    } else {
      const auto* failure = std::get_if<EnvironmentFlowFailure>(&capture);
      test::Check(failure && failure->kind == EnvironmentFlowError::kAmbiguousJoin &&
                  failure->offset == catch_pc);
    }
  }
  const bool covered_pop = handler == HandlerEnvironment::kTooManyPops && entry_frames.value > pop_at_entry;
  if (handler != HandlerEnvironment::kCleanup && handler != HandlerEnvironment::kNeutralCycle && !covered_pop) {
    const auto* failure = std::get_if<EnvironmentFlowFailure>(&result);
    test::Check(failure && failure->kind == EnvironmentFlowError::kAmbiguousJoin &&
                failure->offset == catch_pc);
    return;
  }
  const auto& env = std::get<EnvironmentFlow>(result);
  test::Check(env.demand != nullptr);
  const auto exact = AnalyzeExceptionEnvironments(flow, ExceptionEnvironmentUse::kExact);
  test::Check(std::get<EnvironmentFlowFailure>(exact).offset == catch_pc);
  std::size_t catches = 0;
  std::size_t entered = 0;
  for (std::size_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    if (node.phase == ExceptionPhase::kCatch) {
      test::Check(env.Reachable(n) && !env.before[n]);
      test::Check(env.demand->local_pops[n] == (covered_pop ? 2U : 1U));
      ++catches;
    }
    for (std::size_t i = 0; i < node.successor_count; ++i) {
      const auto& edge = node.successors[i];
      if (edge.kind == ExceptionArcKind::kException) {
        test::Check(flow.nodes[edge.target.value].phase == ExceptionPhase::kCatch);
        test::Check(env.Reachable(edge.target.value));
        ++entered;
      }
    }
  }
  test::Check(catches == 1 && entered == 2);

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t v = 0; v < ssa.Values().size(); ++v) {
    const auto& value = ssa.Values()[v];
    if (std::holds_alternative<MethodEntry>(value.origin) &&
        std::holds_alternative<abc::RegisterId>(value.slot))
      entries.push_back({{v}, ValueKinds::Language()});
  }

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, entries, PendingExceptionValues::kLanguage));
  const auto input = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const auto graph = std::get<ValueProgram>(ImportPhasedValues({flow, ssa, env, values, input, frame}));
  auto topology = std::get<ValueEnvironments>(BuildPhasedValueEnvironments(graph));
  test::Check(graph.environment_demand == env.demand && topology.flow.demand == env.demand);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedValueEnvironments(graph, topology)));
  if (covered_pop) {
    auto weaker = graph;
    auto demand = std::make_shared<EnvironmentDemand>(*env.demand);
    demand->entry_frames = {};
    weaker.environment_demand = demand;
    topology.flow.demand = demand;
    test::Check(std::get<ValueEnvironmentError>(BuildPhasedValueEnvironments(weaker)) ==
        ValueEnvironmentError::kState);
    test::Check(std::get<ValueEnvironmentError>(VerifyPhasedValueEnvironments(weaker, topology)) ==
        ValueEnvironmentError::kState);
    topology.flow.demand = env.demand;
  }
  for (const auto& phase : graph.phases) {
    if (phase.phase == ExceptionPhase::kCatch) {
      test::Check(phase.reachability == PhaseReachability::kReachable &&
                  !topology.phase_entries[phase.input.value]);
      topology.phase_entries[phase.input.value] = CapturedDepth{0};
      test::Check(std::get<ValueEnvironmentError>(VerifyPhasedValueEnvironments(graph, topology)) ==
                  ValueEnvironmentError::kState);
      topology.phase_entries[phase.input.value].reset();
    }
  }
}
void CheckCaptureLayoutJoin(std::uint8_t other_slots, std::uint8_t selected_slot) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto body = test::Body(std::vector<std::uint8_t>{
      byte(Op::kLDA_V8), 0, byte(Op::kJEQZ_IMM8), 6,
      byte(Op::kNEWLEXENV_IMM8), 2, byte(Op::kJMP_IMM8), 4,
      byte(Op::kNEWLEXENV_IMM8), other_slots,
      byte(Op::kSTLEXVAR_IMM4_IMM4), static_cast<std::uint8_t>(selected_slot << 4),
      byte(Op::kSTLEXVAR_IMM4_IMM4), 0x21,
      byte(Op::kLDLEXVAR_IMM4_IMM4), static_cast<std::uint8_t>(selected_slot << 4),
      byte(Op::kRETURN)});
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 1));
  const auto source = AnalyzeExceptionEnvironments(flow, ExceptionEnvironmentUse::kSource);
  const auto* unavailable = std::get_if<EnvironmentFlowFailure>(&source);
  test::Check(unavailable && unavailable->kind == EnvironmentFlowError::kAmbiguousJoin);
  const auto capture = AnalyzeCaptureEnvironmentBindings(flow);
  if (other_slots != 2 || selected_slot >= 2) {
    test::Check(std::holds_alternative<EnvironmentFlowFailure>(capture));
    return;
  }
  const auto& summary = std::get<CaptureEnvironmentBindings>(capture);
  test::Check(summary.bindings.size() == 3);
  const auto& local = summary.bindings.front().binding;
  test::Check(std::holds_alternative<EnvironmentId>(local.environment) &&
              local.slot == LexicalSlot{selected_slot});
  const auto& outer = summary.bindings[1].binding;
  test::Check(outer.environment == EnvironmentRef{CapturedDepth{0}} &&
              outer.slot == LexicalSlot{2});
  test::Check(summary.bindings.back().binding.environment == local.environment);
}

void CheckCaptureLexicalAllocationFailure(abc::ProfileId profile, bool language_failure) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const std::array<std::uint8_t, 6> property{byte(Op::kLDA_V8), 0,
      byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0};
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
  const abc::CodeOffset first{static_cast<std::uint32_t>(bytes.size())};
  bytes.insert(bytes.end(), property.begin(), property.end());
  bytes.push_back(byte(Op::kPOPLEXENV));
  if (language_failure) bytes.insert(bytes.end(), property.begin(), property.end());
  const abc::CodeOffset allocation{static_cast<std::uint32_t>(bytes.size())};
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  bytes.insert(bytes.end(), property.begin(), property.end());
  bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
  const abc::CodeOffset handler{static_cast<std::uint32_t>(bytes.size())};
  // Both language exceptions arrive with a local frame above the capture.
  // The original allocation failure can instead reach this access before
  // installing that frame. A real language throw in the gap must still count.
  bytes.insert(bytes.end(), {byte(Op::kSTLEXVAR_IMM4_IMM4), 1, byte(Op::kRETURN)});
  auto body = test::Body(bytes);
  body.tries.push_back({first, handler.value - first.value, 0, 1});
  body.handlers.push_back({{}, handler, static_cast<std::uint32_t>(bytes.size()) - handler.value});
  for (const auto resources : {LexicalAllocationFailures::kObservable, LexicalAllocationFailures::kExcluded}) {
    const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, 1,
        nullptr, nullptr, PrivateNameUse::kObserve, nullptr, resources));
    const auto summary = AnalyzeCaptureEnvironmentBindings(flow);
    const auto excluded = resources == LexicalAllocationFailures::kExcluded;
    bool allocation_arc = false;
    std::size_t language_arcs = 0;
    for (const auto& node : flow.nodes) {
      const auto& instruction = flow.instructions[node.instruction.value];
      for (const auto edge : std::span(node.successors).first(node.successor_count)) {
        if (edge.kind != ExceptionArcKind::kException) continue;
        if (instruction.pc == allocation) allocation_arc = true;
        if (std::holds_alternative<NamedRead>(instruction.operation)) ++language_arcs;
      }
    }
    test::Check(allocation_arc != excluded && language_arcs == (language_failure ? 3U : 2U));
    if (!excluded || language_failure) {
      const auto* failure = std::get_if<EnvironmentFlowFailure>(&summary);
      test::Check(failure && failure->kind == EnvironmentFlowError::kAmbiguousJoin && failure->offset == handler);
    } else {
      const auto& capture = std::get<CaptureEnvironmentBindings>(summary);
      test::Check(capture.bindings.size() == 1);
      const auto& site = capture.bindings.front();
      test::Check(flow.instructions[flow.nodes[site.instruction].instruction.value].pc == handler &&
          site.binding.environment == EnvironmentRef{CapturedDepth{0}} && site.binding.slot == LexicalSlot{0});
    }
  }
}
}  // namespace
// A listed transition that arrives with the target's first-state chain keeps
// that state. The other crossing starts the second state on its own.
void CheckCaptureNeutralCrossing() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kPOPLEXENV), byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED)};
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),
               {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {4};
  region.length = catch_pc - 4;
  region.handler_count = 1;
  abc::CatchHandler handler;
  handler.offset = {catch_pc};
  handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc;
  body.tries.push_back(region);
  body.handlers.push_back(handler);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase kind) {
    const auto found = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == kind &&
          flow.instructions[node.instruction.value].pc.value == pc;
    });
    test::Check(found != flow.nodes.end());
    return ExceptionNodeId{
        static_cast<std::uint32_t>(found - flow.nodes.begin())};
  };
  const auto on_throw = [&](std::uint32_t pc) {
    const auto throwing = phase(pc, ExceptionPhase::kBefore);
    const auto& node = flow.nodes[throwing.value];
    const auto edges = std::span(node.successors).first(node.successor_count);
    const auto handler_edge = std::ranges::find(
        edges, ExceptionArcKind::kException, &ExceptionArc::kind);
    test::Check(handler_edge != edges.end());
    return EnvironmentFrameEdge{
        throwing, static_cast<std::uint8_t>(handler_edge - edges.begin()),
        ExceptionArcKind::kException};
  };
  // The loop frame is still installed at the second call and already popped
  // at the third one. Both failures reach the same handler.
  const EnvironmentFrameEdge transitions[]{on_throw(6), on_throw(9)};
  const ExceptionNodeId sites[]{phase(2, ExceptionPhase::kBefore),
                                phase(catch_pc, ExceptionPhase::kBefore)};
  const auto result =
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites);
  const auto& proof = std::get<EnvironmentCaptureTransitions>(result);
  test::Check(proof.exact && proof.sites.size() == 2 &&
              proof.after_inactive.empty());
  test::Check(proof.neutral.size() == 1 &&
              proof.neutral.front() == transitions[0]);
  const auto* before = proof.sites[1].before_transition.Fixed();
  const auto* after = proof.sites[1].after_transition.Fixed();
  test::Check(before && before->locals == 1 &&
              before->outer == CapturedDepth{0});
  test::Check(after && after->locals == 0 && after->outer == CapturedDepth{0});
  test::Check(proof.sites[0].before_transition.Fixed() &&
              !proof.sites[0].after_transition.Witness());
  // Alone, the later crossing arrives with a chain that differs from the
  // handler's, and an already exact trace keeps its first result.
  const auto single = AnalyzeEnvironmentCaptureTransitions(
      flow, std::span(transitions).last(1), {}, sites);
  const auto& kept = std::get<EnvironmentCaptureTransitions>(single);
  test::Check(kept.exact && kept.neutral.empty() && kept.sites.size() == 2);
  test::Check(kept.sites[1].before_transition.Fixed() &&
              kept.sites[1].after_transition.Fixed());
  test::Check(kept.sites[1].before_transition.Fixed()->locals == 1 &&
              kept.sites[1].after_transition.Fixed()->locals == 0);
  const auto limited = AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites);
}

// A handler branch reached in the second state is decided by the scalar the
// arriving failures carry. Its other arc is reported and not followed.
void CheckCaptureAfterStateGuard(bool constant) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes;
  // v0 is true before the guarded region, or stays the invocation's argument.
  if (constant)
    bytes.insert(bytes.end(), {byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0});
  const auto guarded = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),
               {byte(Op::kCALLARG0_IMM8), 0, byte(Op::kNEWLEXENV_IMM8), 1,
                byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kCALLARG0_IMM8), 0,
                byte(Op::kPOPLEXENV), byte(Op::kPOPLEXENV),
                byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED)});
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),
               {byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 5,
                byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED),
                byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {guarded};
  region.length = catch_pc - guarded;
  region.handler_count = 1;
  abc::CatchHandler handler;
  handler.offset = {catch_pc};
  handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_pc;
  body.tries.push_back(region);
  body.handlers.push_back(handler);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));

  const auto ssa =
      std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto phase = [&](std::uint32_t pc, ExceptionPhase kind) {
    const auto found = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == kind &&
          flow.instructions[node.instruction.value].pc.value == pc;
    });
    test::Check(found != flow.nodes.end());
    return ExceptionNodeId{
        static_cast<std::uint32_t>(found - flow.nodes.begin())};
  };
  const auto on_throw = [&](std::uint32_t pc) {
    const auto throwing = phase(pc, ExceptionPhase::kBefore);
    const auto& node = flow.nodes[throwing.value];
    const auto edges = std::span(node.successors).first(node.successor_count);
    const auto handler_edge = std::ranges::find(
        edges, ExceptionArcKind::kException, &ExceptionArc::kind);
    test::Check(handler_edge != edges.end());
    return EnvironmentFrameEdge{
        throwing, static_cast<std::uint8_t>(handler_edge - edges.begin()),
        ExceptionArcKind::kException};
  };
  // The first failure arrives with the handler's first-state chain, which the
  // frame allocation's own exception edge supplies: a neutral crossing. The
  // second follows the allocation and the third a pop below the invocation
  // entry, so the handler's own read has two second-state chains.
  const EnvironmentFrameEdge transitions[]{
      on_throw(guarded), on_throw(guarded + 6), on_throw(guarded + 10)};
  const ExceptionNodeId sites[]{phase(guarded + 4, ExceptionPhase::kBefore),
                                phase(catch_pc + 4, ExceptionPhase::kBefore)};
  const auto plain =
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites);
  const auto& varying = std::get<EnvironmentCaptureTransitions>(plain);
  test::Check(!varying.exact && varying.neutral.size() == 1 &&
              varying.neutral.front() == transitions[0] &&
              varying.after_inactive.empty());
  test::Check(!varying.sites[1].after_transition.Fixed() &&
              varying.sites[1].after_transition.Witness());
  const auto result = AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa);
  const auto& proof = std::get<EnvironmentCaptureTransitions>(result);
  test::Check(proof.neutral.size() == 1);
  test::Check(proof.after_inactive.size() == (constant ? 1U : 0U));
  test::Check(proof.exact == constant);
  if (!constant) return;
  // v0 is true on both arriving failures: the handler skips the read after the
  // branch, which only its fallthrough arm can reach.
  const auto branch = phase(catch_pc + 2, ExceptionPhase::kCommit);
  const auto& node = flow.nodes[branch.value];
  const auto& skipped = proof.after_inactive.front();
  test::Check(skipped.source == branch &&
              skipped.kind == ExceptionArcKind::kFallthrough);
  test::Check(node.successors[skipped.ordinal].kind ==
              ExceptionArcKind::kFallthrough);
  test::Check(proof.sites[1].before_transition.Fixed() &&
              !proof.sites[1].after_transition.Witness());
  const auto limited = AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites,
      {}, &ssa);
}

namespace {
// Phase node of the instruction at `pc`.
ExceptionNodeId GuardPhase(const ExceptionFlow& flow, std::uint32_t pc,
                           ExceptionPhase kind) {
  const auto found = std::ranges::find_if(flow.nodes, [&](const auto& node) {
    return node.phase == kind &&
        flow.instructions[node.instruction.value].pc.value == pc;
  });
  test::Check(found != flow.nodes.end());
  return ExceptionNodeId{
      static_cast<std::uint32_t>(found - flow.nodes.begin())};
}
// The arc by which a throw of the instruction at `pc` reaches its handler.
EnvironmentFrameEdge GuardThrow(const ExceptionFlow& flow, std::uint32_t pc) {
  const auto throwing = GuardPhase(flow, pc, ExceptionPhase::kBefore);
  const auto& node = flow.nodes[throwing.value];
  const auto edges = std::span(node.successors).first(node.successor_count);
  const auto handler = std::ranges::find(
      edges, ExceptionArcKind::kException, &ExceptionArc::kind);
  test::Check(handler != edges.end());
  return EnvironmentFrameEdge{
      throwing, static_cast<std::uint8_t>(handler - edges.begin()),
      ExceptionArcKind::kException};
}
// The arc that leaves the Commit of the instruction at `pc`.
EnvironmentFrameEdge GuardLeaves(const ExceptionFlow& flow, std::uint32_t pc) {
  const auto leaving = GuardPhase(flow, pc, ExceptionPhase::kCommit);
  const auto& node = flow.nodes[leaving.value];
  const auto edges = std::span(node.successors).first(node.successor_count);
  const auto normal = std::ranges::find_if(edges, [](const ExceptionArc& arc) {
    return arc.kind != ExceptionArcKind::kException;
  });
  test::Check(normal != edges.end());
  return EnvironmentFrameEdge{
      leaving, static_cast<std::uint8_t>(normal - edges.begin()), normal->kind};
}
// A handler of its own for the instructions in [start, end).
void GuardTry(abc::MethodBody& body, std::uint32_t start, std::uint32_t end,
              std::uint32_t handler, std::uint32_t finish) {
  abc::TryRegion region;
  region.offset = {start};
  region.length = end - start;
  region.first_handler = static_cast<std::uint32_t>(body.handlers.size());
  region.handler_count = 1;
  abc::CatchHandler entry;
  entry.offset = {handler};
  entry.length = finish - handler;
  body.tries.push_back(region);
  body.handlers.push_back(entry);
}
ExceptionSsa GuardSsa(const ExceptionFlow& flow, std::uint64_t frame) {

  return std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame));
}
EnvironmentCaptureTransitions GuardProof(
    const std::variant<EnvironmentCaptureTransitions, EnvironmentFrameError>&
        result) {
  test::Check(std::holds_alternative<EnvironmentCaptureTransitions>(result));
  return std::get<EnvironmentCaptureTransitions>(result);
}

void CheckFrameArrivalsThroughTwoHandlers() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  auto body = test::Body({byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kPOPLEXENV), byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kPOPLEXENV), byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED), static_cast<std::uint8_t>(kThrow),
      static_cast<std::uint8_t>(kThrow >> 8), byte(Op::kRETURNUNDEFINED)});
  GuardTry(body, 2, 16, 17, 19);
  GuardTry(body, 17, 19, 19, 20);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto result = ProposeEnvironmentFrameArrivals(flow);
  const auto& partition = std::get<RepresentativeFrameArrivals>(result);
  test::Check(partition.alternatives == std::vector{GuardThrow(flow, 9), GuardThrow(flow, 14)});
  const ExceptionNodeId handler = GuardPhase(flow, 19, ExceptionPhase::kCatch);
  const auto trace = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, partition.alternatives, {}, std::span{&handler, 1}));
  // The merged rethrow still carries every physical state. The candidate
  // chooses a declaration route and does not certify a physical omission.
  const auto* ordinary = trace.sites[0].before_transition.Fixed();
  test::Check(ordinary && ordinary->locals == 1 &&
              trace.sites[0].after_transition.Witness() &&
              !trace.sites[0].after_transition.Fixed());
  const auto limited = ProposeEnvironmentFrameArrivals(
      flow);
}

void CheckFrameArrivalsKeepOrdinaryJoins() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto body = test::Body({byte(Op::kLDA_V8), 1, byte(Op::kJEQZ_IMM8), 4,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kRETURNUNDEFINED)});
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  test::Check(std::get<EnvironmentFrameError>(ProposeEnvironmentFrameArrivals(flow)) ==
              EnvironmentFrameError::kCorrespondence);
}

void CheckFrameArrivalsAtSharedContinuation(std::uint32_t calls, bool split) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kCallback = 1;
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
  const auto position = [&] { return static_cast<std::uint32_t>(bytes.size()); };
  const auto call = [&] {
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), kCallback});
    const auto pc = position();
    bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
    return pc;
  };
  const auto protected_start = position();
  call();
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
  std::vector<std::uint32_t> nested_calls;
  for (std::uint32_t i = 0; i < calls; ++i) {
    if (split) bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), 2});
    nested_calls.push_back(call());
  }
  const auto protected_end = position();
  // Both ordinary exits into the shared continuation need the same height.
  // The deeper throw must remain an alternate arrival at the handler.
  bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kJMP_IMM8), 4});
  const auto handler = position();
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), 2});
  const auto read = position();
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURN)});
  auto body = test::Body(bytes);
  GuardTry(body, protected_start, protected_end, handler, read);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto result = ProposeEnvironmentFrameArrivals(flow);
  const auto& selected = std::get<RepresentativeFrameArrivals>(result).alternatives;
  std::vector<EnvironmentFrameEdge> expected;
  for (const auto pc : nested_calls) expected.push_back(GuardThrow(flow, pc));
  test::Check(selected == expected);
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const auto view = ExceptionBindingView::Build(flow, frames, selected);
  const auto& ordinary = std::get<ExceptionBindingView>(view);
  const auto observe = GuardPhase(flow, read, ExceptionPhase::kBefore);
  const auto routes = AnalyzeEnvironmentBindingTransitions(flow, ordinary, selected, std::span{&observe, 1});
  const auto& site = std::get<EnvironmentBindingTransitions>(routes).sites.front();
  test::Check(site.before && site.after && site.before != site.after);
}

enum class FrameBackedge { kRetain, kRenew };
std::uint64_t CheckFrameArrivalsOnExceptionalBackedges(std::uint32_t calls, bool split, FrameBackedge backedge_mode) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kCondition = 3;
  constexpr std::uint8_t kCallback = 1;
  constexpr std::uint8_t kSaved = 2;
  std::vector<std::uint8_t> bytes;
  const auto position = [&] { return static_cast<std::uint32_t>(bytes.size()); };
  const auto patch = [&](std::uint32_t from, std::uint32_t to) {
    const auto distance = static_cast<std::uint16_t>(to - from);
    bytes[from + 1] = static_cast<std::uint8_t>(distance);
    bytes[from + 2] = static_cast<std::uint8_t>(distance >> 8);
  };
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), kCondition, byte(Op::kSTLEXVAR_IMM4_IMM4), 0});
  const auto loop = position();
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
      byte(Op::kLDA_V8), kCondition});
  const auto branch = position();
  bytes.insert(bytes.end(), {byte(Op::kJEQZ_IMM16), 0, 0});
  const auto protected_start = position();
  bytes.push_back(byte(Op::kPOPLEXENV));
  std::vector<std::uint32_t> shallow;
  for (std::uint32_t i = 0; i < calls; ++i) {
    if (split) bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), 3, 0});
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), kCallback});
    shallow.push_back(position());
    bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
  }
  bytes.push_back(byte(Op::kRETURNUNDEFINED));
  patch(branch, position());
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), kCallback, byte(Op::kCALLARG0_IMM8), 0});
  const auto protected_end = position();
  if (backedge_mode == FrameBackedge::kRenew) {
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
        byte(Op::kSTA_V8), kSaved,
        byte(Op::kPOPLEXENV), byte(Op::kNEWLEXENV_IMM8), 1,
        byte(Op::kLDA_V8), kSaved,
        byte(Op::kSTLEXVAR_IMM4_IMM4), 0});
  }
  const auto backedge = position();
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), 0, 0});
  patch(backedge, loop);
  const auto handler = position();
  bytes.insert(bytes.end(), {byte(Op::kJMP_IMM16), 0, 0});
  patch(handler, loop);
  auto body = test::Body(bytes);
  GuardTry(body, protected_start, protected_end, handler, position());
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto result = ProposeEnvironmentFrameArrivals(flow);
  const auto* partition = std::get_if<RepresentativeFrameArrivals>(&result);
  test::Check(partition);
  std::vector<EnvironmentFrameEdge> expected;
  for (const auto pc : shallow) expected.push_back(GuardThrow(flow, pc));
  test::Check(partition->alternatives == expected);
  const auto ssa = GuardSsa(flow, 5);
  const auto renewed = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded, {}, partition->alternatives);
  const ExceptionNodeId observed[]{GuardPhase(flow, loop, ExceptionPhase::kBefore)};
  if (backedge_mode == FrameBackedge::kRetain) {
    test::Check(std::get<EnvironmentRenewalFailure>(renewed).kind == EnvironmentRenewalError::kSourceScope);
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto projection = ExceptionBindingView::Build(flow, frames, partition->alternatives);
    const auto& ordinary = std::get<ExceptionBindingView>(projection);
    const auto head = ordinary.Before()[observed[0].value];
    test::Check(head && std::holds_alternative<EnvironmentId>(*head));
    const auto cell = ordinary.Environments().Resolve(*head, LexicalAddress{{0}, {0}});
    test::Check(std::get<LexicalBinding>(cell).environment == *head);
  } else {
    test::Check(std::holds_alternative<EnvironmentRenewal>(renewed));
  }
  const auto replay = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, partition->alternatives, {}, observed, {}, &ssa));
  // Replaying the full graph still sees repeated frame changes. The height
  // chosen for declaration inference cannot certify this physical read.
  const auto& site = replay.sites.front();
  const auto* ordinary = site.before_transition.Fixed();
  test::Check(ordinary && ordinary->locals == 1 &&
      site.after_transition.Witness() && !site.after_transition.Fixed());
  return flow.nodes.size();
}
}  // namespace

// The first entry into a handler saves a register, and a later failure leads
// from there into the second state. The saved value reaches the second
// handler's branch. A cut ends the second state of the first entry, so the
// read behind the branch has one chain and the trace is exact: the register
// is not examined, and nothing is retired.
void CheckCaptureCutFirstStateValue() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{
      byte(Op::kLDFALSE), byte(Op::kSTA_V8), 0,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED), byte(Op::kLDA_V8), 2,
      byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED),
      byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 5,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED),
      byte(Op::kRETURNUNDEFINED)};
  auto body = test::Body(bytes);
  // The property read is the cut. The second failure then reaches the second
  // handler from the first state alone, with the saved false.
  GuardTry(body, 5, 16, 17, 28);
  GuardTry(body, 25, 27, 28, 36);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 8));
  const auto ssa = GuardSsa(flow, 8);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 14),
                                            GuardThrow(flow, 25)};
  const ExceptionNodeId cuts[]{GuardPhase(flow, 19, ExceptionPhase::kCommit)};
  const ExceptionNodeId sites[]{GuardPhase(flow, 32, ExceptionPhase::kBefore)};
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, cuts, sites));
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, cuts, sites, {}, &ssa));
  test::Check(plain.exact && plain.neutral.empty() &&
              plain.after_inactive.empty() && plain.sites.size() == 1);
  test::Check(proof.exact && proof.neutral.empty() && proof.after_inactive.empty());
  // The saved false takes the fallthrough arc to the read.
  test::Check(!proof.sites[0].before_transition.Witness() &&
              proof.sites[0].after_transition.Fixed() &&
              proof.sites[0].after_transition.Witness());
}

// The same two handlers without the cut. The first failure's second state
// reaches the second failure too, so the arc into the second handler carries
// routes of both states and the read has a chain per route. The register that
// the first entry saved decides the branch only when every entry saved one
// value: its phi keeps every input, also the ones of the first state.
void CheckCaptureCarriedFirstStateValue(bool saved) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{
      byte(saved ? Op::kLDTRUE : Op::kLDFALSE), byte(Op::kSTA_V8), 0,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED), byte(Op::kLDA_V8), 2,
      byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED),
      byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 8,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kNOP), byte(Op::kNOP), byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
      byte(Op::kRETURNUNDEFINED)};
  auto body = test::Body(bytes);
  GuardTry(body, 5, 16, 17, 28);
  GuardTry(body, 25, 27, 28, 41);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 8));
  const auto ssa = GuardSsa(flow, 8);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 14),
                                            GuardThrow(flow, 25)};
  const ExceptionNodeId sites[]{GuardPhase(flow, 38, ExceptionPhase::kBefore)};
  // The first failure kept the frame of the allocation when it reached the
  // second handler and jumps over the two pushes. The other entries arrive
  // without that frame.
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  test::Check(!plain.exact && plain.neutral.empty() &&
              plain.after_inactive.empty() && plain.sites.size() == 1);
  test::Check(!plain.sites[0].before_transition.Witness() &&
              !plain.sites[0].after_transition.Fixed() &&
              plain.sites[0].after_transition.Witness());
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(proof.neutral.empty());
  test::Check(proof.after_inactive.size() == (saved ? 1U : 0U));
  // The chains of the two handlers still differ, so the read stays varying.
  test::Check(!proof.exact);
  test::Check(!proof.sites[0].before_transition.Witness() &&
              !proof.sites[0].after_transition.Fixed() &&
              proof.sites[0].after_transition.Witness());
  if (!saved) return;
  // Every entry saved true: the second state never takes the fallthrough
  // arc of the branch.
  const auto branch = GuardPhase(flow, 30, ExceptionPhase::kCommit);
  const auto& skipped = proof.after_inactive.front();
  test::Check(skipped.source == branch &&
              skipped.kind == ExceptionArcKind::kFallthrough);
  test::Check(flow.nodes[branch.value].successors[skipped.ordinal].kind ==
              ExceptionArcKind::kFallthrough);
}

// A handler sets a register, and its code lies in the range of an outer
// handler that a failure of the first state also reaches directly. The second
// state reaches the definition, but one of its routes enters the outer
// handler below it. The register decides the outer handler's branch only when
// the value of the first state agrees with the one the inner handler set.
void CheckCaptureGuardDominance(bool saved) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{
      byte(saved ? Op::kLDTRUE : Op::kLDFALSE), byte(Op::kSTA_V8), 0,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED), byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), 0,
      byte(Op::kJEQZ_IMM8), 4, byte(Op::kNOP), byte(Op::kNOP),
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED)};
  auto body = test::Body(bytes);
  // The first call has the inner handler alone. The second call, and the code
  // of that handler, have the outer one.
  GuardTry(body, 5, 9, 12, 17);
  GuardTry(body, 5, 12, 17, 26);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto ssa = GuardSsa(flow, 5);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 7),
                                            GuardThrow(flow, 9)};
  const ExceptionNodeId sites[]{GuardPhase(flow, 23, ExceptionPhase::kBefore)};
  // The direct failure keeps the frame pushed before the guarded calls. The
  // failure of the inner handler arrives after another push: the read has two
  // second-state chains.
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  test::Check(!plain.exact && plain.neutral.empty() &&
              plain.after_inactive.empty() && plain.sites.size() == 1);
  test::Check(!plain.sites[0].before_transition.Witness() &&
              !plain.sites[0].after_transition.Fixed() &&
              plain.sites[0].after_transition.Witness());
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(proof.neutral.empty());
  test::Check(proof.after_inactive.size() == (saved ? 1U : 0U));
  // The two arrivals still differ in their chains, so the read stays varying.
  test::Check(!proof.exact);
  test::Check(!proof.sites[0].before_transition.Witness() &&
              !proof.sites[0].after_transition.Fixed() &&
              proof.sites[0].after_transition.Witness());
  if (!saved) return;
  // Both states carry true: the second state never takes the arc that jumps
  // over the read.
  const auto branch = GuardPhase(flow, 19, ExceptionPhase::kCommit);
  const auto& skipped = proof.after_inactive.front();
  test::Check(skipped.source == branch &&
              skipped.kind == ExceptionArcKind::kTaken);
  test::Check(flow.nodes[branch.value].successors[skipped.ordinal].kind ==
              ExceptionArcKind::kTaken);
}

// Work of the guard refinement for a handler of `branches` branches on one
// register it set. Each fallthrough arm pushes a frame, so the read at the
// end has a chain per arm until every branch is decided.
std::uint64_t CheckCaptureGuardScale(std::size_t branches) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED)};
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),
               {byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0});
  for (std::size_t i = 0; i < branches; ++i)
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0, byte(Op::kJEQZ_IMM8), 4,
                               byte(Op::kNEWLEXENV_IMM8), 1});
  const auto read_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
                             byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  GuardTry(body, 2, 6, catch_pc, static_cast<std::uint32_t>(bytes.size()));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto ssa = GuardSsa(flow, 5);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 4)};
  const ExceptionNodeId sites[]{
      GuardPhase(flow, read_pc, ExceptionPhase::kBefore)};
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  test::Check(!plain.exact && plain.neutral.empty() &&
              plain.after_inactive.empty());
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(proof.exact && proof.neutral.empty());
  test::Check(proof.after_inactive.size() == branches);
  for (const auto& edge : proof.after_inactive)
    test::Check(edge.kind == ExceptionArcKind::kTaken);
  const auto* after = proof.sites[0].after_transition.Fixed();
  test::Check(after && after->locals == branches + 1);
  return flow.nodes.size();
}

// An exact trace costs the same with the register SSA: its branches are not
// visited at all.
void CheckCaptureGuardExact(std::size_t branches) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED)};
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),
               {byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0});
  for (std::size_t i = 0; i < branches; ++i)
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0, byte(Op::kJEQZ_IMM8), 3,
                               byte(Op::kNOP)});
  const auto last = static_cast<std::uint32_t>(bytes.size());
  bytes.push_back(byte(Op::kRETURNUNDEFINED));
  auto body = test::Body(bytes);
  GuardTry(body, 2, 4, catch_pc, static_cast<std::uint32_t>(bytes.size()));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 8));
  const auto ssa = GuardSsa(flow, 8);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 2)};
  const ExceptionNodeId sites[]{
      GuardPhase(flow, last, ExceptionPhase::kBefore)};
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(plain.exact && proof.exact && plain.neutral.empty() &&
              proof.neutral.empty() && plain.after_inactive.empty() &&
              proof.after_inactive.empty());
}

// A listed transition can be an arc that leaves a Commit which changes the
// frame. The chain it delivers is the one after that change. The first route
// below reaches the handler entry through such a Commit, the second one in
// the first state with the chain that the first route had before the Commit.
// Leaving a POPLEXENV is no neutral crossing; leaving a NEWLEXENV is one.
void CheckCaptureNeutralEffect(bool pop) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), 1, byte(Op::kJEQZ_IMM8), 6};
  std::uint32_t entry = 0, read_pc = 0;
  if (pop) {
    bytes.insert(bytes.end(), {byte(Op::kNOP), byte(Op::kNOP),
        byte(Op::kJMP_IMM8), 5, byte(Op::kCALLARG0_IMM8), 0,
        byte(Op::kPOPLEXENV)});
    entry = 13;
    read_pc = 15;
  } else {
    bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1,
        byte(Op::kJMP_IMM8), 6, byte(Op::kCALLARG0_IMM8), 0,
        byte(Op::kNEWLEXENV_IMM8), 1});
    entry = 14;
    read_pc = 16;
  }
  bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED)});
  test::Check(bytes.size() == read_pc + 3);
  auto body = test::Body(bytes);
  GuardTry(body, 10, 12, entry, static_cast<std::uint32_t>(bytes.size()));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  // The call's failure, the arc out of the Commit at 12, and the arc out of
  // the Commit of the handler's own allocation.
  const EnvironmentFrameEdge leaving = GuardLeaves(flow, 12);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 10), leaving,
                                            GuardLeaves(flow, entry)};
  const ExceptionNodeId sites[]{
      GuardPhase(flow, read_pc, ExceptionPhase::kBefore)};
  const auto proof = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  // The failing close keeps the depth of its route: the read has two
  // second-state chains in both cases.
  test::Check(!proof.exact && proof.sites.size() == 1 &&
              proof.after_inactive.empty());
  test::Check(!proof.sites[0].before_transition.Witness() &&
              !proof.sites[0].after_transition.Fixed() &&
              proof.sites[0].after_transition.Witness());
  test::Check(proof.neutral.size() == (pop ? 0U : 1U));
  if (!pop)
    test::Check(proof.neutral.front() == leaving &&
                leaving.kind == ExceptionArcKind::kFallthrough);
}

// Work of the guard pass for a handler whose guards unlock one another: each
// guard writes the register that the next guard reads, and its arms differ in
// value and in frame depth. One pass decides the first guard alone. The later
// guards would need the arc that the first one retires, so the trace stays
// varying, and the work grows linearly with the number of branches.
std::uint64_t CheckCaptureChainedGuards(std::size_t branches) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED), byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0};
  constexpr std::uint32_t catch_pc = 7;
  for (std::size_t i = 0; i < branches; ++i)
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 7,
        byte(Op::kLDFALSE), byte(Op::kSTA_V8), 0, byte(Op::kJMP_IMM8), 7,
        byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0, byte(Op::kNEWLEXENV_IMM8), 1});
  const auto read_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
                             byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  GuardTry(body, 2, 6, catch_pc, static_cast<std::uint32_t>(bytes.size()));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto ssa = GuardSsa(flow, 5);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 4)};
  const ExceptionNodeId sites[]{
      GuardPhase(flow, read_pc, ExceptionPhase::kBefore)};
  const auto plain = GuardProof(
      AnalyzeEnvironmentCaptureTransitions(flow, transitions, {}, sites));
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(!plain.exact && plain.neutral.empty());
  test::Check(plain.after_inactive.empty());
  test::Check(!proof.exact && proof.neutral.empty() &&
              proof.after_inactive.size() == 1);
  // The first guard sees the true that the handler stored and never takes
  // the arm that stores false.
  const auto branch = GuardPhase(flow, catch_pc + 5, ExceptionPhase::kCommit);
  const auto& skipped = proof.after_inactive.front();
  test::Check(skipped.source == branch &&
              skipped.kind == ExceptionArcKind::kFallthrough);
  test::Check(flow.nodes[branch.value].successors[skipped.ordinal].kind ==
              ExceptionArcKind::kFallthrough);
  return flow.nodes.size();
}

void CheckCaptureGuardOnTransition() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  // In the first state v0 is false and the branch's fallthrough crosses
  // into the second state. The catch enters that state with v0 true and
  // takes the other arm, which pushes a frame before the same observation.
  const std::vector<std::uint8_t> bytes{
      byte(Op::kLDFALSE), byte(Op::kSTA_V8), 0, byte(Op::kLDA_V8), 1,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kJMP_IMM8), 7,
      byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0, byte(Op::kJMP_IMM8), 2,
      byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 4, byte(Op::kJMP_IMM8), 6,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kJMP_IMM8), 2,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED)};
  auto body = test::Body(bytes);
  GuardTry(body, 5, 7, 9, 14);
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto ssa = GuardSsa(flow, 5);
  const auto branch = GuardPhase(flow, 16, ExceptionPhase::kCommit);
  const auto& node = flow.nodes[branch.value];
  const auto arcs = std::span(node.successors).first(node.successor_count);
  const auto skip = std::ranges::find_if(arcs, [](const ExceptionArc& arc) {
    return arc.kind == ExceptionArcKind::kFallthrough;
  });
  test::Check(skip != arcs.end());
  const EnvironmentFrameEdge crossing{
      branch, static_cast<std::uint8_t>(skip - arcs.begin()), skip->kind};
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, 5), crossing};
  const ExceptionNodeId sites[]{GuardPhase(flow, 24, ExceptionPhase::kBefore)};
  const auto proof = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, sites, {}, &ssa));
  test::Check(std::ranges::find(proof.after_inactive, crossing) != proof.after_inactive.end());
  test::Check(!proof.exact && !proof.sites.front().after_transition.Fixed());

  using enum EnvironmentCaptureStage;
  const EnvironmentCaptureArc guarded{true, false, true, false};
  test::Check(guarded.Follow(kBeforeTransition) == kAfterTransition);
  test::Check(!guarded.Follow(kAfterTransition));
  const EnvironmentCaptureArc blocked{true, false, false, true};
  test::Check(!blocked.Follow(kBeforeTransition) && !blocked.Follow(kAfterTransition));
}

void CheckCaptureGuardMemory() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kLDTRUE), byte(Op::kSTA_V8), 0,
      byte(Op::kCALLARG0_IMM8), 0, byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kPOPLEXENV), byte(Op::kPOPLEXENV), byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED)};
  constexpr std::uint32_t guarded = 3;
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0, byte(Op::kJNEZ_IMM8), 5,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kRETURNUNDEFINED),
      byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  GuardTry(body, guarded, catch_pc, catch_pc,
           static_cast<std::uint32_t>(bytes.size()));
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto ssa = GuardSsa(flow, 5);
  const EnvironmentFrameEdge transitions[]{GuardThrow(flow, guarded),
      GuardThrow(flow, guarded + 6), GuardThrow(flow, guarded + 10)};
  const auto read = GuardPhase(flow, catch_pc + 4, ExceptionPhase::kBefore);
  const std::vector<ExceptionNodeId> observed(8 * flow.nodes.size(), read);
  const auto decided = GuardProof(AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, {}, observed, {}, &ssa));
  test::Check(decided.exact && decided.after_inactive.size() == 1 &&
              decided.neutral.size() == 1);
}

int main() {
  CheckPairedCatchPayloads();
  CheckFrameArrivalsThroughTwoHandlers();
  CheckFrameArrivalsKeepOrdinaryJoins();
  for (const auto calls : {1u, 200u, 201u, 400u})
    for (const bool split : {false, true}) CheckFrameArrivalsAtSharedContinuation(calls, split);
  for (const auto mode : {FrameBackedge::kRetain, FrameBackedge::kRenew})
    for (const bool split : {false, true}) {
      const auto small = CheckFrameArrivalsOnExceptionalBackedges(200, split, mode);
      const auto boundary = CheckFrameArrivalsOnExceptionalBackedges(201, split, mode);
      test::Check(CheckFrameArrivalsOnExceptionalBackedges(402, split, mode) < 3 * std::max(small, boundary));
    }
  CheckCaptureNeutralCrossing();
  CheckCaptureAfterStateGuard(true);
  CheckCaptureAfterStateGuard(false);
  CheckCaptureCutFirstStateValue();
  CheckCaptureCarriedFirstStateValue(false);
  CheckCaptureCarriedFirstStateValue(true);
  CheckCaptureGuardDominance(false);
  CheckCaptureGuardDominance(true);
  for (const std::size_t branches : {1U, 2U, 200U})
    CheckCaptureGuardExact(branches);
  CheckCaptureNeutralEffect(true);
  CheckCaptureNeutralEffect(false);
  CheckCaptureGuardMemory();
  CheckCaptureGuardOnTransition();
  const auto guards_200 = CheckCaptureGuardScale(200);
  const auto guards_201 = CheckCaptureGuardScale(201);
  const auto chained_200 = CheckCaptureChainedGuards(200);
  const auto chained_201 = CheckCaptureChainedGuards(201);
  test::Check(CheckCaptureChainedGuards(402) <
              3 * std::max(chained_200, chained_201));
  test::Check(CheckCaptureGuardScale(402) <
              3 * std::max(guards_200, guards_201));
  CheckCaptureDistanceToAllocation();
  CheckCaptureLayoutJoin(2, 1);
  CheckCaptureLayoutJoin(1, 0);
  CheckCaptureLayoutJoin(2, 2);
  for (const auto profile : {abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
    for (const bool language_failure : {false, true}) CheckCaptureLexicalAllocationFailure(profile, language_failure);
  CheckAllocationAbsenceAtJoin();
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckSlotWriterProvenance(padding);
  CheckFrameEntryAndParallelEdges();
  for (const auto count : {3U, 200U, 201U, 402U}) CheckManyBindingArrivals(count);
  CheckManyBindingArrivals(3, true);
  CheckLoopFramePartition(1, LoopFrames::kRetainedInner);
  CheckLoopFramePartition(1, LoopFrames::kReplacedOuter);
  CheckLoopFramePartition(1, LoopFrames::kBalanced);
  const auto loop_200 = CheckLoopFramePartition(200, LoopFrames::kBalanced);
  const auto loop_201 = CheckLoopFramePartition(201, LoopFrames::kBalanced);
  test::Check(CheckLoopFramePartition(402, LoopFrames::kBalanced) < 3 * std::max(loop_200, loop_201));
  CheckCapturePastEntry();
  CheckCaptureAfterReplacingEntry();
  const auto capture_200 = CheckCaptureTransition(200);
  const auto capture_201 = CheckCaptureTransition(201);
  test::Check(CheckCaptureTransition(402) < 3 * std::max(capture_200, capture_201));
  const auto repeated_200 = CheckCaptureTransition(200, false);
  const auto repeated_201 = CheckCaptureTransition(201, false);
  test::Check(CheckCaptureTransition(402, false) < 3 * std::max(repeated_200, repeated_201));
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckConditionalFrameRoutes(padding);
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckUnobservedEntryPop(padding);
  for (const auto padding : {0U, 200U, 201U, 402U}) {
    for (const int delta : {-1, 0, 1}) CheckCaptureRouteCycle(padding, delta);
  }
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckRebasedFrameSelection(padding);
  for (const auto count : {1U, 200U, 201U, 402U})
    for (const bool throws : {false, true}) CheckSlotOverwrites(count, throws);
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckFrameCleanupRoutes(padding);
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckEnvironmentLayoutProjection(padding);
  for (const auto padding : {0U, 200U, 201U, 402U})
    CheckEnvironmentLayoutProjection(padding, false, false, false, true);
  for (const auto observer : {FrameObserver::kClosureCreation, FrameObserver::kSendableClass}) {
    for (const bool pop : {false, true}) {
      const auto small = CheckSharedObserverAncestry(200, pop, observer);
      const auto boundary = CheckSharedObserverAncestry(201, pop, observer);
      test::Check(CheckSharedObserverAncestry(402, pop, observer) < 3 * std::max(small, boundary));
    }
  }
  CheckEnvironmentLayoutProjection(0, true);
  CheckEnvironmentLayoutProjection(0, false, true);
  CheckEnvironmentLayoutProjection(0, false, false, true);
  CheckSendableClassAncestry(1);
  const auto shared_reads = std::max(CheckSendableClassAncestry(200), CheckSendableClassAncestry(201));
  test::Check(CheckSendableClassAncestry(402) < 3 * shared_reads);
  CheckProjectedCallerPops(false);
  CheckProjectedCallerPops(true);
  CheckProjectedLoopPops(false);
  CheckProjectedLoopPops(true);
  CheckFrameExceptionRoutes();
  CheckPoppedRethrowRepresentative();
  for (std::uint8_t slots : {1, 2}) CheckRethrownFrameSelection(slots);
  for (const std::uint16_t count : {200, 201, 402}) CheckFrameAncestorIndex(count);
  for (const auto profile : {abcd::abc::ProfileId::kDynamic1202, abcd::abc::ProfileId::kDynamic1206,
                            abcd::abc::ProfileId::kDynamic1301}) {
    Run(profile);
    Run(profile, 1, Exit::kThrow);
  }
  for (const std::size_t count : {200, 201, 402}) Run(abcd::abc::ProfileId::kDynamic1301, count);
  for (const std::size_t copies : {0, 1, 200, 201, 402})
    CheckHandlerEnvironment(HandlerEnvironment::kCleanup, copies);
  for (const std::size_t copies : {200, 201, 402})
    CheckHandlerEnvironment(HandlerEnvironment::kRead, copies);
  for (const std::size_t copies : {0, 1}) {
    CheckHandlerEnvironment(HandlerEnvironment::kNeutralCycle, copies);
    CheckHandlerEnvironment(HandlerEnvironment::kRead, copies);
    CheckHandlerEnvironment(HandlerEnvironment::kDebugger, copies);
    CheckHandlerEnvironment(HandlerEnvironment::kTooManyPops, copies);
    CheckHandlerEnvironment(HandlerEnvironment::kPopCycle, copies);
    CheckHandlerEnvironment(HandlerEnvironment::kTooManyPops, copies, {1});
    CheckHandlerEnvironment(HandlerEnvironment::kTooManyPops, copies, {1}, true);
    CheckHandlerEnvironment(HandlerEnvironment::kTooManyPops, copies, {2}, true);
    CheckHandlerEnvironment(HandlerEnvironment::kRead, copies, {1});
    CheckHandlerEnvironment(HandlerEnvironment::kPopCycle, copies, {2});
  }
}
