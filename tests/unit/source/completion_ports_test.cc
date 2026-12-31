// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/completion_ports.h"
#include "../../../src/source/close_stage_routes.h"
#include "../../../src/source/completion_plan.h"
#include "../../../src/source/forward_control.h"
#include "../../../src/source/for_of_evaluation.h"
#include "../../../src/source/phased_body.h"
#include "../../../src/source/phased_function_file.h"
#include "../../../src/source/recovery_flow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>

#include "abcd/abc/call_type.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/exception_captures.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/corpus/abc_file.h"

using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
void Check(bool ok, std::source_location site = std::source_location::current()) {
  if (!ok) { std::cerr << site.line() << " assertion failed\n"; std::abort(); }
}
template<class T, class... U> T Take(std::variant<U...> result, std::source_location at=std::source_location::current()) {
  if (auto* p = std::get_if<T>(&result)) return std::move(*p);
  std::cerr << "line=" << at.line()<<" alternative=" << result.index();
  std::visit([](const auto& f) {
    if constexpr (std::is_enum_v<std::decay_t<decltype(f)>>) std::cerr << " enum=" << unsigned(f);
    if constexpr (requires { f.kind; }) std::cerr << " kind=" << unsigned(f.kind);
  }, result);
  std::cerr << '\n'; std::abort();
}

void CheckForwardRethrowScope() {
  // The first arm exits to a return, the second to a copy and rethrow.
  ExceptionControl control;
  auto forward = std::make_shared<ForwardRegions>();
  control.skeleton.forward_regions = forward;
  auto& nodes = control.skeleton.nodes;
  nodes.resize(8);
  for (std::uint32_t i = 0; i < 4; ++i) {
    control.units.emplace_back(PhaseControlUnit{{i + 10}});
    nodes[i].block = {i};
  }
  nodes[0].arms = ControlArms{ControlId{6}, ControlId{7}};
  nodes[2].next = ControlId{3};
  for (std::uint32_t i = 0; i < 2; ++i) {
    forward->regions.push_back({{4 + i}, {i ? 4U : 0U}, WorkBlockId{i + 1}});
    nodes[4 + i].synthetic = RegionControl{{i}};
    nodes[4 + i].next = ControlId{i + 1};
    nodes[6 + i].synthetic = RegionTransfer{{i}, EdgeId{i}};
  }
  const auto scope = [&] { return ForwardRethrowScope(control, {0}, {13}); };
  Check(scope() == ControlId{5});
  std::swap(nodes[0].arms->taken, nodes[0].arms->fallthrough);
  Check(scope() == ControlId{5});
  nodes[1].next = ControlId{3};
  Check(!scope());
  nodes[1].next.reset();
  nodes[2].arms = ControlArms{};
  Check(!scope());
  nodes[2].arms.reset();
  forward->regions[1].target = WorkBlockId{1};
  Check(!scope());
}

// A retained catch rethrows through nested closes. The VM remembers a
// different set of already closed iterators on each arrival at that catch.
void CheckRetainedCloseStages(std::uint32_t count) {
  CompletionPorts ports{};
  ports.roots.resize(count);
  ports.roots.front() = 0;
  const auto width = count + 1;
  std::vector<std::uint8_t> placed;
  for (const auto base : {0U, width}) {
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto first = static_cast<std::uint32_t>(ports.transitions.size());
      ports.qualified.push_back({CompletionEntryIndex{i}, base + i, true, first, 1});
      ports.transitions.push_back({CompletionExitIndex{i}, base + i + 1});
      ports.order.push_back(base + i);
      placed.push_back(base == 0);
    }
    ports.qualified.push_back({WorkBlockId{0}, base + count, false, 0, 0});
    ports.order.push_back(base + count);
    placed.push_back(0);
  }
  ports.ordinary_qualified_count = ports.order.size();
  ProtocolForwarding forwarding;
  const auto matches = [&] {
    return MatchCloseStageRoutes(ports, forwarding, placed, *std::pmr::new_delete_resource());
  };
  const auto pairs = matches();
  Check(pairs.size() == ports.qualified.size() && !pairs.back());
  for (std::uint32_t i = 0; i < count; ++i) Check(pairs[width + i] == i);
  auto& tail = ports.qualified[width + count - 1];
  tail.executes = false;
  Check(matches().empty());
  tail.executes = true;
  ports.transitions.back().origin = CompletionExitIndex{count};
  Check(matches().empty());
  ports.transitions.back().origin = CompletionExitIndex{count - 1};
  ports.qualified.back().position = WorkBlockId{1};
  Check(matches().empty());
  ports.qualified.back().position = WorkBlockId{0};
  forwarding.blocks.push_back(TryId{0});
  Check(matches().empty());
  forwarding.blocks.clear();
  placed.front() = 0;
  Check(matches().empty());
}

