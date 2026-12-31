// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/closure_frame.h"
#include "../../../src/source/record_close_frames.h"
#include "../../../src/source/close_frame_receivers.h"
#include "../../../src/source/record_positions.h"
#include "../../../src/source/nullish_syntax.h"
#include "../../../src/source/recovery_flow.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/phased_body.h"
#include "../../../src/source/phased_method.h"
#include "../../../src/source/tree_flow.h"
#include "abcd/source/exception_region_failure.h"
#include "analysis/ssa_fixture.h"
#include <array>

using namespace abcd;
using namespace abcd::source;
using test::Check;

namespace {
void CheckedModuleAssignment(bool copies) {
  using namespace analysis;
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto guard = static_cast<std::uint16_t>(Op::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  std::vector<std::uint8_t> code{byte(Op::kLDLEXVAR_IMM4_IMM4), 0x21};
  if (copies) code.insert(code.end(), {byte(Op::kSTA_V8), 1});
  code.insert(code.end(), {static_cast<std::uint8_t>(guard), static_cast<std::uint8_t>(guard >> 8), 0, 0,
      byte(Op::kLDA_V8), 3, byte(Op::kSTLEXVAR_IMM4_IMM4), 0x21, byte(Op::kRETURNUNDEFINED)});
  auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(code), abc::ProfileId::kDynamic1301, 5));
  EnvironmentCaptureTransitions paths;
  using State = EnvironmentCaptureObservation::State;
  for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
    const auto& node = flow.nodes[i];
    const auto& op = flow.instructions[node.instruction.value].operation;
    if (node.phase == ExceptionPhase::kBefore &&
        (std::holds_alternative<LexicalLoad>(op) || std::holds_alternative<LexicalStore>(op)))
      paths.sites.push_back({{i}, {{1, {0}}, 0, State::kFixed}, {{0, {0}}, 0, State::kFixed}});
  }
  Check(paths.sites.size() == 2);
  EntryFrameCount entry{1, EntryFrameCoverage::kModuleChain};
  const auto checked = [&] {
    std::vector<unsigned char> incoming;
    return CheckGuardedFrameStore(flow, paths, 1, entry, paths.sites[0].phase, incoming);
  };
  const auto probe = [&] { return GuardedModuleStoreGap(flow, paths, 1, entry, paths.sites[0].phase); };
  const auto gap = probe();
  Check(gap && gap->approximate_from_join && gap->kind == PhasedCaptureGapKind::kFrameSelection &&
      gap->address.slot.value == 2 && gap->working_pc.value == 0);
  entry.coverage = EntryFrameCoverage::kKnownPrefix;
  Check(!probe());
  entry.coverage = EntryFrameCoverage::kModuleChain;
  entry.value = 2;
  Check(!probe()); // Two distinct real destinations.
  auto pair = checked();
  Check(pair && pair->write.ordinary.value == 0 && pair->write.alternate.value == 1 &&
      pair->write.slot.value == 2 && pair->write.pc.value == (copies ? 10 : 8));
  bool unknown = false;
  std::uint16_t slots = 3;
  CapturedRangeLookup lookup = [&](abc::CodeOffset pc, CapturedSlot selection)
      -> std::optional<FrameSlotRangeEvidence> {
    if (unknown && selection.depth.value) return {};
    return FrameSlotRangeEvidence{pc, {27}, {8}, selection.slot, slots};
  };
  Check(MeasuredFrameWrite(pair->write, entry, lookup));
  Check(!MeasuredFrameWrite(pair->write, entry, {}));
  slots = 2;
  Check(!MeasuredFrameWrite(pair->write, entry, lookup));
  slots = 3;
  unknown = true;
  Check(!MeasuredFrameWrite(pair->write, entry, lookup));
  unknown = false;
  entry.value = 6;
  for (auto& site : paths.sites) {
    site.before_transition.chain.outer = {1};
    site.after_transition.chain.outer = {3};
  }
  pair = checked();
  Check(pair && pair->write.ordinary.value == 1 && pair->write.alternate.value == 4 &&
      MeasuredFrameWrite(pair->write, entry, lookup));
  for (auto& site : paths.sites) {
    site.before_transition.chain.outer = {};
    site.after_transition.chain.outer = {};
  }
  entry.value = 1;
  paths.exact = false;
  Check(!probe());
  paths.exact = true;
  auto& write = paths.sites.back();
  write.after_transition.state = State::kVarying;
  Check(!probe());
  write.after_transition.state = State::kFixed;
  write.after_transition.chain.outer = {1};
  Check(!probe());
  write.after_transition.chain.outer = {0};
  auto& store = std::get<LexicalStore>(flow.instructions[flow.nodes[write.phase.value].instruction.value].operation);
  ++store.address.slot.value;
  Check(!probe());
  --store.address.slot.value;
  for (auto& insn : flow.instructions) {
    if (auto* check = std::get_if<HoleGuard>(&insn.operation)) {
      check->value = abc::RegisterId{1};
      Check(!probe());
      check->value = Accumulator{};
    }
  }
  Check(probe().has_value());
  auto& bypass = flow.nodes.back();
  bypass.successors[0] = {write.phase, ExceptionArcKind::kNormal};
  bypass.successor_count = 1;
  Check(!probe());
}

void CheckedStoreSequence() {
  using namespace analysis;
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto guard = static_cast<std::uint16_t>(Op::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  std::vector<std::uint8_t> code;
  for (std::uint8_t slot : {2, 3}) {
    const auto address = static_cast<std::uint8_t>(slot << 4);
    code.insert(code.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), address, static_cast<std::uint8_t>(guard),
        static_cast<std::uint8_t>(guard >> 8), 0, 0, byte(Op::kLDA_V8), 3,
        byte(Op::kSTLEXVAR_IMM4_IMM4), address});
  }
  code.push_back(byte(Op::kRETURNUNDEFINED));
  auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(code), abc::ProfileId::kDynamic1301, 5));
  EnvironmentCaptureTransitions paths;
  std::vector<EnvironmentFrameObservation> observations;
  using State = EnvironmentCaptureObservation::State;
  for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
    const auto& node = flow.nodes[i];
    if (node.phase != ExceptionPhase::kBefore) continue;
    const auto& op = flow.instructions[node.instruction.value].operation;
    const auto* load = std::get_if<LexicalLoad>(&op);
    const auto* store = std::get_if<LexicalStore>(&op);
    if (!load && !store) continue;
    const auto kind = load ? EnvironmentFrameAccessKind::kRead : EnvironmentFrameAccessKind::kWrite;
    observations.push_back({{i}, EnvironmentFrameCellAccess{kind, load ? load->address : store->address}, {}});
    paths.sites.push_back({{i}, {{0, {0}}, 0, State::kFixed}, {{0, {1}}, 0, State::kFixed}});
  }
  Check(observations.size() == 4);
  EnvironmentFlow bindings{std::get<EnvironmentIndex>(EnvironmentIndex::Build({}))};
  bindings.before.resize(flow.nodes.size(), CapturedDepth{0});
  const EnvironmentTopologyView topology{bindings};
  std::uint16_t capacity = 4;
  CapturedRangeLookup lookup = [&](abc::CodeOffset pc, CapturedSlot selection) {
    return FrameSlotRangeEvidence{pc, {27}, {8}, selection.slot, capacity};
  };
  std::vector<FrameWriteAssumption> writes;
  const auto probe = [&] {
    return GuardedModuleStoreGap(flow, paths, 1, {2, EntryFrameCoverage::kModuleChain},
        paths.sites.front().phase, observations, &topology, lookup, &writes);
  };
  Check(probe() && writes.size() == 2 && writes[0].pc.value == 8 && writes[0].slot.value == 2 &&
      writes[1].pc.value == 18 && writes[1].slot.value == 3);
  writes.clear();
  capacity = 3;
  Check(!probe() && writes.empty());  // The second assignment has no alternate slot.
  capacity = 4;
  paths.sites.back().after_transition.state = State::kVarying;
  Check(!probe() && writes.empty());
  paths.sites.back().after_transition.state = State::kFixed;
  observations[2].operation = EnvironmentFrameObserver::kCreateFunction;
  Check(!probe() && writes.empty());
}

