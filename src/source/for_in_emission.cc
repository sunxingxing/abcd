// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "for_in_emission.h"
#include "for_in_quota.h"
#include "evaluation_plan.h"
#include "evaluation_liveness.h"
#include "loop_step_placement.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
using namespace analysis;
std::size_t ForInEmissionView::RetainedBytes() const {
  const auto bytes = []<class T>(const std::vector<T>& values) {
    return values.capacity() * sizeof(T);
  };
  return bytes(continuations) + bytes(loops) + bytes(wrappers) + bytes(forwarded_regions) +
      bytes(forwarded_operations) + bytes(forwarded_blocks) + bytes(stages.before) +
      bytes(stages.assignments) + bytes(step_stages.edges) + bytes(step_stages.slots) +
      bytes(step_stages.demands) + bytes(copies);
}
namespace {
template<class Normalize>
void IndexEnumerationSteps(const ValueProgram& graph, const EvaluationPlan& evaluation,
    const ForInPlan& plan, const DominatorTree& dominators, Normalize normalize,
    ForInEmissionView& view, detail::ForInQuota& q) {
  const auto& phis = *evaluation.phis;
  const auto& exceptions = *evaluation.exceptions;
  std::pmr::vector<const PhiBundle*> bundles(graph.edges.size(), nullptr, &q.memory);
  std::pmr::vector<LoopStepSite> sites(&q.memory);
  std::pmr::vector<std::uint8_t> refused(plan.loops.size(), 0, &q.memory);
  for (std::size_t b = 0; b < phis.bundles.size(); ++b) {
    q.Step(); const auto& bundle = phis.bundles[b];
    if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming)) bundles[edge->value] = &bundle;
    const auto* stage = std::get_if<ThrowCopies>(&exceptions.placements[b]);
    if (!stage || view.Suppresses(stage->edge)) continue;
    const auto member = plan.operations[stage->operation.value];
    if (!member) continue;
    const auto& loop = plan.loops[member->loop];
    if (stage->operation != loop.advance || !view.stages.before[loop.acquisition.value]) continue;
    for (std::uint32_t j = 0; j < bundle.count; ++j) {
      q.Step(); const auto c = bundle.first + j;
      const auto slot = exceptions.staging[c]; if (!slot) continue;
      const auto operand = normalize(phis.copies[c].source);
      const auto* value = std::get_if<ValueId>(&operand);
      if ((!evaluation.exception_emission.bundles.empty() && evaluation.exception_emission.bundles[b]) ||
          (value && (plan.values[value->value] || !HasRetainedCatchSnapshotValue(graph, evaluation, *value)))) {
        refused[member->loop] = 1;
        continue;
      }
      sites.push_back({member->loop, *stage, *slot, operand});
    }
  }
  const auto setup = [&](std::uint32_t i) -> std::optional<LoopStepSetup> {
    if (refused[i]) return {};
    const auto& loop = plan.loops[i];
    const auto& save = *view.stages.before[loop.acquisition.value];
    return LoopStepSetup{loop.header, save.handler, loop.acquisition,
        std::span{view.stages.assignments}.subspan(save.first, save.count), save.first};
  };
  const auto eligible = [&](EdgeId edge) {
    const auto& arc = graph.edges[edge.value];
    return !view.forwarded_blocks[arc.source.value] && !view.forwarded_blocks[arc.target.value];
  };
  view.step_stages = PlaceLoopStepStages(graph, evaluation, phis, bundles, dominators, sites, setup, normalize, eligible, q);
}