// Compose the close-outcome and forwarding results at the recovery boundary.
// Both incoming edges lead through two unchanged-payload handlers. Only the
// comparison edge is impossible under the close proof. A feasible action
// must use the qualified continuation even when it shares the same handler.
void CheckExcludedForwardedClose(std::uint32_t relay_length) {
  constexpr WorkBlockId comparison{0}, call{1}, inner{2};
  const WorkBlockId outer{inner.value + relay_length + 1}, close{outer.value + 2};
  const ValueHandler enter_inner{{TryId{0}, {}, {}}, inner};
  const ValueHandler enter_outer{{TryId{1}, {}, {}}, outer};
  const ValueHandler enter_close{{TryId{2}, {}, {}}, close};
  constexpr FlowPoint close_entry{0}, continuation{1}, action_before{2};
  OriginalFlow original;
  original.iterations.Emplace();
  auto& iterations = *original.iterations;
  auto& view = iterations.view;
  auto& forwarding = view.forwarding;
  original.blocks.resize(close.value + 1);
  original.phases.resize(original.blocks.size());
  view.close_blocks.resize(original.blocks.size());
  view.close_blocks[comparison.value] = view.close_blocks[close.value] = 1;
  view.excluded_close_throws = {1, 0, 0, 0};
  iterations.raw_close_members.resize(original.blocks.size());
  iterations.raw_close_members[comparison.value] = OriginalCloseMember{{0}, CloseMemberRole::kComparison};
  iterations.raw_close_members[close.value] = OriginalCloseMember{{0}, CloseMemberRole::kComparison};
  iterations.statements = {StmtId{0}};
  forwarding.blocks.resize(original.blocks.size());
  forwarding.regions = {ForwardedException{{0}, enter_outer},
                        ForwardedException{{1}, enter_close}, std::nullopt};
  forwarding.close_enclosures = {TryId{0}};
  forwarding.exits = {TryId{0}, TryId{0}, TryId{1}, std::nullopt};
  forwarding.closed_dispatches = {{0}, {1}};
  original.exception_regions = {
      {{{0}, {inner.value}}, {{inner.value}, {outer.value}}},
      {{{inner.value}, {outer.value}}, {{outer.value}, {close.value}}},
      {{{outer.value}, {close.value}}, {{close.value}, {close.value + 1}}}};

  const auto connect = [&](WorkBlockId from, WorkBlockId to,
                           std::optional<ValueHandler> handler, std::optional<ValueId> payload) {
    auto& block = original.blocks[from.value];
    block.first_edge = {static_cast<std::uint32_t>(original.edges.size())};
    block.edge_count = 1;
    original.edges.push_back({from, to, handler ? FlowEdgeKind::kException : FlowEdgeKind::kFallthrough, 0});
    original.phases[from.value] = {{from.value}, {from.value}, ExceptionPhase::kBefore};
    if (!handler) return;
    const OpId op{static_cast<std::uint32_t>(original.operations.size())};
    original.phases[from.value].operation = op;
    block.first_op = op;
    block.op_count = 1;
    OriginalOperation operation{};
    operation.block = from;
    operation.life = ValueLife::kLive;
    operation.exceptional = payload ? ExceptionalCompletion::kAlwaysThrow : ExceptionalCompletion::kMayThrow;
    operation.forwarding_throw = payload.has_value();
    if (payload) {
      operation.first_use = {static_cast<std::uint32_t>(original.uses.size())};
      operation.use_count = 1;
      original.uses.emplace_back(OperandUse{op, OperandRole::kThrownValue, ReadPurpose::kOperand, *payload});
    }
    original.operations.push_back(operation);
    forwarding.operations.push_back(forwarding.blocks[from.value]);
    original.exceptional_exits.push_back({op, {}, LanguageEffect::kNone, handler});
  };
  connect(comparison, inner, enter_inner, {});
  connect(call, inner, enter_inner, {});
  for (std::uint32_t b = inner.value; b < outer.value; ++b) {
    forwarding.blocks[b] = TryId{0};
    if (b + 1 == outer.value) connect({b}, outer, enter_outer, ValueId{0});
    else connect({b}, {b + 1}, {}, {});
  }
  forwarding.blocks[outer.value] = forwarding.blocks[outer.value + 1] = TryId{1};
  connect(outer, {outer.value + 1}, {}, {});
  connect({outer.value + 1}, close, enter_close, ValueId{1});
  for (const auto handler : {inner, outer, close})
    original.phases[handler.value] = {{handler.value}, {handler.value}, ExceptionPhase::kCatch};
  original.values = {{CatchDefinition{inner}, ValueKinds::Language(), {}},
                     {CatchDefinition{outer}, ValueKinds::Language(), {}}};
  original.canonical_values = {{0}, {1}};
  auto ports = std::make_shared<CompletionPorts>();
  ports->relay_gates.push_back({{{{outer.value + 1}, 0}, {0}, {outer.value}}, 0});
  view.completion_ports = ports;

  RecoveryFlow flow;
  flow.original = &original;
  flow.original_phases.resize(original.blocks.size());
  flow.original_handlers.resize(original.blocks.size());
  flow.original_actions.resize(original.operations.size());
  flow.original_actions[1] = FlowOriginalAction{action_before, {}, {continuation, {}}};
  flow.original_exceptions.resize(original.exceptional_exits.size());
  flow.original_exception_evaluations.resize(original.exceptional_exits.size());
  flow.original_exceptions[0] = FlowExcludedCloseFailure{};
  flow.iterations = {FlowIteration{}};
  flow.iteration_closes.resize(1);
  flow.iteration_closes.front().entry = close_entry;
  const std::optional<FlowPoint> target[] = {continuation};
  auto recovered = flow;
  VerifyProtocolForwardingRecovery({}, recovered, target);
  Check(std::holds_alternative<FlowExcludedCloseFailure>(*recovered.original_exceptions[0]));
  Check(!recovered.original_exception_evaluations[0]);
  const auto& routed = std::get<FlowForwardedException>(*recovered.original_exceptions[1]);
  Check(routed.thrown == continuation && routed.before == action_before && routed.payload == ValueId{0});

  // Using the unqualified close entry on the live edge restarts the iterator.
  flow.original_actions[1]->exceptions.thrown = close_entry;
  try {
    VerifyProtocolForwardingRecovery({}, flow, target);
    Check(false);
  } catch (TreeStructureError error) {
    Check(error == TreeStructureError::kOwnership);
  }

  // A fresh exception can prove both the inner and enclosing iterator
  // closed. The single relay gate on its own stops at the outer close.
  forwarding.closed_dispatches.clear();
  original.edges[1].target = outer;
  original.exceptional_exits[1].handler = enter_outer;
  forwarding.exits[1] = TryId{1};
  ports->closed_gate_arrivals.push_back({{0}, {{call.value}, 0}});
  const FlowPoint outer_close{3};
  const std::optional<FlowPoint> first_bypass[] = {outer_close};
  std::vector<std::optional<FlowPoint>> qualified(original.exceptional_exits.size());
  qualified[1] = continuation;
  flow.original_actions[1]->exceptions.thrown = continuation;
  const auto verify = [&](bool accepted) {
    auto trial = flow;
    try {
      VerifyProtocolForwardingRecovery({}, trial, first_bypass, qualified);
      Check(accepted);
      const auto& route = std::get<FlowForwardedException>(*trial.original_exceptions[1]);
      Check(route.before == action_before && route.thrown == continuation && route.payload == ValueId{1});
    } catch (TreeStructureError error) {
      Check(!accepted && error == TreeStructureError::kOwnership);
    }
  };
  verify(true);
  flow.original_actions[1]->exceptions.thrown = outer_close;
  verify(false);
  flow.original_actions[1]->exceptions.thrown = continuation;
  ports->closed_gate_arrivals.front().edge.successor = 1;
  verify(false);
}

struct PortCounters {
  std::uint32_t method;
  std::size_t entries, exits, resumes, nodes, transitions, qualified;
  double seconds = 0;

  nlohmann::json Json() const {
    return {{"method", method}, {"entries", entries}, {"exits", exits},
            {"resumes", resumes}, {"nodes", nodes}, {"transitions", transitions},
            {"qualified", qualified}, {"seconds", seconds}};
  }
};