void ShiftedClassClosure() {
  using namespace analysis;
  using State = EnvironmentCaptureObservation::State;
  std::array<EnvironmentFrameObservation, 2> observers{{
      {{1}, EnvironmentFrameObserver::kAwait, {}},
      {{2}, EnvironmentFrameObserver::kCreateFunction, {}}}};
  EnvironmentCaptureTransitions paths;
  paths.sites.push_back({{1}, {}, {}});
  paths.sites.push_back({{2}, {{1, {0}}, 0, State::kFixed}, {{0, {0}}, 0, State::kFixed}});
  const auto probe = [&] { return ShiftedClosureSite(observers, paths); };
  Check(probe() == ExceptionNodeId{2});
  paths.sites[0].after_transition.state = State::kFixed;
  Check(!probe()); // Another observer sees the changed chain.
  paths.sites[0].after_transition.state = State::kUnreached;
  paths.sites[1].after_transition.state = State::kVarying;
  Check(!probe());
  paths.sites[1].after_transition.state = State::kFixed;
  paths.sites[1].after_transition.chain.outer = {1};
  Check(!probe());
  paths.sites[1].after_transition.chain.outer = {0};
  observers[1].operation = EnvironmentFrameObserver::kCreateClass;
  Check(!probe());
  observers[1].operation = EnvironmentFrameObserver::kCreateFunction;
  paths.exact = false;
  Check(!probe());
  CapturePreservations facts;
  const auto slot = [&] { return HighestReadOnlySlot(facts, {8}); };
  facts.sites.push_back({{8}, {}});
  Check(!slot());
  facts.lexical_reads.push_back({{8}, {{0}, {4}}});
  facts.lexical_reads.push_back({{8}, {{0}, {1}}});
  Check(slot() && slot()->slot.value == 4);
  facts.lexical_reads.back().creation = {9};
  Check(!slot());
  facts.lexical_reads.back().creation = {8};
  facts.lexical_reads.back().cell.depth = {1};
  Check(!slot());
  facts.lexical_reads.back().cell.depth = {0};
  facts.lexical_reads.back().private_key = 0;
  Check(!slot());
  facts.lexical_reads.back().private_key.reset();
  facts.sites[0].writes.push_back({{0}, {1}});
  Check(!slot());
}

void ShiftedClosureRead() {
  using namespace analysis;
  const LexicalAddress address{{2}, {7}};
  SemanticInstruction insn{{10}, LexicalLoad{address}, {}, abc::CodeOffset{14}};
  EntryFrameCount entry{3, EntryFrameCoverage::kModuleChain};
  FrameSlotRangeEvidence evidence{{14}, {27}, {8}, {7}, 7};
  unsigned calls = 0;
  CapturedRangeLookup lookup = [&](abc::CodeOffset pc, CapturedSlot selected) {
    ++calls;
    Check(pc.value == 14 && selected.depth.value == 2 && selected.slot == address.slot);
    return evidence;
  };
  const auto probe = [&] { return ShiftedCaptureGap(insn, address, {0}, 2, entry, lookup); };
  const auto gap = probe();
  Check(gap && gap->approximate_from_join && gap->kind == PhasedCaptureGapKind::kFrameSelection);
  Check(gap->pc.value == 14 && gap->working_pc.value == 10 && gap->slot_range &&
      gap->slot_range->creator == evidence.creator);
  evidence.slots = 8;
  Check(!probe());
  evidence.slots = 7;
  evidence.slot = {9};
  Check(!probe());
  evidence.slot = {7};
  evidence.pc = {10};
  Check(!probe());
  evidence.pc = {14};
  Check(!ShiftedCaptureGap(insn, address, {2}, 2, entry, lookup));
  Check(!ShiftedCaptureGap(insn, address, {0}, 3, entry, lookup));
  Check(!ShiftedCaptureGap(insn, {{3}, {7}}, {0}, 2, entry, lookup));
  Check(!ShiftedCaptureGap(insn, address, {0}, 2, entry, {}));
  entry.coverage = EntryFrameCoverage::kKnownPrefix;
  Check(!probe());
  entry.coverage = EntryFrameCoverage::kModuleChain;
  insn.operation = LexicalStore{address, Accumulator{}};
  Check(!probe());
  Check(calls == 4);
}
void CloseContinuation() {
  using namespace analysis;
  ExceptionFlow flow;
  flow.nodes.resize(5);
  const auto connect = [&](unsigned source, unsigned target, ExceptionArcKind kind) {
    auto& node = flow.nodes[source];
    node.successors[node.successor_count++] = {{target}, kind};
  };
  connect(0, 1, ExceptionArcKind::kNormal);
  connect(1, 2, ExceptionArcKind::kException);
  connect(2, 3, ExceptionArcKind::kNormal);
  connect(3, 4, ExceptionArcKind::kException);
  FrameCloseArrival arrival{{7}, FrameCloseArrivalKind::kCloseFailure, {1}, 0};
  const EnvironmentFrameCellAccess write{EnvironmentFrameAccessKind::kWrite, {}};
  const EnvironmentFrameCellAccess read{EnvironmentFrameAccessKind::kRead, {}};
  std::array<EnvironmentFrameObservation, 2> observations{{{{0}, write, {}}, {{4}, read, {}}}};
  const auto checked = [&] { return ReadOnlyCloseContinuation(flow, {&arrival, 1}, observations); };
  Check(checked());
  observations.back().operation = write;
  Check(!checked());
  observations.back().operation = EnvironmentFrameObserver::kCreateFunction;
  Check(!checked());
  observations.back().operation = read;
  arrival.kind = FrameCloseArrivalKind::kNonThrowingComparison;
  Check(!checked());
  arrival.kind = FrameCloseArrivalKind::kCloseFailure;
  arrival.successor = 1;
  Check(!checked());
  arrival.successor = 0;
  connect(4, 2, ExceptionArcKind::kTaken);
  Check(checked());
  connect(4, 0, ExceptionArcKind::kFallthrough);
  Check(!checked());
}
void MeasuredClosureGap() {
  constexpr auto module = analysis::EntryFrameCoverage::kModuleChain;
  constexpr abc::EntityOffset method{31};
  PhasedCaptureGap gap{{12}, {9}, {{0}, {3}}};
  Check(!MeasuredClosureSlotGap(gap, method, module));
  gap.slot_range = FrameSlotRangeEvidence{gap.pc, method, {4}, {3}, 3};
  Check(MeasuredClosureSlotGap(gap, method, module));
  Check(!MeasuredClosureSlotGap(gap, {32}, module));
  Check(!MeasuredClosureSlotGap(gap, method, analysis::EntryFrameCoverage::kKnownPrefix));
  gap.slot_range->slots = 4;
  Check(!MeasuredClosureSlotGap(gap, method, module));
  gap.slot_range->slots = 3;
  gap.slot_range->slot = {4};
  Check(!MeasuredClosureSlotGap(gap, method, module));
  gap.slot_range->slot = {3};
  gap.slot_range->pc = {15};
  Check(!MeasuredClosureSlotGap(gap, method, module));
  gap.slot_range->pc = gap.pc;
  gap.kind = PhasedCaptureGapKind::kFrameSelection;
  Check(!MeasuredClosureSlotGap(gap, method, module));
}
void TerminalEntryFrames() {
  using analysis::EntryFrameCoverage;
  ConditionalFrameBinding binding{};
  binding.terminal_scope_exit = true;
  TreeFlow flow{};
  const auto module = EntryFrameCoverage::kModuleChain;
  Check(!VerifyTerminalCloseFrame(binding, flow, {1, module}));
  auto original = std::make_shared<OriginalFlow>();
  flow.original = original;
  Check(!VerifyTerminalCloseFrame(binding, flow, {1, module}));
  original->iterations.Emplace();
  for (const auto frames : {0U, 1U, 2U, 5U}) {
    Check(VerifyTerminalCloseFrame(binding, flow, {frames, module}));
    Check(!VerifyTerminalCloseFrame(binding, flow, {frames, EntryFrameCoverage::kKnownPrefix}));
  }
  binding.ordinary_frame_approximation = abc::CodeOffset{5};
  Check(!VerifyTerminalCloseFrame(binding, flow, {1, module}));
  binding.ordinary_frame_approximation.reset();
  binding.terminal_scope_exit = false;
  Check(!VerifyTerminalCloseFrame(binding, flow, {1, module}));
}
struct Family {
  std::vector<FunctionTree> trees;
  std::vector<RecordPositionOwner> owners;
  OriginalFlow reader;
  std::shared_ptr<analysis::ValueEnvironments> layout;

