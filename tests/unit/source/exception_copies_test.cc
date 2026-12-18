// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/exception_copies.h"
#include "../../../src/source/exception_snapshot_index.h"
#include "../../../src/source/exception_result_stages.h"
#include "../../../src/source/flow_read_versions.h"
#include "../../../src/source/flow_cycles.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/phased_availability_scope.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/exception_plan.h"
#include "../../../src/source/exception_control.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/evaluation_aliases.h"
#include "../../../src/source/evaluation_liveness.h"
#include "../../../src/source/for_of_evaluation.h"
#include "../../../src/source/for_in_checks.h"
#include "../../../src/source/loop_step_placement.h"
#include "../../../src/source/binding_plan.h"
#include "../../../src/source/expression_forest.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/family_print.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/tree_flow.h"
#include "../../../src/source/tree_edge_flow.h"
#include "../../../src/source/completion_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "analysis/ssa_fixture.h"

#include <sstream>
#include <string_view>
#include <array>
#include <memory_resource>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
void FieldStaging() {
  enum class Placement { kOperandPrefix, kDefinitionTail, kDefinitionPrefix, kPrematureTail, kWrongResult, kWrongEdge };
  for (const auto placement : {Placement::kOperandPrefix, Placement::kDefinitionTail,
                               Placement::kDefinitionPrefix, Placement::kPrematureTail, Placement::kWrongResult,
                               Placement::kWrongEdge}) {
    constexpr OpId load{0}, definition{1};
    constexpr EdgeId edge{0};
    constexpr CatchSlotId catch_slot{0};
    constexpr WorkBlockId handler{1};
    constexpr SymbolId captured{0}, snapshot{1};
    constexpr TreeOriginId field_origin{0}, edge_origin{1};
    constexpr auto operand = SpecialValue::kUndefined;
    const bool prefix = placement == Placement::kOperandPrefix;
    const bool premature = placement == Placement::kPrematureTail;
    const auto entry = prefix ? load : definition;
    ValueProgram graph;
    graph.ops.resize(2);
    graph.ops[definition.value].origin = OriginId{field_origin.value};
    graph.edges = {{{0}, handler, FlowEdgeKind::kException, 0}};
    EvaluationPlan plan;
    auto& phis = plan.phis.emplace();
    phis.copies.push_back({ValueId{0}, operand});
    phis.bundles.push_back({edge, 0, 1});
    phis.projection.push_back(PhiCopyUse::kRetained);
    auto& exceptions = plan.exceptions.emplace();
    exceptions.slots.push_back({handler, ValueId{0}});
    exceptions.staging.push_back(catch_slot);
    exceptions.placements.push_back(ThrowCopies{edge, entry, handler});
    if (prefix || premature) {
      auto& emission = plan.exception_emission;
      emission.groups.push_back({definition, entry, handler, 0, 0, 1,
          premature ? StagePosition::kAfterOperands : StagePosition::kPrefix});
      emission.assignments.push_back({catch_slot, operand});
      emission.bundles = {0};
      emission.entries.resize(graph.ops.size());
      emission.entries[entry.value] = 0;
    }
    FunctionTree tree;
    tree.origins = {OriginalSite{}, EdgeOrigin{placement == Placement::kWrongEdge ? EdgeId{1} : edge}};
    tree.symbols.push_back({tree.body_scope, NameId{}, BindingKind::kCompilerTemporary,
        DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kExceptionSnapshot});
    tree.symbols.push_back({tree.body_scope, NameId{}, BindingKind::kCompilerTemporary,
        DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kFieldSnapshot});
    const auto add = [&](TreeExpression expression, TreeOriginId origin) {
      const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
      tree.expressions.push_back({std::move(expression), origin});
      return id;
    };
    const auto rhs = add(ObjectExpr{{0, 0}}, field_origin);
    const auto input = add(TreeLiteral{UndefinedLiteral{}}, edge_origin);
    const auto stage = add(AssignmentExpr{SymbolTarget{captured}, input}, edge_origin);
    ExprId value;
    if (prefix || premature || placement == Placement::kDefinitionPrefix) {
      value = add(SequenceExpr{stage, rhs}, field_origin);
    } else {
      const auto save = add(AssignmentExpr{SymbolTarget{snapshot}, rhs}, field_origin);
      const auto result = add(SymbolExpr{placement == Placement::kWrongResult ? captured : snapshot}, field_origin);
      value = add(SequenceExpr{save, add(SequenceExpr{stage, result}, field_origin)}, field_origin);
    }
    tree.properties.push_back({.key = NameId{}, .value = value, .origin = field_origin});
    TreeFlow flow;
    flow.expressions = {std::nullopt, value};
    flow.initializers = {std::nullopt, PropertyId{0}};
    flow.definitions = OriginalDefinitions<ExprId>(tree.expressions.size());
    std::vector<std::uint8_t> declared{1, 1}, assigned{0, 0};
    CompletionTreeView sequences(tree, CompletionPlan{});
    TreeEdgeFlow checker(graph, plan, tree, flow, declared, assigned, sequences);
    bool accepted = false;
    try {
      checker.EmbeddedStages([](OpId, ExprId) { test::Check(false); });
      checker.Finish();
      accepted = true;
    } catch (TreeFlowError error) {
      if (premature) test::Check(error == TreeFlowError::kPlacement);
      else test::Check(error == TreeFlowError::kSnapshot || error == TreeFlowError::kSequence);
    }
    const bool tail = placement == Placement::kDefinitionTail;
    test::Check(accepted == (prefix || tail || placement == Placement::kDefinitionPrefix));
    if (accepted) {
      test::Check(flow.expressions[definition.value] == rhs && flow.staged_values[value.value] == rhs);
      test::Check(flow.copies[0].embedded_stage == !prefix && flow.copies[0].stage_after_operands == tail);
      const auto* saved = flow.definitions.Find(stage);
      test::Check(saved &&
          std::get<OpId>(std::get<OriginalSavedDefinition>(saved->origin).placement) == entry);
    }
  }
}
void EdgeScratchLifetime(std::uint32_t count) {
  class ScratchProbe final : public std::pmr::memory_resource {
   public:
    ScratchProbe() : previous_(std::pmr::set_default_resource(this)) {}
    ~ScratchProbe() override { std::pmr::set_default_resource(previous_); }
    std::size_t Live() const { return live_; }

   private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
      auto* result = previous_->allocate(bytes, alignment);
      live_ += bytes;
      return result;
    }
    void do_deallocate(void* address, std::size_t bytes, std::size_t alignment) override {
      previous_->deallocate(address, bytes, alignment);
      live_ -= bytes;
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
    std::pmr::memory_resource* previous_;
    std::size_t live_ = 0;
  };
  ValueProgram graph;
  graph.edges.resize(count);
  graph.ops.resize(count);
  graph.blocks.resize(count);
  EvaluationPlan plan;
  plan.phis.emplace();
  plan.exceptions.emplace();
  FunctionTree tree;
  const auto verify = [&]() {
    ScratchProbe storage;
    TreeFlow flow;
    CompletionTreeView sequences(tree, CompletionPlan{});
    bool admitted = false;
    const auto baseline = storage.Live();
    try {
      TreeEdgeFlow checker(graph, plan, tree, flow, {}, {}, sequences);
      if (count) test::Check(storage.Live() > baseline);
      checker.Finish();
      admitted = true;
    } catch (TreeStructureError error) {
    }
    // Both destruction and unwinding partial construction release the actual
    // indexes. No scratch is attached to the published flow or its byte grant.
    test::Check(admitted && storage.Live() == baseline);
  };
  verify();
}
enum class SnapshotWrite { kNone, kChange, kSelf, kCaptured };
std::uint64_t SnapshotVersions(std::uint32_t distance, SnapshotWrite intervening, bool bypass) {
  RecoveryFlow flow;
  const FlowPoint end{distance + 2}, repeat{distance + 3};
  constexpr FlowPoint entry{0}, earlier{1};
  constexpr SymbolId binding{0};
  flow.entry = entry;
  flow.events.resize(repeat.value + 1);
  flow.bindings.resize(1);
  flow.bindings[0].kind = BindingKind::kCompilerTemporary;
  flow.bindings[0].exposure = FlowBindingExposure::kPrivate;
  flow.events[earlier.value].read = binding;
  flow.events[end.value].read = binding;
  const auto write = [&](FlowPoint point) {
    flow.events[point.value].definition = FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};
    flow.definitions.push_back({point, binding, FlowDefinitionKind::kAssignment});
  };
  write(entry);
  write(repeat);
  if (intervening != SnapshotWrite::kNone) {
    write(FlowPoint{distance + 1});
    auto& definition = flow.definitions.back();
    if (intervening == SnapshotWrite::kSelf) definition.copy = binding;
    if (intervening == SnapshotWrite::kCaptured) {
      definition.kind = FlowDefinitionKind::kIterationCopy;
      definition.input = FlowCapturedValue{entry, binding};
    }
  }
  const auto link = [&](FlowPoint from, FlowPoint to) {
    const auto edge = flow.edges.size();
    flow.edges.push_back({from, to, FlowCompletion::kNormal,
        flow.events[to.value].incoming, flow.events[from.value].outgoing});
    flow.events[to.value].incoming = edge;
    flow.events[from.value].outgoing = edge;
  };
  for (std::uint32_t i = 0; i < repeat.value; ++i) link(FlowPoint{i}, FlowPoint{i + 1});
  link(repeat, earlier);
  if (bypass) link(repeat, FlowPoint{2});
  const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  constexpr std::array<std::uint8_t, 1> tracked{1};
  const FlowReadVersions versions(flow, live, tracked);
  SnapshotReadVersions lazy(flow, live, tracked);
  for (const auto from : {earlier, end, entry}) {
    for (const auto to : {earlier, end, entry}) {
      test::Check(lazy.Preserved({from, binding}, {to, binding}) ==
                  versions.Preserved({from, binding}, {to, binding}));
    }
  }
  test::Check(versions.Preserved({earlier, binding}, {end, binding}) == ((intervening == SnapshotWrite::kNone || intervening == SnapshotWrite::kSelf) && !bypass));
  return flow.events.size();
}

// The snapshot and the loop-carried copy must both depend on the same
// activation. A different input on any repeat invalidates that proof.
void SnapshotCopyJoin(std::uint32_t distance, FlowDefinitionKind kind, bool change, bool repeat_source) {
  RecoveryFlow flow;
  constexpr SymbolId source{0}, copy{1}, saved{2};
  constexpr FlowPoint entry{0}, setup{1}, snapshot{2}, read{3}, header{4};
  const FlowPoint repeat{header.value + distance};
  flow.entry = entry;
  flow.events.resize(repeat.value + 1);
  flow.bindings.resize(3);
  for (auto& binding : flow.bindings) {
    binding.kind = BindingKind::kCompilerTemporary;
    binding.exposure = FlowBindingExposure::kPrivate;
  }
  const auto assign = [&](FlowPoint point, SymbolId binding, std::optional<SymbolId> input) {
    flow.events[point.value].definition = FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};
    flow.definitions.push_back({point, binding, point == repeat ? FlowDefinitionKind::kAssignment : kind, input});
  };
  assign(entry, source, {});
  assign(setup, copy, source);
  assign(snapshot, saved, copy);
  assign(repeat, copy, change ? std::nullopt : std::optional{source});
  flow.events[read.value].read = saved;
  flow.events[header.value].read = copy;
  const auto link = [&](FlowPoint from, FlowPoint to) {
    const auto edge = flow.edges.size();
    flow.edges.emplace_back(from, to, FlowCompletion::kNormal,
        flow.events[to.value].incoming, flow.events[from.value].outgoing);
    flow.events[to.value].incoming = edge;
    flow.events[from.value].outgoing = edge;
  };
  for (std::uint32_t i = 0; i < repeat.value; ++i) link({i}, {i + 1});
  link(repeat, header);
  if (repeat_source) link(repeat, entry);
  const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto cycles = std::get<FlowCycles>(AnalyzeFlowCycles(flow));
  constexpr std::array<std::uint8_t, 3> tracked{1, 1, 1};
  const FlowReadVersions versions(flow, live, tracked, cycles.cyclic);
  test::Check(versions.Preserved({read, saved}, {header, copy}) == (!change && !repeat_source));
}

DominatorTree IndexFixtureEdges(ValueProgram& graph) {
  std::vector<std::uint32_t> offsets(graph.blocks.size() + 1);
  std::vector<BlockId> successors;
  for (std::uint32_t i = 0; i < graph.blocks.size(); ++i) {
    auto& block = graph.blocks[i];
    block.first_edge = EdgeId{offsets[i]};
    while (successors.size() < graph.edges.size() && graph.edges[successors.size()].source.value == i)
      successors.push_back(BlockId{graph.edges[successors.size()].target.value});
    offsets[i + 1] = static_cast<std::uint32_t>(successors.size());
    block.edge_count = offsets[i + 1] - offsets[i];
  }
  test::Check(successors.size() == graph.edges.size());
  return std::get<DominatorTree>(BuildDominators({offsets, successors}));
}