std::optional<PortCounters> RunCases(const char* path, const char* selector,
                                     unsigned long padding, std::string_view mode,
                                     std::ostream* details) {
  if (!path) {
    CheckForwardRethrowScope();
    for (const auto depth : {1U, 2U, 200U, 201U, 400U, 800U}) CheckRetainedCloseStages(depth);
    for (const auto length : {1U, 200U, 201U}) CheckExcludedForwardedClose(length);
  }
  std::optional<PortCounters> first_row;
  auto file = Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(
      path ? path : ABCD_COMPLETION_PORTS_FIXTURE));
  const auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  unsigned count = 0;
  for (const auto& method : index.methods) {
    bool selected_method=method.name.ends_with("#first");
    if (selector) {
      const std::string selected = selector;
      selected_method=std::all_of(selected.begin(),selected.end(),[](char c){return c>='0'&&c<='9';})
          ?method.offset.value==std::stoul(selected):method.name.ends_with("#"+selected);
    }
    if(!method.code || !selected_method)continue;
    const auto call = Take<abc::CallType>(abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(call.value)));
    auto body = Take<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method.code));
    if(padding) {
      const auto nop=test::Body({0xd5}).instructions.front();
      for(auto& instruction:body.instructions){instruction.offset.value+=padding;if(instruction.branch_target)instruction.branch_target->value+=padding;}
      for(auto& region:body.tries)region.offset.value+=padding;
      for(auto& handler:body.handlers)handler.offset.value+=padding;
      body.instructions.insert(body.instructions.begin(),padding,nop);
      for(std::uint32_t i=0;i<padding;++i)body.instructions[i].offset={i};
    }
    if (mode == "registers") for(auto& instruction:body.instructions)
      for(auto& operand:instruction.decoded.operands)if(operand.kind==abc::OperandKind::kRegister) {
        if(operand.raw_bits==0)operand.raw_bits=1;else if(operand.raw_bits==1)operand.raw_bits=0;
      }
    const auto read_in_context = [&](auto read) {
      const auto lookup = Take<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
      const auto roles = Take<MethodRoleIndex>(MethodRoleIndex::Build(*file, header, index, lookup));
      const auto record = std::find_if(index.records.begin(), index.records.end(),
          [&](const auto& row) { return row.offset == method.owner_offset; });
      Check(record != index.records.end());
      const auto context = Take<RecordModuleContext>(ReadRecordModuleContext(*file, header, index,
          *record, abc::FilePackaging::kMerged));
      const PhasedModuleBinding binding{*file, header, index, context, {}};
      const auto identity = MakeRouteInputIdentity(hash, header);
      if (mode == "selected-return") {
        const auto sites = Take<ClassMethodSites>(ClassMethodSites::Build(*file, header, index, lookup));
        const auto occurrence = sites.Find(method.offset);
        if (occurrence.count == 1) {
          const FunctionContext owner(Take<ClassTreeContext>(ClassTreeContext::Resolve(*file,
              header, index, lookup, roles, sites, occurrence.first, identity)));
          return read(owner, binding);
        }
      }
      const auto sites = Take<FunctionCreationSites>(FunctionCreationSites::Build(*file, header, index, lookup));
      const auto occurrence = sites.Find(method.offset);
      Check(occurrence.count == 1);
      const FunctionContext owner(Take<CreationTreeContext>(CreationTreeContext::Resolve(*file,
          header, index, lookup, roles, sites, occurrence.first, identity)));
      return read(owner, binding);
    };
    if (mode == "selected-return") {
      const auto function = read_in_context([&](const FunctionContext& owner, const PhasedModuleBinding& binding) {
        return Take<FilePhasedFunction>(FilePhasedFunction::Read(*file, header, index, owner, &binding,
            InputCaptureMode::kConditional));
      });
      const auto& phased = function.Phases();
      const auto view = phased.ForOfInput();
      Check(view && view->ownership.Summary().completion_ports);
      const auto& ports = *view->ownership.Summary().completion_ports;
      const auto verify = [&](const CompletionPorts& changed) {
        return VerifyCompletionPorts(view->body, header.profile, phased.Graph(), view->input, view->regions,
            view->ownership.Keys(), view->ownership.Scan(), changed);
      };
      Take<std::uint64_t>(verify(ports));
      const auto first = std::ranges::find_if(ports.exits, [&](const auto& exit) {
        return exit.next_entry && exit.original.pending.kind == PendingCompletionKind::kReturn &&
            exit.original.pending.payload != ports.entries[*exit.next_entry].original.pending.payload;
      });
      Check(first != ports.exits.end());
      const auto second = std::ranges::find_if(ports.exits, [&](const auto& exit) {
        return exit.next_entry == first->next_entry && exit.original.exit == first->original.exit &&
            exit.original.pending.kind == PendingCompletionKind::kReturn &&
            exit.original.pending.payload != first->original.pending.payload;
      });
      Check(second != ports.exits.end());
      auto changed = ports;
      changed.exits[first - ports.exits.begin()].original.pending.payload = second->original.pending.payload;
      Check(Take<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kPayload);
      ++count;
      continue;
    }
    if (mode == "retained-return" || mode == "replacement-return" || mode == "unproved-retained-return" ||
        mode == "relay-gate" || mode == "nested-relay-gate") {
      const auto function = read_in_context([&](const FunctionContext& owner, const PhasedModuleBinding& binding) {
        return Take<FilePhasedFunction>(FilePhasedFunction::Read(*file, header, index, owner, &binding,
            InputCaptureMode::kConditional));
      });
      const auto& phased = function.Phases();
      const auto view = phased.ForOfInput();
      Check(view.has_value());
      const auto& graph = phased.Graph();
      const auto evaluation = Take<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, IncomingCells::kConditional,
          {}, {}, {}, {}, ClosureWrites::kUnknown, {}, {}, &*view));
      const auto plan = Take<CompletionPlan>(BuildCompletionPlan(graph, view->regions, view->control, evaluation));
      if (mode == "nested-relay-gate") {
        const auto& ports = view->ownership.Summary().completion_ports;
        Check(ports && ports->relay_gates.size() > 1);
        for (const auto& gate : ports->relay_gates) {
          const auto& closed = ports->qualified[gate.root];
          const auto entry = std::get<CompletionEntryIndex>(closed.position).value;
          Check(!closed.executes && ports->roots[entry] && ports->qualified[*ports->roots[entry]].executes);
        }
        const auto& forwarding = view->ownership.Forwarding();
        Check(!forwarding.closed_dispatches.empty());
        const auto& first = forwarding.closed_dispatches.front();
        const auto initial = graph.exceptional_exits[first.original_exit].handler;
        Check(initial.has_value());
        const auto catcher = graph.phases[initial->entry.value].input;
        const auto conditional = std::ranges::find_if(ports->closed_gate_arrivals, [&](const auto& arm) {
          return arm.premise && arm.premise->catcher == catcher;
        });
        Check(conditional != ports->closed_gate_arrivals.end());
        bool keeps_open = false;
        for (std::uint32_t e = 0; e < graph.exceptional_exits.size(); ++e) {
          const auto& exit = graph.exceptional_exits[e];
          if (exit.handler != initial || forwarding.operations[exit.op.value]) continue;
          if (!std::ranges::binary_search(forwarding.closed_dispatches,
                  ProtocolForwarding::ClosedDispatch{e})) keeps_open = true;
        }
        Check(keeps_open);
        auto changed = *ports;
        auto& forged = changed.closed_gate_arrivals[conditional - ports->closed_gate_arrivals.begin()];
        forged.premise.reset();
        const auto replay = VerifyCompletionPorts(view->body, header.profile, graph, view->input, view->regions,
            view->ownership.Keys(), view->ownership.Scan(), changed);
        Check(Take<CompletionPortFailure>(replay).kind == CompletionPortError::kActivation);
        ++count;
        continue;
      }
      if (mode == "replacement-return") {
        Check(plan.retained_returns.empty());
      } else if (mode == "unproved-retained-return") {
        // The successful early return has a physical path. The same cleanup
        // also has a live Break continuation, so it lacks a proven handler arm.
        Check(plan.retained_returns.size() == 1 && !plan.retained_returns.front().finalizer);
        Check(plan.retained_handlers.empty());
        const auto& certificate = view->ownership.Summary().completion_ports;
        // This catch can call user code and break. Its incoming guard facts
        // cannot justify erasing it or bypassing the next close.
        Check(certificate && certificate->relay_gates.empty() && certificate->closed_gate_arrivals.empty());
      } else if (mode == "relay-gate") {
        const auto& certificate = view->ownership.Summary().completion_ports;
        Check(certificate && certificate->relay_gates.size() == 2 && !certificate->closed_gate_arrivals.empty());
        const auto& left = certificate->relay_gates.front().guard;
        const auto& right = certificate->relay_gates.back().guard;
        Check(left.dispatch != right.dispatch && left.selector == right.selector && left.catcher == right.catcher);
        const auto replay = [&](const CompletionPorts& proposal) {
          return VerifyCompletionPorts(view->body, header.profile, graph, view->input, view->regions,
              view->ownership.Keys(), view->ownership.Scan(), proposal);
        };
        Take<std::uint64_t>(replay(*certificate));
        const auto& gate = certificate->relay_gates.front();
        const auto& closed = certificate->qualified[gate.root];
        const auto index = std::get<CompletionEntryIndex>(closed.position).value;
        Check(certificate->entries[index].original.edge == gate.guard.dispatch);
        Check(!closed.executes && closed.closed && closed.count);
        Check(certificate->roots[index] && certificate->qualified[*certificate->roots[index]].executes);
        for (auto i = closed.first; i < closed.first + closed.count; ++i) {
          const auto exit = certificate->transitions[i].CloseExit();
          Check(exit && certificate->exits[*exit].original.outcome.BypassesGuard());
        }
        const auto& raw = view->input.flow;
        std::optional<ClosedGateArrival> observed, other;
        for (const auto& input : view->input.ssa.Inputs(gate.guard.selector)) {
          const auto* incoming = std::get_if<SsaEdge>(&input.edge);
          if (!incoming) continue;
          const auto& arc = raw.nodes[incoming->source.value].successors[incoming->successor];
          if (arc.kind != ExceptionArcKind::kException) continue;
          Check(arc.target == gate.guard.catcher);
          const ClosedGateArrival arm{gate.guard.selector, {{incoming->source.value}, incoming->successor}};
          if (std::ranges::binary_search(certificate->closed_gate_arrivals, arm)) observed = arm;
          else other = arm;
        }
        Check(observed && other);
        auto changed = *certificate;
        const auto arm = std::ranges::lower_bound(changed.closed_gate_arrivals, *other);
        changed.closed_gate_arrivals.insert(arm, *other);
        Check(Take<CompletionPortFailure>(replay(changed)).kind == CompletionPortError::kActivation);
        changed = *certificate;
        const auto selected = std::ranges::lower_bound(changed.closed_gate_arrivals, *observed);
        // A valid direct arrival cannot be replaced with a cyclic premise
        // about the same Catch, even if its original edge is unchanged.
        selected->premise = ClosedGateArrival::Premise{gate.guard.selector, gate.guard.catcher};
        Check(Take<CompletionPortFailure>(replay(changed)).kind == CompletionPortError::kActivation);
        changed = *certificate;
        changed.relay_gates.front().guard.catcher = certificate->entries[index].catcher.value();
        Check(Take<CompletionPortFailure>(replay(changed)).kind == CompletionPortError::kActivation);
      } else {
        Check(plan.retained_returns.size() == 2);
        for (const auto& route : plan.retained_returns) {
          const auto& close = std::get<ProtocolCloseUnit>(view->control.units[route.close.value]);
          Check(close.continuation == CloseContinuationPlacement::kRequiresFinalizer &&
              close.pending.kind == PendingCompletionKind::kBreak &&
              std::holds_alternative<ValueReturn>(graph.ops[route.terminal.value].operation));
          Check(!route.cleanup.empty());
        }
        auto changed = view->control;
        const auto& route = plan.retained_returns.front();
        auto& close = std::get<ProtocolCloseUnit>(changed.units[route.close.value]);
        const auto witness = close.first_port;
        Check(witness < changed.protocol_ports.size());
        for (auto port = witness; port < witness + close.port_count; ++port)
          if (changed.protocol_ports[port].pending.kind == PendingCompletionKind::kBreak) {
            changed.protocol_ports[port].pending.target = CompletionCaller{};
            break;
          }
        const auto mutated = Take<CompletionPlan>(BuildCompletionPlan(graph, view->regions, changed, evaluation));
        Check(mutated.retained_returns.size() == 1 && mutated.retained_returns.front().close != route.close);
      }
      ++count;
      continue;
    }
    if (mode == "closed-return") {
      // Async methods must use the same normalized input as production.
      const auto function = read_in_context([&](const FunctionContext& owner, const PhasedModuleBinding& binding) {
        return Take<FilePhasedFunction>(FilePhasedFunction::Read(*file, header, index, owner, &binding));
      });
      const auto& phased = function.Phases();
      const auto view = phased.ForOfInput();
      Check(view && view->ownership.Summary().completion_ports);
      const auto& ports = *view->ownership.Summary().completion_ports;
      const auto verify = [&](const CompletionPorts& changed) {
        return VerifyCompletionPorts(view->body, header.profile, phased.Graph(), view->input, view->regions,
            view->ownership.Keys(), view->ownership.Scan(), changed);
      };
      Take<std::uint64_t>(verify(ports));
      const auto closed = std::ranges::find(ports.entries, CompletionPortDisposition::kClosedReturn,
          &CompletionPortEntry::disposition);
      Check(closed != ports.entries.end() && closed->closed_guard && !closed->catcher &&
          std::holds_alternative<CompletionCaller>(closed->original.pending.target));
      const auto index = static_cast<std::size_t>(closed - ports.entries.begin());
      Check(ports.roots[index].has_value());
      const auto root = *ports.roots[index];
      const auto& route = ports.qualified[root];
      Check(!route.executes && route.count && route.closed);
      for (auto p = route.first; p < route.first + route.count; ++p) {
        const auto& transition = ports.transitions[p];
        const auto exit = transition.CloseExit();
        Check(exit && !transition.next && ports.exits[*exit].original.outcome.BypassesGuard() &&
            ports.exits[*exit].original.pending == closed->original.pending);
      }
      const auto fresh = std::ranges::find_if(ports.entries, [&](const auto& entry) {
        const auto i = static_cast<std::size_t>(&entry - ports.entries.data());
        return entry.protocol == closed->protocol && !entry.closed_guard && !entry.catcher &&
            ports.roots[i] && ports.qualified[*ports.roots[i]].executes;
      });
      Check(fresh != ports.entries.end());
      auto changed = ports;
      // Another occurrence in this same protocol may still run its getter
      // and call. Replay checks guard truth on the original entering edge.
      changed.entries[fresh - ports.entries.begin()].closed_guard = true;
      Check(std::get<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kEntry);
      changed = ports;
      changed.qualified[root].executes = true;
      Check(std::get<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kOrder);
      changed = ports;
      changed.exits[*ports.transitions[route.first].CloseExit()].original.pending.payload = CompletionExceptionValue{};
      Check(std::get<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kPayload);
      ++count;
      continue;
    }
    if(mode=="split") {
      const auto branch=std::find_if(body.instructions.begin(),body.instructions.end(),[](const auto& instruction){
        const auto op=instruction.decoded.opcode;return op==abc::Opcode::kJEQZ_IMM8 || op==abc::Opcode::kJEQZ_IMM16 || op==abc::Opcode::kJNEZ_IMM8 || op==abc::Opcode::kJNEZ_IMM16;
      });Check(branch!=body.instructions.end() && branch->branch_target);
      const auto end=body.instructions.back().offset.value+body.instructions.back().decoded.size;
      auto jump=test::Body({static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32),0,0,0,0}).instructions.front();
      jump.offset={end};jump.branch_target=branch->branch_target;jump.decoded.branch_delta=std::int64_t(jump.branch_target->value)-end;
      jump.decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*jump.decoded.branch_delta);
      branch->branch_target=abc::CodeOffset{end};branch->decoded.branch_delta=std::int64_t(end)-branch->offset.value;
      branch->decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*branch->decoded.branch_delta);body.instructions.push_back(jump);
    }
    if(mode=="copies") {
      auto copy=body.instructions.front();
      Check(copy.decoded.opcode==abc::Opcode::kLDA_V8 || copy.decoded.opcode==abc::Opcode::kMOV_V8_V8);
      const std::uint32_t size=copy.decoded.size,at=copy.offset.value+size;
      const auto shifted=[&](std::uint32_t pc){return pc>=at?pc+size:pc;};
      for(auto& instruction:body.instructions){instruction.offset.value=shifted(instruction.offset.value);if(instruction.branch_target){instruction.branch_target->value=shifted(instruction.branch_target->value);instruction.decoded.branch_delta=std::int64_t(instruction.branch_target->value)-instruction.offset.value;}}
      for(auto& region:body.tries){const auto end=shifted(region.offset.value+region.length);region.offset.value=shifted(region.offset.value);region.length=end-region.offset.value;}
      for(auto& handler:body.handlers){const auto end=shifted(handler.offset.value+handler.length);handler.offset.value=shifted(handler.offset.value);handler.length=end-handler.offset.value;}
      copy.offset={at};body.instructions.insert(body.instructions.begin()+1,copy);
    }
    const auto flow_owner=std::make_shared<ExceptionFlow>(Take<ExceptionFlow>(BuildExceptionFlow(body, header.profile, frame.registers, {}, &frame)));
    const auto& flow=*flow_owner;

    const auto ssa_owner=std::make_shared<ExceptionSsa>(Take<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers)));
    const auto& ssa=*ssa_owner;
    std::vector<EntryValueFact> entries;
    for (std::uint32_t v = 0; v < ssa.Values().size(); ++v)
      if (std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
        if (const auto* reg = std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);
            reg && reg->value >= method.code->registers)
          entries.push_back({{v}, ValueKinds::Language()});
    const auto env = Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    auto locals = Take<ExceptionLocals>(ProveExceptionLocals(flow, env, {}, ClosureWrites::kLanguage));
    const auto captures = Take<ExceptionCaptures>(PlanExceptionCaptures(flow, env));
    const auto modules = Take<ExceptionModules>(ProveExceptionModules(flow, ssa));
    auto loads = locals.loads;
    loads.insert(loads.end(), captures.loads.begin(), captures.loads.end());
    loads.insert(loads.end(), modules.loads.begin(), modules.loads.end());
    const auto values = Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage, loads, {}, CallResultValues::kLanguage,
        FrameReceiver::kUnknown, kSourceArithmetic, ExceptionThrowRefinement::kGuardedCatchPayload,
        GlobalReadValues::kUnknown,flow_owner,ssa_owner));
    const auto proof = Take<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values, nullptr, ExceptionInputDomain::kHoleTransport));
    const PhasedValueInput input{flow, ssa, env, values, proof, frame};
    const auto graph = Take<ValueProgram>(ImportPhasedValues(input));
    const auto plan = Take<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
    const auto keys = Take<IteratorKeys>(ResolveIteratorKeys({*file, header, index}, method.offset, graph));
    const auto scan = Take<IteratorProtocolScan>(ScanIteratorProtocols(graph, input, plan, keys));
    if (!padding && (mode.empty() || mode == "retained-cleanup")) {
      const auto phased = read_in_context([&](const FunctionContext& owner, const PhasedModuleBinding& binding) {
        return Take<PhasedBody>(PhasedBody::Build(owner, body, &binding));
      });
      const auto certificate = phased.ForOfInput();
      Check(certificate.has_value());
      const auto& frozen = *certificate;
      Check(frozen.ownership.MatchesPrepared(frozen.body, phased.Graph(), frozen.input, frozen.regions));
      Check(!frozen.ownership.MatchesPrepared(body, phased.Graph(), frozen.input, frozen.regions));
      Check(Take<std::uint64_t>(VerifyExceptionControl(frozen.body, phased.Graph(), frozen.input,
          frozen.regions, frozen.control, &frozen.ownership)) == 1);
      const auto copied_control = frozen.control;
      Check(!frozen.ownership.MatchesCheckedControl(body, phased.Graph(), frozen.input, frozen.regions, frozen.control));
      const auto copied_regions = frozen.regions;
      Check(!frozen.ownership.MatchesCheckedControl(frozen.body, phased.Graph(), frozen.input,
          copied_regions, frozen.control));
      if (frozen.ownership.Summary().completion_ports) {
        const auto& checked = frozen.ownership.CheckedEvaluation();
        Check(static_cast<bool>(checked));
        EvaluationPlan evaluation;
        Check(!BuildForOfEvaluation(phased.Graph(), frozen, evaluation, nullptr));
        Check(evaluation.for_of == checked);
        Take<std::uint64_t>(VerifyForOfEvaluationPlan(phased.Graph(), frozen, *checked));
        auto changed = *checked;
        changed.uses.clear();
        Check(std::holds_alternative<ForOfIterationFailure>(
            VerifyForOfEvaluationPlan(phased.Graph(), frozen, changed)));
      }
      auto next_graph = phased.Graph();
      ++next_graph.revision.value;
      Check(!frozen.ownership.MatchesPrepared(frozen.body, next_graph, frozen.input, frozen.regions));
      Check(Take<ExceptionControlError>(VerifyExceptionControl(frozen.body, next_graph, frozen.input,
          frozen.regions, frozen.control, &frozen.ownership)) == ExceptionControlError::kRevision);
      const auto changed = body.tries.front().length;
      const auto* original_instructions = body.instructions.data();
      const auto* original_tries = body.tries.data();
      body.tries.front().length = 0;
      Check(body.instructions.data() == original_instructions && body.tries.data() == original_tries);
      Check(std::holds_alternative<ExceptionControlError>(VerifyExceptionControl(body, phased.Graph(),
          frozen.input, frozen.regions, frozen.control, &frozen.ownership)));
      body.tries.front().length = changed;
      Take<std::uint64_t>(VerifyExceptionControl(frozen.body, phased.Graph(), frozen.input,
          frozen.regions, frozen.control, &frozen.ownership));
    }
    const auto refused = Take<ExceptionControlRegionFailure>(BuildExceptionControl(body, graph, input, plan, nullptr, {}, {}, TryExitMode::kSingleContinuation));
    Check(refused.kind == ExceptionControlError::kMultipleExits);
    auto derived=DeriveCompletionPorts(body, header.profile, graph, input, plan,keys,scan,refused);
    if (mode == "no-transfer") {
      // The ordinary try really has distinct exits, but this iterator only
      // closes on throw. An independent placement can still emit the method.
      auto original = Take<OriginalCloseCompletion>(BuildOriginalCloseCompletion(
          body, header.profile, graph, input, plan, keys, scan, kSourceContract));
      Check(!original.summary.has_nested_acquisition && !original.entries.closes.empty());
      for (const auto& close : original.entries.closes) {
        Check(!close.entries.empty());
        for (const auto& entry : close.entries)
          Check(entry.entry.pending.kind == PendingCompletionKind::kThrow);
      }
      Check(Take<CompletionPortFailure>(std::move(derived)).kind == CompletionPortError::kCoverage);
      // The same original edge cannot acquire a transfer by relabelling its
      // pending throw. Replay validates this before activation sees the entry.
      original.entries.closes.front().entries.front().entry.pending.kind = PendingCompletionKind::kReturn;
      const auto forged = VerifyCloseEntries(body, header.profile, graph, input, plan, keys, scan,
          original.entries, CompletionReplay::kAllProtocols);
      Check(std::get<CloseEntryFailure>(forged).kind == CloseEntryError::kCorrespondence);
      ++count;
      continue;
    }
    if(const auto* f=std::get_if<CompletionPortFailure>(&derived);f && f->edge) {
      std::cerr<<"port witness pc="<<flow.instructions[flow.nodes[f->edge->source.value].instruction.value].pc.value<<'\n';
      const auto local=Take<CloseCompletionSummary>(AnalyzeCloseCompletion(body,header.profile,graph,input,plan,keys,scan));
      for(const auto& r:local.regions)for(const auto& m:r.members)if(m.node==f->edge->source)
        std::cerr<<"member read="<<r.read.value<<" role="<<unsigned(m.role)<<'\n';
    }
    auto ports = Take<CompletionPorts>(std::move(derived));
    if (mode == "retained-cleanup") {
      bool closed = false, open = false;
      for (std::size_t i = 0; i < ports.entries.size(); ++i) {
        const auto& entry = ports.entries[i];
        if (entry.original.pending.kind != PendingCompletionKind::kThrow || !ports.roots[i]) continue;
        const auto& route = ports.qualified[*ports.roots[i]];
        if (entry.disposition == CompletionPortDisposition::kAction) {
          Check(route.executes && route.closed == 0);
          open = true;
        } else if (entry.disposition == CompletionPortDisposition::kClosedThrow) {
          Check(!route.executes && route.closed != 0 && route.count != 0);
          for (auto p = route.first; p < route.first + route.count; ++p) {
            const auto exit = ports.transitions[p].CloseExit();
            Check(exit && ports.exits[*exit].original.outcome.BypassesGuard() &&
                ports.exits[*exit].original.pending == entry.original.pending);
          }
          closed = true;
        }
      }
      Check(open && closed);
    }
    if (mode == "forward") {
      std::vector<std::uint32_t> pending;
      for (const auto& route : ports.qualified) {
        for (auto i = route.first; i < route.first + route.count; ++i) {
          const auto& transition = ports.transitions[i];
          const auto index = transition.CloseExit();
          if (!index) continue;
          const auto& exit = ports.exits[*index];
          if (exit.original.outcome.kind != CloseOutcomeKind::kGetterThrow) continue;
          const auto* target = std::get_if<ExceptionNodeId>(&exit.original.pending.target);
          if (!target || flow.nodes[target->value].phase != ExceptionPhase::kCatch) continue;
          for (std::uint32_t r = 0; r < plan.regions.size(); ++r) {
            const auto& binding = plan.regions[r].binding;
            if (!binding || graph.phases[binding->block.value].input != *target) continue;
            const bool protocol = std::any_of(scan.regions.begin(), scan.regions.end(),
                [r](const auto& region) { return region.region.value == r; });
            if (!protocol) {
              Check(transition.next.has_value());
              pending.push_back(*transition.next);
            }
          }
        }
      }
      Check(!pending.empty());
      std::vector<bool> visited(ports.qualified.size());
      std::vector<CompletionEdge> rethrows;
      for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto id = pending[i];
        if (visited[id]) continue;
        visited[id] = true;
        const auto& route = ports.qualified[id];
        Check(std::holds_alternative<WorkBlockId>(route.position) && !route.executes);
        for (auto a = route.first; a < route.first + route.count; ++a) {
          const auto& arc = ports.transitions[a];
          Check(arc.next.has_value());
          const auto& next = ports.qualified[*arc.next];
          Check(next.closed == route.closed);
          if (const auto* entry = std::get_if<CompletionEntryIndex>(&next.position)) {
            const auto cut = std::get<CompletionEdge>(arc.origin);
            Check(cut == ports.entries[entry->value].original.edge);
            // This Catch also receives ordinary failures before the inner
            // close. Its physical rethrow must retain that independent root.
            Check(next.executes && ports.roots[entry->value]);
            Check(ports.qualified[*ports.roots[entry->value]].closed == 0);
            rethrows.push_back(cut);
          } else pending.push_back(*arc.next);
        }
      }
      std::sort(rethrows.begin(), rethrows.end());
      rethrows.erase(std::unique(rethrows.begin(), rethrows.end()), rethrows.end());
      const auto branch = method.name.ends_with("#forwardedBranch");
      Check(rethrows.size() == (branch ? 2 : 1));
    }
    if (!selector) {
      // The first fixture's abrupt close can call return normally and
      // immediately rethrow the incoming error without checking the result.
      bool executed = false;
      for (const auto& route : ports.qualified) {
        for (auto i = route.first; i < route.first + route.count; ++i) {
          const auto exit = ports.transitions[i].CloseExit();
          if (!exit) continue;
          const auto& leaving = ports.exits[*exit].original;
          if (leaving.outcome.kind != CloseOutcomeKind::kUncheckedReturn) continue;
          Check(route.executes && leaving.outcome.event.has_value() && !leaving.outcome.exception);
          const auto entry = std::get<CompletionEntryIndex>(route.position);
          Check(leaving.pending == ports.entries[entry.value].original.pending);
          executed = true;
        }
      }
      Check(executed);
    }
    const PortCounters row{method.offset.value, ports.entries.size(), ports.exits.size(),
                           ports.resumes.size(), flow.nodes.size(), ports.transitions.size(),
                           ports.qualified.size()};
    if (!first_row) first_row = row;
    if (details) {
      *details << "method=" << row.method << " entries=" << row.entries
               << " exits=" << row.exits << " resumes=" << row.resumes
               << " nodes=" << row.nodes << " transitions=" << row.transitions
               << " qualified=" << row.qualified << '\n';
    }
    const auto verify = [&](const CompletionPorts& changed) {
      return VerifyCompletionPorts(body, header.profile, graph, input, plan, keys, scan, changed);
    };
    Take<std::uint64_t>(verify(ports));
    if (mode == "retained-cleanup") {
      auto changed = ports;
      const auto entry = std::ranges::find(changed.entries, CompletionPortDisposition::kClosedThrow,
          &CompletionPortEntry::disposition);
      Check(entry != changed.entries.end() && entry->closed_guard);
      const auto fresh = std::ranges::find_if(changed.entries, [&](const auto& candidate) {
        return candidate.protocol == entry->protocol && candidate.catcher == entry->catcher &&
            candidate.disposition == CompletionPortDisposition::kAction && !candidate.closed_guard;
      });
      Check(fresh != changed.entries.end());
      // A shared Catch does not make its two original predecessors equivalent.
      // Replay checks which edge actually proved the guard, even if the roots
      // and their previously verified close outcomes stay in the certificate.
      std::swap(entry->closed_guard, fresh->closed_guard);
      Check(std::get<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kEntry);
      std::swap(entry->closed_guard, fresh->closed_guard);
      entry->disposition = CompletionPortDisposition::kAction;
      Check(std::get<CompletionPortFailure>(verify(changed)).kind == CompletionPortError::kEntry);
    }
    auto composed=Take<CloseCompletionSummary>(AnalyzeCloseCompletion(body,header.profile,graph,input,
        plan,keys,scan,kSourceContract,std::make_shared<CompletionPorts>(ports)));
    for(const auto& r:composed.regions)if(r.boundary && r.boundary->missing) {
      const auto& f=*r.boundary->missing;
      std::cerr<<"missing read="<<r.read.value<<" gap="<<unsigned(*f.ownership_gap);
      if(f.node)std::cerr<<" pc="<<flow.instructions[flow.nodes[f.node->value].instruction.value].pc.value;
      std::cerr<<'\n';
    }
    auto owner=Take<VerifiedProtocolRegionOwnership>(VerifyProtocolRegionOwnership(body,header.profile,
        graph,input,plan,keys,scan,std::move(composed)));
    auto controlled=Take<ExceptionControl>(BuildExceptionControl(body,graph,input,plan,&owner));
    Take<std::uint64_t>(VerifyExceptionControl(body,graph,input,plan,controlled,&owner));
    if (mode == "control-structure") {
      const auto verify_control = [&](const ExceptionControl& proposal) {
        return VerifyExceptionControl(body, graph, input, plan, proposal, &owner);
      };
      Take<std::uint64_t>(verify_control(controlled));
      auto changed = controlled;
      const auto role = std::ranges::find(changed.region_roles, ExceptionRegionRole::kOrdinaryTry);
      Check(role != changed.region_roles.end());
      auto& region = changed.regions[role - changed.region_roles.begin()];
      Check(region.has_value());
      region.reset();
      Check(Take<ExceptionControlError>(verify_control(changed)) == ExceptionControlError::kStructure);
    }
    for(std::uint32_t t=0;t<plan.regions.size();++t) {
      bool compiler=false;for(const auto& region:scan.regions)compiler|=region.region.value==t;
      if(compiler || plan.layout.regions[t].inactive)continue;
      bool calls=false;const auto& handler=plan.layout.regions[t].handler;
      for(auto i=handler.begin.value;i<handler.end.value;++i)
        calls|=std::holds_alternative<OrdinaryCall>(flow.instructions[i].operation)||std::holds_alternative<ReceiverCall>(flow.instructions[i].operation);
      if(calls)Check(controlled.region_roles[t]==ExceptionRegionRole::kOrdinaryTry);
    }

    auto identity=Take<ForOfIdentityIndex>(IndexForOfIdentities(body,graph,input,plan,controlled,owner,kSourceContract));

    auto iteration=Take<ForOfIterationProof>(ProveForOfIterations(body,graph,input,plan,controlled,owner,kSourceContract,identity));

    auto events=Take<ForOfEvents>(BuildForOfEvents(body,graph,input,plan,controlled,owner,kSourceContract,identity,iteration));

    const ForOfEvaluationInput selected{body,input,plan,controlled,owner,kSourceContract};
    auto evaluated=Take<ForOfEvaluationPlan>(BuildForOfEvaluationPlan(graph,selected));
    // The combined derivation reuses its own index. Independent entry points
    // must produce the same identity, iteration and event evidence.
    Check(evaluated.identity.loops == identity.loops && evaluated.identity.operations == identity.operations &&
        evaluated.identity.values == identity.values && evaluated.identity.uses == identity.uses);
    Check(evaluated.iteration.iterations == iteration.iterations && evaluated.iteration.definitions == iteration.definitions &&
        evaluated.iteration.phis == iteration.phis && evaluated.iteration.references == iteration.references);
    Check(evaluated.events.events == events.events && evaluated.events.commits == events.commits &&
        evaluated.events.ports == events.ports);

    if(!evaluated.outputs.empty()) {
      auto changed=evaluated;changed.outputs[0].value.value++;
      Check(std::get<ForOfIterationFailure>(VerifyForOfEvaluationPlan(graph,selected,changed)).kind==ForOfIterationError::kCorrespondence);
    }
    auto broken = ports;
    broken.resumes.pop_back();
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kCoverage);
    broken = ports; broken.contexts[0].value++;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kProtection);
    broken = ports; broken.enclosing_handlers[0] ^= 1;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kProtection);
    broken = ports; broken.entries[0].original.edge.successor++;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kEntry);
    broken = ports;
    auto& kind = broken.entries.front().original.pending.kind;
    kind = kind == PendingCompletionKind::kReturn ? PendingCompletionKind::kThrow : PendingCompletionKind::kReturn;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kEntry);
    broken = ports; broken.exits[0].original.pending.kind = PendingCompletionKind::kNormal;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind == CompletionPortError::kPayload);
    broken=ports;if(broken.activation) {
      broken.activation->region.value++;
      Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kInput);
    }
    broken=ports;
    Check(broken.gates[0].slot.has_value());
    broken.gates[0].slot->value^=1;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kActivation);
    broken=ports;broken.gates[0].predicate.value++;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kActivation);
    broken=ports;broken.qualified[0].executes=!broken.qualified[0].executes;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kOrder);
    broken=ports;broken.transitions.pop_back();
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kOrder);
    broken=ports;broken.closed[0].left=1;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kOrder);
    broken=ports;
    const auto root=std::find_if(broken.roots.begin(),broken.roots.end(),[](const auto& value){return value.has_value();});
    Check(root!=broken.roots.end());root->reset();
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kOrder);
    broken=ports;broken.range_members.pop_back();
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kCoverage);
    broken=ports;
    std::visit([](auto& transfer){transfer.source.value^=1;},broken.payloads.front());
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kPayload);
    broken=ports;broken.exits.front().original.outcome.kind=
        broken.exits.front().original.outcome.kind==CloseOutcomeKind::kGetterThrow
            ?CloseOutcomeKind::kCallThrow:CloseOutcomeKind::kGetterThrow;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kPayload);
    broken=ports;broken.resumes.front().target.value++;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kCoverage);
    broken=ports;broken.payloads.clear();
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kPayload);
    broken=ports;broken.protection[1].parent=ProtectionContextId{1};
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kProtection);
    broken=ports;broken.refused_exits[0].continuation=broken.refused_exits[1].continuation;
    Check(std::get<CompletionPortFailure>(verify(broken)).kind==CompletionPortError::kEntry);
    ++count;
  }
  Check(count != 0);
  return first_row;
}