  explicit Family(std::size_t siblings) : trees(siblings + 4) {
    // The selected method uses a creator cell. A sibling and its escaping
    // child both bind the same cell, under different source symbol IDs.
    for (std::uint32_t i = 0; i < trees.size(); ++i) {
      trees[i].owner = {i};
      trees[i].symbols.resize(2);
      owners.push_back({&trees[i], nullptr});
    }
    auto selection = std::make_shared<CloseFrameSelection>();
    selection->reads.push_back({{3}, CloseCreatorValue{{{0}, {0}}, analysis::SpecialValue::kUndefined}});
    selection->returns.push_back({5});
    trees[1].close_frame_selection = std::move(selection);
    trees[1].conditional_binding_join = std::make_shared<ConditionalFrameBinding>();
    trees[2].captures.push_back({{1}, {{0}, {0}}});
    trees[3].captures.push_back({{1}, {{2}, {1}}});
    trees.back().names = {u"frameClosed", u"frameClosed_", u"framePending", u"closeValue"};
    reader.cells.emplace();
    reader.cells->bindings.push_back({{analysis::CapturedDepth{0}, {0}}, {1}, {}});
    reader.operations.resize(1);
    layout = std::make_shared<analysis::ValueEnvironments>(analysis::ValueEnvironments{
      {}, {}, {std::get<analysis::EnvironmentIndex>(analysis::EnvironmentIndex::Build({}))}});
    layout->flow.bindings.push_back({0, {analysis::CapturedDepth{0}, {0}}});
    reader.environments = layout;
    owners[2].original = owners[3].original = &reader;
  }
  std::optional<RecordCloseFrames> Prove() const {
    const HostRealmBinding realm{u"closeValue_"};
    GlobalScope scope{};
    scope.realm_binding = &realm;
    return RecordCloseFrames::Prove(owners, scope);
  }
};
// Both arms supply a copy to a phi. Only the store/load before the transition
// differs in the negative case. The same dominating fresh load still executes.
void ReceiverCopies() {
  using namespace analysis;
  ExceptionFlow flow;
  flow.nodes.resize(12);
  const auto connect = [&](unsigned from, unsigned to) {
    auto& node = flow.nodes[from];
    node.successors[node.successor_count++] = {{to}, ExceptionArcKind::kNormal};
  };
  connect(0, 1); connect(1, 2); connect(2, 3); connect(3, 4); connect(4, 5);
  connect(5, 6); connect(5, 8); connect(6, 7); connect(8, 9);
  connect(7, 10); connect(9, 10); connect(10, 11);
  flow.nodes[2].successors[0].kind = ExceptionArcKind::kException;
  const EnvironmentFrameEdge transition{{2}, 0, ExceptionArcKind::kException};
  ValueProgram graph;
  graph.phases.resize(flow.nodes.size());
  for (unsigned i = 0; i < graph.phases.size(); ++i) graph.phases[i].input = {i};
  const auto operation = [&](ValueOperation syntax, unsigned before, unsigned commit) {
    const OpId id{static_cast<unsigned>(graph.ops.size())};
    const ValueId value{static_cast<unsigned>(graph.values.size())};
    auto& op = graph.ops.emplace_back();
    op.operation = syntax; op.block = {before}; op.result = value;
    graph.values.push_back({OpResult{id, WorkBlockId{commit}}, ValueKinds::Language()});
    return value;
  };
  const auto old = operation(ValueLexicalLoad{}, 0, 1);
  const auto fresh = operation(ValueLexicalLoad{}, 3, 4);
  const auto copy = [&](unsigned before, unsigned commit) {
    const auto result = operation(ValueCopy{}, before, commit);
    const auto id = std::get<OpResult>(graph.values[result.value].origin).op;
    graph.ops[id.value].first_use = {static_cast<unsigned>(graph.uses.size())};
    graph.ops[id.value].use_count = 1;
    graph.uses.push_back({id, OperandRole::kInput, ReadPurpose::kOperand, fresh});
    return result;
  };
  const auto left = copy(6, 7), right = copy(8, 9);
  const ValueId phi{static_cast<unsigned>(graph.values.size())};
  graph.values.push_back({PhiDefinition{{10}}, ValueKinds::Language()});
  const auto arm = [&](unsigned from, ValueId value) {
    const EdgeId edge{static_cast<unsigned>(graph.edges.size())};
    graph.edges.push_back({{from}, {10}});
    graph.uses.push_back({phi, OperandRole::kInput, ReadPurpose::kOperand, value, IncomingKey{edge}});
  };
  arm(7, left); arm(9, right);
  std::vector<CloseFramePhase> phases(flow.nodes.size());
  phases[3].transition_target = phases[3].selected_read = true;
  CloseReceiverUse use{{11}, phi};
  const auto prove = [&] {
    return VerifyCloseReceivers(flow, graph, phases, {&transition, 1}, {&use, 1});
  };
  Check(prove());
  graph.uses[1].operand = old;
  Check(!prove());
  graph.uses[1].operand = fresh;
  phases[3].selected_read = false;
  Check(!prove());
  phases[3].selected_read = true;
  Check(prove());
  // The comparison's nominal exceptional arc would bypass both copies.
  // Neither receiver dominance nor selection may follow a proved dead edge.
  const auto ordinal = flow.nodes[3].successor_count;
  connect(3, 11);
  flow.nodes[3].successors[ordinal].kind = ExceptionArcKind::kException;
  Check(!prove());
  phases[3].inactive_edges |= 1U << ordinal;
  Check(prove());
  flow.nodes[3].successors[ordinal].target = {10};
  const EdgeId inactive{static_cast<unsigned>(graph.edges.size())};
  graph.edges.push_back({{3}, {10}, FlowEdgeKind::kException, ordinal});
  graph.uses.push_back({phi, OperandRole::kInput, ReadPurpose::kOperand, old, IncomingKey{inactive}});
  Check(prove()); // A dead phi input still names a reachable Before phase.
  phases[3].inactive_edges = 0;
  Check(!prove());
}
void FrameExceptionEvaluations() {
  using namespace analysis;
  FunctionTree tree{};
  tree.parameter_scope = {0};
  tree.body_scope = {1};
  tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
  tree.names = {u"binding"};
  tree.symbols = {{{1}, {0}, BindingKind::kModule, DeclarationKind::kLet, NameEvidence::kMetadata, {}}};
  tree.modules = {{{0}, {{0}, {0}}}};
  tree.origins = {OriginalSite{{0}, {0}}};
  tree.expressions = {{SymbolExpr{{0}}, {0}}};
  tree.statements = {{BlockStmt{{1}, 0, 1}, {0}}, {ReturnStmt{ExprId{0}}, {0}}};
  tree.children = {{1}};
  auto selection = std::make_shared<CloseFrameSelection>();
  selection->live = LiveFrameSelection{{0}, {}};
  tree.close_frame_selection = selection;

  OriginalFlow original{};
  original.statements = tree.statements.size();
  original.bindings = tree.symbols.size();
  original.input_ranges.resize(tree.expressions.size());
  constexpr OpId read{0}, guard{1};
  original.operations.resize(2);
  original.operations[read.value].block = {0};
  original.operations[guard.value].block = {1};
  original.operations[guard.value].exceptional = ExceptionalCompletion::kMayThrow;
  original.phases = {{{0}, {0}, ExceptionPhase::kBefore, read},
      {{1}, {1}, ExceptionPhase::kBefore, guard}, {{2}, {1}, ExceptionPhase::kCommit, guard}};
  original.action_regions = {{{0}, read, guard, read, SymbolId{0}, WorkBlockId{2}}};
  original.action_region_members = {OriginalActionRegionId{0}, OriginalActionRegionId{0}};
  original.exceptional_exits = {{guard}};
  std::array<std::optional<SymbolId>, 1> aliases{};
  std::array<std::optional<PrimitiveId>, 1> literals{};
  std::array<std::optional<ExprId>, 1> replacements{};
  std::array<std::uint8_t, 2> omitted{};
  const std::array evaluations{ExpressionEvaluation::kRequired};
  const std::array<std::uint8_t, 1> stores{1};
  LegacyFlowProjection projection{aliases, literals, replacements, omitted, evaluations, stores};
  projection.original = &original;
  RecoveryFlow flow;
  for (const bool split : {false, true}) {
    if (split) {
      original.phases.insert(original.phases.begin() + 1, {{3}, {0}, ExceptionPhase::kCommit});
      original.operations[guard.value].block = {2};
      original.action_regions[0].commit = WorkBlockId{3};
    }
    flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(flow)));
    Check(!flow.original_actions[guard.value]);
    const auto& route = std::get<FlowOriginalException>(*flow.original_exceptions[0]);
    Check(flow.original_regions[0] && route.before == flow.original_regions[0]->before);
    Check(flow.original_exception_evaluations[0] == route.before);
    IndexOriginalEvaluationDemand(flow);
    Check(flow.original_evaluation_demand == std::vector<std::uint8_t>{1});
  }
  tree.close_frame_selection.reset();
  flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(flow)));
  Check(flow.original_exceptions[0] && !flow.original_exception_evaluations[0]);
  tree.close_frame_selection = std::move(selection);
  original.action_regions[0].reference.reset();
  flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(flow)));
  Check(!flow.original_exceptions[0] && !flow.original_exception_evaluations[0]);

  // A guard with a verified initialized captured read uses the same demand
  // channel. A different raw value cannot inherit that physical read.
  tree.modules.clear();
  tree.capture_scope = ScopeId{2};
  tree.scopes.push_back({ScopeKind::kCaptures, {}});
  tree.scopes[0].parent = tree.capture_scope;
  tree.symbols[0].scope = *tree.capture_scope;
  tree.symbols[0].kind = BindingKind::kCapture;
  tree.owner = {1};
  tree.captures = {{{0}, {{0}, {0}}}};
  original.action_regions.clear();
  original.action_region_members.clear();
  original.cells.emplace();
  original.cells->bindings.push_back({{CapturedDepth{0}, {0}}, {0}, *tree.capture_scope});
  original.cells->references = {OriginalCellReference{{0}, CellAccessKind::kLoad, {0}}, {}};
  original.values.push_back({OpResult{read}, ValueKinds::Language(), {}});
  original.operations[read.value].result = ValueId{0};
  original.operations[read.value].result_expression = ExprId{0};
  original.operations[read.value].intrinsic_expression = ExprId{0};
  original.operations[guard.value].evidence.Edit().initialized_guard = OriginalInitializedGuard{read, {0}};
  flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(flow)));
  Check(flow.original_exceptions[0].has_value());
  const auto& excluded = std::get<FlowExcludedGuardFailure>(*flow.original_exceptions[0]);
  Check(flow.original_exception_evaluations[0] == excluded.input);
  IndexOriginalEvaluationDemand(flow);
  Check(flow.original_evaluation_demand == std::vector<std::uint8_t>{1});
  original.operations[guard.value].evidence.Edit().initialized_guard->value = {1};
  flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(flow)));
  Check(!flow.original_exceptions[0] && !flow.original_exception_evaluations[0]);
}
void ScopedMarkerBoundary() {
  using namespace analysis;
  constexpr ScopeId body{0}, inner{1};
  constexpr SymbolId captured{1};
  constexpr FlowPoint allocation{0}, initialize{1}, marker{2}, call{3}, normal{4}, handler{5}, read{6}, done{7};
  FunctionTree tree{};
  tree.body_scope = body;
  tree.scopes = {{ScopeKind::kFunctionBody, {}}, {ScopeKind::kBlock, body}};
  tree.statements.resize(4);
  tree.statements[3].statement = BlockStmt{};
  OriginalFlow original{};
  original.cells.emplace();
  original.cells->bindings = {{{CapturedDepth{0}, {0}}, {0}, body}, {{EnvironmentId{0}, {0}}, captured, inner}};
  original.cells->references = {std::nullopt, OriginalCellReference{{0}, CellAccessKind::kLoad, {0}}};
  original.exceptional_exits = {{{0}}};

  RecoveryFlow flow{};
  flow.original = &original;
  flow.linked_edges = true;
  flow.events.resize(8);
  auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
  scopes.events = {{body, inner}, {inner, inner}, {inner, inner}, {inner, inner},
      {inner, body}, {body, body}, {body, body}, {body, body}};
  flow.entry = allocation;
  flow.terminal = done;
  flow.bindings.resize(3);
  flow.bindings[0].lifetime = EnclosingBindingLifetime{};
  auto& binding = flow.bindings[captured.value];
  binding.kind = BindingKind::kLocal;
  binding.declaration = StmtId{2};
  binding.lifetime = ScopeBindingLifetime{inner, allocation, normal};
  binding.allocation = allocation;
  binding.scope = OriginalBindingScope{SourceRegionId{0}};
  flow.source_regions = {{{0}, {1}}};
  flow.source_occurrences = {SourcePosition{0}, SourcePosition{1}, SourcePosition{0}, SourcePosition{1}};
  flow.original_cell_units = {FlowOriginalUnit{{}, EnclosingBindingLifetime{}},
      FlowOriginalUnit{inner, binding.lifetime, allocation}};
  flow.original_actions = {FlowOriginalAction{call, normal, {handler}}};
  flow.original_exceptions = {FlowOriginalException{call, handler}};
  flow.statements = {marker, read, initialize, handler};
  flow.statement_semantics.resize(tree.statements.size());
  flow.statement_semantics[0].emplace().normal_exit = normal;
  flow.events[allocation.value].kind = FlowEventKind::kEnterScope;
  flow.events[call.value].owner = StmtId{0};
  flow.events[handler.value].owner = StmtId{3};
  flow.events[read.value].kind = FlowEventKind::kRead;
  flow.events[read.value].read = SymbolId{0};
  flow.events[read.value].read_completion = FlowReadCompletion::kInitialized;
  flow.references = {{read, {0}, FlowReferenceKind::kRead, ExprId{0}, {}, StmtId{1}}};
  flow.original_cell_references = {std::nullopt, FlowReferenceId{0}};
  flow.normal_kinds = {ValueKinds::Language()};
  flow.normal_truths = {TruthDomains::All()};
  const auto edge = [&](FlowPoint from, FlowPoint to, FlowCompletion completion = FlowCompletion::kNormal) {
    flow.edges.emplace_back(from, to, completion, flow.events[to.value].incoming, flow.events[from.value].outgoing);
    flow.events[from.value].outgoing = flow.events[to.value].incoming = flow.edges.size() - 1;
  };
  edge(allocation, initialize); edge(initialize, marker); edge(marker, call); edge(call, normal); edge(normal, done);
  edge(call, handler, FlowCompletion::kThrow); edge(handler, read); edge(read, done);
  edge(call, read); // This read runs before reset, but no exception has selected the pending cell.
  LiveFrameSelection selection{{0}, {{{1}, {0}, LiveFrameCell{{1}, captured, false, true}}}, true};
  const auto place = [&] { return PlaceFrameMarkers(tree, flow, selection, NullishSyntax{}); };

  flow.definitions = {{.point=handler, .binding=SymbolId{2}, .kind=FlowDefinitionKind::kCatch,
      .catch_entry=handler}};
  flow.events[handler.value].definition = FlowDefinitionId{0};
  Check(!place()); // Capturing a TDZ cell cannot justify an initialized read.
  flow.definitions.push_back({.point=initialize, .binding=captured, .kind=FlowDefinitionKind::kInitializer,
      .declaration=StmtId{2}});
  flow.events[initialize.value].definition = FlowDefinitionId{1};
  Check(place().has_value());
  Check(place()->statements == std::vector<StmtId>{{0}});
  Check(place()->capture_handlers == std::vector<StmtId>{{3}});
  edge(allocation, handler, FlowCompletion::kThrow);
  Check(place().has_value()); // This throw reaches the same catch without a pending cell.
  edge(marker, handler, FlowCompletion::kThrow);
  Check(!place()); // An unrelated throw from a marked region cannot commit the cell.
  flow.edges.back().active = false;
  auto& cell = std::get<LiveFrameCell>(selection.reads[0].alternate);
  cell.capture_at_throw = false;
  Check(!place()); // The cell is out of scope at the catch's original use.
  cell.capture_at_throw = true;
  flow.events[read.value].read_completion = FlowReadCompletion::kUnproved;
  edge(read, done, FlowCompletion::kThrow);
  Check(place().has_value());
  binding.allocation = flow.original_cell_units[1]->allocation = call;
  Check(!place()); // A new activation between capture and throw invalidates the closure.
}
// A projected optional call either skips its member or enters the throwing
// operation. Both normal paths can meet a later shallow-frame throw.
void OptionalMarkerBoundary() {
  FunctionTree tree{};
  tree.statements.resize(3);
  OriginalFlow original{};
  original.method = tree.method;
  original.cells.emplace();
  RecoveryFlow flow{};
  flow.original = &original;
  flow.identity = tree.identity;
  flow.cfg_revision = tree.cfg_revision;
  flow.value_revision = tree.value_revision;
  flow.entry = {0};
  flow.linked_edges = true;
  flow.events.resize(8);
  flow.bindings.resize(2);
  for (std::uint32_t i = 0; i < 2; ++i) {
    original.cells->bindings.push_back({{analysis::CapturedDepth{i}, {0}}, {i}, {}});
    flow.bindings[i].lifetime = EnclosingBindingLifetime{};
    flow.original_cell_units.push_back(FlowOriginalUnit{{}, EnclosingBindingLifetime{}});
  }
  original.cells->references = {std::nullopt, OriginalCellReference{{0}, CellAccessKind::kLoad, {0}}};
  original.exceptional_exits.push_back({{0}});
  flow.original_actions.push_back(FlowOriginalAction{{2}, FlowPoint{3}, {{5}}});
  flow.original_exceptions.push_back(FlowOriginalException{{2}, {5}});
  flow.statements = {{1}, {2}, {5}};
  flow.statement_semantics.resize(3);
  flow.statement_semantics[0].emplace().normal_exit = FlowPoint{3};
  flow.events[1].owner = StmtId{0};
  flow.events[2].owner = StmtId{1};
  flow.events[5].owner = StmtId{2};
  flow.references.push_back({{5}, {0}, FlowReferenceKind::kRead, ExprId{0}, {}, StmtId{2}});
  flow.original_cell_references = {std::nullopt, FlowReferenceId{0}};
  flow.normal_kinds = {analysis::ValueKinds::Language()};
  flow.normal_truths = {TruthDomains::All()};
  const auto edge = [&](unsigned from, unsigned to, FlowCompletion completion = FlowCompletion::kNormal) {
    flow.edges.emplace_back(FlowPoint{from}, FlowPoint{to}, completion,
                            flow.events[to].incoming, flow.events[from].outgoing);
    flow.events[from].outgoing = flow.events[to].incoming = flow.edges.size() - 1;
  };
  edge(0, 1); edge(1, 2); edge(1, 3); edge(2, 3);
  const auto abrupt = flow.edges.size();
  edge(2, 5, FlowCompletion::kThrow);
  edge(3, 1); edge(3, 4); edge(4, 5, FlowCompletion::kThrow);
  edge(5, 6); edge(5, 6, FlowCompletion::kThrow);
  NullishSyntax nullish;
  nullish.statement_omitted_by = {std::nullopt, StmtId{0}, std::nullopt};
  LiveFrameSelection sites{{0}, {{{1}, {0}, LiveFrameCell{{1}, {1}}}}};
  const auto place = [&] {
    return PlaceFrameMarkers(tree, flow, sites, nullish);
  };
  const auto projected = place();
  Check(projected && projected->statements == std::vector<StmtId>{{0}});
  // An await rejection has its own completion edge but preserves the same
  // original throw arrival and marker lifetime as a synchronous action.
  flow.events[2].kind = FlowEventKind::kSuspend;
  flow.edges[abrupt].completion = FlowCompletion::kResumeThrow;
  Check(place().has_value());
  flow.events[2].kind = FlowEventKind::kControl;
  flow.edges[abrupt].completion = FlowCompletion::kThrow;

  // Two raw instructions can share the native read's Before and handler.
  // Require their individual retained routes and the same frame on both.
  const auto action = flow.original_actions[0];
  flow.original_actions[0].reset();
  flow.original_exception_evaluations = {FlowPoint{2}};
  flow.original_exceptions[0] = FlowIterationException{{0}, 0, FlowPoint{2}, {5}};
  Check(place().has_value());
  std::get<FlowIterationException>(*flow.original_exceptions[0]).original_exit = 1;
  Check(!place());
  std::get<FlowIterationException>(*flow.original_exceptions[0]).original_exit = 0;
  flow.original_exception_evaluations[0] = FlowPoint{1};
  Check(!place());
  flow.original_exception_evaluations[0] = FlowPoint{2};
  original.exceptional_exits.push_back({{2}});
  flow.original_exceptions.push_back(FlowIterationException{{0}, 1, FlowPoint{2}, {5}});
  flow.original_exception_evaluations.push_back(FlowPoint{2});
  Check(!place());
  flow.original_actions[0] = action;
  flow.original_exceptions[0] = FlowOriginalException{{2}, {5}};
  Check(!place());
  sites.exits.push_back(1);
  Check(place().has_value());
  sites.exits.pop_back();
  original.exceptional_exits.pop_back();
  flow.original_exceptions.pop_back();
  flow.original_exception_evaluations.clear();

  // A disappeared TDZ instruction has no action of its own. Its unchanged
  // GetValue either supplies the actual throw or is proved initialized here.
  original.operations.resize(3);
  original.operations[0].life = original.operations[2].life = analysis::ValueLife::kLive;
  original.operations[0].evidence.Edit().initialized_guard = OriginalInitializedGuard{{2}, {0}};
  original.operations[2].result = analysis::ValueId{0};
  original.operations[2].result_expression = ExprId{1};
  original.values.push_back({analysis::OpResult{{2}}, analysis::ValueKinds::Language(), {}});
  original.cells->references.push_back(OriginalCellReference{{0}, CellAccessKind::kLoad, {1}});
  flow.original_cell_references.push_back(FlowReferenceId{1});
  flow.references.push_back({{2}, {0}, FlowReferenceKind::kRead, ExprId{1}, {}, StmtId{1}});
  flow.original_actions.resize(3);
  flow.original_actions[2] = action;
  flow.events[2].kind = FlowEventKind::kRead;
  flow.events[2].expression = ExprId{1};
  flow.original_actions[0].reset();
  flow.original_exceptions[0] = FlowExcludedGuardFailure{{1}, {2}, {5}};
  Check(place().has_value());
  std::get<FlowExcludedGuardFailure>(*flow.original_exceptions[0]).target = FlowPoint{6};
  Check(!place());
  std::get<FlowExcludedGuardFailure>(*flow.original_exceptions[0]).target = FlowPoint{5};
  flow.edges[abrupt].active = false;
  Check(!place());
  flow.events[2].read_completion = FlowReadCompletion::kInitialized;
  const auto initialized = place();
  Check(initialized && initialized->statements.empty());
  flow.events[2].read_completion = FlowReadCompletion::kUnproved;
  flow.events[2].expression.reset();
  flow.events[2].kind = FlowEventKind::kControl;
  flow.edges[abrupt].active = true;
  flow.original_actions[0] = action;
  flow.original_exceptions[0] = FlowOriginalException{{2}, {5}};

  // A nominal conversion exit can select the same frame, even if the
  // checked Number identity has no source evaluation of its own.
  original.operations[2].first_use = {0};
  original.operations[2].use_count = 1;
  original.operations[2].evidence.Edit().number_identity = OriginalNumberIdentity{{0}, {1}};
  original.uses.emplace_back(analysis::OperandUse{analysis::OpId{2}, analysis::OperandRole::kInput,
      analysis::ReadPurpose::kOperand, analysis::IntegerLiteral{7}});
  original.exceptional_exits.push_back({{2}});
  flow.original_actions[2].reset();
  flow.expressions = {{5}, {2}};
  flow.normal_exits = {FlowPoint{6}, std::nullopt};
  flow.normal_kinds.push_back({});
  flow.original_exceptions.push_back(FlowExcludedArrayCursorFailure{});
  sites.exits.push_back(1);
  const auto array_cursor = place();
  Check(array_cursor && array_cursor->statements == std::vector<StmtId>{{0}});
  flow.original_exceptions[1] = FlowExcludedNumberFailure{{1}, {}, {5}};
  const auto dead_number = place();
  Check(dead_number && dead_number->statements == std::vector<StmtId>{{0}});
  flow.normal_exits[1] = FlowPoint{3};
  std::get<FlowExcludedNumberFailure>(*flow.original_exceptions[1]).input = FlowPoint{2};
  flow.normal_kinds[1] = analysis::ValueKinds::Number();
  Check(place().has_value());
  flow.normal_kinds[1] = analysis::ValueKinds::Language();
  Check(!place());
  flow.normal_kinds[1] = analysis::ValueKinds::Number();
  std::get<FlowExcludedNumberFailure>(*flow.original_exceptions[1]).input = FlowPoint{1};
  Check(!place());
  std::get<FlowExcludedNumberFailure>(*flow.original_exceptions[1]).input = FlowPoint{2};
  original.uses[0].operand = analysis::SpecialValue::kUndefined;
  Check(!place());
  sites.exits.pop_back();
  original.exceptional_exits.pop_back();
  flow.original_exceptions.pop_back();

  // An unrelated handler can exit or rejoin at the reset without using
  // the selector. Its live edge into a selected read must still be rejected.
  constexpr unsigned other_handler = 7;
  flow.events[other_handler].owner = StmtId{2};
  edge(1, other_handler, FlowCompletion::kThrow);
  edge(other_handler, 6);
  Check(place().has_value());
  edge(other_handler, 5);
  Check(!place());
  flow.edges.back().active = false;
  edge(other_handler, 3);
  Check(place().has_value());

  // Missing the short-circuit exit leaves a stale selector for the next throw.
  flow.statement_semantics[0]->normal_exit = FlowPoint{6};
  Check(!place());
  flow.statement_semantics[0]->normal_exit = FlowPoint{3};
  // An effectful optional base would throw before the original frame change.
  edge(1, 5, FlowCompletion::kThrow);
  Check(!place());
  flow.edges.back().active = false;
  Check(place().has_value());
  // A missing unit or a proved nonthrowing read cannot lend its TDZ behavior
  // to a different live declaration at the same catch address.
  flow.events[5].read_completion = FlowReadCompletion::kInitialized;
  Check(!place());
  flow.events[5].read_completion = FlowReadCompletion::kUnproved;
  original.cells->bindings[1].binding = {2};
  Check(!place());
}
void PredicateMarkerBoundary(FlowCompletion transfer, bool has_alternate) {
  constexpr StmtId branch{0}, on_true{1}, on_false{2}, reader{3};
  constexpr ExprId value{0}, condition{1};
  constexpr FlowPoint entry{0}, before{1}, predicate{2}, truth{3}, yes{4}, no{5},
      exit{6}, cleanup{7}, read{8}, terminal{9};
  FunctionTree tree{};
  tree.statements.resize(4);
  tree.statements[branch.value].statement = IfStmt{condition, on_true,
      has_alternate ? std::optional{on_false} : std::nullopt};
  OriginalFlow original{};
  original.cells.emplace();
  original.cells->references = {std::nullopt, OriginalCellReference{{0}, CellAccessKind::kLoad, value}};
  original.exceptional_exits = {{{0}}, {{2}}};
  RecoveryFlow flow{};
  flow.original = &original;
  flow.linked_edges = true;
  flow.entry = entry;
  flow.terminal = terminal;
  flow.events.resize(10);
  flow.bindings.resize(2);
  for (std::uint32_t i = 0; i < 2; ++i) {
    original.cells->bindings.push_back({{analysis::CapturedDepth{i}, {0}}, {i}, {}});
    flow.bindings[i].lifetime = EnclosingBindingLifetime{};
    flow.original_cell_units.push_back(FlowOriginalUnit{{}, EnclosingBindingLifetime{}});
  }
  flow.original_actions = {FlowOriginalAction{predicate, truth, {read}}, std::nullopt,
      FlowOriginalAction{cleanup, terminal, {read}}};
  flow.original_exceptions = {FlowOriginalException{predicate, read}, FlowOriginalException{cleanup, read}};
  flow.statements = {before, yes, no, read};
  flow.statement_semantics.resize(tree.statements.size());
  flow.statement_semantics[branch.value] = FlowStatement{.normal_exit=exit, .entry_value=condition};
  flow.events[predicate.value].owner = branch;
  flow.events[truth.value].kind = FlowEventKind::kTruthBranch;
  flow.events[truth.value].expression = condition;
  flow.events[truth.value].owner = branch;
  flow.references.push_back({read, {0}, FlowReferenceKind::kRead, value, {}, reader});
  flow.original_cell_references = {std::nullopt, FlowReferenceId{0}};
  flow.normal_exits = {terminal, truth};
  flow.normal_kinds = {analysis::ValueKinds::Language(), analysis::ValueKinds::Language()};
  flow.normal_truths = {TruthDomains::All(), TruthDomains::All()};
  const auto edge = [&](FlowPoint from, FlowPoint to, FlowCompletion completion = FlowCompletion::kNormal) {
    flow.edges.emplace_back(from, to, completion, flow.events[to.value].incoming, flow.events[from.value].outgoing);
    flow.events[from.value].outgoing = flow.events[to.value].incoming = flow.edges.size() - 1;
  };
  edge(entry, before); edge(before, predicate); edge(predicate, truth);
  edge(predicate, read, FlowCompletion::kThrow);
  edge(truth, yes, FlowCompletion::kTaken);
  edge(truth, has_alternate ? no : exit, FlowCompletion::kNotTaken);
  if (has_alternate) edge(no, exit);
  edge(exit, cleanup); edge(cleanup, terminal); edge(cleanup, read, FlowCompletion::kThrow);
  edge(read, terminal); edge(read, terminal, FlowCompletion::kThrow);
  edge(yes, exit);
  const LiveFrameSelection selection{{0}, {{{1}, value, LiveFrameCell{{1}, {1}}}}};
  const auto place = [&] { return PlaceFrameMarkers(tree, flow, selection, NullishSyntax{}); };
  const auto normal = place();
  Check(normal && normal->reset_predicates.empty());

  // An early transfer can run cleanup before any statement-exit reset.
  flow.edges.back().active = false;
  edge(yes, cleanup, transfer);
  const auto redirected = place();
  Check(redirected && redirected->statements == std::vector<StmtId>{branch});
  Check(redirected->reset_predicates == std::vector<StmtId>{branch});
  flow.normal_exits[condition.value].reset();
  Check(!place());
  flow.normal_exits[condition.value] = truth;
  edge(before, read, FlowCompletion::kThrow);
  Check(!place()); // A distinct predicate failure still observes the stale marker.
}
void RetainFailedFrameRefinement() {
  using namespace analysis;
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr std::uint8_t kArgument = 3;
  std::vector<std::uint8_t> code{byte(Op::kNEWLEXENV_IMM8), 2};
  const abc::CodeOffset protected_start{static_cast<std::uint32_t>(code.size())};
  code.insert(code.end(), {byte(Op::kLDA_V8), kArgument, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), kArgument, byte(Op::kCALLARG0_IMM8), 0,
      byte(Op::kRETURNUNDEFINED)});
  const abc::CodeOffset handler{static_cast<std::uint32_t>(code.size())};
  code.insert(code.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0x10, byte(Op::kRETURN)});
  auto body = test::Body(code);
  body.tries = {{protected_start, handler.value - protected_start.value, 0, 1}};
  body.handlers = {{std::nullopt, handler, static_cast<std::uint32_t>(code.size()) - handler.value}};
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 5));
  const auto renewal = std::get<EnvironmentRenewalFailure>(
      ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded));
  Check(renewal.pc == handler && renewal.frame_join);
  const abc::EntityOffset method{1};
  PhasedFlowFailure earlier{PhasedMethodError::kEnvironment,
      EnvironmentFlowFailure{EnvironmentFlowError::kAmbiguousJoin, handler}, method, handler, handler, renewal};
  Check(IsOmittablePhasedFrame(earlier));
  auto missing_renewal = earlier;
  missing_renewal.renewal.reset();
  Check(!IsOmittablePhasedFrame(missing_renewal));
  PhasedOmissionRefusal receipt{earlier};
  ConditionalFrameBinding binding{method, handler, 1, false};
  const auto reject = ExceptionControlError::kStructure;
  Check(!RetainFrameOmission(receipt, binding, reject));
  binding.ordinary_frame_approximation = handler;
  ++binding.join.value;
  Check(!RetainFrameOmission(receipt, binding, reject));
  binding.join = handler;
  ++binding.method.value;
  Check(!RetainFrameOmission(receipt, binding, reject));
  binding.method = method;
  auto malformed = earlier;
  malformed.renewal->frame_join.reset();
  PhasedOmissionRefusal unproved{std::move(malformed)};
  Check(!RetainFrameOmission(unproved, binding, reject));
  auto retained = RetainFrameOmission(receipt, binding, reject);
  Check(retained && IsOmittablePhasedFrame(*retained) && retained->later_control_refusal == reject);
  Check(retained->pc == handler && retained->working_pc == handler && retained->method == method);
  Check(retained->renewal->frame_join->frames == renewal.frame_join->frames);
}

}  // namespace

