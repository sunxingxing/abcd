// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_topology.h"
#include "protocol_performance.h"
#include "iterator_continuation.h"
#include "for_of_scope.h"
#include "forward_value_regions.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ExceptionControlError;
void Require(bool valid, Error error) { if (!valid) throw error; }
// Keep a certified RETURN corridor together in forward layouts. A ready
// NEXT sibling interleaved with its cleanup would introduce cross-label
// entries. Preferences never override dependencies or create new edges.
ForwardOrderGroupIndex YieldOrder(const ValueProgram& graph, const PhasedValueInput& input,
                                  const ExceptionTopology& topology) {
  const auto& control = topology.mapping;
  struct Corridor { abc::CodeOffset begin, end; };
  std::vector<Corridor> routes;
  // Reuse the terminal-to-suspension associations from exception
  // projection. Ordinary functions do not allocate a group index.
  for (const auto& exit : topology.loops.yield_exits) {
    const auto suspension = exit.suspension.value;
    Require(suspension < graph.phases.size(), Error::kStructure);
    const auto op = graph.phases[suspension].operation;
    Require(op && op->value < graph.ops.size(), Error::kStructure);
    const auto* yield = std::get_if<ValueYield>(&graph.ops[op->value].operation);
    Require(yield && yield->origin.Get().return_route && yield->origin.Get().return_route->completion, Error::kStructure);
    // Include the preserving return itself. Scheduling NEXT after the
    // payload load but before its return can split the cleanup across labels.
    routes.push_back({yield->origin.Get().create, *yield->origin.Get().return_route->completion});
  }
  if (routes.empty()) return {};
  std::ranges::sort(routes, {}, &Corridor::begin);
  ForwardOrderGroupIndex result;
  result.count = routes.size();
  result.offsets.reserve(control.units.size() + 1);
  for (const auto& unit : control.units) {
    result.offsets.push_back(static_cast<std::uint32_t>(result.groups.size()));
    const auto source = SinglePassSource(graph, control, unit);
    Require(source.value < input.flow.nodes.size(), Error::kStructure);
    const auto index = input.flow.nodes[source.value].instruction.value;
    Require(index < input.flow.instructions.size(), Error::kStructure);
    const auto& site = input.flow.instructions[index];
    const auto pc = site.origin.value_or(site.pc);
    const auto end = std::ranges::upper_bound(routes, pc, {}, &Corridor::begin);
    if (end == routes.begin() || pc > std::prev(end)->end) continue;
    result.groups.push_back({static_cast<std::uint32_t>(std::prev(end) - routes.begin())});
  }
  result.offsets.push_back(static_cast<std::uint32_t>(result.groups.size()));
  return result;
}
Error Translate(ControlError error) {
  switch (error) {
    case ControlError::kRevision: return Error::kRevision;
    case ControlError::kCycle: return Error::kCycle;
    case ControlError::kCrossEntry: return Error::kCrossEntry;
    case ControlError::kWorkLimit: return Error::kWorkLimit;
    case ControlError::kResourceLimit: return Error::kResourceLimit;
    case ControlError::kInvalidGraph: case ControlError::kUncoveredBlock:
    case ControlError::kIrreducible: case ControlError::kLoopExits: return Error::kStructure;
  }
  return Error::kStructure;
}
void CheckInput(const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions) {
  const auto checked = VerifyExceptionPlan(body, graph, input, regions);
  if (const auto* error = std::get_if<ExceptionPlanError>(&checked)) {
    switch (*error) {
      case ExceptionPlanError::kResourceLimit: throw Error::kResourceLimit;
      case ExceptionPlanError::kWorkLimit: throw Error::kWorkLimit;
      case ExceptionPlanError::kRevision: throw Error::kRevision;
      case ExceptionPlanError::kInput: case ExceptionPlanError::kLayout:
      case ExceptionPlanError::kBinding: case ExceptionPlanError::kTransfer: throw Error::kInput;
    }
  }
}
void CheckProtocolOwnership(const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions, const VerifiedProtocolRegionOwnership* protocols) {
  if (!protocols) return;
  if (protocols->MatchesPrepared(body, graph, input, regions)) {
    MethodPerformanceScope performance(MethodPhase::kCloseReuse);
    if (performance) {
      const auto& summary = protocols->Summary();
      const auto* ports = summary.completion_ports.get();
      performance.Analysis(ProtocolPerformanceInput(graph, input, summary.replay,
          ports ? std::optional{ports->refused_region} : std::nullopt,
          ports ? &ports->refused_exits : nullptr), false);
    }
    return;
  }
  const auto checked = VerifyCloseCompletion(body, protocols->Profile(), graph, input, regions,
      protocols->Keys(), protocols->Scan(), protocols->Summary(), protocols->Contract());
  if (const auto* failure = std::get_if<CloseCompletionFailure>(&checked))
    throw failure->kind == CloseCompletionError::kResourceLimit ? Error::kResourceLimit :
        failure->kind == CloseCompletionError::kWorkLimit ? Error::kWorkLimit : Error::kStructure;
}
template <typename T> void Compare(const std::vector<T>& expected, const std::vector<T>& actual) {
  Require(expected.size() == actual.size(), Error::kStructure);
  for (std::size_t i = 0; i < expected.size(); ++i) {
    Require(expected[i] == actual[i], Error::kStructure);
  }
}
// A protected body and its handler are separate forward components. Constrain
// their enclosing try in the declaration's component, keeping the actual
// creation sites for CellLifetimes and the independent tree check.
ForwardCaptureScopeDemand CaptureAnchors(const ExceptionTopology& topology,
    const ExceptionPlan& plan, ForwardCaptureScopeDemand demand, std::vector<WorkBlockId>& projected) {
  // Both projections publish phase units in original block order before
  // appending wrappers. Native closes compact that prefix by removing their
  // private phases. Look up the surviving unit instead of reusing the block ID.
  const auto unit = [&](WorkBlockId block) -> WorkBlockId {
    const auto& units = topology.mapping.units;
    const auto at = std::lower_bound(units.begin(), units.end(), block,
        [](const ExceptionControlUnit& candidate, WorkBlockId wanted) {
          const auto* phase = std::get_if<PhaseControlUnit>(&candidate);
          return phase && phase->block < wanted;
        });
    Require(at != units.end(), Error::kStructure);
    const auto* phase = std::get_if<PhaseControlUnit>(&*at);
    Require(phase && phase->block == block, Error::kStructure);
    const auto index = static_cast<std::size_t>(at - units.begin());
    Require(index < topology.owners.size(), Error::kStructure);
    return {static_cast<std::uint32_t>(index)};
  };
  const auto declaration_unit = unit(demand.declaration);
  const auto declaration = topology.owners[declaration_unit.value];
  projected.reserve(demand.captures.size());
  for (const auto capture : demand.captures) {
    projected.push_back(unit(capture));
  }
  if (std::ranges::all_of(projected, [&](WorkBlockId at) {
        return topology.owners[at.value] == declaration;
      })) return {declaration_unit, projected};
  struct Anchor {
    std::optional<TryId> enclosing;
    bool emitted = false;
  };
  std::vector<Anchor> anchors;
  anchors.resize(topology.mapping.regions.size());
  // Parents precede children. One pass shares the outermost enclosing
  // wrapper across all captures, even in deeply nested handlers.
  for (const auto id : plan.layout.source_order) {
    Require(id.value < anchors.size(), Error::kStructure);
    const auto& region = topology.mapping.regions[id.value];
    if (!region) continue;
    Require(region->wrapper.value < topology.owners.size(), Error::kStructure);
    const auto parent = topology.owners[region->wrapper.value];
    if (parent == declaration) anchors[id.value].enclosing = id;
    else if (parent) {
      Require(parent->value < anchors.size(), Error::kStructure);
      anchors[id.value].enclosing = anchors[parent->value].enclosing;
    }
  }
  std::size_t count = 0;
  for (const auto capture : projected) {
    const auto region = topology.owners[capture.value];
    if (region == declaration) {
      projected[count++] = capture;
      continue;
    }
    Require(region && region->value < anchors.size(), Error::kCrossEntry);
    const auto outer = anchors[region->value].enclosing;
    Require(outer.has_value(), Error::kCrossEntry);
    if (anchors[outer->value].emitted) continue;
    anchors[outer->value].emitted = true;
    projected[count++] = {topology.mapping.regions[outer->value]->wrapper.value};
  }
  projected.resize(count);
  return {declaration_unit, projected};
}
void LoopEntries(ExceptionControl& mapping, const ControlPlan& plan) {
  // O(V+R+L): a try arm beginning at a loop header enters its wrapper once;
  // the loop body itself still starts at the original projected node.
  std::vector<std::optional<ControlId>> wrappers;
  wrappers.resize(mapping.units.size());
  for (const auto& loop : plan.loops) {
    Require(loop.header.value < wrappers.size(), Error::kStructure);
    wrappers[loop.header.value] = loop.wrapper;
  }
  for (auto& region : mapping.regions) {
    if (!region) continue;
    if (wrappers[region->body.value]) region->body = *wrappers[region->body.value];
    if (wrappers[region->handler.value]) region->handler = *wrappers[region->handler.value];
  }
}
bool IsSourceFreeRoot(const ValueProgram& graph, const ExceptionFlow& flow,
                      const ExceptionControlUnit& unit) {
  if (const auto* phase = std::get_if<PhaseControlUnit>(&unit))
    return graph.phases[phase->block.value].reachability == PhaseReachability::kUnreachable;
  const auto* close = std::get_if<ProtocolCloseUnit>(&unit);
  if (!close || close->pending.kind != PendingCompletionKind::kThrow) return false;
  Require(close->entry.source.value < flow.nodes.size(), Error::kStructure);
  const auto& source = flow.nodes[close->entry.source.value];
  Require(close->entry.successor < source.successor_count, Error::kStructure);
  return source.successors[close->entry.successor].kind == ExceptionArcKind::kException;
}
void ForwardEntries(const ValueProgram& graph, const ExceptionFlow& flow, ExceptionTopology& topology,
    const ControlPlan& plan) {
  const auto& entries = plan.forward_regions->entries;
  Require(entries.size() >= topology.entries.size(), Error::kStructure);
  std::vector<std::optional<ControlId>> wrappers;
  wrappers.resize(topology.mapping.units.size());
  auto& inactive = topology.mapping.inactive_controls;
  std::size_t inactive_count = 0;
  for (std::size_t i = 0; i < topology.entries.size(); ++i) {
    const auto root = topology.entries[i].value;
    Require(root < wrappers.size() && !wrappers[root], Error::kStructure);
    wrappers[root] = entries[i];
    if (!IsSourceFreeRoot(graph, flow, topology.mapping.units[root])) continue;
    const auto& part = plan.forward_regions->components[i];
    Require(i != 0 && part.entry.value == root && part.count == 1 && topology.blocks[root].arc_count == 0,
        Error::kStructure);
    inactive_count += 1 + plan.nodes[root].next.has_value();
  }
  // The normal layout has shells for separate roots. A proven exception-only
  // close keeps all runtime completions in its native protocol; only the
  // source scaffolding around that unit belongs to this omission list.
  inactive.resize(inactive_count);
  std::size_t placed = 0;
  if (inactive_count) for (std::size_t i = 0; i < topology.entries.size(); ++i) {
    const auto root = topology.entries[i].value;
    if (!IsSourceFreeRoot(graph, flow, topology.mapping.units[root])) continue;
    inactive[placed++] = entries[i];
    if (const auto terminal = plan.nodes[root].next) inactive[placed++] = *terminal;
  }
  for (auto& region : topology.mapping.regions) {
    if (!region) continue;
    Require(wrappers[region->body.value] && wrappers[region->handler.value], Error::kStructure);
    region->body = *wrappers[region->body.value];
    region->handler = *wrappers[region->handler.value];
  }
}
std::vector<ControlNodeId> Roots(const ExceptionTopology& topology) {
  std::vector<ControlNodeId> roots;
  roots.resize(topology.entries.size());
  for (std::size_t i = 0; i < roots.size(); ++i) {
    roots[i] = {topology.entries[i].value};
  }
  return roots;
}
void ProtocolLoopLayout(const ValueProgram& graph, ControlGraphView view,
    ExceptionTopology& topology, std::span<const ControlNodeId> roots,
    const IteratorContinuationProof* continuations) {
  auto discovered = BuildLoopForest(view, roots, &topology.loops.dominance);
  if (const auto* failure = std::get_if<LoopError>(&discovered)) {
    if (*failure == LoopError::kResourceLimit) throw Error::kResourceLimit;
    if (*failure == LoopError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kStructure;
  }
  auto forest = std::get<LoopForest>(std::move(discovered));
  if (forest.loops.empty()) {
    topology.loops.dominance = {};
    return;
  }
  topology.loops.loops = std::move(forest.loops);
  topology.loops.owners = std::move(forest.owners);
  if (continuations) topology.loop_exit_constraints = IteratorContinuationConstraints(
      graph, topology.mapping, *continuations);
  ExtendLoopExitCorridors(view, roots, topology.loops, topology.loop_exit_constraints);
  topology.scoped_entries.resize(roots.size());
  for (std::size_t i = 0; i < roots.size(); ++i) {
    topology.scoped_entries[i] = {roots[i], {}};
  }
}
void CheckProjection(const ValueProgram& graph, const ExceptionFlow& flow, ExceptionTopology& topology,
                     const ExceptionControl& actual) {
  const ControlGraphView view{ControlProjection{graph.revision, graph.cfg_revision, topology.blocks, topology.edges}};
  Require(actual.skeleton.loops.size() == topology.loops.loops.size(), Error::kStructure);
  Require(topology.nested_transfers.empty() || actual.skeleton.forward_regions, Error::kStructure);
  if (actual.skeleton.forward_regions) {
    if (actual.skeleton.loops.empty()) {
      const auto roots = Roots(topology);
      VerifyScopedForwardControl(view, roots, topology.nested_transfers, actual.skeleton);
    } else {
      VerifyLoopForwardControl(view, topology.scoped_entries, std::move(topology.loops), actual.skeleton,
          topology.nested_transfers, topology.loop_exit_constraints);
    }
    ForwardEntries(graph, flow, topology, actual.skeleton);
  } else if (actual.skeleton.loops.empty()) VerifyControlSkeleton(view, topology.entries, actual.skeleton);
  else {
    VerifyScopedLoopControl(view, topology.scoped_entries, std::move(topology.loops),
        actual.skeleton, topology.loop_exit_constraints);
    LoopEntries(topology.mapping, actual.skeleton);
  }
  const auto& mapping = topology.mapping;
  Compare(mapping.units, actual.units);
  Compare(mapping.arcs, actual.arcs);
  Compare(mapping.regions, actual.regions);
  Compare(mapping.inactive_phases, actual.inactive_phases);
  Compare(mapping.inactive_controls, actual.inactive_controls);
  Compare(mapping.region_roles, actual.region_roles);
  Compare(mapping.forwarded_enclosures, actual.forwarded_enclosures);
  Compare(mapping.protocol_ports, actual.protocol_ports);
}
}
std::variant<ExceptionControl, ExceptionControlError, ExceptionControlFailure, ExceptionControlRegionFailure> BuildExceptionControl(
    const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions,
    const VerifiedProtocolRegionOwnership* protocols,
    std::shared_ptr<const IteratorContinuationProof> continuations,
    std::shared_ptr<const SinglePassScopes> single_pass, TryExitMode exit_mode,
    std::optional<LexicalScopeDemand> scope) {
  const MethodPerformanceScope performance(MethodPhase::kControl);
  try {
    CheckInput(body, graph, input, regions);
    CheckProtocolOwnership(body, graph, input, regions, protocols);
    if (continuations) {
      Require(protocols != nullptr, Error::kInput);
      auto checked = VerifyIteratorContinuations(body, graph, input, regions, *protocols, *continuations);
      if (const auto* f = std::get_if<ForOfPlacementFailure>(&checked))
        throw f->kind == ForOfPlacementError::kResourceLimit ? Error::kResourceLimit :
            f->kind == ForOfPlacementError::kWorkLimit ? Error::kWorkLimit : Error::kStructure;
    }
    std::optional<ControlLoopScopeDemand> loop_scope;
    if (scope) {
      if (const auto* demand = std::get_if<ControlLoopScopeDemand>(&*scope)) loop_scope = *demand;
      Require(!loop_scope || (!protocols && !single_pass && !continuations), Error::kInput);
    }
    auto topology = protocols?ProjectProtocolControl(graph,regions,input,*protocols,continuations):
        ProjectExceptionControl(graph, regions, exit_mode, loop_scope);
    // The ordinary route may report a multi-exit region for the completion
    // retry. A proposed forwarding tail cannot itself publish ordinary control.
    Require(protocols || !regions.layout.requires_forwarding, Error::kStructure);
    const ControlGraphView view{ControlProjection{graph.revision, graph.cfg_revision, topology.blocks, topology.edges}};
    const bool discover_protocol_loops = protocols && topology.ports.empty();
    if (discover_protocol_loops) {
      const auto roots = Roots(topology);
      ProtocolLoopLayout(graph, view, topology, roots, continuations.get());
    }
    // A shared continuation belongs to one lexical scope. Keep the same
    // projection and replace only the failed structured ownership proposal.
    const auto fallback = single_pass ? ControlFallback::kNone : ControlFallback::kForward;
    // The ordinary exception projection preserves the original phase-block
    // prefix. These values can identify closed joins needing an enclosing
    // selection without rebuilding the projection or analyzing its operands.
    const auto phased_values = protocols ? std::span<const analysis::ValueDefinition>{} :
        std::span<const analysis::ValueDefinition>{graph.values};
    auto skeleton = [&] {
      try {
        std::vector<WorkBlockId> projected;
        std::optional<ForwardCaptureScopeDemand> captures;
        if (const auto* deferred = scope ? std::get_if<ForwardCaptureScopeDemand>(&*scope) : nullptr)
          captures = CaptureAnchors(topology, regions, *deferred, projected);
        if (!topology.loops.loops.empty()) {
          auto groups = YieldOrder(graph, input, topology);
          return BuildLoopControl(view, topology.scoped_entries, std::move(topology.loops), fallback,
              topology.nested_transfers, topology.loop_exit_constraints, captures, &groups);
        }
        if (captures || !topology.nested_transfers.empty()) {
          const auto roots = Roots(topology);
          const auto groups = single_pass ? BuildSinglePassOrderGroups(graph, topology.mapping, *single_pass) :
              YieldOrder(graph, input, topology);
          return BuildScopedForwardControl(view, roots, topology.nested_transfers,
              {.phased_values = phased_values, .capture = captures, .groups = groups.View()});
        }
        try { return BuildControlSkeleton(view, topology.entries); }
        catch (const ControlFailure& failure) {
          if (fallback != ControlFallback::kForward || failure.kind != ControlError::kCrossEntry) throw;
          try {
            const auto roots = Roots(topology);
            const auto groups = YieldOrder(graph, input, topology);
            return BuildScopedForwardControl(view, roots, {},
                {.phased_values = phased_values, .groups = groups.View()});
          } catch (ControlError error) {
            if (error == ControlError::kResourceLimit || error == ControlError::kWorkLimit) throw;
            throw failure;
          }
        }
      }
      catch (ControlFailure& failure) {
        const auto locate = [&](ControlLocation& location) {
          if (location.origin != ControlOriginKind::kBlock) return;
          if (location.node >= topology.mapping.units.size()) throw Error::kStructure;
          std::visit([&](const auto& unit) {
            using T = std::decay_t<decltype(unit)>;
            if constexpr (std::is_same_v<T, PhaseControlUnit>) {
              location.origin = ControlOriginKind::kPhase; location.source = unit.block.value;
              const auto& phase = graph.phases[unit.block.value];
              const auto& instruction = input.flow.instructions[phase.instruction.value];
              location.working_pc = instruction.pc;
              location.pc = instruction.origin.value_or(instruction.pc);
            } else if constexpr(std::is_same_v<T, ProtocolCloseUnit>) {
              location.origin=ControlOriginKind::kProtocolClose;location.source=unit.protocol.value;
            } else {
              location.origin = std::is_same_v<T, TryControlUnit> ? ControlOriginKind::kTry : ControlOriginKind::kTryExit;
              location.source = unit.region.value;
            }
          }, topology.mapping.units[location.node]);
        };
        MapControlLocations(failure.control, locate);
        throw ExceptionControlFailure{Translate(failure.kind), std::move(failure)};
      }
    }();
    // Layout scratch is gone. Independent verification must fit alongside
    // both the projected topology and the surviving skeleton.
    if (skeleton.forward_regions) ForwardEntries(graph, input.flow, topology, skeleton);
    else if(discover_protocol_loops) {
      std::vector<ControlNodeId> roots;roots.resize(topology.entries.size());
      for(std::size_t i=0;i<roots.size();++i)roots[i]={topology.entries[i].value};
      VerifyControlRegions(view,roots,skeleton);
    }
    else if (skeleton.loops.empty()) VerifyControlSkeleton(view, topology.entries, skeleton);
    else {
      VerifyControlRegions(view, topology.scoped_entries, skeleton);
      LoopEntries(topology.mapping, skeleton);
    }
    auto result = std::move(topology.mapping);
    result.skeleton = std::move(skeleton);
    if(single_pass) {
      Require(protocols!=nullptr,Error::kInput);
      auto checked=VerifySinglePassScopes(body,graph,input,regions,result,*protocols,*single_pass);
      if(const auto* f=std::get_if<SinglePassFailure>(&checked))throw f->kind==SinglePassError::kResourceLimit?Error::kResourceLimit:f->kind==SinglePassError::kWorkLimit?Error::kWorkLimit:Error::kStructure;
      PlaceSinglePassScopes(graph,result,*single_pass);
      result.single_pass=std::move(single_pass);
    }
    return result;
  } catch (ExceptionControlRegionFailure& failure) {
    // All locations come from immutable input phases. PC 0 is a real value;
    // synthetic summaries have a region identity, not an invented instruction.
    if(failure.region.value>=body.tries.size())return Error::kInput;
    const auto& region=body.tries[failure.region.value];
    if(region.first_handler>=body.handlers.size())return Error::kInput;
    const auto handler=body.handlers[region.first_handler].offset;
    const auto locate=[&](WorkBlockId block,auto& pc,auto& working) {
      if(block.value>=graph.phases.size())return;
      const auto site=graph.phases[block.value].instruction.value;
      if(site>=input.flow.instructions.size())return;
      const auto& instruction=input.flow.instructions[site];
      pc=instruction.origin.value_or(instruction.pc);working=instruction.pc;
    };
    for(auto& exit:failure.exits) {
      if(exit.from)locate(*exit.from,exit.pc,exit.working_pc);
      locate(exit.target,exit.target_pc,exit.target_working_pc);
      locate(exit.continuation,exit.continuation_pc,exit.continuation_working_pc);
    }
    failure.exception_region=ExceptionRegionEvidence{failure.region,{},{},region.offset,handler,failure.exits};
    if(failure.region.value>=regions.regions.size())return Error::kInput;
    std::optional<abc::CodeOffset> working;
    locate(regions.regions[failure.region.value].body,failure.exception_region->body_pc,working);
    locate(regions.regions[failure.region.value].handler,failure.exception_region->handler_pc,working);
    return std::move(failure);
  } catch (const ExceptionControlFailure& failure) { return failure;
  } catch (Error error) { return error;
  } catch (ControlError error) { return Translate(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
static std::variant<std::uint64_t, ExceptionControlError> VerifyExceptionControlFresh(
    const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions,
    const ExceptionControl& control,
    const VerifiedProtocolRegionOwnership* protocols, TryExitMode exit_mode) {
  if (protocols && exit_mode == TryExitMode::kLexical &&
      protocols->MatchesCheckedControl(body, graph, input, regions, control)) {
    return std::uint64_t{1};
  }
  const MethodPerformanceScope performance(MethodPhase::kControlValidation);
  try {
    if(control.single_pass) {
      Require(protocols != nullptr && !control.loop_scope, Error::kInput);
      auto built=BuildExceptionControl(body,graph,input,regions,protocols,control.continuations,control.single_pass);
      const auto* expected=std::get_if<ExceptionControl>(&built);
      if(!expected)return std::visit([](const auto& value){using T=std::decay_t<decltype(value)>;if constexpr(std::is_same_v<T,ExceptionControl>)return Error::kStructure;else if constexpr(std::is_same_v<T,ExceptionControlError>)return value;else return value.kind;},built);
      const auto& a=expected->skeleton;const auto& b=control.skeleton;
      Require(a.entry==b.entry && a.revision==b.revision && a.cfg_revision==b.cfg_revision && a.view==b.view && a.nodes.size()==b.nodes.size() && a.loops.size()==b.loops.size() && a.edges.size()==b.edges.size(),Error::kStructure);
      for(std::size_t n=0;n<a.nodes.size();++n){const auto& x=a.nodes[n];const auto& y=b.nodes[n];Require(x.block==y.block && x.next==y.next && x.synthetic==y.synthetic && x.arms.has_value()==y.arms.has_value() && x.decision.has_value()==y.decision.has_value(),Error::kStructure);if(x.arms)Require(x.arms->taken==y.arms->taken && x.arms->fallthrough==y.arms->fallthrough,Error::kStructure);if(x.decision)Require(x.decision->evaluate==y.decision->evaluate && x.decision->evaluate_on_taken==y.decision->evaluate_on_taken && x.decision->shared_on_taken==y.decision->shared_on_taken && x.decision->join==y.decision->join && x.decision->predicate==y.decision->predicate && x.decision->prefix==y.decision->prefix,Error::kStructure);}
      for(std::size_t n=0;n<a.loops.size();++n){const auto& x=a.loops[n];const auto& y=b.loops[n];Require(x.header==y.header && x.parent==y.parent && x.body==y.body && x.wrapper==y.wrapper && x.exit==y.exit,Error::kStructure);}
      for(std::size_t n=0;n<a.edges.size();++n){const auto& x=a.edges[n];const auto& y=b.edges[n];Require(x.edge==y.edge && x.owner==y.owner && x.placement==y.placement,Error::kStructure);}
      Require(bool(a.forward_regions) == bool(b.forward_regions), Error::kStructure);
      if (a.forward_regions) {
        Compare(a.forward_regions->regions, b.forward_regions->regions);
        Compare(a.forward_regions->entries, b.forward_regions->entries);
        Compare(a.forward_regions->components, b.forward_regions->components);
        Require(a.forward_regions->outer == b.forward_regions->outer &&
            a.forward_regions->layout == b.forward_regions->layout, Error::kStructure);
      }
      Compare(expected->iterator_scopes,control.iterator_scopes);Compare(expected->units,control.units);Compare(expected->arcs,control.arcs);Compare(expected->regions,control.regions);Compare(expected->region_roles,control.region_roles);Compare(expected->protocol_ports,control.protocol_ports);Compare(expected->inactive_phases,control.inactive_phases);
      Compare(expected->forwarded_enclosures, control.forwarded_enclosures);
      Compare(expected->inactive_controls, control.inactive_controls);
      return std::uint64_t{};
    }
    const auto continuations = control.continuations;
    CheckInput(body, graph, input, regions);
    CheckProtocolOwnership(body, graph, input, regions, protocols);
    if (continuations) {
      Require(protocols != nullptr, Error::kInput);
      auto checked = VerifyIteratorContinuations(body, graph, input, regions, *protocols, *continuations);
      if (const auto* f = std::get_if<ForOfPlacementFailure>(&checked))
        throw f->kind == ForOfPlacementError::kResourceLimit ? Error::kResourceLimit :
            f->kind == ForOfPlacementError::kWorkLimit ? Error::kWorkLimit : Error::kStructure;
    }
    Require(protocols || !regions.layout.requires_forwarding, Error::kStructure);
    Require(!control.loop_scope || !protocols, Error::kInput);
    auto topology = protocols?ProjectProtocolControl(graph,regions,input,*protocols,continuations):
        ProjectExceptionControl(graph, regions, exit_mode, control.loop_scope);
    if (control.skeleton.forward_regions && protocols && topology.ports.empty()) {
      const ControlGraphView view{ControlProjection{graph.revision,graph.cfg_revision,topology.blocks,topology.edges}};
      const auto roots = Roots(topology);
      ProtocolLoopLayout(graph, view, topology, roots, continuations.get());
      CheckProjection(graph, input.flow, topology, control);
    } else if(protocols && topology.ports.empty()) {
      const ControlGraphView view{ControlProjection{graph.revision,graph.cfg_revision,topology.blocks,topology.edges}};
      std::vector<ControlNodeId> roots;roots.resize(topology.entries.size());
      for(std::size_t i=0;i<roots.size();++i)roots[i]={topology.entries[i].value};
      VerifyControlRegions(view,roots,control.skeleton);
      Compare(topology.mapping.units,control.units);Compare(topology.mapping.arcs,control.arcs);
      Compare(topology.mapping.regions,control.regions);Compare(topology.mapping.region_roles,control.region_roles);
      Compare(topology.mapping.forwarded_enclosures, control.forwarded_enclosures);
      Compare(topology.mapping.protocol_ports,control.protocol_ports);
      Compare(topology.mapping.inactive_phases,control.inactive_phases);
      Compare(topology.mapping.inactive_controls, control.inactive_controls);
    } else CheckProjection(graph, input.flow, topology, control);
    return std::uint64_t{};
  } catch (const ExceptionControlRegionFailure& failure) { return failure.kind;
  } catch (Error error) { return error;
  } catch (ControlError error) { return Translate(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

ScopedExceptionControlCheck::ScopedExceptionControlCheck(const abc::MethodBody& body,
    const ValueProgram& graph, const PhasedValueInput& input, const ExceptionPlan& regions,
    const ExceptionControl& control, const VerifiedProtocolRegionOwnership* protocols)
    : previous_(active_), input_(body, graph, input, regions, control), protocols_(protocols),
      revision_(graph.revision), cfg_revision_(graph.cfg_revision) {
  active_ = this;
}
ScopedExceptionControlCheck::~ScopedExceptionControlCheck() { active_ = previous_; }
bool ScopedExceptionControlCheck::Matches(const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions, const ExceptionControl& control,
    const VerifiedProtocolRegionOwnership* protocols) const {
  return protocols == protocols_ && graph.revision == revision_ && graph.cfg_revision == cfg_revision_ &&
      input_ == VerifiedProtocolRegionOwnership::ControlInput(body, graph, input, regions, control);
}
std::variant<std::uint64_t, ExceptionControlError> VerifyExceptionControl(
    const abc::MethodBody& body, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& regions,
    const ExceptionControl& control,
    const VerifiedProtocolRegionOwnership* protocols, TryExitMode exit_mode) {
  auto* scope = ScopedExceptionControlCheck::active_;
  if (scope && (exit_mode != TryExitMode::kLexical ||
      !scope->Matches(body, graph, input, regions, control, protocols))) scope = nullptr;
  if (scope && scope->checked_) {
    return std::uint64_t{1};
  }
  auto checked = VerifyExceptionControlFresh(body, graph, input, regions, control, protocols, exit_mode);
  if (scope) scope->checked_ = std::holds_alternative<std::uint64_t>(checked);
  return checked;
}
}  // namespace abcd::source