PortCounters Measure(const char* path = nullptr, const char* selector = nullptr,
                     unsigned long padding = 0, std::string_view mode = {}) {
  const auto start = std::chrono::steady_clock::now();
  auto row = RunCases(path, selector, padding, mode, nullptr);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  Check(row.has_value());
  row->seconds = std::round(std::chrono::duration<double>(elapsed).count() * 10000) / 10000;
  return *row;
}

void CheckPadding(const char* path, const PortCounters& target, std::string_view mode,
                  nlohmann::json& rows) {
  const auto selector = std::to_string(target.method);
  std::size_t nodes_per_nop = 0;
  for (const auto padding : {100UL, 200UL, 201UL, 400UL, 800UL}) {
    const auto row = Measure(path, selector.c_str(), padding, mode);
    Check(row.entries == target.entries);
    Check(row.exits == target.exits);
    Check(row.resumes == target.resumes);
    Check(row.qualified == target.qualified);
    Check(row.transitions == target.transitions);
    // Each prefix NOP contributes the same phase nodes outside the protected region.
    Check(row.nodes > target.nodes);
    const auto delta = row.nodes - target.nodes;
    if (!nodes_per_nop) {
      Check(delta % padding == 0);
      nodes_per_nop = delta / padding;
      Check(nodes_per_nop > 0);
    }
    Check(delta == padding * nodes_per_nop);
    auto result = row.Json();
    result["padding"] = padding;
    rows.push_back(std::move(result));
  }
}