void NativePhiAliasActivation() {
  enum class Flow { kSingle, kBackedge, kExceptionalReentry, kBypass };
  constexpr WorkBlockId entry{0}, anchor{1}, operation{2}, caught{3};
  constexpr ValueId root{0}, alias{1};
  for (auto flow : {Flow::kSingle, Flow::kBackedge, Flow::kExceptionalReentry, Flow::kBypass}) {
    ValueProgram graph;
    graph.blocks.resize(4);
    graph.phases.resize(graph.blocks.size());
    graph.phases[anchor.value].phase = ExceptionPhase::kCommit;
    graph.phases[caught.value].phase = ExceptionPhase::kCatch;
    graph.values = {{PhiDefinition{anchor}, ValueKinds::Language(), {}},
        {PhiDefinition{caught}, ValueKinds::Language(), {}}};
    graph.edges = {{entry, anchor, FlowEdgeKind::kFallthrough, 0}};
    if (flow == Flow::kBypass) graph.edges.push_back({entry, caught, FlowEdgeKind::kException, 1});
    graph.edges.push_back({anchor, operation, FlowEdgeKind::kFallthrough, 0});
    const auto catch_edge = graph.edges.size();
    graph.edges.push_back({operation, caught, FlowEdgeKind::kException, 0});
    if (flow == Flow::kBackedge) graph.edges.push_back({operation, anchor, FlowEdgeKind::kTaken, 1});
    if (flow == Flow::kExceptionalReentry) graph.edges.push_back({caught, anchor, FlowEdgeKind::kFallthrough, 0});
    const auto order = IndexFixtureEdges(graph);
    // Give each graph the same identity premise. It grants no source alias if
    // the root can reexecute or an exceptional path bypasses its assignment.
    constexpr std::array identities{root, root};
    graph.uses = {{root, OperandRole::kPhiInput, ReadPurpose::kOperand, root},
        {alias, OperandRole::kPhiInput, ReadPurpose::kOperand, root}};
    std::array<ForOfUseDisposition, 2> uses{};
    bool has_binding_roots = false;
    const auto aliases = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses);
    if (flow == Flow::kSingle) test::Check(aliases.size() == graph.values.size() && aliases[alias.value] == root);
    else test::Check(aliases.empty());

    graph.phases[caught.value].phase = ExceptionPhase::kBefore;
    graph.edges[catch_edge].kind = FlowEdgeKind::kFallthrough;
    test::Check(IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses).empty());
    uses[1].close_exit = true;
    const auto continuation = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses);
    if (flow == Flow::kSingle)
      test::Check(continuation.size() == graph.values.size() && continuation[alias.value] == root);
    else test::Check(continuation.empty());
    uses[1].close_exit = false;
    uses[1].implicit_close = true;
    const auto close = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses);
    if (flow == Flow::kSingle) test::Check(close.size() == graph.values.size() && close[alias.value] == root);
    else test::Check(close.empty());

    // The same identity can carry a pending exception through close. It
    // cannot narrow to a normal value or outlive its current activation.
    const auto pending = ValueKinds::Language().Join(ValueKinds::Hole());
    const auto check_transport = [&](ValueKinds source, ValueKinds target, bool accepted) {
      auto transport = graph;
      transport.values[root.value].domain = source;
      transport.values[alias.value].domain = target;
      const auto roots = IndexPhasedPhiAliases(transport, identities, order, has_binding_roots, uses);
      test::Check(has_binding_roots == accepted);
      if (accepted) test::Check(roots.size() == graph.values.size() && roots[alias.value] == root);
      else test::Check(roots.empty());
    };
    check_transport(pending, pending, flow == Flow::kSingle);
    check_transport(pending, ValueKinds::Language(), false);
    check_transport(pending, ValueKinds::Hole(), false);
    check_transport(ValueKinds::Environment(), ValueKinds::Environment(), false);

    // A single unplaced close input also disqualifies an otherwise
    // source-placed anchor. Its slot would miss the hidden assignment.
    graph.uses.push_back(graph.uses.front());
    const std::array mixed{uses[0], uses[1], uses[1]};
    test::Check(IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, mixed).empty());
    graph.uses.pop_back();

    uses[0].implicit_close = true;
    test::Check(IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses).empty());
    uses[0].implicit_close = false;
    uses[0].protocol = IteratorProtocolId{0};
    test::Check(IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses).empty());

    // The same catch identity can enter an ordinary join or a nested catch.
    // A bypass fails availability, and a re-entry needs activation evidence.
    graph.phases[anchor.value].phase = ExceptionPhase::kCatch;
    graph.edges[0].kind = FlowEdgeKind::kException;
    uses[0].protocol.reset();
    for (const auto phase : {ExceptionPhase::kBefore, ExceptionPhase::kCatch}) {
      graph.phases[caught.value].phase = phase;
      graph.edges[catch_edge].kind = phase == ExceptionPhase::kCatch ?
          FlowEdgeKind::kException : FlowEdgeKind::kFallthrough;
      const auto from_catch = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, {},
          CatchPhiBindings::kReuse);
      test::Check(has_binding_roots == (flow == Flow::kSingle));
      if (has_binding_roots) test::Check(from_catch.size() == graph.values.size() && from_catch[alias.value] == root);
      else test::Check(from_catch.empty());

      // The original Catch retains the storage for both ordinary reads and
      // those reached through its iterator's implicit close.
      const auto close_from_catch = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses);
      test::Check(has_binding_roots == (flow == Flow::kSingle));
      if (has_binding_roots)
        test::Check(close_from_catch.size() == graph.values.size() && close_from_catch[alias.value] == root);
      else test::Check(close_from_catch.empty());

      uses[1].implicit_close = false;
      uses[1].close_exit = true;
      test::Check(IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses).empty());
      uses[1].close_exit = false;
      uses[1].implicit_close = true;
    }
  }
}
void Append(ValueProgram& graph, OperandUse use) {
  const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
  auto& value = graph.values[std::get<ValueId>(use.operand).value];
  use.next = value.first_use;
  if (use.next) graph.uses[use.next->value].previous = id;
  value.first_use = id;
  graph.uses.push_back(use);
}
// The outer header and inner join belong to a mixed copy SCC. The private
// copy's raw anchor is the join, but only the checked phi projection can
// conclude that the join still refers to the current header activation.
void PrivateIteratorAliasThroughPhi() {
  constexpr WorkBlockId entry{0}, left{1}, right{2}, header{3}, join{4}, before{5}, commit{6};
  constexpr ValueId first{0}, second{1}, carried{2}, joined{3}, snapshot{4};
  constexpr auto language = ValueKinds::Language();
  constexpr auto none = LanguageEffect::kNone;
  for (const bool transported : {false, true}) for (const auto changes_value : {false, true}) {
    ValueProgram graph;
    graph.blocks.resize(commit.value + 1);
    graph.phases.resize(graph.blocks.size());
    graph.phases[commit.value].phase = ExceptionPhase::kCommit;
    graph.blocks[before.value].op_count = 1;
    graph.values = {{EntryDefinition{ParameterEntry{0}}, language, {}},
        {EntryDefinition{ParameterEntry{1}}, language, {}}, {PhiDefinition{header}, language, {}},
        {PhiDefinition{join}, language, {}}, {OpResult{{0}, commit}, language, {}}};
    graph.ops = {{ValueCopy{}, before, 0, {0}, 1, snapshot, none, none,
        ExceptionalCompletion::kImpossible, {0}}};
    Append(graph, {OpId{0}, OperandRole::kInput, ReadPurpose::kOperand, joined});
    const auto link = [&](WorkBlockId from, WorkBlockId to, std::uint8_t successor,
                          std::optional<std::pair<ValueId, ValueId>> input = {}) {
      const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
      graph.edges.push_back({from, to, FlowEdgeKind::kFallthrough, successor});
      if (input) Append(graph, {input->first, OperandRole::kPhiInput, ReadPurpose::kOperand,
          input->second, IncomingKey{edge}});
    };
    link(entry, left, 0);
    link(entry, right, 1);
    link(left, header, 0, std::pair{carried, first});
    link(right, header, 0, std::pair{carried, second});
    link(header, join, 0, std::pair{joined, carried});
    link(join, before, 0);
    link(before, commit, 0);
    link(commit, header, 0, std::pair{carried, transported ? snapshot : joined});
    link(commit, join, 1, std::pair{joined, changes_value ? second : joined});
    const auto order = IndexFixtureEdges(graph);
    const auto raw = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    test::Check(raw.canonical[joined.value] == joined && raw.canonical[snapshot.value] == (transported ? snapshot : joined));
    const auto projection = std::get<ValueIdentities>(AnalyzeValueIdentities(graph,
        ValueIdentityMode::kTrivialEquations));
    auto iteration = std::make_shared<ForOfEvaluationPlan>();
    iteration->operations = {ForOfMember{{0}, ForOfRole::kTransport}};
    iteration->values.resize(graph.values.size());
    iteration->values[snapshot.value] = ForOfMember{{0}, ForOfRole::kClose};
    iteration->uses.resize(graph.uses.size());
    for (std::size_t i = 0; i < graph.uses.size(); ++i)
      iteration->uses[i].implicit_close = graph.uses[i].owner == decltype(OperandUse::owner){joined};
    if (transported) {
      // The private join reaches a retained edge via an erased iterator move.
      // Only a unanimous value in the same activation may reuse the header.
      iteration->values[snapshot.value].reset();
      iteration->values[joined.value] = ForOfMember{{0}, ForOfRole::kClose};
      iteration->identity.canonical = projection.canonical;
      iteration->bindings.resize(graph.values.size());
      for (auto& use : iteration->uses)
        if (use.implicit_close) use.protocol = IteratorProtocolId{0};
      const auto anchor = [&] {
        bool has_roots = false;
        const auto roots = IndexPhasedPhiAliases(graph, projection.canonical, order, has_roots, iteration->uses);
        return roots.empty() ? std::optional<ValueId>{} : roots[joined.value];
      };
      test::Check(!anchor());
      const auto indexed = IndexForOfCopySources(graph, *iteration);
      if (changes_value) {
        test::Check(std::holds_alternative<ForOfIterationFailure>(indexed));
      } else {
        test::Check(std::holds_alternative<std::uint64_t>(indexed));
        test::Check(anchor() == carried);
        iteration->bindings[snapshot.value] = IteratorProtocolId{0};
        test::Check(std::holds_alternative<std::uint64_t>(IndexForOfCopySources(graph, *iteration)));
        test::Check(!anchor());
      }
      continue;
    }
    EvaluationPlan plan;
    plan.for_of = iteration;
    plan.operations.resize(graph.ops.size());
    plan.operations[0].kind = EvaluationKind::kForOfEvent;
    auto& phis = plan.phis.emplace();
    phis.identity_roots = IndexPhasedPhiAliases(graph, projection.canonical, order,
        phis.has_phi_binding_roots, iteration->uses);
    test::Check(phis.IdentityRoot(joined) == (changes_value ? std::nullopt : std::optional{carried}));
    test::Check(std::holds_alternative<EvaluationAliasesBuilt>(BuildEvaluationAliases(graph, plan, {}, {}, &order)));
    const auto root = changes_value ? joined : carried;
    test::Check(plan.aliases[snapshot.value] == root);
    const auto verifies = [&](const EvaluationPlan& candidate) {
      return std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(graph, candidate, &order));
    };
    test::Check(verifies(plan));
    auto forged = plan;
    forged.aliases[snapshot.value] = changes_value ? carried : joined;
    test::Check(!verifies(forged));
    // A fixed point of the raw proof cannot justify its own new source alias.
    auto private_anchor = std::make_shared<ForOfEvaluationPlan>(*iteration);
    private_anchor->values[carried.value] = ForOfMember{{0}, ForOfRole::kClose};
    forged = plan;
    forged.for_of = std::move(private_anchor);
    for (auto& alias : forged.aliases) if (alias == carried) alias = first;
    test::Check(!verifies(forged));
  }
}
void CatchSnapshotsFromMixedPhi(bool carries_hole = false) {
  enum class Case { kSameValue, kBypass, kChangedValue, kRefinement };
  constexpr WorkBlockId entry{0}, start{1}, header{2}, first_read{3}, first_commit{4},
      later_read{5}, later_commit{6}, latch{7};
  constexpr ValueId initial{0}, updated{1}, carried{2}, first{3}, later{4};
  const auto language = ValueKinds::Language();
  const auto transport = carries_hole ? language.Join(ValueKinds::Hole()) : language;
  for (const auto sample : {Case::kSameValue, Case::kBypass, Case::kChangedValue, Case::kRefinement}) {
    ValueProgram graph;
    graph.blocks.resize(latch.value + 1);
    graph.blocks[first_read.value].op_count = graph.blocks[later_read.value].op_count = 1;
    graph.blocks[later_read.value].first_op = OpId{1};
    graph.phases.resize(graph.blocks.size());
    graph.phases[first_commit.value].phase = graph.phases[later_commit.value].phase = ExceptionPhase::kCommit;
    graph.phases[first_commit.value].operation = OpId{0};
    graph.phases[later_commit.value].operation = OpId{1};
    graph.values = {{EntryDefinition{ParameterEntry{0}}, language, {}},
        {EntryDefinition{ParameterEntry{1}}, language, {}}, {PhiDefinition{header}, transport, {}},
        {OpResult{{0}, first_commit}, transport, {}},
        {OpResult{{1}, later_commit}, sample == Case::kRefinement ? ValueKinds::Defined() : transport, {}}};
    constexpr auto none = LanguageEffect::kNone;
    graph.ops = {{ValueCopy{}, first_read, 0, {0}, 1, first, none, none, ExceptionalCompletion::kImpossible, {0}},
        {ValueCopy{}, later_read, 0, {1}, 1, later, none, none, ExceptionalCompletion::kImpossible, {1}}};
    Append(graph, {OpId{0}, OperandRole::kInput, ReadPurpose::kOperand, carried});
    Append(graph, {OpId{1}, OperandRole::kInput, ReadPurpose::kOperand,
        sample == Case::kChangedValue ? updated : carried});
    const auto input = [&](WorkBlockId source, ValueId value, std::uint8_t successor) {
      const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
      graph.edges.push_back({source, header, FlowEdgeKind::kFallthrough, successor});
      Append(graph, {carried, OperandRole::kPhiInput, ReadPurpose::kOperand, value, IncomingKey{edge}});
    };
    graph.edges.push_back({entry, start, FlowEdgeKind::kFallthrough, 0});
    if (carries_hole) {
      // The loop carries either a language value or the VM's pending
      // completion marker. Admit the marker through the real transport proof.
      const OpId producer{static_cast<std::uint32_t>(graph.ops.size())};
      graph.blocks[entry.value].first_op = producer;
      graph.blocks[entry.value].op_count = 1;
      graph.phases[entry.value].operation = producer;
      graph.phases[start.value].phase = ExceptionPhase::kCommit;
      graph.phases[start.value].operation = producer;
      graph.values[initial.value] = {OpResult{producer, start}, ValueKinds::Hole(), {}};
      graph.ops.push_back({ValueHole{}, entry, 0, {}, 0, initial, none, none, ExceptionalCompletion::kImpossible, {}});
    }
    input(start, initial, 0);
    graph.edges.push_back({header, first_read, FlowEdgeKind::kFallthrough, 0});
    if (sample == Case::kBypass) graph.edges.push_back({header, later_read, FlowEdgeKind::kTaken, 1});
    graph.edges.push_back({first_read, first_commit, FlowEdgeKind::kFallthrough, 0});
    graph.edges.push_back({first_commit, later_read, FlowEdgeKind::kFallthrough, 0});
    graph.edges.push_back({later_read, later_commit, FlowEdgeKind::kFallthrough, 0});
    graph.edges.push_back({later_commit, latch, FlowEdgeKind::kFallthrough, 0});
    // Distinct possible loop updates prevent the global SCC from choosing one
    // root, even though both copies read the same phi within an activation.
    input(latch, first, 0);
    input(latch, later, 1);
    input(latch, updated, 2);
    const auto order = IndexFixtureEdges(graph);
    const auto roots = std::get<ValueIdentities>(AnalyzeValueIdentities(graph)).canonical;
    if (sample == Case::kSameValue) test::Check(roots[first.value] == first && roots[later.value] == later);

    // The snapshot index consumes only validated SSA operands, dominance and
    // these already classified exceptional copy sources.
    EvaluationPlan plan;
    plan.operations.resize(graph.ops.size());
    for (auto& operation : plan.operations) operation.kind = EvaluationKind::kRoot;
    plan.phis.emplace().copies = {{carried, first}, {carried, later}};
    plan.exceptions.emplace().staging = {CatchSlotId{0}, CatchSlotId{0}};
    if (carries_hole) {
      plan.flow = EvaluationFlow::kPhased;
      plan.exception_stage_domain = ExceptionStageDomain::kUniform;
      plan.holes = std::get<HoleProtocol>(AnalyzeHoleProtocol(graph));
      plan.phis->domain = PhiDomain::kHoleTransport;
      plan.operations.front().temporary = TemporaryReason::kCrossRegionValue;
      test::Check(plan.holes->phi_transport);
      test::Check(HasRetainedCatchSnapshotValue(graph, plan, first));
      test::Check(!HasRetainedEvaluationValue(graph, plan, first));
    }
    const auto snapshots = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, plan, &order));
    if (sample == Case::kSameValue)
      test::Check(snapshots.values.size() == graph.values.size() && snapshots.values[later.value] == first);
    else test::Check(snapshots.values.empty());

    if (carries_hole) {
      test::Check(std::holds_alternative<EvaluationAliasesBuilt>(
          BuildEvaluationAliases(graph, plan, {}, snapshots.values, &order)));
      test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(graph, plan, &order)));
      auto unchecked = plan;
      unchecked.holes.reset();
      test::Check(!HasRetainedCatchSnapshotValue(graph, unchecked, first));
      if (sample == Case::kSameValue) {
        test::Check(plan.aliases[later.value] == first);
        test::Check(std::holds_alternative<EvaluationFailure>(
            VerifyEvaluationAliases(graph, unchecked, &order)));
      }
      plan.exceptions->staging = {{}, {}};
      plan.phase_prefix_domain = PhasePrefixDomain::kSelection;
      test::Check(std::get<SelectionSnapshotAliases>(
          ProposeSelectionSnapshotAliases(graph, plan, order)).values.empty());
      continue;
    }
    plan.exceptions->staging = {{}, {}};
    plan.phase_prefix_domain = PhasePrefixDomain::kSelection;
    const auto selection = std::get<SelectionSnapshotAliases>(ProposeSelectionSnapshotAliases(graph, plan, order));
    test::Check(selection.values.empty() == (sample != Case::kSameValue));
    test::Check(std::holds_alternative<EvaluationAliasesBuilt>(
        BuildEvaluationAliases(graph, plan, {}, selection.values, &order)));
    test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(graph, plan, &order)));
    if (sample == Case::kSameValue) {
      test::Check(selection.values[later.value] == first && plan.aliases[later.value] == first);
      plan.aliases[first.value] = later;
      plan.aliases[later.value] = later;
      plan.operations[0].kind = EvaluationKind::kAlias;
      plan.operations[1].kind = EvaluationKind::kRoot;
    } else {
      // A bypass, a different source or a stronger result domain cannot
      // reuse this snapshot, even when the later copy is otherwise pure.
      plan.aliases[later.value] = first;
      plan.operations[1].kind = EvaluationKind::kAlias;
    }
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationAliases(graph, plan, &order)));
  }
}
enum class PhiBindingPath { kNative, kCloseExit, kCatch, kCatchToClose, kForwarded };
std::uint64_t NativePhiAliasChain(std::uint32_t length, bool bypass, bool catch_entry,
    PhiBindingPath path = PhiBindingPath::kNative) {
  constexpr WorkBlockId entry{0}, anchor{1};
  constexpr ValueId initial{0}, next{1}, root{2};
  const WorkBlockId last{length+1};
  ValueProgram graph;
  graph.blocks.resize(length+2);
  graph.phases.resize(graph.blocks.size());
  graph.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}},
      {EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}},
      {PhiDefinition{anchor}, ValueKinds::Language(), {}}};
  const bool catch_source = path == PhiBindingPath::kCatch || path == PhiBindingPath::kCatchToClose;
  if (catch_source) graph.phases[anchor.value].phase = ExceptionPhase::kCatch;
  graph.edges.push_back({entry, anchor, catch_source ? FlowEdgeKind::kException : FlowEdgeKind::kFallthrough, 0});
  Append(graph, {root, OperandRole::kPhiInput, ReadPurpose::kOperand, initial, IncomingKey{EdgeId{0}}});
  if (bypass) graph.edges.push_back({entry, {2}, FlowEdgeKind::kTaken, 1});
  for (std::uint32_t i = anchor.value; i < last.value; ++i) {
    const auto target = WorkBlockId{i+1};
    const auto kind = catch_entry && target == last ? FlowEdgeKind::kException : FlowEdgeKind::kFallthrough;
    graph.edges.push_back({{i}, target, kind, 0});
    graph.values.push_back({PhiDefinition{target}, ValueKinds::Language(), {}});
    Append(graph, {ValueId{i+2}, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{i+1}, IncomingKey{EdgeId{static_cast<std::uint32_t>(graph.edges.size() - 1)}}});
  }
  if (catch_entry) graph.phases[last.value].phase = ExceptionPhase::kCatch;
  graph.edges.push_back({last, anchor, catch_source ? FlowEdgeKind::kException : FlowEdgeKind::kTaken, 0});
  Append(graph, {root, OperandRole::kPhiInput, ReadPurpose::kOperand, next,
      IncomingKey{EdgeId{static_cast<std::uint32_t>(graph.edges.size() - 1)}}});
  if (path == PhiBindingPath::kCloseExit) {
    // This continuation also preserves its own previous value on an ordinary
    // backedge. Only its other incoming edge closes an iterator.
    graph.edges.push_back({last, last, FlowEdgeKind::kFallthrough, 1});
    const ValueId retained{static_cast<std::uint32_t>(graph.values.size() - 1)};
    Append(graph, {retained, OperandRole::kPhiInput, ReadPurpose::kOperand, retained,
        IncomingKey{EdgeId{static_cast<std::uint32_t>(graph.edges.size() - 1)}}});
  }
  const auto order = IndexFixtureEdges(graph);
  // Independent of storage projection, all the original value equations in
  // the chain have one root. With a bypass, dominance must still refuse reuse.
  const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(graph)).canonical;
  test::Check(identities[root.value] == root && identities.back() == root);
  const bool native = path == PhiBindingPath::kNative || path == PhiBindingPath::kCatchToClose ||
      path == PhiBindingPath::kCloseExit;
  std::vector<ForOfUseDisposition> uses(native ? graph.uses.size() : 0);
  for (std::size_t i = 0; i < uses.size(); ++i) {
    if (std::get<ValueId>(graph.uses[i].owner) == root) continue;
    if (path == PhiBindingPath::kCloseExit) uses[i].close_exit = i + 1 < uses.size();
    else uses[i].implicit_close = true;
  }
  bool has_binding_roots = false;
  const auto aliases = IndexPhasedPhiAliases(graph, identities, order, has_binding_roots, uses,
      path == PhiBindingPath::kForwarded ? CatchPhiBindings::kEquivalent :
      path == PhiBindingPath::kCatch ? CatchPhiBindings::kReuse : CatchPhiBindings::kPreserve);
  test::Check(has_binding_roots == !bypass);
  if (bypass) test::Check(aliases.empty());
  else {
    test::Check(aliases.size() == graph.values.size());
    for (std::size_t v = root.value+1; v < aliases.size(); ++v) test::Check(aliases[v] == root);
  }
  return aliases.size();
}
void NativePhiAliases() {
  NativePhiAliasActivation();
  NativePhiAliasChain(3, true, true);
  NativePhiAliasChain(3, true, false, PhiBindingPath::kCloseExit);
  NativePhiAliasChain(3, true, true, PhiBindingPath::kCatch);
  NativePhiAliasChain(3, false, true, PhiBindingPath::kCatch);
  NativePhiAliasChain(3, true, true, PhiBindingPath::kCatchToClose);
  std::uint64_t previous_activation = 0, previous_catch_activation = 0;
  for (const auto length : {200U, 201U, 400U, 800U}) {
    const auto work = NativePhiAliasChain(length, false, true);
    if (previous_activation) test::Check(work < previous_activation * 3);
    previous_activation = work;
    test::Check(NativePhiAliasChain(length, false, false, PhiBindingPath::kCloseExit) == work);
    const auto catch_work = NativePhiAliasChain(length, false, true, PhiBindingPath::kCatchToClose);
    if (previous_catch_activation) test::Check(catch_work < previous_catch_activation * 3);
    previous_catch_activation = catch_work;
  }
}
ValueProgram ReadAndCatch(std::uint32_t count) {
  ValueProgram graph;
  graph.blocks = {{{0}, 1, {0}, 2}, {{1}, 0, {2}, 1},
      {{1}, 1, {3}, 1}, {{2}, 0, {4}, 0},
      {{2}, 1, {4}, 1}, {{3}, 0, {5}, 0}, {{3}, 0, {5}, 1}};
  graph.phases = {{{0}, {0}, ExceptionPhase::kBefore, OpId{0}},
      {{1}, {0}, ExceptionPhase::kCommit, OpId{0}},
      {{2}, {1}, ExceptionPhase::kBefore, OpId{1}},
      {{3}, {1}, ExceptionPhase::kCommit, OpId{1}},
      {{4}, {2}, ExceptionPhase::kBefore, OpId{2}},
      {{5}, {2}, ExceptionPhase::kCommit, OpId{2}},
      {{6}, {2}, ExceptionPhase::kCatch, {}}};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kFallthrough, 0},
      {{0}, {6}, FlowEdgeKind::kException, 1},
      {{1}, {2}, FlowEdgeKind::kFallthrough, 0},
      {{2}, {3}, FlowEdgeKind::kFallthrough, 0},
      {{4}, {5}, FlowEdgeKind::kFallthrough, 0},
      {{6}, {4}, FlowEdgeKind::kFallthrough, 0}};
  graph.origins = {{{0}, {0}, {}}, {{1}, {4}, {}}, {{2}, {5}, {}}};
  graph.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}},
      {OpResult{{0}, WorkBlockId{1}}, ValueKinds::Language(), {}},
      {CatchDefinition{{6}}, ValueKinds::Language(), {}}};
  // A domain narrower than the input keeps each phi a distinct value; an
  // exact identity reads its root and would need no catch slot.
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back({PhiDefinition{{6}}, ValueKinds::Defined(), {}});
  constexpr auto kReadEffects = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
  graph.ops = {{ValueNamedRead{{0}}, {0}, 0, {0}, 1, ValueId{1},
      kReadEffects, kReadEffects, ExceptionalCompletion::kMayThrow, {0}},
      {ValueReturn{}, {2}, 0, {1}, 1, {}, LanguageEffect::kNone,
      LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {1}},
      {ValueReturn{}, {4}, 0, {2}, 1, {}, LanguageEffect::kNone,
      LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {2}}};
  Append(graph, {OpId{0}, OperandRole::kBase, ReadPurpose::kOperand, ValueId{0}, {}, {}, {}, {}});
  Append(graph, {OpId{1}, OperandRole::kReturnValue, ReadPurpose::kOperand, ValueId{1}, {}, {}, {}, {}});
  Append(graph, {OpId{2}, OperandRole::kReturnValue, ReadPurpose::kOperand,
      ValueId{count ? 3U : 2U}, {}, {}, {}, {}});
  for (std::uint32_t i = 0; i < count; ++i)
    Append(graph, {ValueId{i + 3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{0}, IncomingKey{EdgeId{1}}, {}, {}, {}});
  return graph;
}
void EquivalentCatchPhiProof() {
  const auto graph = ReadAndCatch(2);
  const PhasedAvailabilityScope available(graph, {});
  const auto copies = std::get<PhiCopies>(BuildPhasedPhiCopies(graph,
      PhiDomain::kLanguage, nullptr, {}, CatchPhiBindings::kEquivalent));
  test::Check(copies.CheckedEquivalentBindings(graph, {}));
  test::Check(copies.IdentityRoot({4}) == ValueId{3});
  const auto staged = std::get<ExceptionCopies>(BuildExceptionCopies(graph, copies));
  test::Check(staged.slots.size() == 1 && staged.slots.front().destination == ValueId{3});
  test::Check(std::holds_alternative<std::monostate>(VerifyPhasedPhiCopies(graph, copies)));

  auto forged = copies;
  forged.projection.front() = PhiCopyUse::kIdentity;
  test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph, forged)) == PhiCopyError::kInput);
  auto other = graph;
  test::Check(std::holds_alternative<std::monostate>(VerifyPhasedPhiCopies(other, copies)));
  other.values[4].domain = ValueKinds::String();
  test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(other, copies)) == PhiCopyError::kInput);

  forged = copies;
  forged.identity_roots.resize(graph.values.size());
  forged.identity_roots[4] = ValueId{0};
  test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph, forged)) == PhiCopyError::kInput);
}
void ForwardedPhiSnapshots() {
  constexpr WorkBlockId entry{0}, left{1}, right{2}, header{3}, copy{4}, commit{5}, merge{6}, handler{7};
  constexpr ValueId first{0}, second{1}, root{2}, snapshot{3}, forwarded{4}, caught{5}, other{6};
  constexpr auto language = ValueKinds::Language();
  constexpr auto none = LanguageEffect::kNone;
  for (const bool retained_copy : {false, true}) {
    ValueProgram graph;
    graph.blocks.resize(handler.value + 1);
    graph.blocks[copy.value].op_count = 1;
    graph.phases.resize(graph.blocks.size());
    graph.phases[commit.value].phase = ExceptionPhase::kCommit;
    graph.phases[handler.value].phase = ExceptionPhase::kCatch;
    graph.values = {{EntryDefinition{ParameterEntry{0}}, language, {}},
        {EntryDefinition{ParameterEntry{1}}, language, {}}, {PhiDefinition{header}, language, {}},
        {OpResult{{0}, commit}, language, {}}, {PhiDefinition{merge}, language, {}},
        {PhiDefinition{handler}, language, {}}};
    if (retained_copy) graph.values.push_back({PhiDefinition{merge}, language, {}});
    graph.ops = {{ValueCopy{}, copy, 0, {0}, 1, snapshot, none, none,
        ExceptionalCompletion::kImpossible, {0}}};
    Append(graph, {OpId{0}, OperandRole::kInput, ReadPurpose::kOperand, root});
    graph.edges = {{entry, left, FlowEdgeKind::kTaken, 0}, {entry, right, FlowEdgeKind::kFallthrough, 1},
        {left, header, FlowEdgeKind::kFallthrough, 0}, {right, header, FlowEdgeKind::kFallthrough, 0},
        {header, copy, FlowEdgeKind::kTaken, 0}, {header, merge, FlowEdgeKind::kFallthrough, 1},
        {copy, commit, FlowEdgeKind::kFallthrough, 0}, {commit, merge, FlowEdgeKind::kFallthrough, 0},
        {commit, handler, FlowEdgeKind::kException, 1},
        {merge, handler, FlowEdgeKind::kException, 0}};
    const auto input = [&](ValueId destination, ValueId source, EdgeId edge) {
      Append(graph, {destination, OperandRole::kPhiInput, ReadPurpose::kOperand, source, IncomingKey{edge}});
    };
    input(root, first, {2});
    input(root, second, {3});
    input(forwarded, root, {5});
    input(forwarded, snapshot, {7});
    input(caught, snapshot, {8});
    // A different value on another throwing path keeps this catch slot
    // live even when the ordinary join forwards its input.
    input(caught, first, {9});
    if (retained_copy) {
      input(other, first, {5});
      input(other, snapshot, {7});
    }
    const auto order = IndexFixtureEdges(graph);
    const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    EvaluationPlan evaluation;
    evaluation.operations.resize(graph.ops.size());
    auto& phis = evaluation.phis.emplace();
    phis.catch_bindings = CatchPhiBindings::kEquivalent;
    phis.identity_roots = IndexPhasedPhiAliases(graph, identities.canonical, order,
        phis.has_phi_binding_roots, {}, phis.catch_bindings);
    test::Check(phis.IdentityRoot(forwarded) == root && !phis.IdentityRoot(caught));
    if (retained_copy) test::Check(!phis.IdentityRoot(other));
    // The snapshot census only needs the classified exceptional use. The
    // normal observations come from the original SSA use lists above.
    phis.copies = {{caught, snapshot}};
    evaluation.exceptions.emplace().staging = {CatchSlotId{0}};
    const auto aliases = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, evaluation, &order));
    if (retained_copy) test::Check(aliases.values.empty());
    else test::Check(aliases.values.size() == graph.values.size() && aliases.values[snapshot.value] == root);

    // A physical save may read the dominating binding while the original
    // graph retains the later phi and the different incoming catch values.
    const auto save_inputs = std::get<std::vector<std::optional<ValueId>>>(
        IndexCatchPhiBindings(graph, evaluation, order, CatchPhiBindings::kEquivalent));
    test::Check(save_inputs[forwarded.value] == root && !save_inputs[caught.value]);
    test::Check(!ValueAvailableAt(graph, order, forwarded, header, 0));
    const auto at = [&](ValueId value, WorkBlockId block) {
      return CatchSnapshotInputAt(graph, evaluation, value, block, 0, order,
          SnapshotRead::kBeforeCopy, save_inputs);
    };
    test::Check(at(forwarded, header) == root);
    test::Check(!at(forwarded, entry));  // The retained value is not yet available.
    test::Check(!at(forwarded, copy));   // A branch can bypass this save.
    test::Check(!at(caught, header));
    if (retained_copy) test::Check(!save_inputs[other.value]);

    phis.catch_bindings = CatchPhiBindings::kPreserve;
    phis.identity_roots.clear();
    phis.has_phi_binding_roots = false;
    phis.copies.front().source = forwarded;
    const auto proposal = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, evaluation, &order));
    test::Check(proposal.has_equivalent_phi_candidate);
    if (retained_copy) {
      phis.copies.front().source = other;
      const auto distinct = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, evaluation, &order));
      test::Check(!distinct.has_equivalent_phi_candidate);
    }
  }
  NativePhiAliasChain(3, true, false, PhiBindingPath::kForwarded);
  NativePhiAliasChain(3, true, true, PhiBindingPath::kForwarded);
  NativePhiAliasChain(3, false, true, PhiBindingPath::kForwarded);
  std::uint64_t previous = 0;
  for (const auto length : {200U, 201U, 400U, 800U}) {
    const auto work = NativePhiAliasChain(length, false, false, PhiBindingPath::kForwarded);
    if (previous) test::Check(work < previous * 3);
    previous = work;
  }
}
void RetainedCatchPhiInputs() {
  constexpr WorkBlockId entry{0}, handler{1}, save{2}, saved{3}, branch{4},
      left{5}, left_commit{6}, right{7}, right_commit{8}, join{9}, outer_catch{10};
  constexpr ValueId caught{0}, snapshot{1}, first{2}, second{3}, merged{4}, outer{5};
  constexpr auto language = ValueKinds::Language();
  constexpr auto none = LanguageEffect::kNone;
  for (const bool separate_copy : {false, true}) {
    ValueProgram graph;
    graph.blocks.resize(outer_catch.value + 1);
    graph.phases.resize(graph.blocks.size());
    graph.phases[handler.value].phase = graph.phases[outer_catch.value].phase = ExceptionPhase::kCatch;
    graph.values = {{CatchDefinition{handler}, language, {}},
        {OpResult{{0}, saved}, language, {}}, {OpResult{{1}, left_commit}, language, {}},
        {OpResult{{2}, right_commit}, language, {}}, {PhiDefinition{join}, language, {}},
        {PhiDefinition{outer_catch}, language, {}}};
    const auto copy = [&](OpId op, WorkBlockId before, WorkBlockId commit, ValueId output, ValueId input) {
      graph.blocks[before.value].first_op = op;
      graph.blocks[before.value].op_count = 1;
      graph.phases[before.value].operation = op;
      graph.phases[commit.value].phase = ExceptionPhase::kCommit;
      graph.phases[commit.value].operation = op;
      graph.ops.push_back({ValueCopy{}, before, 0, UseId{op.value}, 1, output, none, none,
          ExceptionalCompletion::kImpossible, {}});
      Append(graph, {op, OperandRole::kInput, ReadPurpose::kOperand, input});
    };
    copy({0}, save, saved, snapshot, caught);
    copy({1}, left, left_commit, first, snapshot);
    copy({2}, right, right_commit, second, separate_copy ? caught : snapshot);
    graph.edges = {{entry, handler, FlowEdgeKind::kException, 0}, {handler, save, FlowEdgeKind::kFallthrough, 0},
        {save, saved, FlowEdgeKind::kFallthrough, 0}, {saved, branch, FlowEdgeKind::kFallthrough, 0},
        {branch, left, FlowEdgeKind::kTaken, 0}, {branch, right, FlowEdgeKind::kFallthrough, 1},
        {left, left_commit, FlowEdgeKind::kFallthrough, 0}, {left_commit, join, FlowEdgeKind::kFallthrough, 0},
        {right, right_commit, FlowEdgeKind::kFallthrough, 0}, {right_commit, join, FlowEdgeKind::kFallthrough, 0},
        {join, outer_catch, FlowEdgeKind::kException, 0}};
    Append(graph, {merged, OperandRole::kPhiInput, ReadPurpose::kOperand, first, IncomingKey{EdgeId{7}}});
    Append(graph, {merged, OperandRole::kPhiInput, ReadPurpose::kOperand, second, IncomingKey{EdgeId{9}}});
    Append(graph, {outer, OperandRole::kPhiInput, ReadPurpose::kOperand, merged, IncomingKey{EdgeId{10}}});
    const auto dominators = IndexFixtureEdges(graph);
    const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    test::Check(identities.canonical[merged.value] == caught);

    EvaluationPlan plan;
    plan.operations.resize(graph.ops.size());
    auto& phis = plan.phis.emplace();
    phis.copies = {{outer, merged}};
    plan.exceptions.emplace().staging = {CatchSlotId{0}};
    const auto proposal = std::get<CatchSnapshotAliases>(BuildCatchSnapshotAliases(graph, plan, &dominators));
    test::Check(proposal.has_catch_phi_candidate);
    phis.catch_bindings = CatchPhiBindings::kReuse;
    phis.identity_roots = IndexPhasedPhiAliases(graph, identities.canonical, dominators,
        phis.has_phi_binding_roots, {}, phis.catch_bindings);
    test::Check(phis.IdentityRoot(merged) == (separate_copy ? std::nullopt : std::optional{snapshot}));
    test::Check(!phis.IdentityRoot(outer));
    const auto save_inputs = std::get<std::vector<std::optional<ValueId>>>(
        IndexCatchPhiBindings(graph, plan, dominators, CatchPhiBindings::kEquivalent));
    if (separate_copy) test::Check(save_inputs.empty());
    else test::Check(save_inputs[merged.value] == snapshot && !save_inputs[outer.value]);
    bool preserves = false;
    test::Check(IndexPhasedPhiAliases(graph, identities.canonical, dominators, preserves).empty());
  }
}