// Snapshot the terminal catch's operands before every original entry into an
// already verified transparent handler. The handler's control proof supplies
// the same payload and destination. Its spelling supplies no storage proof.
void IndexForwardedStages(const ValueProgram& graph, const EvaluationPlan& evaluation, const ForInPlan& plan,
    ForInEmissionView& view, detail::ForInQuota& q) {
  if (!evaluation.exceptions || !evaluation.phis || evaluation.result_saved) return;
  const auto& phis = *evaluation.phis;
  const auto& exceptions = *evaluation.exceptions;
  std::pmr::vector<std::size_t> outgoing(&q.memory);
  bool stages_needed = false;
  for (std::size_t b = 0; b < phis.bundles.size(); ++b) {
    q.Step(); const auto* stage = std::get_if<ThrowCopies>(&exceptions.placements[b]);
    if (!stage || !view.forwarded_blocks[graph.edges[stage->edge.value].source.value]) continue;
    outgoing.push_back(b);
    q.Step(phis.bundles[b].count);
    stages_needed |= StagedCopyCount(exceptions, phis, b) != 0;
  }
  if (!stages_needed) return;
  auto identified = AnalyzeValueIdentities(graph, q.Remaining());
  if (const auto* error = std::get_if<ValueSimplifyError>(&identified))
    q.Fail(*error == ValueSimplifyError::kResourceLimit ? ForInError::kResourceLimit :
        *error == ValueSimplifyError::kWorkLimit ? ForInError::kWorkLimit : ForInError::kCorrespondence);
  const auto& identities = std::get<ValueIdentities>(identified);
  q.memory.Retain(identities.allocated_bytes); q.Step(identities.work);
  const auto normalize = [&](const ValueOperand& input) {
    auto source = ResolveEvaluationOperand(evaluation, input);
    if (const auto* value = std::get_if<ValueId>(&source))
      source = ResolveEvaluationOperand(evaluation, identities.canonical[value->value]);
    return source;
  };
  auto available = VerifyPhasedValueFlow(graph, q.Remaining());
  if (const auto* error = std::get_if<ValueAvailabilityError>(&available))
    q.Fail(*error == ValueAvailabilityError::kResourceLimit ? ForInError::kResourceLimit :
        *error == ValueAvailabilityError::kWorkLimit ? ForInError::kWorkLimit : ForInError::kCorrespondence);
  const auto& flow = std::get<PhasedValueFlowProof>(available);
  q.memory.Retain(flow.allocated_bytes); q.Step(flow.work);

  struct Region { std::optional<ForwardedStageSite> save; bool refused = false; bool entered = false; };
  std::pmr::vector<Region> regions(view.loops.size(), {}, &q.memory);
  std::pmr::vector<StageAssignment> pending(&q.memory), assignments(&q.memory);
  for (const auto b : outgoing) {
    q.Step(); const auto& stage = std::get<ThrowCopies>(exceptions.placements[b]);
    const auto& edge = graph.edges[stage.edge.value];
    auto& region = regions[*view.forwarded_blocks[edge.source.value]];
    if (view.forwarded_blocks[edge.target.value] ||
        (!evaluation.exception_emission.bundles.empty() && evaluation.exception_emission.bundles[b])) {
      region.refused = true;
      continue;
    }
    const auto& bundle = phis.bundles[b];
    pending.clear();
    for (std::uint32_t j = 0; j < bundle.count; ++j) {
      q.Step(); const auto c = bundle.first + j;
      if (const auto slot = exceptions.staging[c]) pending.push_back({*slot, normalize(phis.copies[c].source)});
    }
    std::sort(pending.begin(), pending.end(), [&](const auto& a, const auto& b) {
      q.Step(); return a.slot < b.slot;
    });
    if (region.save) {
      const auto& first = *region.save;
      q.Step(first.count);
      region.refused |= first.handler != stage.handler || first.count != pending.size() ||
          !std::equal(pending.begin(), pending.end(), assignments.begin() + first.first);
    } else {
      q.Require(pending.size() <= UINT32_MAX - assignments.size(), ForInError::kResourceLimit);
      region.save = ForwardedStageSite{stage.edge, stage.handler, static_cast<std::uint32_t>(assignments.size()),
          static_cast<std::uint32_t>(pending.size())};
      q.Step(pending.size()); assignments.insert(assignments.end(), pending.begin(), pending.end());
    }
  }
  std::pmr::vector<EdgeId> incoming(&q.memory);
  for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
    q.Step(); const auto& edge = graph.edges[i];
    const auto owner = view.forwarded_blocks[edge.target.value];
    if (!owner || view.forwarded_blocks[edge.source.value]) continue;
    auto& region = regions[*owner]; if (!region.save || region.refused) continue;
    const auto op = graph.phases[edge.source.value].operation;
    if (edge.kind != FlowEdgeKind::kException || !op) { region.refused = true; continue; }
    for (const auto& assignment : std::span{assignments}.subspan(region.save->first, region.save->count)) {
      q.Step(); const auto* value = std::get_if<ValueId>(&assignment.source);
      if (value && (!HasRetainedCatchSnapshotValue(graph, evaluation, *value) ||
          !ValueAvailableAt(graph, flow.dominators, *value, edge.source, graph.ops[op->value].order))) {
        region.refused = true;
        break;
      }
    }
    if (region.refused || !region.save->count) continue;
    region.entered = true;
    incoming.push_back(EdgeId{i});
  }
  auto& result = view.stages;
  std::size_t total = 0;
  for (const auto edge : incoming) {
    q.Step(); const auto& arc = graph.edges[edge.value];
    const auto& region = regions[*view.forwarded_blocks[arc.target.value]];
    if (region.refused) continue;
    if (result.before.empty()) { q.Reserve(result.before, graph.ops.size()); result.before.resize(graph.ops.size()); }
    const auto op = *graph.phases[arc.source.value].operation;
    auto& site = result.before[op.value]; q.Require(!site);
    q.Require(region.save->count <= UINT32_MAX - total, ForInError::kResourceLimit);
    total += region.save->count;
    site = ForwardedStageSite{edge, region.save->handler, 0, region.save->count};
  }
  if (result.before.empty()) return;
  q.Reserve(result.assignments, total);
  for (auto& site : result.before) {
    q.Step(); if (!site) continue;
    const auto& saved = *regions[*view.forwarded_blocks[graph.edges[site->entry.value].target.value]].save;
    site->first = static_cast<std::uint32_t>(result.assignments.size());
    q.Step(saved.count);
    result.assignments.insert(result.assignments.end(), assignments.begin() + saved.first,
        assignments.begin() + saved.first + saved.count);
  }
  if (view.copies.empty()) q.Array(view.copies, graph.edges.size());
  for (const auto b : outgoing) {
    q.Step(); const auto& stage = std::get<ThrowCopies>(exceptions.placements[b]);
    const auto& region = regions[*view.forwarded_blocks[graph.edges[stage.edge.value].source.value]];
    if (region.entered && !region.refused) view.copies[stage.edge.value] = ForInCopyPlacement::kForwardedSnapshot;
  }
  IndexEnumerationSteps(graph, evaluation, plan, flow.dominators, normalize, view, q);
  for (const auto& demand : view.step_stages.demands) {
    q.Step(); view.copies[demand.placement.edge.value] = ForInCopyPlacement::kStepSnapshot;
  }
}