void CheckScaling() {
  const auto fixture = ABCD_COMPLETION_PORTS_FIXTURE;
  const auto rethrows = (std::filesystem::path(fixture).parent_path() /
                         "forwarded_close-O0.abc").string();
  const auto base = Measure();
  const auto forwarded = Measure(rethrows.c_str(), "forwardedBranch", 0, "forward");
  auto rows = nlohmann::json::array();
  CheckPadding(fixture, base, "", rows);
  CheckPadding(rethrows.c_str(), forwarded, "forward", rows);
  for (const auto padding : {200UL, 201UL})
    Measure(fixture, "caught", padding, "control-structure");
  const auto selector = std::to_string(base.method);
  for (const auto* variant : {"registers", "copies", "split"}) {
    const auto row = Measure(fixture, selector.c_str(), 0, variant);
    Check(row.entries == base.entries);
    auto result = row.Json();
    result["variant"] = variant;
    rows.push_back(std::move(result));
  }
  const nlohmann::json report{{"base", base.Json()}, {"forwarded", forwarded.Json()},
                              {"measurements", std::move(rows)}};
  std::cout << report.dump() << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--scale") {
    CheckScaling();
    return 0;
  }
  RunCases(argc > 1 ? argv[1] : nullptr, argc > 2 ? argv[2] : nullptr,
           argc > 3 ? std::stoul(argv[3]) : 0, argc > 4 ? argv[4] : "", &std::cout);
}