// Index-level fixture: only validated-copy inputs consumed by this index are
// populated. Full graph/copy validation is exercised separately by Staging.
std::uint64_t SnapshotContents(std::uint32_t count) {
  ValueProgram graph;
  graph.ops.resize(count + 2);
  EvaluationPlan plan;
  plan.phis.emplace(); plan.exceptions.emplace();
  for (std::uint32_t i = 0; i <= count; ++i)
    graph.exceptional_exits.push_back({OpId{i}, {}, LanguageEffect::kNone, {}});
  constexpr std::uint32_t kVariants = 4, kCopies = 3;
  plan.aliases = {ValueId{0}, ValueId{0}};
  for (std::uint32_t i = 0; i < count; ++i) {
    const ValueOperand input = i % kVariants == 0 ? ValueOperand{SpecialValue::kNull} :
        i % kVariants == 1 ? ValueOperand{analysis::IntegerLiteral{0}} :
        i % kVariants == 2 ? ValueOperand{Float64Bits{0}} : ValueOperand{ValueId{(i / kVariants) % 2}};
    plan.phis->bundles.push_back({EdgeId{i}, i * kCopies, kCopies, {}, {}});
    plan.exceptions->placements.push_back(ThrowCopies{EdgeId{i}, OpId{i}, WorkBlockId{0}});
    // Permuting copy order must not change a snapshot. An unstaged copy must
    // not appear in it; integer zero and double zero remain distinct inputs.
    for (std::uint32_t j = 0; j < kCopies; ++j) {
      const auto slot = i % 2 ? kCopies - j - 1 : j;
      plan.phis->copies.push_back({ValueId{slot}, slot == 0 ? input : ValueOperand{SpecialValue::kUndefined}});
      plan.exceptions->staging.push_back(slot == 2 ? std::nullopt : std::optional{CatchSlotId{slot}});
    }
  }
  const auto index = BuildExceptionSnapshotIndex(graph, plan);
  test::Check(index.operations.size() == graph.ops.size());
  test::Check(index.operations[count].has_value() && !index.operations[count + 1]);
  test::Check(index.snapshots[index.operations[count]->value].count == 0);
  test::Check(index.snapshots.size() == 1 + std::min(count, kVariants));
  test::Check(index.cells.size() == 2 * std::min(count, kVariants));
  const auto legacy = IndexExceptionSnapshots(graph, plan);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto range = index.snapshots[index.operations[i]->value];
    test::Check(range.count == 2 && legacy[i] == index.operations[i]->value);
    test::Check(index.cells[range.first].slot == CatchSlotId{0});
    test::Check(index.cells[range.first + 1].slot == CatchSlotId{1});
    const auto first = i * kCopies + (i % 2 ? 2 : 0);
    test::Check(SameStageOperand(index.cells[range.first].source, ResolveEvaluationOperand(plan, plan.phis->copies[first].source)));
    // Small exhaustive oracle is intentionally independent of interning order.
    for (std::uint32_t j = 0; j < count; ++j)
      test::Check((index.operations[i] == index.operations[j]) == (i % kVariants == j % kVariants));
  }
  (void)BuildExceptionSnapshotIndex(graph, plan);
  plan.exceptions.reset();
  const auto empty = BuildExceptionSnapshotIndex(graph, plan);
  test::Check(empty.snapshots.size() == 1 && empty.cells.empty());
  for (std::uint32_t i = 0; i <= count; ++i)
    test::Check(empty.operations[i] == ExceptionSnapshotId{0});
  test::Check(!empty.operations[count + 1]);
  return graph.ops.size();
}
void Staging(std::uint32_t count) {
  auto graph = ReadAndCatch(count);
  const auto built = BuildPhasedPhiCopies(graph);
  test::Check(std::holds_alternative<PhiCopies>(built));
  const auto& copies = std::get<PhiCopies>(built);
  test::Check(copies.flow == PhiFlow::kPhased);
  test::Check(std::get<PhiCopyError>(BuildPhiCopies(graph)) == PhiCopyError::kFlow);
  test::Check(std::get<PhiCopyError>(VerifyPhiCopies(graph, copies)) == PhiCopyError::kFlow);
  auto planned = BuildExceptionCopies(graph, copies);
  test::Check(std::holds_alternative<ExceptionCopies>(planned));
  const auto& plan = std::get<ExceptionCopies>(planned);
  test::Check(plan.slots.size() == count && plan.staging.size() == count);
  if (count) {
    test::Check(plan.commits.size() == 1 && plan.commits[0].count == count);
    const auto before = std::get<ThrowCopies>(plan.placements[0]);
    test::Check(before.operation == OpId{0} && before.handler == WorkBlockId{6});
    // Execute only the permitted pre-throw writes. Existing phi locations must
    // remain untouched when the getter returns, including across repeated calls.
    constexpr std::uint32_t kOldPhi = 17, kInput = 29, kNextInput = 41;
    std::vector<std::uint32_t> locations(graph.values.size(), kOldPhi);
    locations[0] = kInput;
    std::vector<std::uint32_t> staged(count);
    const auto stage = [&] {
      for (std::size_t i = 0; i < copies.copies.size(); ++i)
        staged[plan.staging[i]->value] = locations[std::get<ValueId>(copies.copies[i].source).value];
    };
    stage();
    for (const auto& slot : plan.slots) test::Check(locations[slot.destination.value] == kOldPhi);
    locations[0] = kNextInput;
    stage();
    for (const auto& commit : plan.commits)
      for (std::uint32_t i = 0; i < commit.count; ++i) {
        const auto slot = commit.first.value + i;
        locations[plan.slots[slot].destination.value] = staged[slot];
      }
    for (const auto& slot : plan.slots) test::Check(locations[slot.destination.value] == kNextInput);
    auto changed = plan;
    changed.placements[0] = NormalCopies{{1}};
    test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
        ExceptionCopyError::kPlacement);
    changed = plan; changed.staging[0].reset();
    test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
        ExceptionCopyError::kSlot);
    changed = plan; changed.slots[0].destination = {1};
    test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
        ExceptionCopyError::kSlot);
    changed = plan; changed.commits.clear();
    test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
        ExceptionCopyError::kCommit);
    auto unavailable = graph;
    test::Check(!ReplaceUse(unavailable, {3}, ValueId{1}));
    test::Check(std::get<PhiCopyError>(BuildPhasedPhiCopies(unavailable)) == PhiCopyError::kFlow);
  }
  const auto verified = VerifyExceptionCopies(graph, copies, plan);
  test::Check(std::holds_alternative<std::uint64_t>(verified));
  const auto evaluated = BuildPhasedEvaluationPlan(graph);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& evaluation = std::get<EvaluationPlan>(evaluated);
  test::Check(evaluation.flow == EvaluationFlow::kPhased);
  test::Check(evaluation.exceptions.has_value() == (count != 0));
  test::Check(evaluation.operations[0].kind == EvaluationKind::kRoot);
  test::Check(evaluation.operations[0].temporary == TemporaryReason::kCrossRegionValue);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
  test::Check(std::get<EvaluationFailure>(VerifyEvaluationPlan(graph, evaluation)) ==
      EvaluationError::kUnsupportedOperation);
  test::Check(std::holds_alternative<BindingError>(BuildBindingPlan(graph, evaluation, 1)));
  const auto bound = BuildPhasedBindingPlan(graph, evaluation, 1);
  test::Check(std::holds_alternative<BindingPlan>(bound));
  const auto& bindings = std::get<BindingPlan>(bound);
  test::Check(bindings.values.size() == graph.values.size());
  test::Check(bindings.flow == EvaluationFlow::kPhased && bindings.catch_slots.size() == count);
  const auto caught_symbol = std::get<SymbolId>(bindings.values[2]);
  const auto caught = std::get<CatchParameterBinding>(bindings.symbols[caught_symbol.value]);
  test::Check(caught.value == ValueId{2} && caught.block == WorkBlockId{6});
  std::vector<bool> slot_symbols(bindings.symbols.size());
  for (std::size_t s = 0; s < bindings.catch_slots.size(); ++s) {
    const auto symbol = bindings.catch_slots[s];
    test::Check(!slot_symbols[symbol.value]); slot_symbols[symbol.value] = true;
    test::Check(std::get<CatchSlotBinding>(bindings.symbols[symbol.value]).slot.value == s);
  }
  for (const auto& value : bindings.values)
    if (const auto* symbol = std::get_if<SymbolId>(&value)) test::Check(!slot_symbols[symbol->value]);
  const auto called = BuildPhasedCallPlan(graph, evaluation);
  test::Check(std::holds_alternative<CallPlan>(called));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedCallPlan(
      graph, evaluation, std::get<CallPlan>(called))));
  test::Check(std::get<CallPlanFailure>(VerifyCallPlan(graph, evaluation, std::get<CallPlan>(called))) ==
      CallPlanError::kEvaluation);
  const std::vector<ExpressionConstant> constants{NameId{0}, std::monostate{}, std::monostate{}};
  const auto expressed = BuildPhasedExpressionForest(graph, evaluation, 1, {0}, {constants, 1});
  test::Check(std::holds_alternative<ExpressionForest>(expressed));
  const auto& forest = std::get<ExpressionForest>(expressed);
  test::Check(forest.work == 0 && forest.allocated_bytes == 0);
  test::Check(forest.edges.empty() && forest.edge_assignments.empty());
  test::Check(forest.throw_assignments.size() == count && forest.catch_assignments.size() == count);
  test::Check(std::holds_alternative<ExpressionFailure>(BuildExpressionForest(
      graph, evaluation, 1, {0}, {constants, 1})));
  std::vector<bool> owned(forest.expressions.size());
  for (const auto roots : {std::span<const ExprId>(forest.throw_assignments),
                           std::span<const ExprId>(forest.catch_assignments)}) {
    for (const auto root : roots) {
      test::Check(!owned[root.value]); owned[root.value] = true;
      const auto rhs = std::get<AssignmentExpr>(forest.expressions[root.value].expression).value;
      test::Check(!owned[rhs.value]); owned[rhs.value] = true;
    }
  }
  for (const auto root : forest.operations) if (root) test::Check(!owned[root->value]);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& staged = forest.expressions[forest.throw_assignments[i].value];
    const auto& saved = std::get<AssignmentExpr>(staged.expression);
    const auto slot = forest.bindings.catch_slots[plan.staging[i]->value];
    test::Check(std::get<SymbolTarget>(saved.target).symbol == slot);
    test::Check(std::get<SymbolExpr>(forest.expressions[saved.value.value].expression).symbol == SymbolId{0});
    test::Check(std::get<EdgeOrigin>(forest.origins[staged.origin.value]).edge == EdgeId{1});
    const auto& committed = forest.expressions[forest.catch_assignments[i].value];
    const auto& assigned = std::get<AssignmentExpr>(committed.expression);
    const auto phi = plan.slots[i].destination;
    test::Check(std::get<SymbolTarget>(assigned.target).symbol == std::get<SymbolId>(forest.bindings.values[phi.value]));
    test::Check(std::get<SymbolExpr>(forest.expressions[assigned.value.value].expression).symbol == slot);
    test::Check(std::get<EdgeOrigin>(forest.origins[committed.origin.value]).edge == EdgeId{5});
  }
  if (count) {
    auto missing = evaluation; missing.exceptions.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, missing)));
    auto forged = evaluation;
    forged.exceptions->placements[0] = NormalCopies{{1}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
    auto unavailable = graph;
    test::Check(!ReplaceUse(unavailable, {2}, ValueId{1}));
    test::Check(std::get<EvaluationFailure>(BuildPhasedEvaluationPlan(unavailable)) ==
        EvaluationError::kUnavailableValue);
  }
}
enum class ThrowingSite : std::uint8_t { kGetter, kCall };
void Decoded(abc::ProfileId profile, ThrowingSite site, std::ostream* output = nullptr, bool result_source = false) {
  // The first getter/call can throw with old r0. The second can throw after r0
  // was updated. Both exceptions enter the same catch, but carry different r0.
  auto body_bytes = std::vector<std::uint8_t>{
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 1,
      static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 2};
  if (result_source) body_bytes.insert(body_bytes.begin() + 2,
      {static_cast<std::uint8_t>(abc::Opcode::kCALLARG0_IMM8), 0});
  const auto append_site = [&] {
    switch (site) {
      case ThrowingSite::kGetter:
        body_bytes.insert(body_bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
        break;
      case ThrowingSite::kCall:
        body_bytes.insert(body_bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLARG0_IMM8), 0});
        break;
    }
  };
  const abc::CodeOffset first_pc{static_cast<std::uint32_t>(body_bytes.size())};
  append_site();
  body_bytes.insert(body_bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 3});
  const abc::CodeOffset second_pc{static_cast<std::uint32_t>(body_bytes.size())};
  append_site();
  body_bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
  const abc::CodeOffset handler_pc{static_cast<std::uint32_t>(body_bytes.size())};
  body_bytes.insert(body_bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  auto body = test::Body(body_bytes);
  abc::TryRegion region;
  region.offset = first_pc; region.length = handler_pc.value - first_pc.value; region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = handler_pc; handler.length = 3;
  body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 3, {}));
  auto built = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
  const auto& flow = std::get<ExceptionFlow>(built);

  auto renamed = ExceptionSsa::Build(flow, frame.registers);
  const auto& ssa = std::get<ExceptionSsa>(renamed);
  std::vector<EntryValueFact> entries;
  for (std::size_t v = 0; v < ssa.Values().size(); ++v) {
    const auto& value = ssa.Values()[v];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (std::holds_alternative<MethodEntry>(value.origin) && reg && reg->value >= frame.locals)
      entries.push_back({{static_cast<std::uint32_t>(v)}, ValueKinds::Language()});
  }
  auto bound = AnalyzeExceptionEnvironments(flow);
  const auto& environments = std::get<EnvironmentFlow>(bound);

  auto propagated = ExceptionValueFlow::Build(flow, ssa, entries,
      PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage);
  const auto& values = std::get<ExceptionValueFlow>(propagated);
  auto checked = VerifyExceptionInputs(flow, ssa, environments, values);
  const auto& proof = std::get<ExceptionInputProof>(checked);
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  auto imported = ImportPhasedValues(input);
  const auto& graph = std::get<ValueProgram>(imported);
  if (result_source) {
    auto evaluation = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
    std::vector<ExpressionConstant> constants(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
    const auto stages = BuildExceptionResultStages(graph, evaluation, WorkBlockId{0});
    test::Check(stages.writes.size() == 2);
    const auto built = BuildResultStagedExpressionForest(graph, evaluation, stages, WorkBlockId{0},
        3, FunctionOwnerId{0}, {constants, 1});
    if (const auto* error = std::get_if<ExpressionFailure>(&built))
      std::cerr << "result forest failure " << static_cast<unsigned>(error->kind) << '\n';
    test::Check(std::holds_alternative<ResultStagedExpressionForest>(built));
    const auto& draft = std::get<ResultStagedExpressionForest>(built);
    test::Check(draft.assignments.size() == 2 && draft.forest.throw_assignments.empty());
    test::Check(draft.forest.work == 0 && draft.forest.allocated_bytes == 0);
    test::Check(draft.forest.catches.size() == 1 && draft.forest.catch_assignments.size() == 1);
    test::Check(draft.forest.throws.empty());
    const auto indexed = IndexExceptionResultStages(graph, evaluation, WorkBlockId{0}, stages);
    for (std::size_t i = 0; i < draft.assignments.size(); ++i) {
      const auto expression = draft.assignments[i]; const auto& write = indexed.writes[i];
      test::Check(write.producer && draft.forest.operations[write.producer->value] == expression);
      const auto& assignment = std::get<AssignmentExpr>(draft.forest.expressions[expression.value].expression);
      test::Check(std::get<SymbolTarget>(assignment.target).symbol == draft.forest.bindings.catch_slots[write.slot.value]);
      test::Check(assignment.value != expression);
    }
    auto missing = stages; missing.writes.pop_back();
    const auto bad = BuildResultStagedExpressionForest(graph, evaluation, missing, WorkBlockId{0},
        3, FunctionOwnerId{0}, {constants, 1});
    test::Check(std::get<ExpressionFailure>(bad) == ExpressionError::kOwnership);
    auto withdrawn = stages; withdrawn.writes.clear();
    for (auto& status : withdrawn.slots) status = ExceptionResultStageStatus::kUnproven;
    const auto retained = BuildResultStagedExpressionForest(graph, evaluation, withdrawn, WorkBlockId{0},
        3, FunctionOwnerId{0}, {constants, 1});
    test::Check(std::holds_alternative<ResultStagedExpressionForest>(retained));
    const auto& old = std::get<ResultStagedExpressionForest>(retained);
    test::Check(old.assignments.empty() && old.forest.throw_assignments.size() == 2);
    const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
    const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
    ExceptionTreeInput context{body, input, regions, control};
    context.result_stages.emplace(ResultStageTreeInput{stages, WorkBlockId{0}});
    FunctionSyntax syntax{};
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
    syntax.names = {u"field"}; syntax.parameters.resize(frame.parameters);
    const auto constructed = BuildExceptionFunctionDraft(graph, context, evaluation, syntax, {constants, 1});
    if (const auto* error = std::get_if<FunctionTreeFailure>(&constructed))
      std::cerr << "normal result tree failure " << static_cast<unsigned>(error->kind) << '\n';
    test::Check(std::holds_alternative<ExceptionFunctionDraft>(constructed));
    const auto& tree = std::get<ExceptionFunctionDraft>(constructed).tree;
    const auto fresh = VerifyExceptionTreeFlow(graph, context, evaluation, tree);
    test::Check(std::holds_alternative<TreeFlow>(fresh));
    const auto semantics = VerifyExceptionTreeSemantics(graph, context, evaluation, tree, {constants, 1});
    if (const auto* error = std::get_if<TreeSemanticError>(&semantics))
      std::cerr << "normal result semantics failure " << static_cast<unsigned>(*error) << '\n';
    test::Check(std::holds_alternative<TreeSemantics>(semantics));
    const auto& recovered = std::get<TreeFlow>(fresh);
    test::Check(recovered.result_assignments.size() == stages.writes.size());
    for (const auto expression : recovered.result_assignments) {
      auto changed = tree;
      std::get<AssignmentExpr>(changed.expressions[expression.value].expression).target =
          SymbolTarget{changed.parameters[0].symbol};
      test::Check(std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, context, evaluation, changed)));
    }
    auto swapped = tree;
    std::swap(std::get<AssignmentExpr>(swapped.expressions[recovered.result_assignments[0].value].expression).value,
        std::get<AssignmentExpr>(swapped.expressions[recovered.result_assignments[1].value].expression).value);
    test::Check(std::holds_alternative<TreeSemanticError>(
        VerifyExceptionTreeSemantics(graph, context, evaluation, swapped, {constants, 1})));
    auto invalid_context = context;
    invalid_context.result_stages.emplace(ResultStageTreeInput{missing, WorkBlockId{0}});
    test::Check(std::get<TreeFlowError>(VerifyExceptionTreeFlow(graph, invalid_context, evaluation, tree)) == TreeFlowError::kSnapshot);
    if (output) {
      const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
      std::ostringstream text;
      test::Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, text)));
      *output << text.str() << ",\n";
    }
    // The uniform-prefix policy must also retain normal-result ownership.
    evaluation.exception_stage_domain = ExceptionStageDomain::kUniform;
    evaluation.exception_emission = BuildExceptionCopyEmission(graph, evaluation);
    const auto grouped = BuildResultStagedExpressionForest(graph, evaluation, stages, WorkBlockId{0},
        3, FunctionOwnerId{0}, {constants, 1});
    test::Check(std::holds_alternative<ResultStagedExpressionForest>(grouped));
    test::Check(std::get<ResultStagedExpressionForest>(grouped).forest.throw_assignments.empty());
    return;
  }
  const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
  const auto copied = BuildPhasedPhiCopies(graph);
  test::Check(std::holds_alternative<PhiCopies>(copied));
  const auto& copies = std::get<PhiCopies>(copied);
  const auto planned = BuildExceptionCopies(graph, copies);
  test::Check(std::holds_alternative<ExceptionCopies>(planned));
  const auto& plan = std::get<ExceptionCopies>(planned);
  test::Check(plan.slots.size() == 1 && plan.commits.size() == 1);
  test::Check(plan.placements.size() == 2 && plan.staging.size() == 2);
  test::Check(plan.staging[0] == plan.staging[1]);
  test::Check(std::get<ValueId>(copies.copies[0].source) == graph.ops[1].result);
  test::Check(std::get<ValueId>(copies.copies[1].source) == graph.ops[4].result);
  test::Check(std::get<ThrowCopies>(plan.placements[0]).operation == OpId{3});
  test::Check(std::get<ThrowCopies>(plan.placements[1]).operation == OpId{6});
  const auto evaluated = BuildPhasedEvaluationPlan(graph);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& evaluation = std::get<EvaluationPlan>(evaluated);
  test::Check(evaluation.exceptions && evaluation.exceptions->slots.size() == 1);
  test::Check(evaluation.operations[3].kind == EvaluationKind::kRoot &&
      evaluation.operations[6].kind == EvaluationKind::kRoot);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, evaluation)));
  std::vector<ExpressionConstant> constants(graph.ops.size());
  if (site == ThrowingSite::kGetter) constants[3] = constants[6] = NameId{0};
  const auto expressed = BuildPhasedExpressionForest(graph, evaluation, 3, {0}, {constants, 1});
  test::Check(std::holds_alternative<ExpressionForest>(expressed));
  const auto& forest = std::get<ExpressionForest>(expressed);
  test::Check(forest.throws.size() == 2 && forest.catches.size() == 1);
  test::Check(forest.throw_assignments.size() == 2 && forest.catch_assignments.size() == 1);
  const auto catch_entry = control.regions.front()->handler;
  test::Check(std::get<PhaseControlUnit>(control.units[catch_entry.value]).block == forest.catches.front().block);
  for (const auto& staged : forest.throws) {
    const auto block = graph.ops[staged.placement.operation.value].block;
    test::Check(std::get<PhaseControlUnit>(control.units[block.value]).block == block);
    test::Check(std::get<RaiseTransfer>(regions.transfers[staged.placement.edge.value]).region == TryId{0});
  }
  const auto& first = forest.expressions[forest.operations[3]->value];
  const auto& second = forest.expressions[forest.operations[6]->value];
  test::Check(std::get<OriginalSite>(forest.origins[first.origin.value]).pc == first_pc);
  test::Check(std::get<OriginalSite>(forest.origins[second.origin.value]).pc == second_pc);
  if (site == ThrowingSite::kCall) {
    test::Check(std::get<CallExpr>(first.expression).reference == CallReference::kValue);
    test::Check(std::get<CallExpr>(second.expression).reference == CallReference::kValue);
  } else {
    test::Check(std::holds_alternative<MemberExpr>(first.expression));
    test::Check(std::holds_alternative<MemberExpr>(second.expression));
  }
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.names = {u"field"}; syntax.parameters.resize(frame.parameters);
  const ExceptionTreeInput context{body, input, regions, control};
  const auto drafted = BuildExceptionFunctionDraft(graph, context, evaluation, syntax, {constants, 1});
  if (const auto* error = std::get_if<FunctionTreeFailure>(&drafted))
    std::cerr << "exception tree error " << static_cast<unsigned>(error->kind) << '\n';
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(drafted));
  const auto& draft = std::get<ExceptionFunctionDraft>(drafted);
  test::Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(draft.tree)));
  const auto checked_tree = VerifyExceptionTreeFlow(graph, context, evaluation, draft.tree);
  if (const auto* error = std::get_if<TreeFlowError>(&checked_tree))
    std::cerr << "exception flow error " << static_cast<unsigned>(*error) << '\n';
  test::Check(std::holds_alternative<TreeFlow>(checked_tree));
  const auto& tree_flow = std::get<TreeFlow>(checked_tree);
  const auto checked_semantics = VerifyExceptionTreeSemantics(
      graph, context, evaluation, draft.tree, {constants, 1});
  if (const auto* error = std::get_if<TreeSemanticError>(&checked_semantics))
    std::cerr << "exception semantics error " << static_cast<unsigned>(*error) << '\n';
  test::Check(std::holds_alternative<TreeSemantics>(checked_semantics));
  const auto& semantics = std::get<TreeSemantics>(checked_semantics);
  test::Check(tree_flow.catch_slots.size() == 1 && tree_flow.catch_slots[0]);
  test::Check(tree_flow.catch_commits.size() == 1 && tree_flow.catch_commits[0].size() == 1);
  test::Check(tree_flow.tries.size() == 1 && tree_flow.tries[0]);
  const auto refuses = [&](const FunctionTree& changed) {
    test::Check(std::holds_alternative<TreeFlowError>(
        VerifyExceptionTreeFlow(graph, context, evaluation, changed)));
  };
  auto changed_tree = draft.tree;
  auto& caught = std::get<TryStmt>(changed_tree.statements[tree_flow.tries[0]->value].statement);
  std::swap(caught.body, caught.handler->body);
  refuses(changed_tree);
  changed_tree = draft.tree;
  const auto& original_try = std::get<TryStmt>(draft.tree.statements[tree_flow.tries[0]->value].statement);
  changed_tree.symbols[original_try.handler->parameter.value].scope = changed_tree.body_scope;
  refuses(changed_tree);
  changed_tree = draft.tree;
  const auto stage = tree_flow.copies[0].expressions[0];
  const auto committed = tree_flow.catch_commits[0][0];
  const auto phi = std::get<SymbolTarget>(std::get<AssignmentExpr>(
      changed_tree.expressions[committed.value].expression).target).symbol;
  std::get<AssignmentExpr>(changed_tree.expressions[stage.value].expression).target = SymbolTarget{phi};
  refuses(changed_tree);
  changed_tree = draft.tree;
  const auto rhs = std::get<AssignmentExpr>(changed_tree.expressions[committed.value].expression).value;
  changed_tree.expressions[rhs.value].expression = SymbolExpr{phi};
  refuses(changed_tree);
  changed_tree = draft.tree;
  bool moved = false;
  for (const auto& node : draft.tree.statements) {
    const auto* block = std::get_if<BlockStmt>(&node.statement);
    if (!block) continue;
    for (std::uint32_t i = 0; i + 1 < block->child_count; ++i) {
      const auto child = block->first_child + i;
      const auto* expression = std::get_if<ExpressionStmt>(
          &draft.tree.statements[draft.tree.children[child].value].statement);
      if (!expression || expression->expression != stage) continue;
      std::swap(changed_tree.children[child], changed_tree.children[child + 1]); moved = true;
    }
  }
  test::Check(moved); refuses(changed_tree);
  changed_tree = draft.tree;
  ++changed_tree.value_revision.value; refuses(changed_tree);
  // These changes retain legal scopes and statement order. Only independent
  // operand/provenance correspondence can reject them.
  changed_tree = draft.tree;
  const auto staged_rhs = std::get<AssignmentExpr>(changed_tree.expressions[stage.value].expression).value;
  changed_tree.expressions[staged_rhs.value].expression = SymbolExpr{draft.tree.parameters[2].symbol};
  test::Check(std::holds_alternative<TreeFlow>(VerifyExceptionTreeFlow(graph, context, evaluation, changed_tree)));
  test::Check(std::get<TreeSemanticError>(VerifyExceptionTreeSemantics(
      graph, context, evaluation, changed_tree, {constants, 1})) == TreeSemanticError::kOperand);
  changed_tree = draft.tree;
  ++std::get<OriginalSite>(changed_tree.origins[graph.ops[3].origin.value]).pc.value;
  test::Check(std::holds_alternative<TreeFlow>(VerifyExceptionTreeFlow(graph, context, evaluation, changed_tree)));
  test::Check(std::get<TreeSemanticError>(VerifyExceptionTreeSemantics(
      graph, context, evaluation, changed_tree, {constants, 1})) == TreeSemanticError::kOrigin);
  test::Check(std::holds_alternative<TreeFlowError>(VerifyTreeFlow(
      graph, control.skeleton, evaluation, draft.tree)));
  std::size_t handlers = 0;
  for (const auto& symbol : draft.tree.symbols)
    if (symbol.kind == BindingKind::kCatchParameter) {
      ++handlers; test::Check(draft.tree.scopes[symbol.scope.value].kind == ScopeKind::kCatch);
    }
  test::Check(handlers == 1 && draft.tree.operations.size() == graph.ops.size());
  const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{draft.tree, {}, {}}}, draft.tree.owner));
  std::ostringstream text;
  const auto printed = std::get<PrintedFamilyDraft>(PrintFamilyDraft(family, text));
  for (const auto& placement : draft.tree.operations) {
    const auto* expression = std::get_if<ExprId>(&placement.node);
    if (!expression) continue;
    const auto& node = draft.tree.expressions[expression->value];
    const auto pc = graph.origins[graph.ops[placement.operation.value].origin.value].pc;
    std::vector<TreeOriginId> pending{node.origin};
    std::vector<bool> visited(draft.tree.origins.size());
    bool found = false;
    while (!pending.empty()) {
      const auto id = pending.back(); pending.pop_back();
      if (visited[id.value]) continue;
      visited[id.value] = true;
      const auto& origin = draft.tree.origins[id.value];
      if (const auto* site = std::get_if<OriginalSite>(&origin)) found |= site->pc == pc;
      if (const auto* combined = std::get_if<CombinedOrigin>(&origin))
        for (std::uint32_t i = 0; i < combined->part_count; ++i)
          pending.push_back(draft.tree.origin_parts[combined->first_part + i]);
    }
    test::Check(found);
    const auto range = printed.members[0].expressions[expression->value];
    test::Check(range.begin < range.end && range.end <= text.str().size());
  }
  if (output) *output << text.str() << ",\n";
}
void MixedPlacements() {
  auto graph = ReadAndCatch(1);
  graph.values.push_back({PhiDefinition{{0}}, ValueKinds::Language(), {}});
  graph.values.push_back({PhiDefinition{{2}}, ValueKinds::Language(), {}});
  graph.values.push_back({PhiDefinition{{4}}, ValueKinds::Language(), {}});
  Append(graph, {ValueId{4}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{0}, IncomingKey{MethodEntryKey{}}, {}, {}, {}});
  Append(graph, {ValueId{5}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{1}, IncomingKey{EdgeId{2}}, {}, {}, {}});
  Append(graph, {ValueId{6}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{2}, IncomingKey{EdgeId{5}}, {}, {}, {}});
  auto built = BuildPhasedPhiCopies(graph);
  test::Check(std::holds_alternative<PhiCopies>(built));
  const auto& copies = std::get<PhiCopies>(built);
  auto planned = BuildExceptionCopies(graph, copies);
  test::Check(std::holds_alternative<ExceptionCopies>(planned));
  const auto& plan = std::get<ExceptionCopies>(planned);
  test::Check(plan.placements.size() == 4 && plan.slots.size() == 1);
  test::Check(std::holds_alternative<EntryCopies>(plan.placements[0]));
  test::Check(std::holds_alternative<ThrowCopies>(plan.placements[1]));
  test::Check(std::get<NormalCopies>(plan.placements[2]).edge == EdgeId{2});
  test::Check(std::get<NormalCopies>(plan.placements[3]).edge == EdgeId{5});
  test::Check(!plan.staging[0] && plan.staging[1] && !plan.staging[2] && !plan.staging[3]);
  auto changed = plan; changed.staging[3] = CatchSlotId{0};
  test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
      ExceptionCopyError::kSlot);
  changed = plan; ++changed.cfg_revision.value;
  test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, copies, changed)) ==
      ExceptionCopyError::kRevision);
  auto wrong = copies; wrong.flow = PhiFlow::kNormal;
  test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph, wrong)) == PhiCopyError::kFlow);
}
void SharedTransportChains() {
  constexpr auto language = ValueKinds::Language();
  constexpr auto none = LanguageEffect::kNone;
  for (const auto count : {200U, 201U, 402U, 804U}) {
    ValueProgram graph;
    graph.values.push_back({PhiDefinition{{0}}, language, {}});
    for (std::uint32_t i = 0; i < count; ++i) {
      graph.values.push_back({OpResult{{i}, WorkBlockId{i + 1}}, language, {}});
      graph.ops.push_back({ValueCopy{}, {i}, 0, {i}, 1, ValueId{i + 1}, none, none,
          ExceptionalCompletion::kImpossible, {i}});
      Append(graph, {OpId{i}, OperandRole::kInput, ReadPurpose::kOperand, ValueId{i}});
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      graph.values.push_back({PhiDefinition{{count + 1}}, language, {}});
      Append(graph, {ValueId{count + 1 + i}, OperandRole::kPhiInput, ReadPurpose::kOperand,
          ValueId{count - i}, IncomingKey{EdgeId{0}}});
    }
    ForOfEvaluationPlan plan;
    plan.operations.resize(graph.ops.size());
    plan.uses.resize(graph.uses.size());
    plan.values.resize(graph.values.size());
    plan.bindings.resize(graph.values.size());
    const auto check = [&](std::optional<UseId> source) {
      const auto work = std::get<std::uint64_t>(IndexForOfCopySources(graph, plan));
      test::Check(work <= graph.uses.size() * 2 + graph.values.size() + graph.ops.size() * 2);
      for (std::uint32_t i = count; i < graph.uses.size(); ++i)
        test::Check(plan.uses[i].transport_source == source);
    };
    plan.operations[0] = ForOfMember{IteratorProtocolId{0}, ForOfRole::kClose};
    check(UseId{0});
    plan.bindings[1] = IteratorProtocolId{0};
    check({});
    plan.bindings[1].reset();
    plan.operations[0].reset();
    check({});

    // Exception staging reads the input of an erased iterator spill even
    // without a phi-use occurrence. A retained snapshot ends the chain.
    EvaluationPlan evaluation;
    evaluation.operations.resize(count);
    for (auto& placement : evaluation.operations) placement.kind = EvaluationKind::kForOfEvent;
    for (auto& owner : plan.operations) owner = ForOfMember{IteratorProtocolId{0}, ForOfRole::kClose};
    const auto verify = [&](ValueId expected) {
      evaluation.for_of = std::make_shared<ForOfEvaluationPlan>(plan);
      SourceOperands operands(graph, evaluation);
      for (auto i = count; i > 0; --i)
        test::Check(operands.Resolve(ValueId{i}) == ValueOperand{i < expected.value ? ValueId{0} : expected});
    };
    verify(ValueId{0});
    const auto middle = count / 2;
    plan.bindings[middle] = IteratorProtocolId{0};
    verify(ValueId{middle});
    plan.bindings[middle].reset();
    plan.operations[middle - 1].reset();
    evaluation.operations[middle - 1].kind = EvaluationKind::kRoot;
    verify(ValueId{middle});
  }
}
void ProjectedLoopCopies() {
  using enum abc::Opcode;
  const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
  // Distinct entry values, a header at PC 4, and a two-location swap on its
  // backedge. Only the source projection eliminates the three physical moves.
  const auto body=test::Body({op(kMOV_V4_V4),0x60,op(kMOV_V4_V4),0x71,
      op(kLDA_V8),8,op(kJEQZ_IMM8),10,
      op(kMOV_V4_V4),0x02,op(kMOV_V4_V4),0x10,op(kMOV_V4_V4),0x21,
      op(kJMP_IMM8),246,op(kLDA_V8),0,op(kRETURN)});
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,6,{}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,abc::ProfileId::kDynamic1206,
      frame.registers, {}, &frame));

  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  std::vector<EntryValueFact> entries;
  for(std::uint32_t i=0;i<ssa.Values().size();++i) {
    const auto& value=ssa.Values()[i];
    const auto* reg=std::get_if<abc::RegisterId>(&value.slot);
    if(std::holds_alternative<MethodEntry>(value.origin) && reg && reg->value>=frame.locals)
      entries.push_back({{i},ValueKinds::Language()});
  }
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values));
  const auto graph=std::get<ValueProgram>(ImportPhasedValues({flow,ssa,env,values,proof,frame}));
  const auto raw=std::get<PhiCopies>(BuildPhasedPhiCopies(graph));
  const auto project = [&](bool saved, bool relay) {
    ForOfEvaluationPlan plan;
    plan.operations.resize(graph.ops.size());
    plan.uses.resize(graph.uses.size());
    plan.values.resize(graph.values.size());
    plan.bindings.resize(graph.values.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& copy = graph.ops[i];
      const auto pc = graph.origins[copy.origin.value].pc.value;
      if (pc < 8 || pc >= 14 || (saved && pc == 8) || (relay && pc == 12)) continue;
      test::Check(std::holds_alternative<ValueCopy>(copy.operation));
      plan.operations[i] = ForOfMember{IteratorProtocolId{0}, ForOfRole::kForwarded};
    }
    test::Check(std::holds_alternative<std::uint64_t>(IndexForOfCopySources(graph, plan)));
    return plan.uses;
  };
  const auto coverage = project(false, false);
  test::Check(std::ranges::count_if(coverage, [](const auto& use) { return use.transport_source.has_value(); }) == 2);
  // An ordinary alias after a forwarded move still reads the old phi.
  // An ordinary snapshot before it already saved that value independently.
  test::Check(project(false, true) == coverage);
  const auto saved = project(true, false);
  test::Check(saved != coverage);
  const auto retained = std::get<PhiCopies>(BuildPhasedPhiCopies(graph, PhiDomain::kLanguage, nullptr, saved));
  for (const auto& bundle : retained.bundles) test::Check(bundle.schedule.temporaries == 0);
  const auto source=std::get<PhiCopies>(BuildPhasedPhiCopies(graph,PhiDomain::kLanguage,nullptr,coverage));
  test::Check(source.inputs==raw.inputs && source.bundles.size()==raw.bundles.size());
  std::size_t cycles=0;
  for(std::size_t b=0;b<source.bundles.size();++b)if(source.bundles[b].schedule.temporaries) {
    ++cycles;
    test::Check(raw.bundles[b].schedule.temporaries==0 && source.bundles[b].schedule.temporaries==1);
    auto changed=source;
    changed.bundles[b].schedule=raw.bundles[b].schedule;
    test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph,changed,coverage))==PhiCopyError::kSchedule);
  }
  test::Check(cycles==1);
  test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph,source))==PhiCopyError::kInput);
}
void CatchCarriesCurrentLoopValue() {
  using enum abc::Opcode;
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  for (const auto padding : {0U, 200U, 201U, 402U}) for (const bool changed : {false, true}) {
    std::vector<std::uint8_t> bytes;
    const auto pc = [&] { return static_cast<std::uint32_t>(bytes.size()); };
    const auto op = [&](abc::Opcode code, std::initializer_list<std::uint8_t> operands = {}) {
      bytes.push_back(static_cast<std::uint8_t>(code));
      bytes.insert(bytes.end(), operands);
    };
    op(kMOV_V8_V8, {0, 5});
    for (unsigned i = 0; i < padding; ++i) op(kNOP);
    const auto header = pc();
    op(kLDA_V8, {7});
    const auto branch = pc();
    op(kJEQZ_IMM8, {0});
    const auto first = pc();
    op(kLDA_V8, {8});
    op(kCALLARG0_IMM8, {0});
    op(kMOV_V8_V8, {1, static_cast<std::uint8_t>(changed ? 6 : 0)});
    op(kMOV_V8_V8, {0, 1});
    op(kLDA_V8, {8});
    op(kCALLARG0_IMM8, {0});
    const auto last = pc();
    op(kMOV_V8_V8, {0, 6});
    op(kJMP_IMM8, {static_cast<std::uint8_t>(header - pc())});
    const auto catch_at = pc();
    op(kMOV_V8_V8, {1, 0});
    op(kJMP_IMM8, {static_cast<std::uint8_t>(header - pc())});
    const auto exit = pc();
    op(kLDA_V8, {0});
    op(kRETURN);
    bytes[branch + 1] = static_cast<std::uint8_t>(exit - branch);
    auto body = test::Body(bytes);
    abc::TryRegion region;
    region.offset = {first}; region.length = last - first; region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler;
    handler.offset = {catch_at}; handler.length = exit - catch_at;
    body.handlers.push_back(handler);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 7, {}));
    const auto flow = std::get<ExceptionFlow>(
        BuildExceptionFlow(body, profile, frame.registers, {}, &frame));

    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
    std::vector<EntryValueFact> entries;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
      const auto& value = ssa.Values()[i];
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (std::holds_alternative<MethodEntry>(value.origin) && reg && reg->value >= frame.locals)
        entries.push_back({{i}, ValueKinds::Language()});
    }
    const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage));
    const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
    const auto graph = std::get<ValueProgram>(ImportPhasedValues({flow, ssa, env, values, proof, frame}));
    std::optional<ValueId> header_value, catch_value;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
      const auto& value = ssa.Values()[i];
      const auto* phi = std::get_if<PhiValue>(&value.origin);
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (!phi || !reg || reg->value != 0) continue;
      const auto& node = flow.nodes[phi->block.value];
      if (node.phase == ExceptionPhase::kCatch) catch_value = graph.input.values[i];
      else if (flow.instructions[node.instruction.value].pc.value == header) header_value = graph.input.values[i];
    }
    test::Check(header_value && catch_value);
    const std::vector<ForOfUseDisposition> native(graph.uses.size());
    const auto copies = std::get<PhiCopies>(
        BuildPhasedPhiCopies(graph, PhiDomain::kLanguage, nullptr, native));
    test::Check(copies.IdentityRoot(*catch_value) == (changed ? std::nullopt : header_value));
    const auto staged = std::get<ExceptionCopies>(BuildExceptionCopies(graph, copies, native));
    test::Check(std::any_of(staged.slots.begin(), staged.slots.end(), [&](const auto& slot) {
      return slot.destination == *catch_value;
    }) == changed);
    const auto checked = std::get<VerifiedPhiCopies>(
        VerifiedPhiCopies::Check(graph, copies, PhiFlow::kPhased, native));
    const auto independent = std::get<std::uint64_t>(VerifyExceptionCopies(graph, copies, staged, native));
    const auto reused = std::get<std::uint64_t>(VerifyExceptionCopies(graph, copies, staged, native, ExceptionCopyProjection::kOriginal, &checked));
    auto forged = copies;
    if (forged.identity_roots.empty()) forged.identity_roots.resize(graph.values.size());
    forged.identity_roots[catch_value->value] = changed ? header_value : std::nullopt;
    test::Check(std::get<PhiCopyError>(VerifyPhasedPhiCopies(graph, forged, native)) ==
        PhiCopyError::kInput);
    test::Check(std::get<ExceptionCopyError>(VerifyExceptionCopies(graph, forged, staged, native, ExceptionCopyProjection::kOriginal, &checked)) == ExceptionCopyError::kPhi);
  }
}
// The entry and the step snapshots are two independent reads of the same
// current value. Preserve the physical copy in both places and compare the
// addressable phi only for its original activation.
void LoopStepSnapshotCopies() {
  enum class Case { kCurrent, kDifferentInitial, kDifferentStep, kBypassCopy, kBypassAcquisition };
  constexpr WorkBlockId acquisition{1}, header{2}, first_step{3}, copy_block{4},
      second_step{5}, latch{6}, handler{7};
  constexpr OpId acquisition_op{1}, first_step_op{2}, copy_op{3}, second_step_op{4};
  constexpr CatchSlotId slot{0};
  constexpr ValueId input{0}, entry_snapshot{1}, current{2}, step_snapshot{3}, different{4};
  const auto language = ValueKinds::Language();
  for (const auto test_case : {Case::kCurrent, Case::kDifferentInitial,
                               Case::kDifferentStep, Case::kBypassCopy, Case::kBypassAcquisition}) {
    ValueProgram graph;
    graph.blocks.resize(8);
    graph.ops.resize(5);
    graph.values = {{EntryDefinition{ParameterEntry{0}}, language},
                    {OpResult{OpId{0}, {}}, language}, {PhiDefinition{header}, language},
                    {OpResult{copy_op, {}}, language}, {EntryDefinition{ParameterEntry{1}}, language}};
    const auto block = [&](WorkBlockId source, std::initializer_list<std::pair<WorkBlockId, FlowEdgeKind>> links) {
      auto& row = graph.blocks[source.value];
      row.first_edge = EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
      row.edge_count = static_cast<std::uint8_t>(links.size());
      std::uint8_t successor = 0;
      for (const auto& [target, kind] : links) graph.edges.push_back({source, target, kind, successor++});
    };
    constexpr auto normal = FlowEdgeKind::kFallthrough;
    constexpr auto exception = FlowEdgeKind::kException;
    if (test_case == Case::kBypassAcquisition)
      block({0}, {{acquisition, normal}, {header, FlowEdgeKind::kTaken}});
    else block({0}, {{acquisition, normal}});
    block(acquisition, {{header, normal}});
    block(header, {{first_step, normal}});
    if (test_case == Case::kBypassCopy)
      block(first_step, {{copy_block, normal}, {handler, exception}, {second_step, FlowEdgeKind::kTaken}});
    else block(first_step, {{copy_block, normal}, {handler, exception}});
    block(copy_block, {{second_step, normal}});
    block(second_step, {{latch, normal}, {handler, exception}});
    block(latch, {{header, normal}});
    block(handler, {});
    const auto copy = [&](OpId id, WorkBlockId owner, ValueId result, ValueId source) {
      auto& op = graph.ops[id.value];
      op.operation = ValueCopy{};
      op.block = owner;
      op.result = result;
      op.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
      op.use_count = 1;
      graph.uses.emplace_back(id, OperandRole::kInput, ReadPurpose::kOperand, source);
    };
    copy({0}, {0}, entry_snapshot, input);
    copy(copy_op, copy_block, step_snapshot, test_case == Case::kDifferentStep ? input : current);
    graph.ops[acquisition_op.value].block = acquisition;
    graph.ops[first_step_op.value].block = first_step;
    graph.ops[second_step_op.value].block = second_step;
    EvaluationPlan evaluation;
    const auto initial = graph.blocks[acquisition.value].first_edge;
    const auto repeat = graph.blocks[latch.value].first_edge;
    auto& phis = evaluation.phis.emplace();
    phis.copies = {{current, test_case == Case::kDifferentInitial ? different : input}, {current, different}};
    phis.bundles = {{initial, 0, 1}, {repeat, 1, 1}};
    if (test_case == Case::kBypassAcquisition) {
      phis.copies.push_back({current, input});
      phis.bundles.push_back({EdgeId{1}, 2, 1});
    }
    std::vector<const PhiBundle*> bundles(graph.edges.size());
    bundles[initial.value] = &phis.bundles[0];
    bundles[repeat.value] = &phis.bundles[1];
    if (test_case == Case::kBypassAcquisition) bundles[1] = &phis.bundles[2];
    const auto throwing = [&](WorkBlockId block) { return EdgeId{graph.blocks[block.value].first_edge.value + 1}; };
    std::array sites{LoopStepSite{0, {throwing(first_step), first_step_op, handler}, slot, current},
                     LoopStepSite{0, {throwing(second_step), second_step_op, handler}, slot, step_snapshot}};
    const std::array saved{StageAssignment{slot, entry_snapshot}};
    const auto setup = [&](std::uint32_t loop) -> std::optional<LoopStepSetup> {
      test::Check(loop == 0);
      return LoopStepSetup{header, handler, acquisition_op, saved, 0};
    };
    const auto dominators = std::get<DominatorTree>(BuildValueDominators(graph));
    abcd::source::detail::ForInChecks checks;
    const auto result = PlaceLoopStepStages(graph, evaluation, phis, bundles, dominators,
        sites, setup, [](const ValueOperand& operand) { return operand; }, [](EdgeId) { return true; }, checks);
    if (test_case != Case::kCurrent) {
      test::Check(result.slots.empty() && result.demands.empty());
      continue;
    }
    test::Check(result.slots.size() == 1 && result.slots[0].repeat_value == current);
    test::Check(result.demands.size() == 2 && result.At(repeat).count == 1 && !result.At(initial).count);
  }
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--equivalent-catch-phi") {
    EquivalentCatchPhiProof();
    ForwardedPhiSnapshots();
    RetainedCatchPhiInputs();
    CatchSnapshotsFromMixedPhi();
    CatchSnapshotsFromMixedPhi(true);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--edge-scratch") {
    for (const auto count : {0U, 1U, 200U, 201U, 400U, 800U}) EdgeScratchLifetime(count);
    FieldStaging();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--loop-step-snapshot") {
    LoopStepSnapshotCopies();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--private-iterator-alias") {
    PrivateIteratorAliasThroughPhi();
    NativePhiAliases();
    return 0;
  }
  const bool emit = argc == 2 && std::string_view(argv[1]) == "--emit";
  const bool emit_results = argc == 2 && std::string_view(argv[1]) == "--emit-results";
  if (emit || emit_results) std::cout << "export const functions = [\n";
  for (const std::uint32_t count : {0U, 1U, 2U, 200U, 201U, 402U}) Staging(count);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206,
                            abc::ProfileId::kDynamic1301}) {
    Decoded(profile, ThrowingSite::kGetter, emit ? &std::cout : nullptr);
    Decoded(profile, ThrowingSite::kCall, emit ? &std::cout : nullptr);
    Decoded(profile, ThrowingSite::kGetter, emit_results ? &std::cout : nullptr, true);
    Decoded(profile, ThrowingSite::kCall, emit_results ? &std::cout : nullptr, true);
  }
  MixedPlacements();
  FieldStaging();
  SharedTransportChains();
  ProjectedLoopCopies();
  CatchCarriesCurrentLoopValue();
  NativePhiAliases();
  CatchSnapshotsFromMixedPhi();
  for (auto kind : {FlowDefinitionKind::kAssignment, FlowDefinitionKind::kInitializer}) {
    for (const auto length : {2U, 200U, 201U, 400U}) SnapshotCopyJoin(length, kind, false, false);
    SnapshotCopyJoin(2, kind, true, false);
    SnapshotCopyJoin(2, kind, false, true);
  }
  SnapshotVersions(2, SnapshotWrite::kChange, false);
  SnapshotVersions(2, SnapshotWrite::kCaptured, false);
  SnapshotVersions(2, SnapshotWrite::kSelf, false);
  SnapshotVersions(2, SnapshotWrite::kSelf, true);
  SnapshotVersions(2, SnapshotWrite::kNone, true);
  std::uint64_t previous_version = 0;
  for (const auto length : {200U, 201U, 400U, 800U}) {
    SnapshotVersions(length, SnapshotWrite::kSelf, false);
    const auto work = SnapshotVersions(length, SnapshotWrite::kNone, false);
    if (previous_version) test::Check(work < previous_version * 3);
    previous_version = work;
  }
  std::uint64_t prior = 0;
  for (const std::uint32_t count : {0U, 1U, 200U, 201U, 400U, 800U}) {
    const auto work = SnapshotContents(count);
    if (count >= 400) test::Check(work < prior * 3);
    prior = work;
  }
  if (emit || emit_results) std::cout << "];\n";
}