void SuppressInertTestCopies(const ValueProgram& graph, const EvaluationPlan& evaluation, const ForInPlan& plan,
    ForInEmissionView& view, detail::ForInQuota& q) {
  if (!evaluation.exceptions || !evaluation.phis || evaluation.result_saved) return;
  for (std::size_t b = 0; b < evaluation.phis->bundles.size(); ++b) {
    q.Step();
    const auto* stage = std::get_if<ThrowCopies>(&evaluation.exceptions->placements[b]);
    if (!stage || !evaluation.phis->bundles[b].count) continue;
    const auto member = plan.operations[stage->operation.value];
    if (!member || member->role != ForInRole::kDoneTest) continue;
    if (!evaluation.exception_emission.bundles.empty() && evaluation.exception_emission.bundles[b]) continue;
    // ForInPlan proved each predicate compares only the native key/done
    // domain with nullish constants, or tests a derived Boolean. The raw
    // comparison opcode's general exception edge cannot be taken here.
    if (view.copies.empty()) q.Array(view.copies, graph.edges.size());
    view.copies[stage->edge.value] = ForInCopyPlacement::kInertTest;
  }
}

ForInEmissionView Build(const ValueProgram& g, const ExceptionPlan& regions,
    const ExceptionControl& control, const ForInPlan& plan, const ForInEvents& events,
    detail::ForInQuota& q, const ProtocolForwarding* projected, const EvaluationPlan* evaluation) {
  const auto verified = VerifyForInEvents(g, plan, events, q.Remaining());
  if (const auto* error = std::get_if<ForInFailure>(&verified)) throw *error;
  q.Step(std::get<std::uint64_t>(verified));
  ForInEmissionView result;
  q.Reserve(result.loops, plan.loops.size());
  q.Reserve(result.continuations, control.skeleton.nodes.size()); result.continuations.resize(control.skeleton.nodes.size());
  q.Reserve(result.wrappers, control.skeleton.loops.size()); result.wrappers.resize(control.skeleton.loops.size());
  q.Reserve(result.forwarded_regions, regions.regions.size()); result.forwarded_regions.resize(regions.regions.size());
  q.Reserve(result.forwarded_operations, g.ops.size()); result.forwarded_operations.resize(g.ops.size());
  q.Reserve(result.forwarded_blocks, g.blocks.size()); result.forwarded_blocks.resize(g.blocks.size());
  std::pmr::vector<std::optional<ControlId>> nodes(g.blocks.size(), {}, &q.memory);
  std::pmr::vector<std::optional<LoopId>> headers(g.blocks.size(), {}, &q.memory);
  for (std::uint32_t n = 0; n < control.units.size(); ++n) {
    q.Step(); if (const auto* phase = std::get_if<PhaseControlUnit>(&control.units[n])) {
      q.Require(phase->block.value < nodes.size() && !nodes[phase->block.value]); nodes[phase->block.value] = ControlId{n};
    }
  }
  for (std::uint32_t l = 0; l < control.skeleton.loops.size(); ++l) {
    q.Step(); const auto h = control.skeleton.loops[l].header.value;
    q.Require(h < control.units.size(), ForInError::kExit);
    const auto* phase = std::get_if<PhaseControlUnit>(&control.units[h]);
    q.Require(phase && !headers[phase->block.value], ForInError::kExit);
    headers[phase->block.value] = LoopId{l};
  }
  ExceptionForwarding forwarding;
  if (!plan.forwarding.empty()) {
    auto summarized = AnalyzeExceptionForwarding(g, q.Remaining());
    if (const auto* error = std::get_if<ForInFailure>(&summarized)) throw *error;
    forwarding = std::get<ExceptionForwarding>(std::move(summarized));
    q.memory.Retain(forwarding.allocated_bytes); q.Step(forwarding.work);
  }
  std::pmr::vector<std::optional<std::uint32_t>> acquisitions(g.ops.size(), {}, &q.memory);
  for (std::uint32_t i = 0; i < plan.loops.size(); ++i) {
    q.Step(); const auto& loop = plan.loops[i]; const auto& event = events.loops[i];
    q.witness = {ForInError::kCorrespondence, loop.acquisition};
    std::optional<LoopId> id;
    if (loop.execution == ForInExecution::kRepeat) {
      id = headers[loop.header.value];
      q.Require(id && !result.wrappers[id->value], ForInError::kExit);
      result.wrappers[id->value] = i;
    }
    const auto branch_block = g.edges[loop.body_edge.value].source;
    q.Require(nodes[branch_block.value], ForInError::kDone);
    const auto decision = *nodes[branch_block.value]; const auto& node = control.skeleton.nodes[decision.value];
    q.Require(node.arms && !node.decision, ForInError::kDone);
    const auto arm = g.edges[loop.body_edge.value].kind == FlowEdgeKind::kTaken ? node.arms->taken : node.arms->fallthrough;
    // An empty selected arm continues at the already-verified join. This is
    // ControlPlan's edge interpretation, not a new follow-selection rule.
    const auto body = arm || !id ? arm : node.next;
    if (id) q.Require(body, ForInError::kExit);
    EnumerationException exception = PhysicalCatch{event.acquisition.exceptional_exit};
    const auto& exit = g.exceptional_exits[event.acquisition.exceptional_exit.value];
    const auto& advance = g.exceptional_exits[event.advance.exceptional_exit.value];
    if (exit.handler != advance.handler) {
      q.Require(exit.handler.has_value() && !forwarding.blocks.empty(), ForInError::kCatchState);
      const auto h = exit.handler->entry;
      q.Require(h.value < forwarding.blocks.size() && forwarding.blocks[h.value], ForInError::kExceptionCorrespondence);
      const auto& f = *forwarding.blocks[h.value];
      q.Require(f.destination == advance.handler, ForInError::kCatchState);
      exception = ForwardedExceptionRoute{event.acquisition.exceptional_exit, h, f.payload, f.destination};
      acquisitions[loop.acquisition.value] = i;
    }
    auto exhausted = g.edges[loop.done_edge.value].kind == FlowEdgeKind::kTaken
        ? node.arms->taken : node.arms->fallthrough;
    // A synthetic loop transfer already represents the implicit exhaustion
    // edge. An owned arm may additionally contain original source actions.
    if (id && exhausted && std::holds_alternative<LoopTransfer>(control.skeleton.nodes[exhausted->value].synthetic))
      exhausted.reset();
    result.loops.push_back({id, decision, body, exception, id.has_value(), exhausted});
  }
  for (const auto& node : control.skeleton.nodes) {
    q.Step(); const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic);
    if (!transfer || transfer->kind != LoopTransferKind::kBreak || !result.wrappers[transfer->loop.value]) continue;
    const auto i = *result.wrappers[transfer->loop.value];
    const auto* source = std::get_if<EdgeId>(&transfer->source);
    if (!source || source->value >= control.arcs.size() || control.arcs[source->value].edge != plan.loops[i].done_edge)
      result.loops[i].exhaustion_only = false;
  }
  // Protected scopes are indexed by instruction. Each throwing operation in a
  // removed wrapper must use its same-payload route. Its handler is checked
  // separately, including the terminal rethrow's own destination.
  for (const auto& exit : g.exceptional_exits) {
    q.Step(); if (!exit.handler) continue;
    const auto op = exit.op; const auto site = g.phases[g.ops[op.value].block.value].instruction.value;
    q.Require(site < regions.layout.scopes.size()); const auto scope = regions.layout.scopes[site];
    if (acquisitions[op.value]) {
      q.Require(scope && scope->part == CatchPart::kProtected, ForInError::kCatchState);
      const auto i = *acquisitions[op.value]; auto& owner = result.forwarded_regions[scope->region.value];
      q.Require(!owner || *owner == i, ForInError::kCatchState); owner = i;
    }
  }
  for (const auto& exit : g.exceptional_exits) {
    q.Step(); if (!exit.handler) continue;
    const auto site = g.phases[g.ops[exit.op.value].block.value].instruction.value;
    const auto scope = regions.layout.scopes[site];
    if (scope && scope->part == CatchPart::kProtected && result.forwarded_regions[scope->region.value]) {
      q.witness.operation = exit.op;
      // Another throwing operation protected by the same transparent region
      // (e.g. the RHS property read) is re-raised unchanged to the forward's
      // destination (or the caller): exactly its route without the region.
      // Recovery checks its source action against that destination.
      const auto i = *result.forwarded_regions[scope->region.value];
      const auto& route = std::get<ForwardedExceptionRoute>(result.loops[i].acquisition);
      q.Require(acquisitions[exit.op.value] == result.forwarded_regions[scope->region.value] ||
          (exit.handler && exit.handler->entry == route.handler), ForInError::kCatchState);
    }
  }
  // Each physical handler entry is visited once. Shared entries must agree on
  // payload/destination; every incoming exception edge is checked below.
  std::pmr::vector<WorkBlockId> pending(&q.memory); pending.reserve(g.blocks.size());
  std::pmr::vector<std::uint8_t> queued(g.blocks.size(), 0, &q.memory);
  std::pmr::vector<std::uint8_t> chains(control.skeleton.nodes.size(), 0, &q.memory);
  for (std::uint32_t r = 0; r < result.forwarded_regions.size(); ++r) {
    q.Step(); if (!result.forwarded_regions[r]) continue;
    const auto i = *result.forwarded_regions[r]; auto& route = std::get<ForwardedExceptionRoute>(result.loops[i].acquisition);
    q.Require(r < control.regions.size(), ForInError::kExceptionCorrespondence);
    if (!control.regions[r]) {
      // A sealed topology already removed this transparent handler. Borrow
      // its same-payload route; the protocol projection remains its sole owner.
      // Ordinary missing wrappers and unproved dispatch still refuse.
      q.Require(r < control.region_roles.size() && control.region_roles[r] == ExceptionRegionRole::kForwardedTry && projected &&
          r < projected->regions.size() && projected->regions[r] == forwarding.blocks[route.handler.value] &&
          route.exit.value < projected->exits.size() && projected->exits[route.exit.value] == TryId{r} &&
          route.handler.value < projected->blocks.size() && projected->blocks[route.handler.value] == TryId{r},
          ForInError::kExceptionCorrespondence);
      route.owner = ForwardingOwner::kProtocolProjection;
      continue;
    }
    const auto& region = *control.regions[r];
    result.continuations[region.wrapper.value] = EnumerationContinuation{region.body};
    std::optional<ControlId> at = region.body;
    while (at) {
      q.Step(); q.Require(!chains[at->value], ForInError::kExit); chains[at->value] = 1;
      const auto& node = control.skeleton.nodes[at->value];
      if (!node.next) result.continuations[at->value] = EnumerationContinuation{control.skeleton.nodes[region.wrapper.value].next};
      at = node.next;
    }
    if (!queued[route.handler.value]) { queued[route.handler.value] = 1; pending.push_back(route.handler); }
    while (!pending.empty()) {
      q.Step(); const auto b = pending.back(); pending.pop_back();
      if (result.forwarded_blocks[b.value]) continue;
      q.Require(forwarding.blocks[b.value] && forwarding.blocks[b.value]->payload == route.payload &&
          forwarding.blocks[b.value]->destination == route.destination, ForInError::kExceptionCorrespondence);
      result.forwarded_blocks[b.value] = i;
      const auto& block = g.blocks[b.value];
      for (std::uint32_t o = 0; o < block.op_count; ++o) { q.Step(); result.forwarded_operations[block.first_op.value + o] = i; }
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        q.Step(); const auto& edge = g.edges[block.first_edge.value + e];
        if (edge.kind == FlowEdgeKind::kException) {
          // The universal forwarding summary already proves this terminal
          // rethrow. Its destination keeps its own physical catch scope.
          q.Require(route.destination && edge.target == route.destination->entry,
              ForInError::kExceptionCorrespondence);
          continue;
        }
        if (!queued[edge.target.value]) { queued[edge.target.value] = 1; pending.push_back(edge.target); }
      }
    }
  }
  for (const auto& edge : g.edges) {
    q.Step(); if (!result.forwarded_blocks[edge.target.value] || result.forwarded_blocks[edge.source.value]) continue;
    q.Require(edge.kind == FlowEdgeKind::kException, ForInError::kExceptionCorrespondence);
    const auto& phase = g.phases[edge.source.value];
    const auto i = *result.forwarded_blocks[edge.target.value];
    const auto& route = std::get<ForwardedExceptionRoute>(result.loops[i].acquisition);
    q.Require(phase.operation && (acquisitions[phase.operation->value] || edge.target == route.handler),
        ForInError::kCatchState);
  }
  if (evaluation) {
    SuppressInertTestCopies(g, *evaluation, plan, result, q);
    IndexForwardedStages(g, *evaluation, plan, result, q);
  }
  result.allocated_bytes = q.memory.Peak(); result.work = q.initial - q.remaining;
  return result;
}
}
std::variant<ForInEmissionView, ForInFailure> BuildForInEmissionView(const ValueProgram& g,
    const ExceptionPlan& regions, const ExceptionControl& control, const ForInPlan& plan,
    const ForInEvents& events, SemanticBudget budget, const ProtocolForwarding* projected,
    const EvaluationPlan* evaluation) {
  detail::ForInQuota q(budget);
  try { return Build(g, regions, control, plan, events, q, projected, evaluation); }
  catch (ForInFailure error) { return error; }
  catch (const std::bad_alloc&) { q.witness.kind = ForInError::kResourceLimit; return q.witness; }
  catch (const std::length_error&) { q.witness.kind = ForInError::kResourceLimit; return q.witness; }
}
std::variant<std::uint64_t, ForInFailure> VerifyForInCopyState(const ValueProgram& g,
    const EvaluationPlan& evaluation, const ForInEmissionView& view, SemanticBudget budget) {
  detail::ForInQuota q(budget);
  try {
    q.Require(evaluation.for_in && view.loops.size() == evaluation.for_in->loops.size());
    for (std::uint32_t i = 0; i < evaluation.for_in->step_prefixes.size(); ++i) {
      q.Step(); if (!evaluation.for_in->step_prefixes[i]) continue;
      // There is no language statement between the native loop header and
      // its next event. An outstanding materialization belongs to a different
      // projection; emitting it in the body loses exhaustion and throw paths.
      q.witness.operation = OpId{i};
      const auto kind = evaluation.operations[i].kind;
      q.Require(kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure, ForInError::kCatchState);
    }
    q.witness.operation.reset();
    if (evaluation.phis) for (std::size_t b = 0; b < evaluation.phis->bundles.size(); ++b) {
      q.Step(); const auto& bundle = evaluation.phis->bundles[b];
      const auto* edge = std::get_if<EdgeId>(&bundle.incoming); if (!edge) continue;
      if (view.Suppresses(*edge)) continue;
      q.witness.edge = *edge;
      if (evaluation.exceptions) if (const auto* caught = std::get_if<ThrowCopies>(&evaluation.exceptions->placements[b])) {
        q.Require(caught->operation.value < evaluation.for_in->operations.size(), ForInError::kCorrespondence);
        if (const auto member = evaluation.for_in->operations[caught->operation.value]) {
          q.Require(member->loop < evaluation.for_in->loops.size(), ForInError::kCorrespondence);
          const auto& loop = evaluation.for_in->loops[member->loop];
          if (caught->operation == loop.acquisition || caught->operation == loop.advance) {
            q.witness.acquisition = loop.acquisition;
            q.witness.operation = caught->operation;
            // Neither implicit event has an independent staging slot.
            q.Step(bundle.count);
            q.Require(StagedCopyCount(*evaluation.exceptions, *evaluation.phis, b) == 0,
                ForInError::kCatchState);
          }
        }
      }
      const auto& original = g.edges[edge->value];
      if (view.forwarded_blocks[original.source.value] || view.forwarded_blocks[original.target.value]) {
        const auto l = view.forwarded_blocks[original.source.value] ?
            *view.forwarded_blocks[original.source.value] : *view.forwarded_blocks[original.target.value];
        q.witness.acquisition = evaluation.for_in->loops[l].acquisition;
        if (evaluation.exceptions) if (const auto* caught = std::get_if<ThrowCopies>(&evaluation.exceptions->placements[b])) {
          q.witness.operation = caught->operation;
          // Identity and protocol occurrences remain in the verified bundle
          // for correspondence. They need no save at the removed handler.
          q.Step(bundle.count);
          q.Require(StagedCopyCount(*evaluation.exceptions, *evaluation.phis, b) == 0,
              ForInError::kCatchState);
        }
        q.Require(bundle.schedule.steps.empty(), ForInError::kCatchState);
      }
    }
    return q.initial - q.remaining;
  } catch (ForInFailure error) { return error;
  } catch (const std::bad_alloc&) { return ForInFailure{ForInError::kResourceLimit};
  } catch (const std::length_error&) { return ForInFailure{ForInError::kResourceLimit}; }
}
std::variant<std::uint64_t, ForInFailure> VerifyForInEmissionView(const ValueProgram& g,
    const ExceptionPlan& regions, const ExceptionControl& control, const ForInPlan& plan,
    const ForInEvents& events, const ForInEmissionView& view, SemanticBudget budget,
    const ProtocolForwarding* projected, const EvaluationPlan* evaluation) {
  auto built = BuildForInEmissionView(g, regions, control, plan, events, budget, projected, evaluation);
  if (const auto* error = std::get_if<ForInFailure>(&built)) return *error;
  const auto& actual = std::get<ForInEmissionView>(built);
  auto remaining = budget.work - actual.work;
  for (const auto count : {view.continuations.size(), view.loops.size(), view.wrappers.size(),
      view.forwarded_regions.size(), view.forwarded_blocks.size(), view.forwarded_operations.size()}) {
    if (count > remaining) return ForInFailure{ForInError::kWorkLimit};
    remaining -= count;
  }
  if (actual.continuations != view.continuations || actual.loops != view.loops || actual.wrappers != view.wrappers ||
      actual.forwarded_regions != view.forwarded_regions || actual.forwarded_blocks != view.forwarded_blocks ||
      actual.forwarded_operations != view.forwarded_operations) return ForInFailure{ForInError::kCorrespondence};
  if (evaluation) {
    for (const auto count : {view.stages.before.size(), view.stages.assignments.size(), view.copies.size(),
        view.step_stages.edges.size(), view.step_stages.slots.size(), view.step_stages.demands.size()}) {
      if (count > remaining) return ForInFailure{ForInError::kWorkLimit};
      remaining -= count;
    }
    if (actual.stages != view.stages || actual.step_stages != view.step_stages || actual.copies != view.copies)
      return ForInFailure{ForInError::kCorrespondence};
  }
  return budget.work - remaining;
}
}