int main() {
  CheckedModuleAssignment(false);
  CheckedStoreSequence();
  CheckedModuleAssignment(true);
  ShiftedClassClosure();
  MeasuredClosureGap();
  ShiftedClosureRead();
  CloseContinuation();
  RetainFailedFrameRefinement();
  {
    FunctionTree tree{};
    PublishOrdinaryFrameApproximation(tree);
    Check(!tree.conditional_binding_join);
    auto receipt = std::make_shared<ConditionalFrameBinding>();
    tree.conditional_binding_join = receipt;
    PublishOrdinaryFrameApproximation(tree);
    Check(tree.conditional_binding_join->approximation_at_join);
    Check(tree.conditional_binding_join->ordinary_frame_approximation == receipt->join);
    tree.conditional_binding_join = receipt;
    tree.close_frame_entry_access = abc::CodeOffset{12};
    tree.close_frame_selection = std::make_shared<CloseFrameSelection>();
    PublishOrdinaryFrameApproximation(tree);
    Check(tree.conditional_binding_join == receipt);  // Exact proof takes precedence.
    tree.close_frame_selection.reset();
    PublishOrdinaryFrameApproximation(tree);
    Check(tree.conditional_binding_join->ordinary_frame_approximation == abc::CodeOffset{12});
    Check(!receipt->ordinary_frame_approximation);  // Prior snapshots remain immutable.
    tree.close_frame_entry_access.reset();
    receipt->frame_slot_range = FrameSlotRangeEvidence{abc::CodeOffset{19}, {}, {}, {}, {}};
    tree.conditional_binding_join = receipt;
    PublishOrdinaryFrameApproximation(tree);
    Check(tree.conditional_binding_join->ordinary_frame_approximation == abc::CodeOffset{19});
    Check(tree.conditional_binding_join->frame_slot_range.has_value());
  }
  FrameExceptionEvaluations();
  ScopedMarkerBoundary();
  OptionalMarkerBoundary();
  PredicateMarkerBoundary(FlowCompletion::kJump, true);
  PredicateMarkerBoundary(FlowCompletion::kReturn, false);
  ReceiverCopies();
  TerminalEntryFrames();
  for (const auto size : {0, 200, 201, 400, 800}) {
    Family family(size);
    const auto proof = family.Prove();
    Check(proof.has_value());
    // An ordinary-binding assumption cannot discharge the physical-frame
    // contract, even if a stale selection object is also attached.
    auto approximate = std::make_shared<ConditionalFrameBinding>(*family.trees[1].conditional_binding_join);
    approximate->ordinary_frame_approximation = abc::CodeOffset{7};
    const auto original = family.trees[1].conditional_binding_join;
    family.trees[1].conditional_binding_join = std::move(approximate);
    Check(!family.Prove());
    family.trees[1].conditional_binding_join = original;
    Check(family.Prove().has_value());
    Check(proof->Find(family.trees[1]) == family.trees[1].close_frame_selection.get());
    Check(proof->Marker() == "frameClosed__" && proof->Payload() == "closeValue__");
    Check(proof->Pending() == "framePending_");
    FunctionTree elsewhere{};
    elsewhere.owner = family.trees[1].owner;
    Check(!proof->Find(elsewhere));
    PrintedFunction fragment{};
    Check(!proof->AllEmitted({&fragment, 1}));
    auto& method = fragment.class_members.emplace_back();
    method.owner = family.trees[1].owner; method.method = family.trees[1].method;
    method.identity = family.trees[1].identity;
    method.bytes = 1;
    method.value_revision = family.trees[1].value_revision; method.cfg_revision = family.trees[1].cfg_revision;
    Check(proof->AllEmitted({&fragment, 1}));
    method.incomplete = true;
    Check(!proof->AllEmitted({&fragment, 1}));

    // The immediate sibling only forwards the cell. Its child's store alone
    // must invalidate the closure proof, even if that child escapes.
    auto forwarding = family.reader;
    forwarding.operations[0].normal = analysis::LanguageEffect::kLexicalRead;
    family.owners[2].original = &forwarding;
    family.reader.operations[0].normal = analysis::LanguageEffect::kLexicalWrite;
    Check(!family.Prove());
    family.trees[2].captures[0].target.symbol = {1};
    Check(family.Prove().has_value()); // Same slot ordinal in an unrelated captured binding.
    family.trees[2].captures[0].target.symbol = {0};
    family.reader.operations[0].normal = analysis::LanguageEffect::kLexicalRead;
    family.owners[3].original = nullptr;
    Check(!family.Prove()); // Missing evidence for the transitive alias alone.
    family.owners[3].original = &family.reader;
    family.trees[1].close_frame_selection.reset();
    Check(!family.Prove());
  }
}
