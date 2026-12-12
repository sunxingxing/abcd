// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/exception_plan.h"
#include "../../../src/source/caller_exit.h"
#include "../../../src/source/exception_control.h"
#include "../../../src/source/completion_ports.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/forward_control.h"
#include "../../../src/source/tree_flow.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/family_print.h"
#include "analysis/ssa_fixture.h"

#include <sstream>
#include <algorithm>
#include <string_view>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
// Pinned dynamic ISA: throw pref_none uses the throw prefix and subopcode zero.
constexpr std::uint8_t kThrowPrefix = 0xfe, kThrowCode = 0x00;
void CloseLabelOrigin(const ExceptionTreeInput& original) {
  for (const bool reverse : {false, true}) {
    const ControlId close{reverse ? 1U : 0U}, other{reverse ? 0U : 1U}, jump{2}, unrelated{3};
    const EdgeId projected{0}, entry{2};
    const RegionTransfer label{{0}, projected};
    ExceptionControl control;
    control.units.resize(2);
    control.units[close.value] = ProtocolCloseUnit{};
    control.skeleton.edges = {{projected, close, EdgePlacement::kNext}};
    control.arcs.resize(1);
    const ExceptionTreeInput input{original.body, original.input, original.regions, control};
    ForOfEmissionView iteration;
    iteration.closes = ForOfEmissionCloses(2, std::vector<std::uint32_t>(2),
        std::vector<ForOfEmissionClose>(1));
    ForOfEmissionClose action{};
    action.edge = entry;
    action.transfer = jump;
    test::Check(iteration.closes.Place(close, 0, std::move(action)));
    const auto origin = [&](ControlId id) {
      return RegionTransferOrigin(control.skeleton, id, label, &input, &iteration);
    };
    auto proved = origin(jump);
    test::Check(proved && std::get<EdgeOrigin>(*proved).edge == entry);
    test::Check(!origin(unrelated));
    control.skeleton.edges[0].owner = other;
    test::Check(!origin(jump));
    control.arcs[0].edge = projected;
    proved = origin(jump);
    test::Check(proved && std::get<EdgeOrigin>(*proved).edge == projected);
  }
}
void Control(const abc::MethodBody& body, const ValueProgram& graph,
             const PhasedValueInput& input, const ExceptionPlan& regions) {
  const auto built = BuildExceptionControl(body, graph, input, regions);
  if (const auto* error = std::get_if<ExceptionControlError>(&built))
    std::cerr << "exception control error " << static_cast<unsigned>(*error) << '\n';
  test::Check(std::holds_alternative<ExceptionControl>(built));
  const auto& control = std::get<ExceptionControl>(built);
  test::Check(control.regions.size() == regions.regions.size());
  test::Check(control.units.size() <= control.skeleton.nodes.size());
  test::Check(control.arcs.size() == control.skeleton.edges.size());
  const ExceptionTreeInput tree_input{body, input, regions, control};
  CloseLabelOrigin(tree_input);
  for (std::size_t r = 0; r < control.regions.size(); ++r) {
    const auto& region = *control.regions[r];
    test::Check(std::get<TryControlUnit>(control.units[region.wrapper.value]).region == TryId{static_cast<std::uint32_t>(r)});
    test::Check(std::get<PhaseControlUnit>(control.units[region.handler.value]).block ==
        regions.regions[r].binding->block);
    // A labelled terminal may follow the normal completion of a whole try
    // wrapper. The terminal belongs to that try, with no additional VM edge.
    const auto terminal = RegionTransferOrigin(control.skeleton, region.wrapper,
        RegionTransfer{{}, WorkBlockId{region.wrapper.value}}, &tree_input, nullptr);
    const auto* origin = terminal ? std::get_if<TryOrigin>(&*terminal) : nullptr;
    test::Check(origin && origin->region == TryId{static_cast<std::uint32_t>(r)});
  }
  std::size_t normal = 0;
  std::vector<bool> seen(graph.edges.size());
  for (std::size_t a = 0; a < control.arcs.size(); ++a) if (const auto& arc = control.arcs[a]; arc.edge) {
    test::Check(arc.edge->value < seen.size());
    if (!seen[arc.edge->value]) { ++normal; seen[arc.edge->value] = true; }
    else {
      // The arm's real edge places its copies once; a following exit-port arc
      // carries the same origin solely for the enclosing-loop transfer.
      const auto source = control.skeleton.edges[a].owner;
      test::Check(source.value < control.units.size());
      const auto* exit = std::get_if<TryExitUnit>(&control.units[source.value]);
      test::Check(exit && exit->source == TryExitSource{*arc.edge});
    }
    test::Check(!std::holds_alternative<RaiseTransfer>(regions.transfers[arc.edge->value]));
  }
  std::size_t expected = 0;
  for (const auto& transfer : regions.transfers) expected += !std::holds_alternative<RaiseTransfer>(transfer);
  test::Check(normal == expected);
  for (std::size_t i = 0; i < control.units.size(); ++i) {
    if (const auto* port = std::get_if<TryExitUnit>(&control.units[i])) {
      auto forged = control;
      // A normal port cannot be relabelled as an instruction/abrupt phase.
      forged.units[i] = PhaseControlUnit{port->target};
      test::Check(std::holds_alternative<ExceptionControlError>(
          VerifyExceptionControl(body, graph, input, regions, forged)));
      forged = control;
      std::get<TryExitUnit>(forged.units[i]).target = WorkBlockId{static_cast<std::uint32_t>(graph.blocks.size())};
      test::Check(std::holds_alternative<ExceptionControlError>(
          VerifyExceptionControl(body, graph, input, regions, forged)));
    }
  }
  const auto checked = VerifyExceptionControl(body, graph, input, regions, control);
  test::Check(std::holds_alternative<std::uint64_t>(checked));
  test::Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, control.skeleton)));
  auto changed = control;
  changed.regions.front()->handler = changed.regions.front()->body;
  test::Check(std::holds_alternative<ExceptionControlError>(
      VerifyExceptionControl(body, graph, input, regions, changed)));
  changed = control;
  changed.skeleton.nodes[changed.skeleton.entry.value].next = changed.skeleton.entry;
  test::Check(std::holds_alternative<ExceptionControlError>(
      VerifyExceptionControl(body, graph, input, regions, changed)));
  changed = control;
  changed.units.front() = TryControlUnit{{0}};
  test::Check(std::holds_alternative<ExceptionControlError>(
      VerifyExceptionControl(body, graph, input, regions, changed)));
  changed = control;
  changed.regions.front()->exit = WorkBlockId{static_cast<std::uint32_t>(graph.blocks.size())};
  test::Check(std::holds_alternative<ExceptionControlError>(
      VerifyExceptionControl(body, graph, input, regions, changed)));
  changed = control;
  if (!changed.inactive_phases.empty()) {
    changed.inactive_phases.clear();
    test::Check(std::holds_alternative<ExceptionControlError>(
        VerifyExceptionControl(body, graph, input, regions, changed)));
  }
  changed = control;
  ++changed.skeleton.revision.value;
  test::Check(std::get<ExceptionControlError>(
      VerifyExceptionControl(body, graph, input, regions, changed)) == ExceptionControlError::kRevision);
  changed = control;
  if (!changed.arcs.empty()) {
    changed.arcs.front().edge = EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
    test::Check(std::holds_alternative<ExceptionControlError>(
        VerifyExceptionControl(body, graph, input, regions, changed)));
  }
  const auto work = std::get<std::uint64_t>(checked);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionControl(
      body, graph, input, regions, control, {SemanticBudget{}.bytes, work})));
  test::Check(std::get<ExceptionControlError>(VerifyExceptionControl(
      body, graph, input, regions, control, {SemanticBudget{}.bytes, work - 1})) == ExceptionControlError::kWorkLimit);
  test::Check(std::holds_alternative<ExceptionControl>(BuildExceptionControl(
      body, graph, input, regions, {SemanticBudget{}.bytes, control.work})));
  test::Check(std::get<ExceptionControlError>(BuildExceptionControl(
      body, graph, input, regions, {SemanticBudget{}.bytes, control.work - 1})) == ExceptionControlError::kWorkLimit);
  test::Check(std::get<ExceptionControlError>(BuildExceptionControl(
      body, graph, input, regions, {0})) == ExceptionControlError::kResourceLimit);
}
void Nested(abc::ProfileId profile, std::uint32_t prelude, std::uint32_t depth = 2) {
  std::vector<std::uint8_t> bytes(prelude, static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED));
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0});
  for (std::uint32_t r = 0; r < depth; ++r) bytes.insert(bytes.end(), {kThrowPrefix, kThrowCode});
  bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
  auto body = test::Body(bytes);
  for (std::uint32_t r = 0; r < depth; ++r) {
    abc::TryRegion region;
    region.offset = {prelude}; region.length = 4 + 2 * r;
    region.first_handler = r; region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler;
    handler.offset = {prelude + region.length}; handler.length = r + 1 == depth ? 1 : 2;
    body.handlers.push_back(handler);
  }
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  auto built = BuildExceptionFlow(body, profile, frame.registers, {}, {}, &frame);
  test::Check(std::holds_alternative<ExceptionFlow>(built));
  const auto& flow = std::get<ExceptionFlow>(built);
  IdfQuota quota{kDefaultSemanticWork};
  auto renamed = ExceptionSsa::Build(flow, frame.registers, quota);
  const auto& ssa = std::get<ExceptionSsa>(renamed);
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  auto bound = AnalyzeExceptionEnvironments(flow);
  const auto& environments = std::get<EnvironmentFlow>(bound);
  IdfQuota value_quota{kDefaultSemanticWork};
  auto propagated = ExceptionValueFlow::Build(flow, ssa, entries, value_quota);
  const auto& values = std::get<ExceptionValueFlow>(propagated);
  auto checked = VerifyExceptionInputs(flow, ssa, environments, values);
  const auto& proof = std::get<ExceptionInputProof>(checked);
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  auto imported = ImportPhasedValues(input);
  test::Check(std::holds_alternative<ValueProgram>(imported));
  const auto& graph = std::get<ValueProgram>(imported);
  auto planned = BuildExceptionPlan(body, graph, input);
  if (const auto* error = std::get_if<ExceptionPlanError>(&planned))
    std::cerr << "exception plan error " << static_cast<unsigned>(*error)
              << " prelude " << prelude << '\n';
  test::Check(std::holds_alternative<ExceptionPlan>(planned));
  const auto& plan = std::get<ExceptionPlan>(planned);
  Control(body, graph, input, plan);
  const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, plan));
  const auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.parameters.resize(1);
  const std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExceptionTreeInput context{body, input, plan, control};
  const auto drafted = BuildExceptionFunctionDraft(graph, context, evaluation, syntax, {constants});
  if (const auto* error = std::get_if<FunctionTreeFailure>(&drafted))
    std::cerr << "nested exception tree error " << static_cast<unsigned>(error->kind) << '\n';
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(drafted));
  const auto& tree = std::get<ExceptionFunctionDraft>(drafted).tree;
  test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(
      graph, context, evaluation, tree, {constants})));
  test::Check(plan.regions.size() == depth && plan.regions[0].binding && plan.regions[1].binding);
  for (std::uint32_t r = 0; r < depth; ++r)
    test::Check(plan.layout.source_order[r] == TryId{depth - r - 1});
  test::Check(plan.layout.regions[0].outer_dispatch == TryId{1});
  test::Check(plan.regions[0].binding->value != plan.regions[1].binding->value);
  std::size_t raises = 0, catches = 0;
  for (std::size_t e = 0; e < graph.edges.size(); ++e) {
    if (const auto* raise = std::get_if<RaiseTransfer>(&plan.transfers[e])) {
      ++raises;
      test::Check(graph.edges[e].kind == FlowEdgeKind::kException);
      test::Check(graph.edges[e].target == plan.regions[raise->region.value].binding->block);
    } else if (const auto* caught = std::get_if<CatchTransfer>(&plan.transfers[e])) {
      ++catches;
      test::Check(graph.edges[e].source == plan.regions[caught->region.value].binding->block);
      test::Check(graph.edges[e].target == plan.regions[caught->region.value].handler);
    }
  }
  test::Check(raises == depth && catches == depth);
  const auto verified = VerifyExceptionPlan(body, graph, input, plan);
  test::Check(std::holds_alternative<std::uint64_t>(verified));
  const auto work = std::get<std::uint64_t>(verified);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionPlan(
      body, graph, input, plan, {SemanticBudget{}.bytes, work})));
  test::Check(std::holds_alternative<ExceptionPlanError>(VerifyExceptionPlan(
      body, graph, input, plan, {SemanticBudget{}.bytes, work - 1})));
  test::Check(std::holds_alternative<ExceptionPlan>(BuildExceptionPlan(
      body, graph, input, {SemanticBudget{}.bytes, plan.work})));
  test::Check(std::holds_alternative<ExceptionPlanError>(BuildExceptionPlan(
      body, graph, input, {SemanticBudget{}.bytes, plan.work - 1})));
  auto changed = plan;
  changed.regions[0].binding = changed.regions[1].binding;
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kBinding);
  changed = plan;
  changed.layout.regions[0].outer_dispatch.reset();
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kLayout);
  changed = plan;
  changed.layout.source_order = {{0}, {1}};
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kLayout);
  changed = plan;
  ++changed.layout.regions[0].body.end.value;
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kLayout);
  changed = plan;
  changed.layout.scopes[prelude].reset();
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kLayout);
  changed = plan;
  for (auto& transfer : changed.transfers)
    if (std::holds_alternative<RaiseTransfer>(transfer)) transfer = NormalTransfer{};
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kTransfer);
  changed = plan;
  for (auto& transfer : changed.transfers)
    if (std::holds_alternative<CatchTransfer>(transfer)) transfer = NormalTransfer{};
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kTransfer);
  changed = plan;
  ++changed.revision.value;
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kRevision);
  changed = plan;
  changed.regions[0].handler = changed.regions[0].body;
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, graph, input, changed)) ==
      ExceptionPlanError::kBinding);
  auto wrong_graph = graph;
  wrong_graph.origins[0].pc.value += 1;
  test::Check(std::get<ExceptionPlanError>(VerifyExceptionPlan(body, wrong_graph, input, plan)) ==
      ExceptionPlanError::kInput);
  test::Check(std::get<ExceptionPlanError>(BuildExceptionPlan(body, graph, input, {0})) ==
      ExceptionPlanError::kResourceLimit);
  test::Check(std::get<ExceptionPlanError>(BuildExceptionPlan(
      body, graph, input, {SemanticBudget{}.bytes, 0})) == ExceptionPlanError::kWorkLimit);
}
void OldLocal(abc::ProfileId profile, bool normal_handler_entry) {
  std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 1,
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0};
  if (normal_handler_entry) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2});
  else bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {4}; region.length = handler_pc - region.offset.value; region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = {handler_pc}; handler.length = 3;
  body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 1, {}));
  auto built = BuildExceptionFlow(body, profile, frame.registers, {}, {}, &frame);
  const auto& flow = std::get<ExceptionFlow>(built);
  IdfQuota quota{kDefaultSemanticWork};
  auto renamed = ExceptionSsa::Build(flow, frame.registers, quota);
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
  IdfQuota value_quota{kDefaultSemanticWork};
  auto propagated = ExceptionValueFlow::Build(flow, ssa, entries, value_quota,
      {}, PendingExceptionValues::kLanguage);
  const auto& values = std::get<ExceptionValueFlow>(propagated);
  auto checked = VerifyExceptionInputs(flow, ssa, environments, values);
  const auto& proof = std::get<ExceptionInputProof>(checked);
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  auto imported = ImportPhasedValues(input);
  const auto& graph = std::get<ValueProgram>(imported);
  const auto planned = BuildExceptionPlan(body, graph, input);
  if (normal_handler_entry) {
    // A handler reachable by a normal jump needs a different control lowering;
    // it must not acquire the catch parameter's scope merely by PC identity.
    const auto& failure=std::get<ExceptionPlanFailure>(planned);
    test::Check(failure.kind == ExceptionPlanError::kLayout &&
        failure.cause.kind == CatchRegionError::kNormalEntry && failure.exception_region);
    return;
  }
  test::Check(std::holds_alternative<ExceptionPlan>(planned));
  const auto& plan = std::get<ExceptionPlan>(planned);
  Control(body, graph, input, plan);
  test::Check(plan.regions[0].binding.has_value());
  const auto loaded = std::get<ValueId>(graph.uses[graph.ops[5].first_use.value].operand);
  test::Check(loaded == graph.ops[1].result && loaded != graph.ops[3].result);
  test::Check(loaded != plan.regions[0].binding->value);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionPlan(body, graph, input, plan)));
}
struct PhiTailRead {
  abc::CodeOffset read;
  EvaluationKind placement;
  bool direct = true;
};
void ReceiverReturnForwarding() {
  constexpr auto load = static_cast<std::uint8_t>(abc::Opcode::kLDA_V8);
  constexpr auto jump = static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8);
  constexpr auto branch = static_cast<std::uint8_t>(abc::Opcode::kJNEZ_IMM8);
  constexpr auto copy = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
  constexpr auto truth = static_cast<std::uint8_t>(abc::Opcode::kLDTRUE);
  constexpr auto returned = static_cast<std::uint8_t>(abc::Opcode::kRETURN);
  constexpr auto global = static_cast<std::uint8_t>(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16);
  constexpr auto guard = static_cast<std::uint16_t>(abc::Opcode::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8);
  constexpr unsigned guard_pc = 4, tail = 7;
  enum class Case { kCopies, kNewValue, kObservable, kBypass, kHandlesException };
  for (const auto shape : {Case::kCopies, Case::kNewValue, Case::kObservable,
                           Case::kBypass, Case::kHandlesException}) {
    std::vector<std::uint8_t> bytes{load, 0, jump, 2, static_cast<std::uint8_t>(guard),
      static_cast<std::uint8_t>(guard >> 8), 0};
    if (shape == Case::kBypass) { bytes[2] = branch; bytes[3] = tail - 2; }
    if (shape == Case::kObservable) bytes.insert(bytes.end(), {global, 0, 0, 0});
    if (shape == Case::kNewValue) bytes.push_back(truth);
    else bytes.insert(bytes.end(), {copy, 1, 0, jump, 2, load, 1});
    const auto return_pc = static_cast<unsigned>(bytes.size());
    bytes.push_back(returned);
    const auto handler_pc = static_cast<unsigned>(bytes.size());
    if (shape == Case::kHandlesException) bytes.insert(bytes.end(), {truth, returned});
    else bytes.insert(bytes.end(), {kThrowPrefix, kThrowCode});
    auto body = test::Body(bytes);
    body.tries.push_back({{guard_pc}, tail - guard_pc, 0, 1});
    abc::CatchHandler handler; handler.offset = {handler_pc}; handler.length = 2;
    body.handlers.push_back(handler);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 1, {}));
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301,
        frame.registers, {}, {}, &frame));
    IdfQuota work{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, work));
    std::vector<EntryValueFact> entries;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i)
      if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin)) entries.push_back({{i}, ValueKinds::Language()});
    const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
        flow, ssa, entries, work, {}, PendingExceptionValues::kLanguage));
    const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments, values));
    const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
    const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
    CallerExits exits(graph, ForwardingReturns::kReceiverChecks);
    SemanticBudget budget;
    const auto ports = exits.CallerReceiverReturns(budget);
    if (shape != Case::kCopies) {
      test::Check(ports.empty());
      continue;
    }
    test::Check(ports.size() == 1);
    const auto pc = [&](OpId op) { return graph.origins[graph.ops[op.value].origin.value].pc; };
    test::Check(pc(ports[0].sites.guard) == abc::CodeOffset{guard_pc} &&
        pc(ports[0].sites.completion) == abc::CodeOffset{return_pc} &&
        ports[0].dispatch.handler_pc == abc::CodeOffset{handler_pc});
  }
}
void DecodedControl(const abc::MethodBody& body, abc::ProfileId profile,
                    std::optional<ExceptionControlError> expected = {}, std::ostream* output = nullptr,
                    std::optional<std::uint32_t> backedge_pc = {}, bool normalized = false,
                    std::optional<PhiTailRead> phi_tail = {}) {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers, {}, {}, &frame));
  constexpr std::uint32_t kOriginalPcBase = 1000;
  if (normalized) for (auto& instruction : flow.instructions)
    instruction.origin = abc::CodeOffset{kOriginalPcBase + instruction.pc.value};
  IdfQuota quota{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, quota));
  std::vector<EntryValueFact> entries;
  for (std::size_t v = 0; v < ssa.Values().size(); ++v)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[v].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[v].slot))
      entries.push_back({{static_cast<std::uint32_t>(v)}, ValueKinds::Language()});
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  IdfQuota value_quota{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, entries, value_quota, {}, PendingExceptionValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments, values));
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  if (expected) {
    const auto rejected = BuildExceptionControl(body, graph, input, regions, {}, nullptr, {}, {},
        TryExitMode::kSingleContinuation);
    if (*expected == ExceptionControlError::kMultipleExits) {
      const auto& failure = std::get<ExceptionControlRegionFailure>(rejected);
      test::Check(failure.kind == *expected && failure.exception_region.has_value());
      const IteratorKeys keys{{0},graph.revision,graph.cfg_revision};
      const IteratorProtocolScan scan{{0},graph.revision,graph.cfg_revision};
      const auto ports=DeriveCompletionPorts(body,profile,graph,input,regions,keys,scan,failure);
      test::Check(std::holds_alternative<CompletionPortFailure>(ports));
      test::Check(std::get<CompletionPortFailure>(ports).kind==CompletionPortError::kCoverage);
      const auto& evidence = *failure.exception_region;
      test::Check(evidence.region == failure.region && evidence.exits == failure.exits);
      test::Check(evidence.working_body_pc == body.tries[failure.region.value].offset);
      test::Check(evidence.working_handler_pc == body.handlers[body.tries[failure.region.value].first_handler].offset);
      test::Check(failure.exits[0].continuation != failure.exits[1].continuation);
      const auto delta = normalized ? kOriginalPcBase : 0;
      test::Check(evidence.body_pc == abc::CodeOffset{evidence.working_body_pc.value + delta});
      test::Check(evidence.handler_pc == abc::CodeOffset{evidence.working_handler_pc.value + delta});
      test::Check(std::get<ExceptionControlError>(BuildExceptionControl(body, graph, input, regions, {0, kDefaultSemanticWork})) == ExceptionControlError::kResourceLimit);
      test::Check(std::get<ExceptionControlError>(BuildExceptionControl(body, graph, input, regions, {64 * 1024 * 1024, 0})) == ExceptionControlError::kWorkLimit);
      for (const auto& exit : failure.exits) {
        const auto edge = std::get<EdgeId>(exit.source);
        test::Check(edge.value < graph.edges.size());
        test::Check(exit.from == graph.edges[edge.value].source && exit.target == graph.edges[edge.value].target);
        const auto site = graph.phases[exit.from->value].instruction.value;
        test::Check(exit.pc == flow.instructions[site].origin.value_or(flow.instructions[site].pc));
        test::Check(exit.working_pc == flow.instructions[site].pc);
      }
      test::Check(std::get<ExceptionControlError>(VerifyExceptionControl(body, graph, input, regions, {}, {},
          nullptr, TryExitMode::kSingleContinuation)) == *expected);
      const auto lexical = BuildExceptionControl(body, graph, input, regions);
      test::Check(std::holds_alternative<ExceptionControl>(lexical));
      const auto& control = std::get<ExceptionControl>(lexical);
      test::Check(control.skeleton.forward_regions != nullptr);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyExceptionControl(body, graph, input, regions, control)));
      auto changed = control;
      std::size_t labelled_exits = 0;
      for (auto& node : changed.skeleton.nodes) {
        auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        if (!transfer || transfer->scope.value >= control.skeleton.forward_regions->layout.scopes.size()) continue;
        const auto* source = std::get_if<WorkBlockId>(&transfer->source);
        if (!source || source->value >= control.units.size() ||
            !std::holds_alternative<TryExitUnit>(control.units[source->value])) continue;
        ++labelled_exits;
        transfer->scope = control.skeleton.forward_regions->outer;
      }
      test::Check(labelled_exits >= failure.exits.size());
      test::Check(std::holds_alternative<ExceptionControlError>(
          VerifyExceptionControl(body, graph, input, regions, changed)));
    } else {
      test::Check(std::get<ExceptionControlError>(rejected) == *expected);
    }
  } else {
    if (!phi_tail) Control(body, graph, input, regions);
    const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
    const auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kReject,
        {}, {}, {}, {}, ClosureWrites::kUnknown, {}, {}, nullptr, nullptr, {}, {}, {}, {},
        PhaseSelectionPlacement::kExpression, EvaluationPlan::CellCoverage::kAccesses,
        ReceiverUses::kMemberReference, &regions.layout));
    std::optional<EvaluationPlan> misplaced;
    if (phi_tail) {
      const auto read = std::find_if(graph.ops.begin(), graph.ops.end(), [&](const auto& op) {
        return std::holds_alternative<ValueNamedRead>(op.operation) && graph.origins[op.origin.value].pc == phi_tail->read;
      });
      test::Check(read != graph.ops.end());
      const auto id = static_cast<std::size_t>(read - graph.ops.begin());
      test::Check(evaluation.operations[id].kind == phi_tail->placement);
      if (phi_tail->direct) {
        auto legacy = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
        test::Check(legacy.operations[id].kind == EvaluationKind::kPhiInput);
        if (phi_tail->placement == EvaluationKind::kRoot) {
          test::Check(std::holds_alternative<EvaluationFailure>(
              VerifyPhasedEvaluationPlan(graph, legacy, {}, nullptr, &regions.layout)));
          misplaced = std::move(legacy);
        }
      }
    }
    std::vector<ExpressionConstant> constants(graph.ops.size());
    for (std::size_t op = 0; op < graph.ops.size(); ++op)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[op].operation)) constants[op] = NameId{0};
    FunctionSyntax syntax{};
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
    syntax.names = {u"field"}; syntax.parameters.resize(frame.parameters);
    const ExceptionTreeInput context{body, input, regions, control};
    if (misplaced) {
      const auto unchecked = BuildExceptionFunctionDraft(graph, context, *misplaced, syntax, {constants, 1});
      const auto& failure = std::get<FunctionTreeFailure>(unchecked);
      const auto& semantic = std::get<TreeSemanticFailure>(failure.cause);
      test::Check(std::get<TreeFlowError>(semantic.cause) == TreeFlowError::kPlacement);
    }
    const auto built = BuildExceptionFunctionDraft(graph, context, evaluation, syntax, {constants, 1});
    if (const auto* error = std::get_if<FunctionTreeFailure>(&built))
      std::cerr << "control draft error " << static_cast<unsigned>(error->kind) << '\n';
    test::Check(std::holds_alternative<ExceptionFunctionDraft>(built));
    const auto& tree = std::get<ExceptionFunctionDraft>(built).tree;
    if (backedge_pc) {
      bool saw_continue = false;
      for (const auto& statement : tree.statements) {
        if (!std::holds_alternative<ContinueStmt>(statement.statement)) continue;
        saw_continue = true;
        const auto edge = std::get<EdgeOrigin>(tree.origins[statement.origin.value]).edge;
        test::Check(edge.value < graph.edges.size());
        // The backedge leaves the Commit phase of the original JMP, not the
        // numerically equal projected arc after exception edges were removed.
        const auto phase = graph.phases[graph.edges[edge.value].source.value];
        test::Check(phase.phase == ExceptionPhase::kCommit);
        test::Check(phase.operation.has_value());
        test::Check(graph.origins[graph.ops[phase.operation->value].origin.value].pc.value == *backedge_pc);
      }
      test::Check(saw_continue);
    }
    const auto checked_tree = VerifyExceptionTreeFlow(graph, context, evaluation, tree);
    if (const auto* error = std::get_if<TreeFlowError>(&checked_tree))
      std::cerr << "exception region flow error " << static_cast<unsigned>(*error) << '\n';
    test::Check(std::holds_alternative<TreeFlow>(checked_tree));
    const auto checked_semantics = VerifyExceptionTreeSemantics(graph, context, evaluation, tree, {constants, 1});
    if (const auto* error = std::get_if<TreeSemanticError>(&checked_semantics))
      std::cerr << "exception region semantics error " << static_cast<unsigned>(*error) << '\n';
    test::Check(std::holds_alternative<TreeSemantics>(checked_semantics));
    const auto& checked_flow = std::get<TreeFlow>(checked_tree);
    std::vector<bool> parameters(tree.symbols.size());
    for (const auto symbol : checked_flow.catch_parameters)
      if (symbol) parameters[symbol->value] = true;
    for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
      const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[i].expression);
      if (!symbol || !parameters[symbol->symbol.value]) continue;
      auto changed = tree;
      changed.expressions[i].expression = SymbolExpr{tree.parameters[0].symbol};
      test::Check(std::holds_alternative<TreeFlow>(VerifyExceptionTreeFlow(graph, context, evaluation, changed)));
      test::Check(std::get<TreeSemanticError>(VerifyExceptionTreeSemantics(
          graph, context, evaluation, changed, {constants, 1})) == TreeSemanticError::kOperand);
      break;
    }
    test::Check(tree.operations.size() == static_cast<std::size_t>(std::count_if(
        graph.ops.begin(), graph.ops.end(), [](const auto& op) { return op.life == ValueLife::kLive; })));
    const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
    std::ostringstream text;
    const auto printed = PrintFamilyDraft(family, text);
    test::Check(std::holds_alternative<PrintedFamilyDraft>(printed));
    const auto& positions = std::get<PrintedFamilyDraft>(printed).members[0];
    const auto source_size = text.str().size();
    for (const auto& placement : tree.operations) {
      if (const auto* statement = std::get_if<StmtId>(&placement.node)) {
        const auto range = positions.statements[statement->value];
        // Recovery may represent a statement by an omission boundary (e.g. a
        // branch printed as one boolean assignment): a zero-width coordinate.
        if (positions.statement_extents[statement->value] == GeneratedExtent::kBoundary)
          test::Check(range.begin == range.end && range.end <= source_size);
        else test::Check(range.begin < range.end && range.end <= source_size);
        const auto origin = tree.statements[statement->value].origin;
        test::Check(std::get<OriginalSite>(tree.origins[origin.value]).pc ==
            graph.origins[graph.ops[placement.operation.value].origin.value].pc);
      } else if (const auto* anchor = std::get_if<AnchorId>(&placement.node)) {
        test::Check(positions.anchors[anchor->value] <= source_size);
      }
    }
    if (output) *output << text.str() << ",\n";
  }
}
void BranchJoin(abc::ProfileId profile, std::ostream* output = nullptr) {
  // Protected diamond rejoins at PC14, then body and handler both continue at
  // PC19. The getter has a raising edge, not a third source-level branch arm.
  std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), 5,
      static_cast<std::uint8_t>(abc::Opcode::kLDTRUE),
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 5,
      static_cast<std::uint8_t>(abc::Opcode::kLDFALSE),
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2,
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 5,
      static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED),
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)};
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.length = 16; region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = {16}; handler.length = 3;
  body.handlers.push_back(handler);
  DecodedControl(body, profile, {}, output);
  body.tries[0].length = 14; // The effect-free gap jump keeps its original PC/edges.
  DecodedControl(body, profile, {}, output);
  {
    // A jump shared by protected and handler paths belongs to neither arm.
    auto shared = bytes;
    constexpr std::size_t kHandlerJumpOperand = 18;
    constexpr std::int8_t kToSharedGap = -3;
    shared[kHandlerJumpOperand] = static_cast<std::uint8_t>(kToSharedGap);
    auto joined = body;
    joined.instructions = test::Body(shared).instructions;
    DecodedControl(joined, profile);
  }
  for (const std::uint32_t count : {1U, 200U, 201U, 402U}) {
    auto corridor = bytes;
    constexpr std::uint32_t kJumpBytes = 2, kGapPc = 14, kHandlerPc = 16;
    std::vector<std::uint8_t> jumps;
    for (std::uint32_t i = 0; i < count; ++i)
      jumps.insert(jumps.end(), {static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), kJumpBytes});
    corridor.insert(corridor.begin() + kGapPc, jumps.begin(), jumps.end());
    auto extended = body;
    extended.instructions = test::Body(corridor).instructions;
    extended.handlers[0].offset = {kHandlerPc + count * kJumpBytes};
    DecodedControl(extended, profile);
  }
  {
    // A getter in the gap is outside the original catch. Moving it into the
    // protected body would change thrown-value routing, even on a single path.
    auto effectful = bytes;
    constexpr std::uint32_t kGapPc = 14, kReadBytes = 4;
    effectful.insert(effectful.begin() + kGapPc,
        {static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    auto outside = body;
    outside.instructions = test::Body(effectful).instructions;
    outside.handlers[0].offset.value += kReadBytes;
    DecodedControl(outside, profile, ExceptionControlError::kMultipleExits);
    DecodedControl(outside, profile, ExceptionControlError::kMultipleExits, nullptr, {}, true);
    // Diagnostic collection is one charged linear census, also for split
    // effectful exit corridors; it never changes the failed control proof.
    for (const std::uint32_t count : {200U, 201U, 400U, 800U}) {
      auto expanded = effectful;
      expanded.insert(expanded.begin() + kGapPc + kReadBytes, count,
          static_cast<std::uint8_t>(abc::Opcode::kNOP));
      auto split = outside;
      split.instructions = test::Body(expanded).instructions;
      split.handlers[0].offset.value += count;
      DecodedControl(split, profile, ExceptionControlError::kMultipleExits);
    }
  }
  body.tries[0].length = 16;
  constexpr std::size_t kBackedgeOperand = 13;
  constexpr std::int8_t kBackedgeToPredicate = -12;
  bytes[kBackedgeOperand] = static_cast<std::uint8_t>(kBackedgeToPredicate);
  body.instructions = test::Body(bytes).instructions;
  DecodedControl(body, profile, {}, output, 12);
}
void OutlinedHandlerReturn(abc::ProfileId profile, std::ostream* output = nullptr) {
  // The ordinary return is laid out between the catch entry and the catch's
  // return of the original exception. The ordinary path never enters catch.
  constexpr std::uint8_t kBody = 4, kHandler = 8, kOrdinaryReturn = 10, kCaughtReturn = 12;
  constexpr std::uint8_t kBranch = 2;
  auto body = test::Body({
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), kOrdinaryReturn - kBranch,
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0, kThrowPrefix, kThrowCode,
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), kCaughtReturn - kHandler,
      static_cast<std::uint8_t>(abc::Opcode::kLDFALSE),
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  abc::TryRegion region; region.offset = {kBody}; region.length = kHandler - kBody; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {kHandler};
  body.tries = {region}; body.handlers = {handler};
  DecodedControl(body, profile, {}, output);
}
void HandlerLoop(abc::ProfileId profile, std::ostream* output = nullptr) {
  // First getter is protected; later reads in the handler's loop are not.
  const std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), 3,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-9)};
  auto body = test::Body(bytes);
  abc::TryRegion region; region.length = 6; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {7}; handler.length = 11;
  body.tries = {region}; body.handlers = {handler};
  DecodedControl(body, profile, {}, output, 16);
}
void HandlerNestedTry(abc::ProfileId profile, std::ostream* output = nullptr) {
  const std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0, kThrowPrefix, kThrowCode,
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0, kThrowPrefix, kThrowCode,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)};
  auto body = test::Body(bytes);
  abc::TryRegion outer; outer.length = 4; outer.handler_count = 1;
  abc::TryRegion inner; inner.offset = {4}; inner.length = 4; inner.first_handler = 1; inner.handler_count = 1;
  body.tries = {outer, inner};
  abc::CatchHandler first; first.offset = {4}; first.length = 5;
  abc::CatchHandler second; second.offset = {8}; second.length = 1;
  body.handlers = {first, second};
  DecodedControl(body, profile, {}, output);
}
void RetryTry(abc::ProfileId profile, std::ostream* output = nullptr) {
  const std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), static_cast<std::uint8_t>(-7)};
  auto body = test::Body(bytes);
  abc::TryRegion region; region.length = 7; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {7}; handler.length = 2;
  body.tries = {region}; body.handlers = {handler};
  DecodedControl(body, profile, {}, output);
}
void DeadPredecessor(abc::ProfileId profile) {
  auto body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN),
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  abc::TryRegion region; region.length = 7; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {11}; handler.length = 1;
  body.tries = {region}; body.handlers = {handler};
  // A dead write/jump into catch code neither creates a normal catch entry
  // nor competes with its live exception payload. Exercise tree verification.
  DecodedControl(body, profile);
}
void PhiScopeTail(abc::ProfileId profile, bool outside, bool split, bool from_handler = false, bool wrapper = false) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kValueRegister = 0;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8), kValueRegister,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0,
      op(abc::Opcode::kSTA_V8), kValueRegister};
  const auto jump = [&] {
    const auto offset = bytes.size();
    bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 0});
    return offset;
  };
  const auto target = [&](std::size_t edge, std::size_t destination) {
    bytes[edge + 1] = static_cast<std::uint8_t>(destination - edge);
  };
  const auto tail = [&] {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kValueRegister});
    if (wrapper) bytes.insert(bytes.end(), {op(abc::Opcode::kTYPEOF_IMM8), 0});
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kValueRegister});
    if (split) {
      const auto next = jump();
      target(next, bytes.size());
    }
    return jump();
  };
  auto success = outside || from_handler ? jump() : tail();
  constexpr abc::CodeOffset kProtectedRead{2};
  auto read = kProtectedRead;
  const auto handler_begin = bytes.size();
  if (from_handler) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kValueRegister});
    read = {static_cast<std::uint32_t>(bytes.size())};
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
  } else {
    bytes.push_back(op(abc::Opcode::kLDUNDEFINED));
  }
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kValueRegister});
  auto caught = !outside && from_handler ? tail() : jump();
  const auto handler_end = bytes.size();
  if (outside) {
    auto& continuation = from_handler ? caught : success;
    target(continuation, bytes.size());
    continuation = tail();
  }
  const auto join = bytes.size();
  target(success, join); target(caught, join);
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kValueRegister, op(abc::Opcode::kRETURN)});
  auto body = test::Body(bytes);
  abc::TryRegion region; region.length = static_cast<std::uint32_t>(handler_begin); region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {static_cast<std::uint32_t>(handler_begin)};
  handler.length = static_cast<std::uint32_t>(handler_end - handler_begin);
  body.tries = {region}; body.handlers = {handler};
  DecodedControl(body, profile, {}, nullptr, {}, false,
      PhiTailRead{read, outside ? EvaluationKind::kRoot : EvaluationKind::kPhiInput, !wrapper});
}
}  // namespace
int main(int argc, char** argv) {
  const auto mode = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
  const bool emit = mode == "--emit";
  if (mode == "--emit-outlined") {
    std::cout << "export const regions = [\n";
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                              abc::ProfileId::kDynamic1301})
      OutlinedHandlerReturn(profile, &std::cout);
    std::cout << "];\n";
    return 0;
  }
  if (!emit) ReceiverReturnForwarding();
  if (emit) std::cout << "export const regions = [\n";
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                            abc::ProfileId::kDynamic1301}) {
    for (const std::uint32_t size : {0U, 1U, 200U, 201U, 402U}) Nested(profile, size);
    OldLocal(profile, false);
    OldLocal(profile, true);
    BranchJoin(profile, emit ? &std::cout : nullptr);
    HandlerLoop(profile, emit ? &std::cout : nullptr);
    RetryTry(profile, emit ? &std::cout : nullptr);
    HandlerNestedTry(profile, emit ? &std::cout : nullptr);
    OutlinedHandlerReturn(profile);
    DeadPredecessor(profile);
    for (const bool outside : {false, true}) for (const bool split : {false, true}) {
      PhiScopeTail(profile, outside, split);
      PhiScopeTail(profile, outside, split, true);
    }
    PhiScopeTail(profile, true, true, false, true);
  }
  for (const std::uint32_t depth : {200U, 201U, 402U})
    Nested(abc::ProfileId::kDynamic1301, 1, depth);
  if (emit) std::cout << "];\n";
}
