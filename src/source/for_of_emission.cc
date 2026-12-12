// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "for_of_emission.h"
#include "for_of_evaluation.h"
#include "assignment_values.h"
#include "completion_ports.h"
#include "evaluation_liveness.h"
#include "forward_control.h"
#include "iterator_continuation.h"
#include "edge_copy_index.h"
#include "method_timing.h"
#include "loop_step_placement.h"
#include "logical_regions.h"
#include "tree_checks.h"
#include "phi_copy_checks.h"
#include "../analysis/idf_scratch.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"
#include <algorithm>
#include <cassert>
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error=ForOfIterationError;
bool SavedByResult(const EvaluationPlan& evaluation, CatchSlotId slot) {
  return evaluation.result_saved &&
      evaluation.result_saved->stages.slots[slot.value] == ExceptionResultStageStatus::kProven;
}
struct Quota {
  detail::IdfScratch memory;std::uint64_t initial,left;
  ForOfIterationFailure witness{Error::kCorrespondence};
  explicit Quota(SemanticBudget b):memory(b.bytes),initial(b.work),left(b.work){}
  [[noreturn]] void Fail(Error e){witness.kind=e;throw witness;}
  void Step(std::uint64_t n=1){MethodTiming::Poll();if(n>left)Fail(Error::kWorkLimit);left-=n;}
  template<class T>void Require(const T& v,Error e=Error::kCorrespondence){if(!v)Fail(e);}
  SemanticBudget Remaining()const{return {memory.Available(),left};}
  template<class T>void Array(std::vector<T>& v,std::size_t n){Require(n<=UINT32_MAX && n<=memory.Available()/sizeof(T),Error::kResourceLimit);Step(n);memory.Retain(n*sizeof(T));v.resize(n);memory.Retain((v.capacity()-n)*sizeof(T));}
};
class ValueAvailability {
 public:
  ValueAvailability(const ValueProgram& graph, Quota& quota) : graph_(graph), quota_(quota) {}
  ValueAvailability(const ValueAvailability&) = delete;
  ValueAvailability& operator=(const ValueAvailability&) = delete;
  ~ValueAvailability() { if (proof_) quota_.memory.Release(proof_->allocated_bytes); }
  const DominatorTree& Dominators() {
    if (!proof_) {
      auto built = VerifyPhasedValueFlow(graph_, quota_.Remaining());
      if (const auto* failure = std::get_if<ValueAvailabilityError>(&built))
        quota_.Fail(*failure == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit :
            *failure == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit : Error::kCorrespondence);
      auto proof = std::get<PhasedValueFlowProof>(std::move(built));
      quota_.memory.Retain(proof.allocated_bytes);
      proof_.emplace(std::move(proof));
      quota_.Step(proof_->work);
    }
    return proof_->dominators;
  }
 private:
  const ValueProgram& graph_;
  Quota& quota_;
  std::optional<PhasedValueFlowProof> proof_;
};
std::optional<EdgeId> OriginalCloseEdge(const ValueProgram& graph,
    std::span<const std::optional<WorkBlockId>> raw_blocks, CompletionEdge edge, Quota& quota) {
  quota.Step();
  if (edge.source.value >= raw_blocks.size() || !raw_blocks[edge.source.value]) return {};
  const auto& block = graph.blocks[raw_blocks[edge.source.value]->value];
  for (std::uint32_t i = 0; i < block.edge_count; ++i) {
    quota.Step();
    const EdgeId id{block.first_edge.value + i};
    if (graph.edges[id.value].successor == edge.successor) return id;
  }
  return {};
}
void IndexPrivateThrowRoutes(const ValueProgram& graph,
    std::span<const std::optional<WorkBlockId>> raw_blocks, ForOfEmissionView& view,
    std::pmr::vector<ControlId>& order, Quota& quota) {
  if (view.completion_ports) return;
  const auto handler = [&](const PendingCompletion& pending) -> std::optional<WorkBlockId> {
    const auto* node = std::get_if<ExceptionNodeId>(&pending.target);
    if (!node) return {};
    quota.Require(node->value < raw_blocks.size() && raw_blocks[node->value]);
    return raw_blocks[node->value];
  };
  bool relay = false;
  for (const auto& port : view.ports) {
    quota.Step();
    if (port.outcome.pending.kind != PendingCompletionKind::kThrow) continue;
    const auto target = handler(port.outcome.pending);
    if (target && view.close_blocks[target->value]) { relay = true; break; }
  }
  if (!relay) return;

  // The local close relation is already verified. Keep its exact edge and
  // every possible outcome while resolving adjacent private throw handlers.
  // In particular, sharing an iterator identity alone supplies no terminal
  // handler or proof that the second region's observable events are skipped.
  struct Entry {
    std::uint32_t unresolved = 0;
    std::optional<std::uint32_t> predecessors;
    std::optional<ForOfThrowRoute> terminal;
  };
  struct Predecessor { ControlId unit; std::optional<std::uint32_t> next; };
  std::pmr::vector<Entry> entries(view.closes.size(), {}, &quota.memory);
  std::pmr::vector<Predecessor> predecessors(view.ports.size(), {}, &quota.memory);
  std::pmr::vector<std::optional<ControlId>> by_edge(graph.edges.size(), {}, &quota.memory);
  quota.Array(view.throw_routes, view.ports.size());
  for (std::uint32_t i = 0; i < view.closes.size(); ++i) {
    quota.Step();
    if (!view.closes[i] || view.closes[i]->pending.kind != PendingCompletionKind::kThrow) continue;
    const auto edge = view.closes[i]->edge;
    quota.Require(!by_edge[edge.value]);
    by_edge[edge.value] = ControlId{i};
  }
  const auto join = [&](ControlId unit, const ForOfThrowRoute& route) {
    if (view.closes[unit.value]->pending.kind != PendingCompletionKind::kThrow) return;
    auto& target = entries[unit.value].terminal;
    quota.Require(!target || target->handler == route.handler);
    target = ForOfThrowRoute{{}, route.handler};
  };
  for (std::uint32_t i = 0; i < view.ports.size(); ++i) {
    quota.Step();
    const auto& port = view.ports[i];
    if (port.outcome.pending.kind != PendingCompletionKind::kThrow) continue;
    const ControlId unit{port.unit.value};
    const auto target = handler(port.outcome.pending);
    const auto* cut = std::get_if<CompletionEdge>(&port.outcome.exit);
    const auto edge = cut ? OriginalCloseEdge(graph, raw_blocks, *cut, quota) : std::nullopt;
    if (!target || !view.close_blocks[target->value]) {
      view.throw_routes[i] = ForOfThrowRoute{{}, target, edge};
      join(unit, *view.throw_routes[i]);
      continue;
    }
    quota.Require(edge && graph.edges[edge->value].kind == FlowEdgeKind::kException &&
        graph.edges[edge->value].target == *target);
    const auto next = by_edge[edge->value];
    quota.Require(next && view.closes[next->value]->entry == *cut &&
        view.closes[next->value]->protocol == port.protocol);
    auto& child = entries[next->value];
    predecessors[i] = {unit, child.predecessors};
    child.predecessors = i;
    view.throw_routes[i] = ForOfThrowRoute{next, {}, edge};
    ++entries[unit.value].unresolved;
  }
  for (std::uint32_t i = 0; i < entries.size(); ++i) {
    quota.Step();
    const auto& entry = entries[i];
    if (view.closes[i] && !entry.unresolved) order.push_back(ControlId{i});
  }
  for (std::size_t i = 0; i < order.size(); ++i) {
    quota.Step();
    const auto unit = order[i];
    const auto& entry = entries[unit.value];
    if (!entry.predecessors) continue;
    quota.Require(entry.terminal);
    for (auto port = entry.predecessors; port; port = predecessors[*port].next) {
      quota.Step();
      const auto owner = predecessors[*port].unit;
      auto& route = *view.throw_routes[*port];
      route.handler = entry.terminal->handler;
      join(owner, route);
      auto& previous = entries[owner.value];
      if (!--previous.unresolved) order.push_back(owner);
    }
  }
  for (const auto& entry : entries) { quota.Step(); quota.Require(!entry.unresolved); }
}
// Unique owners are original close region ordinals. A shared node alone
// cannot authorize dropping a private exception edge.
enum class CloseMembership : std::uint32_t { kOutside, kShared, kFirstRegion };
enum class CloseStageRoute : std::uint8_t { kNone, kBoundary, kCovered, kUnplaced };
struct CloseStageCoverage {
  std::pmr::vector<CloseStageRoute> exits, relays;
  std::pmr::vector<std::uint8_t> entries;

  explicit CloseStageCoverage(Quota& quota) : exits(&quota.memory), relays(&quota.memory), entries(&quota.memory) {}
  bool CoversExit(EdgeId edge) const {
    return !exits.empty() && exits[edge.value] == CloseStageRoute::kCovered;
  }
  bool CoversRelay(EdgeId edge) const {
    return !relays.empty() && relays[edge.value] == CloseStageRoute::kCovered;
  }
};

bool InForwardedHandler(const ForOfEmissionView& view, WorkBlockId block) {
  return !view.forwarding.blocks.empty() && view.forwarding.blocks[block.value].has_value();
}

struct QualifiedCloseRoot {
  ControlId unit;
  std::uint32_t state;
  EdgeId edge;
  IteratorProtocolId protocol;
};
std::pmr::vector<QualifiedCloseRoot> QualifiedCloseRoots(
    const ValueProgram& graph, const ForOfEmissionView& view,
    std::span<const std::optional<WorkBlockId>> raw_blocks,
    std::span<const std::optional<ControlId>> nodes, bool include_retained_throws,
    Quota& quota) {
  std::pmr::vector<QualifiedCloseRoot> roots(&quota.memory);
  if (!view.completion_ports) return roots;
  const auto& ports = *view.completion_ports;
  // Each projected action borrows its verified root once. Successful copy
  // placement and exceptional staging consume the same sparse index.
  for (std::uint32_t i = 0; i < view.closes.size(); ++i) {
    quota.Step(); if (!view.closes[i]) continue;
    const auto& close = *view.closes[i];
    const auto at = std::lower_bound(ports.entries.begin(), ports.entries.end(), close.entry,
        [&](const auto& entry, auto edge) { quota.Step(); return entry.original.edge < edge; });
    quota.Require(at != ports.entries.end() && at->original.edge == close.entry);
    const auto root = ports.roots[at - ports.entries.begin()];
    quota.Require(root.has_value());
    roots.push_back({ControlId{i}, *root, close.edge, close.protocol});
  }
  if (include_retained_throws) {
    for (std::size_t i = 0; i < ports.entries.size(); ++i) {
      quota.Step();
      const auto& entry = ports.entries[i];
      if (entry.disposition != CompletionPortDisposition::kClosedThrow) continue;
      const auto root = ports.roots[i];
      const auto edge = OriginalCloseEdge(graph, raw_blocks, entry.original.edge, quota);
      quota.Require(root && !ports.qualified[*root].executes && edge);
      const auto& arc = graph.edges[edge->value];
      quota.Require(arc.kind == FlowEdgeKind::kException && nodes[arc.source.value]);
      roots.push_back({*nodes[arc.source.value], *root, *edge, entry.protocol});
    }
  }
  return roots;
}

template<class Append, class Read, class Substitute, class Store, class Available>
std::size_t IndexQualifiedCloseStages(const ValueProgram& graph,
    std::span<const std::optional<WorkBlockId>> raw_blocks, ForOfEmissionView& view,
    std::span<const QualifiedCloseRoot> roots, CloseStageCoverage& coverage,
    std::pmr::vector<StageAssignment>& pending,
    const std::pmr::vector<StageAssignment>& assignments,
    Append append, Read read, Substitute substitute, Store store, Available available, Quota& quota) {
  using Proof = ForOfCloseStageProof;
  const auto& ports = *view.completion_ports;
  const auto hidden = [&](const CompletionPosition& position) {
    const auto* block = std::get_if<WorkBlockId>(&position);
    return !block || InForwardedHandler(view, *block);
  };
  const auto child = [&](const CompletionQualifiedTransition& arc) -> std::optional<std::uint32_t> {
    if (arc.next && hidden(ports.qualified[*arc.next].position)) return arc.next;
    return {};
  };
  std::pmr::vector<std::uint8_t> placed(ports.qualified.size(), 0, &quota.memory);
  quota.Step(graph.edges.size());
  coverage.entries.resize(graph.edges.size());
  for (const auto& root : roots) {
    quota.Step();
    placed[root.state] = 1;
    coverage.entries[root.edge.value] = 1;
  }
  // A retained Catch is a source boundary, even when its bytecode eventually
  // rethrows. Transport only through the handler proven to be implicit.
  for (const auto id : ports.order) {
    quota.Step(); if (!placed[id]) continue;
    const auto& state = ports.qualified[id];
    for (auto i = state.first; i < state.first + state.count; ++i) {
      quota.Step(); if (const auto next = child(ports.transitions[i])) placed[*next] = 1;
    }
  }
  std::pmr::vector<ForOfCloseStageRange> ranges(ports.qualified.size(), {}, &quota.memory);
  quota.Step(graph.edges.size());
  coverage.exits.resize(graph.edges.size());
  coverage.relays.resize(graph.edges.size());
  // A certified boundary remains distinct from an internal edge even when
  // no currently projected activation traverses it.
  for (const auto& port : ports.exits) {
    quota.Step();
    const auto* boundary = std::get_if<CompletionEdge>(&port.original.exit);
    if (boundary) if (const auto edge = OriginalCloseEdge(graph, raw_blocks, *boundary, quota))
      coverage.exits[edge->value] = CloseStageRoute::kBoundary;
  }
  const auto mark = [](auto& routes, EdgeId edge, bool represented) {
    auto& state = routes[edge.value];
    if (!represented) state = CloseStageRoute::kUnplaced;
    else if (state != CloseStageRoute::kUnplaced) state = CloseStageRoute::kCovered;
  };
  // The same original edge can execute under different activation states.
  // An unplaced occurrence prevents omission of that physical edge's copies.
  for (auto at = ports.order.rbegin(); at != ports.order.rend(); ++at) {
    quota.Step(); const auto id = *at;
    if (id >= ports.ordinary_qualified_count) continue;
    const auto& state = ports.qualified[id];
    if (!hidden(state.position)) continue;
    pending.clear();
    bool unproved = false;
    for (auto i = state.first; i < state.first + state.count; ++i) {
      quota.Step(); const auto& arc = ports.transitions[i];
      const auto exit = arc.CloseExit();
      const auto* cut = exit ? std::get_if<CompletionEdge>(&ports.exits[*exit].original.exit) :
          std::get_if<CompletionEdge>(&arc.origin);
      const auto edge = cut ? OriginalCloseEdge(graph, raw_blocks, *cut, quota) : std::nullopt;
      const auto next = child(arc);
      if (!edge) {
        unproved |= next.has_value();
        continue;
      }
      mark(coverage.exits, *edge, placed[id]);
      mark(coverage.relays, *edge, placed[id] && next.has_value());
      if (!placed[id]) continue;
      if (next) {
        const auto& range = ranges[*next];
        unproved |= range.proof == Proof::kUnproved;
        const auto first = pending.size();
        append(range);
        substitute(first, *edge);
      } else read(*edge);
    }
    if (placed[id]) store(ranges[id], unproved);
  }
  const auto first_assignment = assignments.size();
  std::pmr::vector<ForOfStageEntry> retained(&quota.memory);
  for (const auto& root : roots) {
    quota.Step();
    const auto i = root.unit.value;
    const auto& range = ranges[root.state];
    if (range.proof == Proof::kNoDemand) continue;
    if (view.close_stages.entries.empty()) quota.Array(view.close_stages.entries, view.closes.size());
    auto& result = view.close_stages.entries[i];
    quota.Require(result.proof == Proof::kNoDemand);
    pending.clear();
    append(range);
    substitute(0, root.edge);
    const bool unproved = range.proof == Proof::kUnproved ||
        std::ranges::any_of(pending, [&](const auto& row) {
          quota.Step(); return !available(row.source, graph.edges[root.edge.value]);
        });
    store(result, unproved);
    if (result.count) result.first -= first_assignment;
    if (!view.closes[i]) retained.push_back({root.unit, root.edge, root.protocol});
  }
  std::sort(retained.begin(), retained.end(), [&](const auto& a, const auto& b) {
    quota.Step(); return a.unit < b.unit;
  });
  quota.Array(view.close_stages.retained_throws, retained.size());
  std::copy(retained.begin(), retained.end(), view.close_stages.retained_throws.begin());
  return first_assignment;
}

void IndexCloseStages(const ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const std::optional<WorkBlockId>> raw_blocks,
    std::span<const ControlId> reverse_order, std::span<const PhiBundle* const> bundles,
    std::span<const QualifiedCloseRoot> qualified_roots, std::span<const ValueId> known_identities,
    std::optional<ValueIdentities>& identities, ForOfEmissionView& view, CloseStageCoverage& coverage,
    ValueAvailability& availability, Quota& quota) {
  if (!evaluation.exceptions) return;
  using Proof = ForOfCloseStageProof;
  const auto& phis = *evaluation.phis;
  const auto& exceptions = *evaluation.exceptions;
  const auto exit_edge = [&](std::size_t port) -> std::optional<EdgeId> {
    if (!view.throw_routes.empty()) {
      const auto& route = view.throw_routes[port];
      return route ? route->edge : std::nullopt;
    }
    const auto& outcome = view.ports[port].outcome;
    const auto* cut = std::get_if<CompletionEdge>(&outcome.exit);
    if (outcome.pending.kind != PendingCompletionKind::kThrow || !cut) return {};
    return OriginalCloseEdge(graph, raw_blocks, *cut, quota);
  };
  const auto canonical = [&](const ValueOperand& operand) -> ValueOperand {
    const auto resolved = ResolveEvaluationOperand(evaluation, operand);
    const auto* value = std::get_if<ValueId>(&resolved);
    if (!value) return resolved;
    // An implicit close owns these operations and offers no source position
    // for their results. A checked immediate copy supplies the same value at
    // the close entry. Effectful producers and other values still need the
    // original availability and retained-storage proofs below.
    if (const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
        result && view.close_blocks[graph.ops[result->op.value].block.value]) {
      if (const auto immediate = ImmediateCopyOperand(graph, result->op)) return *immediate;
    }
    if (!known_identities.empty())
      return ResolveEvaluationOperand(evaluation, ValueOperand{known_identities[value->value]});
    if (!identities) {
      auto indexed = AnalyzeValueIdentities(graph, quota.Remaining(), ValueIdentityMode::kTrivialEquations);
      if (const auto* failure = std::get_if<ValueSimplifyError>(&indexed))
        quota.Fail(*failure == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
            *failure == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kCorrespondence);
      identities = std::get<ValueIdentities>(std::move(indexed));
      quota.memory.Retain(identities->allocated_bytes);
      quota.Step(identities->work);
    }
    return ResolveEvaluationOperand(evaluation, ValueOperand{identities->canonical[value->value]});
  };
  const auto available = [&](const ValueOperand& operand, const WorkEdge& input) {
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) return true;
    const auto offset = input.kind == FlowEdgeKind::kException ? 0 : graph.blocks[input.source.value].op_count;
    return ValueAvailableAt(graph, availability.Dominators(), *value, input.source, offset);
  };
  std::pmr::vector<StageAssignment> assignments(&quota.memory), pending(&quota.memory);
  std::pmr::vector<std::uint32_t> incoming(&quota.memory);
  std::pmr::vector<std::optional<std::size_t>> incoming_index(&quota.memory);
  const auto read = [&](EdgeId edge) {
    if (const auto* bundle = bundles[edge.value]) {
      for (std::size_t c = bundle->first; c < std::size_t(bundle->first) + bundle->count; ++c) {
        quota.Step();
        if (const auto slot = exceptions.staging[c]; slot && !SavedByResult(evaluation, *slot))
          pending.push_back({*slot, canonical(phis.copies[c].source)});
      }
    }
  };
  const auto append = [&](const ForOfCloseStageRange& range) {
    quota.Step(range.count);
    pending.insert(pending.end(), assignments.begin() + range.first,
        assignments.begin() + range.first + range.count);
  };
  const auto substitute = [&](std::size_t first, EdgeId edge) {
    // A close entry can transport the exact incoming value of a Catch phi.
    // Substitute over the original parallel copy, once. Repeated substitution
    // at the same edge would incorrectly read a destination's new value.
    const auto* bundle = bundles[edge.value];
    if (!bundle || first == pending.size()) return;
    if (view.completion_ports && incoming_index.empty()) {
      quota.Step(graph.edges.size());
      incoming_index.resize(graph.edges.size());
    }
    if (incoming_index.empty()) incoming.clear();
    const auto indexed = incoming_index.empty() ? std::nullopt : incoming_index[edge.value];
    const auto start = indexed.value_or(incoming.size());
    if (!indexed) {
      for (std::uint32_t c = 0; c < bundle->count; ++c) {
        quota.Step(); incoming.push_back(bundle->first + c);
      }
      std::sort(incoming.begin() + start, incoming.end(), [&](auto a, auto b) {
        quota.Step(); return phis.copies[a].destination < phis.copies[b].destination;
      });
      if (!incoming_index.empty()) incoming_index[edge.value] = start;
    }
    const auto inputs = std::span{incoming}.subspan(start, bundle->count);
    for (auto& assignment : std::span{pending}.subspan(first)) {
      quota.Step();
      if (const auto* value = std::get_if<ValueId>(&assignment.source)) {
        const auto at = std::lower_bound(inputs.begin(), inputs.end(), *value,
            [&](auto copy, auto id) { quota.Step(); return phis.copies[copy].destination < id; });
        if (at != inputs.end() && phis.copies[*at].destination == *value)
          assignment.source = canonical(phis.copies[*at].source);
      }
    }
  };
  const auto store = [&](ForOfCloseStageRange& result, bool unproved) {
    if (pending.empty() && !unproved) return;
    result.proof = Proof::kUnproved;
    if (unproved) return;
    std::sort(pending.begin(), pending.end(), [&](const auto& a, const auto& b) {
      quota.Step(); return a.slot < b.slot;
    });
    std::size_t used = 0;
    for (const auto& assignment : pending) {
      quota.Step();
      if (used && pending[used - 1].slot == assignment.slot) {
        if (!(pending[used - 1] == assignment)) return;
      } else pending[used++] = assignment;
    }
    quota.Require(assignments.size() <= UINT32_MAX - used, Error::kResourceLimit);
    result = {Proof::kVerified, static_cast<std::uint32_t>(assignments.size()), static_cast<std::uint32_t>(used)};
    quota.Step(used); assignments.insert(assignments.end(), pending.begin(), pending.begin() + used);
  };
  const auto entry = [&](ControlId unit) {
    quota.Step();
    const auto& close = *view.closes[unit.value];
    pending.clear();
    bool unproved = false;
    for (auto p = close.first_port; p < close.first_port + close.port_count; ++p) {
      quota.Step();
      const auto edge = exit_edge(p);
      if (!edge) continue;
      const auto next = view.throw_routes.empty() ? std::nullopt : view.throw_routes[p]->continuation;
      if (next) {
        if (view.close_stages.entries.empty()) continue;
        const auto& child = view.close_stages.entries[next->value];
        unproved |= child.proof == Proof::kUnproved;
        append(child);
      } else read(*edge);
    }
    if (pending.empty() && !unproved) return;
    if (view.close_stages.entries.empty()) quota.Array(view.close_stages.entries, view.closes.size());
    if (!unproved) {
      substitute(0, close.edge);
      unproved = std::ranges::any_of(pending, [&](const auto& row) {
        quota.Step(); return !available(row.source, graph.edges[close.edge.value]);
      });
    }
    store(view.close_stages.entries[unit.value], unproved);
  };
  std::size_t first = 0;
  if (view.completion_ports) {
    first = IndexQualifiedCloseStages(graph, raw_blocks, view, qualified_roots, coverage,
        pending, assignments, append, read, substitute, store, available, quota);
  } else if (reverse_order.empty()) {
    for (std::uint32_t i = 0; i < view.closes.size(); ++i) {
      quota.Step(); if (view.closes[i]) entry(ControlId{i});
    }
  } else for (const auto unit : reverse_order) entry(unit);
  quota.Array(view.close_stages.assignments, assignments.size() - first);
  std::copy(assignments.begin() + first, assignments.end(), view.close_stages.assignments.begin());
}
LoopStepStages PlanStepStages(const ValueProgram&, const EvaluationPlan&,
    std::span<const std::optional<WorkBlockId>>, const ForOfEvaluationPlan&,
    std::pmr::vector<const PhiBundle*>&, const ForOfEmissionView&, ValueAvailability&, Quota&,
    std::pmr::vector<LoopStepSite>&, std::span<const std::optional<ForOfCloseStageSite>> = {},
    std::span<const EdgeId> = {});

std::size_t StepStageBytes(const LoopStepStages& plan) {
  return plan.edges.capacity() * sizeof(LoopStepEdge) + plan.slots.capacity() * sizeof(LoopStepSlot) +
      plan.demands.capacity() * sizeof(LoopStepDemand);
}

void PublishStepStages(const ValueProgram& graph, ForOfEmissionView& view, LoopStepStages steps, Quota& quota) {
  if (steps.demands.empty()) return;
  if (view.exit_copies.edges.empty()) quota.Array(view.exit_copies.edges, graph.edges.size());
  for (const auto& demand : steps.demands) {
    quota.Step();
    if (!demand.close) view.exit_copies.edges[demand.placement.edge.value] = ForOfCopyPlacement::kStepSnapshot;
  }
  view.step_stages = std::move(steps);
}

void PlaceCloseStages(const ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const std::optional<WorkBlockId>> raw_blocks, const std::optional<ValueIdentities>& identities,
    std::span<const ValueId> known_identities, const CloseStageCoverage& coverage,
    const ForOfEvaluationPlan& plan, std::pmr::vector<const PhiBundle*>& bundles,
    std::span<const CloseMembership> close_owners, ValueAvailability& availability,
    ForOfEmissionView& view, Quota& quota) {
  auto& stages = view.close_stages;
  if (stages.assignments.empty() || !evaluation.for_of) return;
  const auto& phis = *evaluation.phis;
  const auto& exceptions = *evaluation.exceptions;
  std::pmr::vector<std::uint8_t> entries(&quota.memory), covered(&quota.memory);
  if (!view.completion_ports) {
    quota.Step(graph.edges.size());
    entries.resize(graph.edges.size());
    covered.resize(graph.edges.size());
  }
  std::pmr::vector<std::uint8_t> hidden_slots(exceptions.slots.size(), 0, &quota.memory);
  // One membership index carries the value-equivalence census and the
  // separate binding result. Equivalent values can live in different
  // Catch scopes, including a binding read by the ordinary source tree.
  constexpr std::uint8_t kCloseSlotRoot = 1u << 0;
  constexpr std::uint8_t kCloseStorage = 1u << 1;
  std::pmr::vector<std::uint8_t> close_values(graph.values.size(), 0, &quota.memory);
  const auto private_value = [&](ValueId value) { return (close_values[value.value] & kCloseStorage) != 0; };
  const auto hidden_phi = [&](ValueId value) {
    return private_value(value) && std::holds_alternative<PhiDefinition>(graph.values[value.value].origin);
  };
  std::pmr::vector<std::optional<ForOfCloseStageSite>> before(graph.ops.size(), {}, &quota.memory);
  std::pmr::vector<std::uint8_t> transfers(view.closes.size(), 0, &quota.memory);
  const auto canonical = [&](ValueId value) {
    value = ResolveEvaluationValue(evaluation, value);
    if (!known_identities.empty()) return known_identities[value.value];
    return identities ? identities->canonical[value.value] : value;
  };
  const auto hidden = [&](WorkBlockId block) {
    return view.close_blocks[block.value] ||
        (view.completion_ports && InForwardedHandler(view, block));
  };
  const auto close_member = [&](WorkBlockId block) -> const CompletionPortMember* {
    if (!view.completion_ports || !view.close_blocks[block.value]) return nullptr;
    const auto& members = view.completion_ports->members;
    const auto node = graph.phases[block.value].input;
    const auto at = std::lower_bound(members.begin(), members.end(), node,
        [&](const auto& member, auto key) { quota.Step(); return member.node < key; });
    if (at == members.end() || at->node != node ||
        (std::next(at) != members.end() && std::next(at)->node == node)) return nullptr;
    return &*at;
  };
  const auto initial_stage = [&](ControlId unit, EdgeId entry) {
    const auto& range = stages.entries[unit.value];
    if (range.proof == ForOfCloseStageProof::kUnproved) return false;
    const auto& edge = graph.edges[entry.value];
    if (!range.count || hidden(edge.source)) return true;
    for (std::uint32_t j = 0; j < range.count; ++j) {
      quota.Step(); const auto& row = stages.assignments[range.first+j];
      if (view.completion_ports && hidden(exceptions.slots[row.slot.value].block)) return false;
      if (const auto* value = std::get_if<ValueId>(&row.source); value &&
          !HasRetainedCatchSnapshotValue(graph, evaluation, *value)) return false;
    }
    if (edge.kind == FlowEdgeKind::kException) {
      const auto op = graph.phases[edge.source.value].operation;
      if (!op || before[op->value]) return false;
      before[op->value] = ForOfCloseStageSite{unit, *op};
    } else {
      if (view.closes[unit.value]->pending.kind == PendingCompletionKind::kNormal) return false;
      transfers[unit.value] = 1;
    }
    return true;
  };
  for (const auto& entry : stages.retained_throws) {
    quota.Step();
    if (hidden(graph.edges[entry.edge.value].source) || !initial_stage(entry.unit, entry.edge)) return;
  }
  for (std::uint32_t i = 0; i < view.closes.size(); ++i) {
    quota.Step(); if (!view.closes[i]) continue;
    const auto& close = *view.closes[i];
    const ControlId id{i};
    if (!view.completion_ports) {
      entries[close.edge.value] = 1;
      for (auto p = close.first_port; p < close.first_port + close.port_count; ++p) {
        quota.Step(); const auto& out = view.ports[p].outcome;
        if (out.pending.kind != PendingCompletionKind::kThrow) continue;
        const auto* cut = std::get_if<CompletionEdge>(&out.exit);
        if (const auto edge = cut ? OriginalCloseEdge(graph, raw_blocks, *cut, quota) : std::nullopt)
          covered[edge->value] = 1;
      }
    }
    if (!initial_stage(id, close.edge)) return;
  }
  for (std::uint32_t i = 0; i < exceptions.slots.size(); ++i) {
    quota.Step(); const auto& slot = exceptions.slots[i];
    if (!hidden(slot.block)) continue;
    hidden_slots[i] = 1;
    close_values[canonical(slot.destination).value] |= kCloseSlotRoot;
  }
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    quota.Step();
    const auto& origin = graph.values[i].origin;
    std::optional<WorkBlockId> definition;
    if (const auto* phi = std::get_if<PhiDefinition>(&origin)) definition = phi->block;
    else if (const auto* event = std::get_if<OpResult>(&origin)) definition = graph.ops[event->op.value].block;
    else if (const auto* caught = std::get_if<CatchDefinition>(&origin)) definition = caught->block;
    if (definition && hidden(*definition) && (close_values[canonical(ValueId{i}).value] & kCloseSlotRoot))
      close_values[i] |= kCloseStorage;
  }
  std::pmr::vector<EdgeId> replaced(&quota.memory);
  std::pmr::vector<std::uint8_t> consumed(graph.uses.size(), 0, &quota.memory);
  struct GroupMember { std::uint32_t group; OpId operation; ControlId unit; };
  struct CloseGroup { std::optional<ControlId> owner; std::size_t unmatched = 0; };
  std::pmr::vector<CloseGroup> groups(&quota.memory);
  std::pmr::vector<GroupMember> members(&quota.memory);
  const auto& emission = evaluation.exception_emission;
  for (std::size_t b = 0; b < phis.bundles.size(); ++b) {
    quota.Step(); const auto* stage = std::get_if<ThrowCopies>(&exceptions.placements[b]);
    const auto& bundle = phis.bundles[b];
    const auto* bundle_edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!bundle_edge || view.exit_copies.Suppresses(*bundle_edge)) continue;
    if (!stage) {
      const auto& edge = graph.edges[bundle_edge->value];
      if (!hidden(edge.source) || bundle.schedule.steps.empty()) continue;
      bool hidden = false, retained = false;
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        quota.Step(); if (phis.projection[i] != PhiCopyUse::kRetained) continue;
        const auto& copy = phis.copies[i];
        const auto* value = std::get_if<ValueId>(&copy.source);
        if (value && hidden_phi(copy.destination) && canonical(copy.destination) == canonical(*value)) {
          hidden = true; consumed[phis.inputs[i].value] = 1;
        } else retained = true;
      }
      if (hidden && retained) return;
      if (hidden) replaced.push_back(*bundle_edge);
      continue;
    }
    const auto& edge = graph.edges[stage->edge.value];
    const bool internal = hidden(edge.source);
    const bool into_private = hidden(edge.target);
    const auto group = emission.bundles.empty() ? std::nullopt : emission.bundles[b];
    if (!view.completion_ports && !internal && !group) {
      const auto& member = evaluation.for_of->operations[stage->operation.value];
      // The native loop reuses its implicit advance points across iterations.
      // A still-unplaced step snapshot has no source write at that point. A
      // close projection cannot supply its missing per-iteration definition.
      if (member && member->role != ForOfRole::kAcquisition) {
        for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
          quota.Step(); const auto slot = exceptions.staging[i];
          if (slot && !SavedByResult(evaluation, *slot)) return;
        }
      }
    }
    if (!internal && !into_private) continue;
    bool needed = false, local_slots = true;
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      quota.Step(); const auto slot = exceptions.staging[i]; if (!slot) continue;
      // A retained handler can read a normal-result save and a projected
      // close save from the same original throw. Private handlers would
      // lose the result slot's source binding during this projection.
      if (SavedByResult(evaluation, *slot)) {
        if (into_private) return;
        continue;
      }
      consumed[phis.inputs[i].value] = 1;
      needed = true;
      local_slots &= exceptions.slots[slot->value].block == edge.target;
    }
    if (!needed) continue;
    const auto original = stage->edge;
    const bool exit_covered = view.completion_ports ? coverage.CoversExit(original) : covered[original.value];
    const bool entry_covered = view.completion_ports ? coverage.entries[original.value] : entries[original.value];
    if ((internal && !exit_covered) || (into_private && !entry_covered && !coverage.CoversRelay(original))) {
      // A verified private handler has no public throw port for this edge.
      // The use census must still account for every original snapshot use.
      if (!internal || !into_private || group || !local_slots || entry_covered) return;
      if (view.completion_ports) {
        if (coverage.exits[original.value] != CloseStageRoute::kNone) return;
        const auto* from = close_member(edge.source);
        const auto* into = close_member(edge.target);
        if (!from || !into || from->protocol != into->protocol || from->read != into->read) return;
        const CompletionEdge key{from->node, edge.successor};
        const auto& ports = view.completion_ports->entries;
        const auto at = std::lower_bound(ports.begin(), ports.end(), key,
            [&](const auto& entry, auto boundary) { quota.Step(); return entry.original.edge < boundary; });
        if (at != ports.end() && at->original.edge == key) return;
      } else {
        const auto& into = graph.phases[edge.target.value];
        const auto owner = close_owners[into.input.value];
        if (into.phase != ExceptionPhase::kCatch || owner == CloseMembership::kOutside ||
            owner == CloseMembership::kShared || owner != close_owners[graph.phases[edge.source.value].input.value]) return;
      }
    }
    if (group) {
      // Every member must be a covered source-to-close port. An unplaced
      // member cannot share a projected save with only part of its group.
      const auto site = before[stage->operation.value];
      if (internal || !into_private || !entry_covered || !site) return;
      if (groups.empty()) {
        quota.Step(emission.groups.size()); groups.resize(emission.groups.size());
        for (const auto id : emission.bundles) {
          quota.Step(); if (id) ++groups[*id].unmatched;
        }
      }
      auto& shared = groups[*group];
      --shared.unmatched;
      if (emission.groups[*group].bundle == b) shared.owner = site->unit;
      members.push_back({*group, stage->operation, site->unit});
    }
    replaced.push_back(stage->edge);
  }
  // Private Catch phis can disappear only if every remaining use is a
  // transparent alias or an original copy covered by the composed route.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    quota.Step(); const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || consumed[i]) continue;
    // This census uses the same executable edges as the bundle walk above.
    // The control owner already accounted for the replaced phi occurrence.
    if (const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
        edge && view.exit_copies.Suppresses(*edge)) continue;
    // Retained phi edges can borrow a public binding through a verified,
    // erased close copy. Check the same source used by the copy planner.
    const auto operand = PhiCopySource(graph, UseId{static_cast<std::uint32_t>(i)}, plan.uses);
    const auto* source = std::get_if<ValueId>(&operand);
    if (!source || (!private_value(*source) &&
        !private_value(ResolveEvaluationValue(evaluation, *source)))) continue;
    const auto transparent = [&](ValueId result) {
      // Subsequent reads are covered by this census only when the result is
      // also close-local or the existing evaluation plan resolves it as an
      // alias. A retained foreign copy would still need the private binding.
      return (private_value(result) || ResolveEvaluationValue(evaluation, result) != result) &&
          canonical(result) == canonical(*source);
    };
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      const auto& op = graph.ops[owner->value];
      if (op.result && std::holds_alternative<ValueCopy>(op.operation) && transparent(*op.result)) continue;
    } else if (transparent(std::get<ValueId>(use.owner))) continue;
    return;
  }
  std::pmr::vector<ForOfCloseStageCoverage> shared_coverage(&quota.memory);
  const auto rows = [&](ControlId unit) {
    const auto& range = stages.entries[unit.value];
    return std::span<const StageAssignment>{stages.assignments}.subspan(range.first, range.count);
  };
  const auto same_snapshot = [&](ControlId saved, ControlId use) {
    const auto owner = view.StageEntry(saved);
    const auto covered = view.StageEntry(use);
    if (owner.protocol != covered.protocol ||
        graph.edges[owner.edge.value].target != graph.edges[covered.edge.value].target) return false;
    const auto wanted = rows(use);
    quota.Step(wanted.size());
    return std::ranges::equal(rows(saved), wanted);
  };
  for (const auto& member : members) {
    quota.Step();
    const auto& shared = groups[member.group];
    if (shared.unmatched || !shared.owner) return;
    const auto owner = *shared.owner;
    if (view.StageEntry(member.unit).protocol != view.StageEntry(owner).protocol) return;
    const auto& group = emission.groups[member.group];
    if (member.unit == owner) {
      const auto& entry = graph.ops[group.entry.value];
      for (const auto& row : rows(owner)) {
        quota.Step();
        if (hidden_slots[row.slot.value]) return;
        if (const auto* value = std::get_if<ValueId>(&row.source);
            value && !ValueAvailableAt(graph, availability.Dominators(), *value, entry.block, entry.order)) return;
      }
    } else {
      const auto expected = rows(owner), actual = rows(member.unit);
      quota.Step(actual.size());
      if (!std::ranges::equal(expected, actual)) return;
      shared_coverage.push_back({member.unit, owner, group.entry});
    }
    before[member.operation.value].reset();
  }
  for (std::size_t i = 0; i < groups.size(); ++i) {
    quota.Step(); if (!groups[i].owner) continue;
    const auto& group = emission.groups[i];
    if (before[group.entry.value]) return;
    before[group.entry.value] = ForOfCloseStageSite{*groups[i].owner, group.root};
  }
  const auto share_close_stage = [&](OpId entry, OpId absorbed) {
    const auto first = before[entry.value];
    const auto second = before[absorbed.value];
    if (!first || first->execution != entry || !second || second->execution != absorbed ||
        !same_snapshot(first->unit, second->unit)) return;
    shared_coverage.push_back({second->unit, first->unit, entry});
    before[absorbed.value].reset();
  };
  // A guarded module read has one native GetValue. Its two original
  // Before ports can each lead into an implicit close, even when all raw
  // catch copies only transport close-local state. Their projected public
  // saves must agree at the read. Keep coverage of the guard's close entry.
  for (const auto& module : evaluation.modules) {
    quota.Step();
    if (module.pair.guard) share_close_stage(module.pair.read, *module.pair.guard);
  }
  // A verified native postfix update executes conversion and arithmetic
  // within one expression. Reuse the conversion's save only when the
  // arithmetic port expects the same private state on the same close route.
  // Recovery still checks both original ports and the value reaching each.
  for (std::uint32_t i = 0; i < evaluation.numeric_successors.size(); ++i) {
    quota.Step();
    const OpId conversion{i};
    if (const auto update = PostfixUpdateOf(graph, evaluation, conversion))
      share_close_stage(conversion, *update);
  }
  if (!replaced.empty() && !emission.literal_close_owners.empty()) {
    // A native literal emits its operands in the allocation's expression.
    // The existing literal census supplies the enclosure and raw handler.
    // Share only equal public saves on that close route. Verification checks
    // the reaching assignment independently at every original throw point.
    struct RelocatedStage { OpId operation; ForOfCloseStageCoverage save; };
    std::pmr::vector<RelocatedStage> relocated(&quota.memory);
    for (const auto& literal : emission.literal_close_owners) {
      quota.Step();
      const auto member = before[literal.operation.value];
      const auto owner = before[literal.allocation.value];
      if (!member || member->execution != literal.operation || !owner ||
          owner->execution != literal.allocation || !same_snapshot(owner->unit, member->unit)) continue;
      const ForOfCloseStageCoverage save{member->unit, owner->unit, literal.allocation};
      shared_coverage.push_back(save);
      relocated.push_back({literal.operation, save});
      before[literal.operation.value].reset();
    }
    // Earlier coverage (for example, the guard of an absorbed module read)
    // keeps its original unit and follows the moved physical save.
    if (!relocated.empty()) for (auto& cover : shared_coverage) {
      quota.Step();
      const auto at = std::lower_bound(relocated.begin(), relocated.end(), cover.entry,
          [&](const auto& literal, OpId entry) { quota.Step(); return literal.operation < entry; });
      if (at == relocated.end() || at->operation != cover.entry || at->save.unit != cover.owner) continue;
      cover.entry = at->save.entry;
      cover.owner = at->save.owner;
    }
  }
  // Acquisition has a source Before port. The other implicit iterator events
  // can reuse its save only with the same dispatch and qualified slot values.
  // Recovery replay independently verifies the reaching write at each throw,
  // including intervening writes and later iterations.
  std::pmr::vector<LoopStepSite> qualified(&quota.memory);
  for (std::uint32_t i = 0; i < before.size(); ++i) {
    quota.Step();
    if (!before[i] || evaluation.operations[i].kind != EvaluationKind::kForOfEvent) continue;
    const auto member = evaluation.for_of->operations[i];
    if (!member) return;
    const auto acquisition = evaluation.for_of->identity.loops[member->protocol.value].acquisition;
    if (acquisition.value == i) continue;
    if (!view.completion_ports || !before[acquisition.value]) return;
    const auto site = before[i]->unit;
    const auto owner = before[acquisition.value]->unit;
    const auto wanted = view.StageEntry(site);
    const auto saved = view.StageEntry(owner);
    const auto entry = graph.ops[acquisition.value].block;
    const auto use = graph.ops[i].block;
    const auto actual = rows(site);
    quota.Step(actual.size());
    if (wanted.protocol != saved.protocol ||
        graph.edges[wanted.edge.value].target != graph.edges[saved.edge.value].target ||
        !availability.Dominators().Dominates({entry.value}, {use.value})) return;
    if (std::ranges::equal(rows(owner), actual)) {
      shared_coverage.push_back({site, owner, acquisition});
    } else {
      for (const auto& row : actual) {
        quota.Step();
        qualified.push_back({member->protocol.value, {wanted.edge, OpId{i}, graph.edges[wanted.edge.value].target},
            row.slot, row.source, site});
      }
    }
    before[i].reset();
  }
  // Publish the projection only after every discarded edge and private
  // binding is accounted for. Unsupported transfers keep the original plan.
  if (replaced.empty()) return;
  if (!qualified.empty()) {
    const auto needed = qualified.size();
    std::sort(replaced.begin(), replaced.end(), [&](auto a, auto b) { quota.Step(); return a < b; });
    auto steps = PlanStepStages(graph, evaluation, raw_blocks, plan, bundles, view, availability, quota,
        qualified, before, replaced);
    std::size_t proved = 0;
    for (const auto& demand : steps.demands) { quota.Step(); proved += demand.close.has_value(); }
    if (proved != needed) {
      quota.memory.Release(StepStageBytes(steps));
      return;
    }
    PublishStepStages(graph, view, std::move(steps), quota);
  }
  auto& exits = view.exit_copies;
  if (exits.edges.empty()) quota.Array(exits.edges, graph.edges.size());
  for (const auto edge : replaced) { quota.Step(); exits.edges[edge.value] = ForOfCopyPlacement::kCloseSnapshot; }
  const auto retain = [&](auto& target, const auto& values) {
    quota.Array(target, values.size()); std::copy(values.begin(), values.end(), target.begin());
  };
  retain(stages.before, before); retain(stages.transfers, transfers);
  retain(stages.coverage, shared_coverage);
  retain(exits.private_slots, hidden_slots);
  quota.Array(exits.private_phis, close_values.size());
  for (std::uint32_t i = 0; i < close_values.size(); ++i)
    exits.private_phis[i] = hidden_phi(ValueId{i});
}
void IndexPhiBundles(const ValueProgram& graph, const PhiCopies& phis,
    std::pmr::vector<const PhiBundle*>& bundles, Quota& quota) {
  if (!bundles.empty()) return;
  quota.Step(graph.edges.size());
  bundles.resize(graph.edges.size());
  for (const auto& bundle : phis.bundles) {
    quota.Step();
    if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming)) bundles[edge->value] = &bundle;
  }
}
// Close units can share long chains of administrative try-exit ports. Resolve
// each suffix once for both source action correspondence and copy placement.
class CloseTransferIndex {
 public:
  CloseTransferIndex(const ExceptionControl& control, Quota& quota)
      : control_(control), quota_(quota), targets_(&quota.memory), path_(&quota.memory) {}
  std::optional<WorkBlockId> EntryPhase(std::optional<WorkBlockId> target,
      bool include_exit_port = false) const {
    if (!target || target->value >= control_.units.size()) return {};
    const auto& unit = control_.units[target->value];
    if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) return phase->block;
    if (const auto* port = std::get_if<TryExitUnit>(&unit); include_exit_port && port) return port->target;
    if (const auto* attempt = std::get_if<TryControlUnit>(&unit);
        attempt && attempt->region.value < control_.regions.size()) {
      const auto& region = control_.regions[attempt->region.value];
      if (region && region->wrapper.value == target->value) return region->entry_phase;
    }
    return {};
  }
  bool PlacesSuccessor(ControlId close, const ProtocolCloseSuccessor& successor,
      EdgePlacement placement) const {
    const auto& edges = control_.skeleton.edges;
    if (successor.arc.value >= edges.size() || successor.arc.value >= control_.arcs.size() ||
        control_.arcs[successor.arc.value].edge) return false;
    const auto& edge = edges[successor.arc.value];
    return edge.edge.value == successor.arc.value && edge.owner == close && edge.placement == placement;
  }
  bool BindLabel(const ValueProgram& graph, const ProtocolCloseUnit& unit, ControlId id,
      bool iterator_exit, ForOfEmissionClose& close) const {
    const auto& plan = control_.skeleton;
    const auto next = plan.nodes[id.value].next;
    quota_.Require(!next || next->value < plan.nodes.size());
    const auto* label = next ? std::get_if<RegionTransfer>(&plan.nodes[next->value].synthetic) : nullptr;
    if (!label) return false;
    const auto& forward = plan.forward_regions;
    quota_.Require(forward && label->scope.value < forward->regions.size());
    const auto target = forward->regions[label->scope.value].target;
    const auto* arc = std::get_if<EdgeId>(&label->source);
    const bool projected = arc && unit.successor && arc->value == unit.successor->arc.value &&
        target && target->value == unit.successor->target.value &&
        PlacesSuccessor(id, *unit.successor, EdgePlacement::kNext);
    const auto* terminal = std::get_if<WorkBlockId>(&label->source);
    // The control projection owns the lexical landing of a branch. Its
    // iterator-exit port may precede the raw copy destination.
    const auto landing = EntryPhase(target, projected);
    quota_.Require(landing && landing->value < graph.phases.size() &&
        (projected || (terminal && terminal->value == id.value)) &&
        ((projected && iterator_exit) || close.pending.target == CompletionTarget{graph.phases[landing->value].input}));
    close.transfer = next;
    close.label_resume = ForOfLabelResume{label->scope, *landing, projected && iterator_exit};
    return true;
  }
  bool IsLocalJoin(ControlId close, const ProtocolCloseUnit& unit, const ForOfEmissionLoop& loop) const {
    if (!loop.loop || !unit.successor || !PlacesSuccessor(close, *unit.successor, EdgePlacement::kJoin))
      return false;
    const auto exit = control_.skeleton.loops[loop.loop->value].exit;
    // A checked try-exit port preserves its parent's continuation. Its
    // control ID can differ from the loop exit while entering the same phase.
    const auto landing = EntryPhase(WorkBlockId{unit.successor->target.value}, true);
    return landing && landing == EntryPhase(exit, true);
  }
  std::optional<ControlId> Find(const ForOfEmissionView& view,
      ControlId close, const ForOfEmissionClose& entry) {
    if (entry.pending.kind == PendingCompletionKind::kBreak &&
        view.single_pass && view.single_pass->scopes[entry.protocol.value]) {
      const auto& scope = *view.single_pass->scopes[entry.protocol.value];
      if (const auto* target = std::get_if<ExceptionNodeId>(&entry.pending.target);
          target && (*target == scope.exit || *target == scope.continuation))
        return close;
    }
    const auto& nodes = control_.skeleton.nodes;
    if (targets_.empty()) {
      quota_.Step(nodes.size());
      targets_.resize(nodes.size());
    }
    path_.clear();
    auto cursor = nodes[close.value].next;
    std::optional<ControlId> transfer;
    while (cursor) {
      quota_.Step();
      quota_.Require(cursor->value < nodes.size());
      auto& cached = targets_[cursor->value];
      if (cached.resolved) { transfer = cached.transfer; break; }
      const auto& node = nodes[cursor->value];
      if (std::holds_alternative<LoopTransfer>(node.synthetic)) {
        cached = {*cursor, true};
        transfer = cursor;
        break;
      }
      if (cursor->value >= control_.units.size() ||
          !std::holds_alternative<TryExitUnit>(control_.units[cursor->value])) {
        cached.resolved = true;
        break;
      }
      cached.resolved = true;
      path_.push_back(*cursor);
      cursor = node.next;
    }
    for (const auto id : path_) { quota_.Step(); targets_[id.value].transfer = transfer; }
    return transfer;
  }

 private:
  struct Target { std::optional<ControlId> transfer; bool resolved = false; };
  const ExceptionControl& control_;
  Quota& quota_;
  std::pmr::vector<Target> targets_;
  std::pmr::vector<ControlId> path_;
};
void IndexStepStages(const ValueProgram&, const EvaluationPlan&,
    std::span<const std::optional<WorkBlockId>>, const ForOfEvaluationPlan&,
    std::pmr::vector<const PhiBundle*>&, ForOfEmissionView&, ValueAvailability&, Quota&);

void IndexExitCopies(const ValueProgram& graph, const ForOfEvaluationInput& source,
    const EvaluationPlan& evaluation, std::span<const std::optional<WorkBlockId>> raw_blocks,
    std::span<const std::optional<ControlId>> nodes, std::span<const ControlId> reverse_order, std::pmr::vector<const PhiBundle*>& bundles,
    std::span<const std::optional<IteratorProtocolId>> nearest,
    const ForOfEvaluationPlan& plan, ForOfEmissionView& view,
    std::span<const CloseMembership> close_owners, CloseTransferIndex& close_transfers, Quota& quota) {
  ValueAvailability availability(graph, quota);
  const auto normal_boundary = [&](EdgeId id) {
    const auto& edge = graph.edges[id.value];
    return (edge.kind == FlowEdgeKind::kTaken || edge.kind == FlowEdgeKind::kFallthrough) &&
        view.close_blocks[edge.source.value] &&
        !view.close_blocks[edge.target.value];
  };
  const auto staged_throw = [&](std::size_t bundle, EdgeId id, bool* refine = nullptr) {
    const auto& edge = graph.edges[id.value];
    if (!evaluation.exceptions || edge.kind != FlowEdgeKind::kException ||
        !view.close_blocks[edge.source.value]) return false;
    // This pass projects individual edge stages. A shared prefix or an
    // earlier result save owns a separate coverage relation.
    if (!evaluation.exception_emission.bundles.empty() &&
        evaluation.exception_emission.bundles[bundle]) return false;
    const auto& phis = *evaluation.phis;
    const auto& copies = phis.bundles[bundle];
    bool local_stage = false;
    bool refine_this_bundle = false;
    for (std::size_t i = copies.first; i < std::size_t(copies.first) + copies.count; ++i) {
      quota.Step();
      const auto slot = evaluation.exceptions->staging[i];
      if (!slot || SavedByResult(evaluation, *slot)) continue;
      local_stage = true;
      if (refine && !*refine && !refine_this_bundle) {
        const auto source = ResolveEvaluationOperand(evaluation, phis.copies[i].source);
        const auto* value = std::get_if<ValueId>(&source);
        if (!value) continue;
        const auto root = plan.identity.canonical[value->value];
        const auto* phi = std::get_if<PhiDefinition>(&graph.values[root.value].origin);
        // A retained Catch's direct incoming value is substituted below.
        // A close-local merge may need unanimous equations within its SCC.
        refine_this_bundle = phi && view.close_blocks[phi->block.value] &&
            graph.phases[phi->block.value].phase != ExceptionPhase::kCatch;
      }
    }
    if (refine) *refine |= refine_this_bundle;
    return local_stage;
  };
  bool has_copies = false;
  bool has_throw_copies = false;
  bool refine_close_identities = false;
  if (evaluation.phis) for (std::size_t i = 0; i < evaluation.phis->bundles.size(); ++i) {
    quota.Step();
    const auto& bundle = evaluation.phis->bundles[i];
    const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!edge) continue;
    if (!has_copies) has_copies = !bundle.schedule.steps.empty() && normal_boundary(*edge);
    if (!has_throw_copies || (!has_copies && !refine_close_identities))
      has_throw_copies |= staged_throw(i, *edge, has_copies ? nullptr : &refine_close_identities);
    if (has_copies && has_throw_copies) break;
  }
  auto& result = view.exit_copies;
  const auto& control = source.control;
  const auto original_edge = [&](CompletionEdge edge) -> std::optional<EdgeId> {
    return OriginalCloseEdge(graph, raw_blocks, edge, quota);
  };

  // A syntactic boundary edge can be absent from the complete close
  // relation. Check every region which mentions the edge before omitting it.
  enum class RawExit : std::uint8_t { kUnproved, kCovered, kPossible };
  std::pmr::vector<RawExit> raw(graph.edges.size(), RawExit::kUnproved, &quota.memory);
  std::pmr::vector<std::uint8_t> inactive_bypasses(&quota.memory);
  const auto bypass_edge = [&](const CloseOutcomeLeaving& outcome) -> std::optional<EdgeId> {
    if (!outcome.outcome.BypassesGuard() || outcome.pending.kind == PendingCompletionKind::kThrow)
      return {};
    const auto* exit = std::get_if<CompletionEdge>(&outcome.exit);
    const auto id = exit ? original_edge(*exit) : std::nullopt;
    return id && normal_boundary(*id) ? id : std::nullopt;
  };
  if (view.completion_ports && has_copies) {
    // The original exit census includes guard arms before activation is
    // known. Qualified transitions are reached from actual entry roots;
    // any use of the same physical edge keeps its copies live.
    const auto& certificate = *view.completion_ports;
    quota.Step(graph.edges.size());
    inactive_bypasses.resize(graph.edges.size());
    for (const auto& port : certificate.exits) {
      quota.Step();
      if (const auto id = bypass_edge(port.original)) inactive_bypasses[id->value] = 1;
    }
    for (const auto& transition : certificate.transitions) {
      quota.Step();
      const auto close = transition.CloseExit();
      if (!close) continue;
      const auto* exit = std::get_if<CompletionEdge>(&certificate.exits[*close].original.exit);
      if (exit) if (const auto id = original_edge(*exit)) inactive_bypasses[id->value] = 0;
    }
  }
  const auto mark_possible = [&](const CloseOutcomeLeaving& outcome) {
    const auto* exit = std::get_if<CompletionEdge>(&outcome.exit);
    if (!exit) return;
    if (const auto id = original_edge(*exit)) {
      if (!inactive_bypasses.empty() && inactive_bypasses[id->value] &&
          outcome.outcome.BypassesGuard() && outcome.pending.kind != PendingCompletionKind::kThrow)
        return;
      raw[id->value] = RawExit::kPossible;
    }
  };
  for (const auto& region : source.ownership.Summary().regions) {
    quota.Step();
    const auto* proof = region.boundary ? &*region.boundary : nullptr;
    const bool complete = proof && proof->entry_coverage == CloseProofState::kVerified &&
        proof->port_coverage == CloseProofState::kVerified;
    for (const auto& edge : region.edges) if (const auto id = original_edge(edge)) {
      if (graph.edges[id->value].kind == FlowEdgeKind::kException) continue;
      if (!complete) raw[id->value] = RawExit::kPossible;
      else if (raw[id->value] == RawExit::kUnproved) raw[id->value] = RawExit::kCovered;
    }
    // An exception inside a close can enter another close's handler. A
    // boundary test alone misses it. Use every region's proof of the actual
    // Before event, and retain any edge with a possible original outcome.
    for (const auto& member : region.members) {
      quota.Step();
      if (!raw_blocks[member.node.value]) continue;
      const auto& block = graph.blocks[raw_blocks[member.node.value]->value];
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        quota.Step(); const auto edge = block.first_edge.value + i;
        if (graph.edges[edge].kind != FlowEdgeKind::kException || raw[edge] == RawExit::kPossible) continue;
        const bool excluded = complete && (member.role == CloseMemberRole::kComparison ||
            member.role == CloseMemberRole::kInfeasible);
        raw[edge] = excluded ? RawExit::kCovered : RawExit::kPossible;
      }
    }
    if (proof) for (const auto& port : proof->ports) { quota.Step(); mark_possible(port); }
    if (region.outcomes)
      for (const auto& port : region.outcomes->leaving) { quota.Step(); mark_possible(port); }
  }
  for (const auto& port : view.ports) { quota.Step(); mark_possible(port.outcome); }
  if (view.completion_ports) {
    for (const auto& port : view.completion_ports->exits) {
      quota.Step(); mark_possible(port.original);
    }
    for (const auto& port : view.completion_ports->resumes) {
      quota.Step();
      if (const auto id = original_edge(port.original)) raw[id->value] = RawExit::kPossible;
    }
  }
  // A result saved at Commit still has a staging obligation at each feasible
  // throw. Transport this original-edge exclusion even if the edge has no
  // local save or copy for the emission pass to place.
  for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i) {
    quota.Step();
    const auto& exit = graph.exceptional_exits[i];
    if (!exit.handler) continue;
    const auto block = graph.ops[exit.op.value].block;
    if (!view.close_blocks[block.value]) continue;
    const auto& source_block = graph.blocks[block.value];
    bool found = false, excluded = true;
    for (std::uint32_t n = 0; n < source_block.edge_count; ++n) {
      quota.Step();
      const auto e = source_block.first_edge.value + n;
      const auto& edge = graph.edges[e];
      if (edge.kind != FlowEdgeKind::kException || edge.target != exit.handler->entry) continue;
      found = true;
      excluded &= raw[e] == RawExit::kCovered;
    }
    if (!found || !excluded) continue;
    if (view.excluded_close_throws.empty())
      quota.Array(view.excluded_close_throws, graph.exceptional_exits.size());
    view.excluded_close_throws[i] = 1;
  }
  if (!evaluation.phis) return;
  if (!has_copies && !has_throw_copies) {
    IndexStepStages(graph, evaluation, raw_blocks, plan, bundles, view, availability, quota);
    return;
  }
  const auto& phis = *evaluation.phis;
  if (has_copies) quota.Array(result.edges, graph.edges.size());
  IndexPhiBundles(graph, phis, bundles, quota);
  for (std::size_t e = 0; e < bundles.size(); ++e) {
    quota.Step();
    if (!bundles[e] || raw[e] != RawExit::kCovered) continue;
    const EdgeId id{static_cast<std::uint32_t>(e)};
    if ((!bundles[e]->schedule.steps.empty() && normal_boundary(id)) ||
        staged_throw(static_cast<std::size_t>(bundles[e] - phis.bundles.data()), id)) {
      if (result.edges.empty()) quota.Array(result.edges, graph.edges.size());
      result.edges[e] = ForOfCopyPlacement::kUnreachable;
    }
  }
  // Normal exit equivalence also needs local equations within an SCC. Close
  // snapshots alone can borrow the already verified protocol identities.
  const auto known = has_copies ? std::span<const ValueId>{} : std::span<const ValueId>{plan.identity.canonical};
  if (!view.completion_ports) IndexStepStages(graph, evaluation, raw_blocks, plan, bundles, view, availability, quota);
  std::optional<ValueIdentities> identities;
  const auto qualified_roots = QualifiedCloseRoots(graph, view, raw_blocks, nodes, has_throw_copies, quota);
  if (has_throw_copies) {
    CloseStageCoverage coverage(quota);
    auto close_identities = known;
    if (refine_close_identities && !known.empty()) {
      auto refined = RefineValueIdentities(graph, known, quota.Remaining());
      if (const auto* failure = std::get_if<ValueSimplifyError>(&refined))
        quota.Fail(*failure == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
            *failure == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kCorrespondence);
      identities = std::get<ValueIdentities>(std::move(refined));
      quota.memory.Retain(identities->allocated_bytes);
      quota.Step(identities->work);
      close_identities = identities->canonical;
    }
    IndexCloseStages(graph, evaluation, raw_blocks, reverse_order, bundles, qualified_roots,
        close_identities, identities, view, coverage, availability, quota);
    PlaceCloseStages(graph, evaluation, raw_blocks, identities, close_identities, coverage,
        plan, bundles, close_owners, availability, view, quota);
  }
  if (view.completion_ports && view.step_stages.demands.empty())
    IndexStepStages(graph, evaluation, raw_blocks, plan, bundles, view, availability, quota);
  if (!has_copies) return;
  quota.Array(result.offsets, view.loops.size() + 1);
  quota.Array(result.transfers, control.skeleton.nodes.size());

  const auto canonical = [&](ValueOperand operand) -> ValueOperand {
    operand = ResolveEvaluationOperand(evaluation, operand);
    const auto* value = std::get_if<ValueId>(&operand);
    return value ? ValueOperand{identities->canonical[value->value]} : operand;
  };
  struct CopyRange { std::size_t first, count; };
  std::pmr::vector<std::optional<CopyRange>> programs(&quota.memory);
  std::pmr::vector<ParallelCopy> copies(&quota.memory);
  const auto normalize = [&](EdgeId id) -> std::optional<CopyRange> {
    auto& program = programs[id.value];
    if (program) return program;
    const auto& bundle = *bundles[id.value];
    if (bundle.expression_input && AssignmentProducer(evaluation, *bundle.expression_input))
      return std::nullopt;
    const auto first = copies.size();
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      quota.Step();
      if (phis.projection[i] != PhiCopyUse::kRetained) continue;
      auto copy = phis.copies[i];
      copy.source = canonical(copy.source);
      if (!SameCopyValue(copy.source, ValueOperand{copy.destination})) copies.push_back(copy);
    }
    std::sort(copies.begin() + first, copies.end(), [&](const auto& a, const auto& b) {
      quota.Step();
      return a.destination < b.destination;
    });
    program = CopyRange{first, copies.size() - first};
    return program;
  };
  const auto equivalent = [&](EdgeId a, EdgeId b) {
    if (a == b) return true;
    const auto* x = bundles[a.value];
    const auto* y = bundles[b.value];
    if (!x || !y || x->schedule.steps.empty() || y->schedule.steps.empty() ||
        graph.edges[a.value].target != graph.edges[b.value].target)
      return false;
    if (!identities) {
      auto indexed = AnalyzeValueIdentities(graph, quota.Remaining(), ValueIdentityMode::kTrivialEquations);
      if (const auto* failure = std::get_if<ValueSimplifyError>(&indexed))
        quota.Fail(*failure == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
            *failure == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kCorrespondence);
      identities = std::get<ValueIdentities>(std::move(indexed));
      quota.memory.Retain(identities->allocated_bytes);
      quota.Step(identities->work);
    }
    if (programs.empty()) { quota.Step(graph.edges.size()); programs.resize(graph.edges.size()); }
    const auto first = normalize(a), second = normalize(b);
    if (!first || !second || first->count != second->count) return false;
    quota.Step(first->count);
    return std::equal(copies.begin() + first->first, copies.begin() + first->first + first->count,
        copies.begin() + second->first, [](const auto& p, const auto& q) {
      return p.destination == q.destination && SameCopyValue(p.source, q.source);
    });
  };

  struct Transfer { ControlId id; std::optional<ForOfResume> resume; };
  const auto close_transfer = [&](ControlId close, const ForOfEmissionClose& entry,
                                  IteratorProtocolId last, std::optional<EdgeId> copies) -> std::optional<Transfer> {
    const auto transfer = entry.transfer ? entry.transfer : close_transfers.Find(view, close, entry);
    if (!transfer) return {};
    if (*transfer == close) {
      if (last != entry.protocol) return {};
      return Transfer{close, {}};
    }
    if (entry.label_resume) {
      const auto& label = *entry.label_resume;
      if (label.iterator_exit) {
        // The raw outcome bypasses the exhaustion corridor. Emit its copies
        // after the native close and continue at the iterator's own exit.
        if (last != entry.protocol || (copies && entry.pending.target !=
            CompletionTarget{graph.phases[graph.edges[copies->value].target.value].input})) return {};
        return Transfer{*transfer, {}};
      }
      if (copies && graph.edges[copies->value].target != label.landing) return {};
      return Transfer{*transfer, label.scope};
    }
    const auto& syntax = control.skeleton.nodes[transfer->value].synthetic;
    const auto* jump = std::get_if<LoopTransfer>(&syntax);
    if (!jump) return {};
    const auto& loop = control.skeleton.loops[jump->loop.value];
    const bool breaking = jump->kind == LoopTransferKind::kBreak;
    if (breaking && view.wrappers[jump->loop.value] == last.value &&
        entry.pending.kind == PendingCompletionKind::kBreak) return Transfer{*transfer, {}};
    const auto closing = view.loops[last.value].loop;
    if (!closing || nearest.empty() ||
        (breaking && entry.pending.kind == PendingCompletionKind::kContinue))
      return {};
    // The verified control plan owns the lexical jump. Its destination must
    // preserve exactly the native scopes active after this close so the
    // copied state cannot be observed before another iterator's return.
    const auto parent = loop.parent ? nearest[loop.parent->value] : std::nullopt;
    const auto closing_parent = control.skeleton.loops[closing->value].parent;
    const auto enclosing = closing_parent ? nearest[closing_parent->value] : std::nullopt;
    if ((breaking ? parent : nearest[jump->loop.value]) != enclosing)
      return {};
    const auto destination = breaking ? loop.exit : std::optional{loop.header};
    const auto phase = close_transfers.EntryPhase(destination);
    if (!phase || entry.pending.target != CompletionTarget{graph.phases[phase->value].input})
      return {};
    return Transfer{*transfer, ForOfLoopResume{jump->kind, jump->loop}};
  };
  struct Route {
    IteratorProtocolId protocol;
    ForOfTransferCopies copies;
    std::uint32_t parent, first, count = 1;
  };
  std::pmr::vector<Route> routes(&quota.memory);
  const auto root = [&](std::uint32_t id) {
    while (routes[id].parent != id) {
      quota.Step();
      routes[id].parent = routes[routes[id].parent].parent;
      id = routes[id].parent;
    }
    return id;
  };
  const auto merge = [&](std::uint32_t a, std::uint32_t b) {
    a = root(a);
    b = root(b);
    if (a == b) return a;
    const auto& left = routes[routes[a].first];
    const auto& right = routes[routes[b].first];
    quota.Require(left.protocol == right.protocol && left.copies.resume == right.copies.resume &&
        equivalent(left.copies.edge, right.copies.edge));
    if (routes[a].count < routes[b].count) std::swap(a, b);
    routes[b].parent = a;
    routes[a].count += routes[b].count;
    routes[a].first = std::min(routes[a].first, routes[b].first);
    return a;
  };
  std::pmr::vector<std::uint8_t> empty_transfers(result.transfers.size(), 0, &quota.memory);
  std::pmr::vector<std::optional<std::uint32_t>> represented(graph.edges.size(), {}, &quota.memory);
  const auto jumps = [](const ForOfEmissionClose& close) {
    return close.pending.kind == PendingCompletionKind::kBreak ||
        close.pending.kind == PendingCompletionKind::kContinue;
  };
  const auto resumes = [](const CloseOutcomeLeaving& outcome) {
    return outcome.outcome.kind == CloseOutcomeKind::kMissingOrNullish ||
        outcome.outcome.kind == CloseOutcomeKind::kSuccessObject || outcome.outcome.BypassesGuard();
  };
  const auto copies_on = [&](EdgeId edge) {
    return bundles[edge.value] && !bundles[edge.value]->schedule.steps.empty();
  };
  const auto select = [&](std::optional<EdgeId>& representative, EdgeId edge) {
    if (copies_on(edge) && (!representative || edge < *representative)) representative = edge;
  };
  const auto attach = [&](std::optional<std::uint32_t>& owner, std::uint32_t route) {
    owner = owner ? merge(*owner, route) : root(route);
  };
  const auto place = [&](ControlId id, const ForOfEmissionClose& close, IteratorProtocolId last,
                         std::optional<EdgeId> representative, bool modeled) -> std::optional<std::uint32_t> {
    const auto transfer = close_transfer(id, close, last, representative);
    if (!representative) {
      if (transfer) {
        quota.Require(!result.transfers[transfer->id.value]);
        empty_transfers[transfer->id.value] = 1;
      }
      return {};
    }
    quota.Require(modeled && transfer && !empty_transfers[transfer->id.value]);
    const auto input = bundles[representative->value]->expression_input;
    quota.Require(!input || !AssignmentProducer(evaluation, *input));
    auto& index = result.transfers[transfer->id.value];
    if (!index) {
      index = static_cast<std::uint32_t>(routes.size());
      routes.push_back({last, {*representative, transfer->resume}, *index, *index});
    } else {
      const auto& route = routes[routes[root(*index)].first];
      quota.Require(route.protocol == last && route.copies.resume == transfer->resume &&
          equivalent(route.copies.edge, *representative));
    }
    return index;
  };
  const auto record = [&](EdgeId edge, std::uint32_t route) {
    if (!represented[edge.value]) {
      const auto representative = routes[routes[root(route)].first].copies.edge;
      quota.Require(equivalent(representative, edge));
    }
    attach(represented[edge.value], route);
  };
  if (view.completion_ports) {
    // A placed action exposes its local outcomes in view.ports. Nested
    // closes can continue through another qualified state before supplying
    // the final normal edge. Borrow that DAG without expanding paths. Each
    // suffix is summarized once and accepted action owners flow forward once.
    const auto& certificate = *view.completion_ports;
    struct Summary {
      std::optional<EdgeId> representative;
      std::optional<IteratorProtocolId> last;
      bool modeled = true;
    };
    struct Relay { std::uint32_t next; };
    struct Terminal { EdgeId edge; IteratorProtocolId last; };
    struct Unmodeled {};
    using Step = std::variant<std::monostate, Relay, Terminal, Unmodeled>;
    const auto state_entry = [&](std::uint32_t id) -> const CompletionPortEntry* {
      const auto* entry = std::get_if<CompletionEntryIndex>(&certificate.qualified[id].position);
      return entry ? &certificate.entries[entry->value] : nullptr;
    };
    const auto transition = [&](std::uint32_t state, const CompletionQualifiedTransition& arc) -> Step {
      const auto* entry = state_entry(state);
      if (!entry || (entry->original.pending.kind != PendingCompletionKind::kBreak &&
                     entry->original.pending.kind != PendingCompletionKind::kContinue)) return {};
      const auto outcome = arc.CloseExit();
      if (!outcome) return Unmodeled{};
      const auto& exit = certificate.exits[*outcome].original;
      if (entry->original.pending != exit.pending)
        return exit.pending.kind == PendingCompletionKind::kThrow ? Step{} : Step{Unmodeled{}};
      const auto* cut = std::get_if<CompletionEdge>(&exit.exit);
      const auto edge = cut ? original_edge(*cut) : std::nullopt;
      if (!edge || !resumes(exit)) return Unmodeled{};
      if (arc.next) {
        const auto* next = state_entry(*arc.next);
        if (!next || next->original.pending != entry->original.pending ||
            (copies_on(*edge) && !result.Suppresses(*edge))) return Unmodeled{};
        return Relay{*arc.next};
      }
      if (!normal_boundary(*edge)) return Unmodeled{};
      return Terminal{*edge, entry->protocol};
    };
    const auto include = [&](Summary& summary, std::optional<IteratorProtocolId> last) {
      if (last) {
        summary.modeled &= !summary.last || summary.last == last;
        summary.last = last;
      }
    };
    quota.Step(certificate.qualified.size());
    std::pmr::vector<Summary> suffixes(certificate.qualified.size(), {}, &quota.memory);
    for (auto at = certificate.order.rbegin(); at != certificate.order.rend(); ++at) {
      quota.Step(); const auto id = *at;
      const auto& state = certificate.qualified[id];
      auto& suffix = suffixes[id];
      for (const auto& arc : std::span{certificate.transitions}.subspan(state.first, state.count)) {
        quota.Step(); const auto step = transition(id, arc);
        if (const auto* relay = std::get_if<Relay>(&step)) {
          const auto& next = suffixes[relay->next];
          suffix.modeled &= next.modeled;
          include(suffix, next.last);
          if (next.representative) select(suffix.representative, *next.representative);
        } else if (const auto* terminal = std::get_if<Terminal>(&step)) {
          include(suffix, terminal->last);
          select(suffix.representative, terminal->edge);
        } else if (std::holds_alternative<Unmodeled>(step)) suffix.modeled = false;
      }
    }
    quota.Step(certificate.qualified.size());
    std::pmr::vector<std::optional<std::uint32_t>> owners(certificate.qualified.size(), {}, &quota.memory);
    for (const auto& root : qualified_roots) {
      quota.Step();
      const auto* close = view.closes[root.unit.value];
      if (!close || !jumps(*close)) continue;
      const auto& suffix = suffixes[root.state];
      if (const auto owner = place(root.unit, *close, suffix.last.value_or(close->protocol),
              suffix.representative, suffix.modeled)) attach(owners[root.state], *owner);
    }
    for (const auto id : certificate.order) {
      quota.Step();
      if (!owners[id]) continue;
      const auto& state = certificate.qualified[id];
      for (const auto& arc : std::span{certificate.transitions}.subspan(state.first, state.count)) {
        quota.Step(); const auto step = transition(id, arc);
        if (const auto* relay = std::get_if<Relay>(&step)) attach(owners[relay->next], *owners[id]);
        else if (const auto* terminal = std::get_if<Terminal>(&step)) record(terminal->edge, *owners[id]);
      }
    }
  } else {
    std::pmr::vector<EdgeId> outcomes(&quota.memory);
    for (std::uint32_t c = 0; c < view.closes.size(); ++c) {
      quota.Step();
      const auto& close = view.closes[c];
      if (!close || !jumps(*close)) continue;
      outcomes.clear();
      std::optional<EdgeId> representative;
      bool modeled = true;
      for (const auto& port : std::span{view.ports}.subspan(close->first_port, close->port_count)) {
        quota.Step();
        if (port.outcome.pending != close->pending) continue;
        const auto* exit = std::get_if<CompletionEdge>(&port.outcome.exit);
        const auto edge = exit ? original_edge(*exit) : std::nullopt;
        if (!edge || !normal_boundary(*edge) || !resumes(port.outcome)) { modeled = false; continue; }
        outcomes.push_back(*edge);
        select(representative, *edge);
      }
      if (const auto owner = place({c}, *close, close->protocol, representative, modeled)) {
        for (const auto edge : outcomes) { quota.Step(); record(edge, *owner); }
      }
    }
  }
  for (std::size_t i = 0; i < represented.size(); ++i) {
    quota.Step();
    if (const auto owner = represented[i]) {
      auto& placement = result.edges[i];
      const auto edge = routes[routes[root(*owner)].first].copies.edge;
      quota.Require(placement == ForOfCopyPlacement::kOriginal);
      placement = i == edge.value ? ForOfCopyPlacement::kAfterClose : ForOfCopyPlacement::kEquivalentExit;
    }
  }
  std::size_t count = 0;
  for (std::uint32_t r = 0; r < routes.size(); ++r) {
    quota.Step();
    if (routes[root(r)].first != r) continue;
    ++result.offsets[routes[r].protocol.value + 1];
    ++count;
  }
  quota.Array(result.routes, count);
  for (std::size_t i = 1; i < result.offsets.size(); ++i) {
    quota.Step(); result.offsets[i] += result.offsets[i - 1];
  }
  std::pmr::vector<std::uint32_t> next(result.offsets.begin(), result.offsets.end(), &quota.memory);
  std::pmr::vector<std::uint32_t> ordered(routes.size(), 0, &quota.memory);
  for (std::uint32_t r = 0; r < routes.size(); ++r) {
    quota.Step();
    const auto owner = root(r);
    if (routes[owner].first != r) continue;
    const auto& route = routes[r];
    const auto index = next[route.protocol.value]++;
    result.routes[index] = route.copies;
    ordered[owner] = index;
  }
  for (auto& index : result.transfers) {
    quota.Step();
    if (index) index = ordered[root(*index)];
  }
}
// A native loop has a source position before acquisition and one at each
// ordinary incoming edge of the next iteration. A carried phi can supply
// the exact snapshot at all implicit step events. The first contribution
// must already agree with setup's save, since acquisition and lookup can
// throw before the first step. Repeat saves read the phi after edge copies.
LoopStepStages PlanStepStages(const ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const std::optional<WorkBlockId>> raw_blocks, const ForOfEvaluationPlan& plan,
    std::pmr::vector<const PhiBundle*>& bundles, const ForOfEmissionView& view,
    ValueAvailability& availability, Quota& quota, std::pmr::vector<LoopStepSite>& sites,
    std::span<const std::optional<ForOfCloseStageSite>> close_sites, std::span<const EdgeId> replaced) {
  if (!evaluation.exceptions || !evaluation.phis ||
      (evaluation.exception_emission.groups.empty() && sites.empty())) return {};
  const auto& copies = *evaluation.phis;
  const auto& exceptions = *evaluation.exceptions;
  const auto& emission = evaluation.exception_emission;
  std::pmr::vector<std::uint8_t> refused(plan.identity.loops.size(), 0, &quota.memory);
  const auto canonical = [&](const ValueOperand& input) -> ValueOperand {
    auto operand = ResolveEvaluationOperand(evaluation, input);
    if (const auto* value = std::get_if<ValueId>(&operand))
      operand = ResolveEvaluationOperand(evaluation, plan.identity.canonical[value->value]);
    return operand;
  };
  for (auto& site : sites) { quota.Step(); site.source = canonical(site.source); }
  const auto removed = [&](EdgeId edge) {
    return view.exit_copies.Suppresses(edge) || std::binary_search(replaced.begin(), replaced.end(), edge,
        [&](auto a, auto b) { quota.Step(); return a < b; });
  };
  for (std::size_t b = 0; b < copies.bundles.size(); ++b) {
    quota.Step(); const auto* stage = std::get_if<ThrowCopies>(&exceptions.placements[b]);
    if (!stage || removed(stage->edge)) continue;
    const auto& member = plan.identity.operations[stage->operation.value];
    if (!member || (member->role != ForOfRole::kAdvanceAwait &&
        (member->role < ForOfRole::kAdvance || member->role > ForOfRole::kValue))) continue;
    const auto& loop = plan.identity.loops[member->protocol.value];
    if (!loop.header || !raw_blocks[loop.header->value]) continue;
    const auto& bundle = copies.bundles[b];
    for (std::uint32_t j = 0; j < bundle.count; ++j) {
      quota.Step(); const auto c = bundle.first + j;
      const auto slot = exceptions.staging[c];
      if (!slot || SavedByResult(evaluation, *slot)) continue;
      const auto operand = canonical(copies.copies[c].source);
      const auto* value = std::get_if<ValueId>(&operand);
      if ((!emission.bundles.empty() && emission.bundles[b]) || view.exit_copies.Private(*slot) ||
          (value && (view.exit_copies.Private(*value) || ForOfValue(evaluation, *value) ||
                     !HasRetainedCatchSnapshotValue(graph, evaluation, *value)))) {
        refused[member->protocol.value] = 1;
        continue;
      }
      sites.push_back({member->protocol.value, *stage, *slot, operand});
    }
  }
  if (sites.empty()) return {};
  IndexPhiBundles(graph, copies, bundles, quota);
  const auto setup = [&](std::uint32_t protocol) -> std::optional<LoopStepSetup> {
    if (refused[protocol]) return {};
    const auto& loop = plan.identity.loops[protocol];
    if (!loop.header || !raw_blocks[loop.header->value]) return {};
    const auto header = *raw_blocks[loop.header->value];
    if (!close_sites.empty()) if (const auto& site = close_sites[loop.acquisition.value]) {
      const auto close = view.StageEntry(site->unit);
      const auto& range = view.close_stages.entries[site->unit.value];
      return LoopStepSetup{header, graph.edges[close.edge.value].target, loop.acquisition,
          std::span{view.close_stages.assignments}.subspan(range.first, range.count), range.first, LoopStepSave::kClose};
    }
    if (emission.entries.empty()) return {};
    const auto group = emission.entries[loop.acquisition.value];
    if (!group) return {};
    const auto& saved = emission.groups[*group];
    if (saved.root != loop.acquisition) return {};
    return LoopStepSetup{header, saved.handler, loop.acquisition,
        std::span{emission.assignments}.subspan(saved.first, saved.count), saved.first};
  };
  const auto eligible = [&](EdgeId edge) {
    return !view.close_blocks[graph.edges[edge.value].source.value] &&
        view.exit_copies.Placement(edge) == ForOfCopyPlacement::kOriginal && !removed(edge);
  };
  return PlaceLoopStepStages(graph, evaluation, copies, bundles, availability.Dominators(), sites, setup, canonical, eligible, quota);
}

void IndexStepStages(const ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const std::optional<WorkBlockId>> raw_blocks, const ForOfEvaluationPlan& plan,
    std::pmr::vector<const PhiBundle*>& bundles, ForOfEmissionView& view,
    ValueAvailability& availability, Quota& quota) {
  std::pmr::vector<LoopStepSite> sites(&quota.memory);
  auto steps = PlanStepStages(graph, evaluation, raw_blocks, plan, bundles, view, availability, quota, sites);
  PublishStepStages(graph, view, std::move(steps), quota);
}

void IndexExhaustionSteps(const ValueProgram& graph, const ForOfEvaluationInput& source,
    const EvaluationPlan& evaluation, std::span<const std::optional<WorkBlockId>> raw_blocks,
    std::pmr::vector<const PhiBundle*>& bundles, ForOfEmissionView& view, Quota& quota) {
  auto& copies = view.exit_copies;
  if (!evaluation.phis || view.loops.empty()) return;
  const auto& iterations = source.ownership.Summary().iterations;
  const auto& flow = source.input.flow;
  quota.Require(iterations.size() == view.loops.size());
  std::pmr::vector<std::uint8_t> shared(iterations.size(), 0, &quota.memory);
  bool needs_copies = false;
  for (const auto& close : view.closes.Rows()) {
    quota.Step();
    if (close.pending.kind != PendingCompletionKind::kBreak) continue;
    const auto i = close.protocol.value;
    const auto& iteration = iterations[i];
    if (close.pending.target != CompletionTarget{iteration.exit}) continue;
    const auto& edge = graph.edges[view.loops[i].exhausted.value];
    if (graph.phases[edge.target.value].input == iteration.exit) continue;
    shared[i] = 1;
    needs_copies = true;
  }
  if (!needs_copies) return;

  IndexPhiBundles(graph, *evaluation.phis, bundles, quota);
  std::pmr::vector<std::uint8_t> visited(raw_blocks.size(), 0, &quota.memory);
  std::pmr::vector<ForOfExhaustionStep> steps(&quota.memory);
  std::pmr::vector<EdgeId> inputs(&quota.memory);
  quota.Step(graph.blocks.size());
  std::pmr::vector<std::uint32_t> predecessors(graph.blocks.size(), 0, &quota.memory);
  ++predecessors.front();  // Invocation is an additional entry to the first phase.
  for (const auto& edge : graph.edges) {
    quota.Step();
    if (graph.phases[edge.source.value].reachability == PhaseReachability::kReachable)
      ++predecessors[edge.target.value];
  }
  quota.Array(copies.exhaustion_offsets, iterations.size() + 1);
  for (std::size_t i = 0; i < iterations.size(); ++i) {
    quota.Step();
    copies.exhaustion_offsets[i] = static_cast<std::uint32_t>(steps.size());
    if (!shared[i]) continue;
    const auto& iteration = iterations[i];
    const auto& exhausted = graph.edges[view.loops[i].exhausted.value];
    auto node = graph.phases[exhausted.target.value].input;
    inputs.clear();
    // Follow the original done edge to the shared continuation. Each interior
    // phase has one incoming edge, so break and exceptional completions cannot
    // execute its roots or input copies. Preserve their original order.
    while (node != iteration.exit) {
      quota.Step();
      quota.Require(node.value < raw_blocks.size() && raw_blocks[node.value] && !visited[node.value]);
      visited[node.value] = 1;
      const auto block = *raw_blocks[node.value];
      quota.Require(predecessors[block.value] == 1);
      const auto& phase = graph.phases[block.value];
      if (phase.phase == ExceptionPhase::kBefore && phase.operation) {
        const auto op = *phase.operation;
        const auto& operation = graph.ops[op.value];
        const auto& placement = evaluation.operations[op.value];
        if (placement.kind == EvaluationKind::kPhiInput) {
          quota.Require(placement.consumer && EvaluationProducer(graph, evaluation, *placement.consumer) == op);
          const auto& incoming = graph.uses[placement.consumer->value].incoming;
          const auto* edge = incoming ? std::get_if<EdgeId>(&*incoming) : nullptr;
          quota.Require(edge != nullptr);
          inputs.push_back(*edge);
        } else if (operation.life == ValueLife::kLive && placement.kind == EvaluationKind::kRoot &&
            placement.temporary && CanErasePureOp(operation)) {
          if (copies.exhaustion_roots.empty()) quota.Array(copies.exhaustion_roots, graph.ops.size());
          quota.Require(!copies.exhaustion_roots[op.value]);
          copies.exhaustion_roots[op.value] = 1;
          steps.emplace_back(op);
        } else {
          quota.Require(operation.life != ValueLife::kLive || placement.kind == EvaluationKind::kAlias ||
              placement.kind == EvaluationKind::kElidedPure || std::holds_alternative<ValueJump>(operation.operation) ||
              std::holds_alternative<ValueNop>(operation.operation));
        }
      }
      const auto& entry = flow.nodes[node.value];
      quota.Require(entry.successor_count == 1 && entry.successors[0].kind != ExceptionArcKind::kException);
      const auto edge = OriginalCloseEdge(graph, raw_blocks, {node, 0}, quota);
      quota.Require(edge && !view.close_blocks[block.value]);
      if (bundles[edge->value] && !bundles[edge->value]->schedule.steps.empty()) {
        if (copies.edges.empty()) quota.Array(copies.edges, graph.edges.size());
        quota.Require(copies.edges[edge->value] == ForOfCopyPlacement::kOriginal);
        copies.edges[edge->value] = ForOfCopyPlacement::kOnExhaustion;
        steps.emplace_back(*edge);
      }
      node = entry.successors[0].target;
    }
    // A materialized copy moves with its existing phi expression consumer.
    for (const auto edge : inputs) {
      quota.Step();
      quota.Require(copies.Placement(edge) == ForOfCopyPlacement::kOnExhaustion);
    }
  }
  copies.exhaustion_offsets.back() = static_cast<std::uint32_t>(steps.size());
  quota.Array(copies.exhaustion_steps, steps.size());
  std::copy(steps.begin(), steps.end(), copies.exhaustion_steps.begin());
}
void IndexInlineCloseLowering(const ValueProgram& graph, const ForOfEvaluationInput& source,
    const ForOfEvaluationPlan& plan, ForOfEmissionView& view, Quota& quota) {
  const auto* ports = view.completion_ports.get();
  if (!ports) return;
  // Ark's IteratorContext::AbortContext emits the close in the abrupt
  // statement's protection. A retained handler that receives a close error
  // but does not protect acquisition requires that lowering. The verifier
  // still replays the actual tree's action, handler and closed-state paths.
  const auto& nodes = source.input.flow.nodes;
  for (const auto& transition : ports->transitions) {
    quota.Step();
    const auto index = transition.CloseExit();
    if (!index || transition.next) continue;
    const auto& exit = ports->exits[*index];
    if (exit.original.pending.kind != PendingCompletionKind::kThrow ||
        ports->entries[exit.entry].original.pending.kind == PendingCompletionKind::kThrow) continue;
    auto& loop = view.loops[exit.protocol.value];
    if (loop.lowering == ForOfLowering::kArkInlineClose) continue;
    const auto* edge = std::get_if<CompletionEdge>(&exit.original.exit);
    if (!edge) continue;
    const auto& dispatch = nodes[edge->source.value].exception;
    if (!dispatch || !dispatch->target) continue;
    const auto region = dispatch->target->region.value;
    if (source.control.region_roles[region] != ExceptionRegionRole::kOrdinaryTry) continue;
    const auto acquire = plan.identity.loops[exit.protocol.value].acquisition;
    const auto at = nodes[graph.phases[graph.ops[acquire.value].block.value].input.value].instruction;
    const auto& protected_range = source.regions.layout.regions[region].body;
    if (at < protected_range.begin || at >= protected_range.end)
      loop.lowering = ForOfLowering::kArkInlineClose;
  }
}
ForOfEmissionView Build(const ValueProgram& g,const ForOfEvaluationInput& source,
    const ForOfEvaluationPlan& plan,Quota& q,const EvaluationPlan* evaluation) {
  // Re-derive all protocol identity, original edges, close priority and ownership
  // before interpreting the immutable ControlPlan. No builder flag is a proof.
  q.memory.Observe(q.memory.Available());
  const auto checked=VerifyForOfEvaluationPlan(g,source,plan,q.Remaining());
  if(const auto* f=std::get_if<ForOfIterationFailure>(&checked))throw *f;
  q.Step(std::get<std::uint64_t>(checked));
  const auto& control=source.control;ForOfEmissionView out;
  out.completion_ports=source.ownership.Summary().completion_ports;
  out.continuations=source.control.continuations;
  out.single_pass=source.control.single_pass;
  if (out.continuations) q.Require(CheckIteratorContinuationInputs(ContinuationInput(g),
      *out.continuations,[&](std::uint64_t n){q.Step(n);}));
  const auto copy=[&](auto& to,const auto& from){q.Array(to,from.size());std::copy(from.begin(),from.end(),to.begin());};
  const auto& f=source.ownership.Forwarding();copy(out.forwarding.regions,f.regions);copy(out.forwarding.blocks,f.blocks);copy(out.forwarding.operations,f.operations);copy(out.forwarding.exits,f.exits);
  copy(out.forwarding.close_enclosures, f.close_enclosures);
  copy(out.forwarding.closed_dispatches, f.closed_dispatches);
  q.Array(out.loops,plan.identity.loops.size());q.Array(out.wrappers,control.skeleton.loops.size());
  q.Require(control.units.size() <= UINT32_MAX, Error::kResourceLimit);
  q.Array(out.ports,plan.events.ports.size());q.Array(out.close_blocks,g.blocks.size());
  std::pmr::vector<std::optional<WorkBlockId>> raw_blocks(source.input.flow.nodes.size(),{},&q.memory);
  for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();const auto r=g.phases[b].input;q.Require(r.value<raw_blocks.size() && !raw_blocks[r.value]);raw_blocks[r.value]=WorkBlockId{b};}
  std::pmr::vector<std::optional<ControlId>> nodes(g.blocks.size(),{},&q.memory);
  std::pmr::vector<std::optional<ControlId>> raw(source.input.flow.nodes.size(),{},&q.memory);
  std::pmr::vector<std::optional<LoopId>> headers(control.units.size(),{},&q.memory);
  std::pmr::vector<CloseMembership> close_raw(source.input.flow.nodes.size(), CloseMembership::kOutside, &q.memory);
  const auto& close_regions = source.ownership.Summary().regions;
  constexpr auto first_owner = static_cast<std::uint32_t>(CloseMembership::kFirstRegion);
  q.Require(close_regions.size() <= UINT32_MAX - first_owner, Error::kResourceLimit);
  for (std::uint32_t i = 0; i < close_regions.size(); ++i) {
    const auto owner = static_cast<CloseMembership>(i + first_owner);
    for (const auto& member : close_regions[i].members) {
      q.Step(); q.Require(member.node.value < close_raw.size());
      auto& at = close_raw[member.node.value];
      at = at == CloseMembership::kOutside || at == owner ? owner : CloseMembership::kShared;
    }
  }
  for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();q.Require(g.phases[b].input.value<close_raw.size());out.close_blocks[b]=close_raw[g.phases[b].input.value]!=CloseMembership::kOutside;}
  std::size_t close_count = 0;
  for (std::uint32_t n = 0; n < control.units.size(); ++n) {
    q.Step();
    const auto& unit = control.units[n];
    if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) {
      q.Require(phase->block.value < nodes.size() && !nodes[phase->block.value]);
      nodes[phase->block.value] = ControlId{n};
      const auto input = g.phases[phase->block.value].input;
      q.Require(input.value < raw.size() && !raw[input.value]);
      raw[input.value] = ControlId{n};
    } else {
      close_count += std::holds_alternative<ProtocolCloseUnit>(unit);
    }
  }
  std::vector<std::uint32_t> close_units;
  std::vector<ForOfEmissionClose> close_rows;
  if (close_count) {
    q.Array(close_units, control.units.size());
    q.Array(close_rows, close_count);
    q.memory.Retain(ForOfEmissionCloses::StorageBytes());
  }
  out.closes=ForOfEmissionCloses(control.units.size(),std::move(close_units),std::move(close_rows));
  for(std::uint32_t l=0;l<control.skeleton.loops.size();++l){q.Step();const auto h=control.skeleton.loops[l].header.value;q.Require(h<headers.size() && !headers[h]);headers[h]=LoopId{l};}
  std::pmr::vector<std::optional<WorkBlockId>> commits(g.ops.size(),{},&q.memory);
  for(const auto& e:plan.events.events){q.Step();q.Require(e.operation.value<commits.size() && !commits[e.operation.value]);commits[e.operation.value]=e.commit;}
  std::pmr::vector<std::uint8_t> breaks(out.single_pass?out.loops.size():0,0,&q.memory);
  if(out.single_pass)for(const auto& cut:out.single_pass->cuts){q.Step();const auto& single=out.single_pass->scopes[cut.protocol.value];if(single && cut.pending.kind==PendingCompletionKind::kBreak)if(const auto* target=std::get_if<ExceptionNodeId>(&cut.pending.target);target && (*target==single->exit||*target==single->continuation))breaks[cut.protocol.value]=1;}
  for(std::uint32_t i=0;i<out.loops.size();++i) {
    const auto& loop=plan.identity.loops[i];q.witness={Error::kCorrespondence,loop.protocol,loop.acquisition};
    q.Require(loop.protocol.value==i && nodes[g.ops[loop.advance.value].block.value]);
    std::optional<ControlId> header;
    if(loop.header){q.Step();q.Require(loop.header->value<raw.size());header=raw[loop.header->value];}
    const auto* single=out.single_pass && out.single_pass->scopes[i] ? &*out.single_pass->scopes[i] : nullptr;
    std::optional<LoopId> id;
    if(single) {q.Require(nodes[g.ops[loop.advance.value].block.value],Error::kAdvance);header=*nodes[g.ops[loop.advance.value].block.value];}
    else {
      if(!header || !headers[header->value]) {
        if(!loop.header)q.witness.scope=ForOfScopeWitness{ForOfScopeWitnessKind::kMissingNaturalLoop,Error::kAdvance,loop.protocol,loop.acquisition,loop.advance,{}};q.Fail(Error::kAdvance);
      }
      id=*headers[header->value];q.Require(!out.wrappers[id->value]);out.wrappers[id->value]=i;
    }
    q.Require(commits[loop.decision.value] && nodes[commits[loop.decision.value]->value],Error::kDone);
    const auto decision=*nodes[commits[loop.decision.value]->value];const auto& node=control.skeleton.nodes[decision.value];
    q.Require(node.arms && !node.decision,Error::kDone);
    std::optional<EdgeId> success,exhausted;
    const auto& block=g.blocks[commits[loop.decision.value]->value];
    for(std::uint32_t e=0;e<block.edge_count;++e){q.Step();const EdgeId edge{block.first_edge.value+e};const auto& original=g.edges[edge.value];
      if(original.successor==loop.exhausted.successor){q.Require(!exhausted);exhausted=edge;}
      else if(g.phases[original.target.value].input==loop.success){q.Require(!success);success=edge;}}
    q.Require(success && exhausted,Error::kDone);
    const auto arm=g.edges[success->value].kind==FlowEdgeKind::kTaken?node.arms->taken:node.arms->fallthrough;
    q.Require(arm || node.next,Error::kEntry);
    const auto& acquire=g.ops[loop.acquisition.value];q.Require(acquire.use_count==1);
    out.loops[i]={loop.protocol,id,*header,decision,arm?*arm:*node.next,*success,*exhausted,acquire.first_use,loop.key};
    out.loops[i].scope=single?ForOfScope{*single}:ForOfScope{NaturalLoopScope{*id}};
    if (loop.advance_callee) out.loops[i].lowering = ForOfLowering::kArkInlineClose;
    if(single)out.loops[i].exhaustion_only=!breaks[i];
  }
  IndexInlineCloseLowering(g, source, plan, out, q);
  std::pmr::vector<std::optional<IteratorProtocolId>> nearest(&q.memory);
  if(out.single_pass) {
    q.Require(out.single_pass->parents.size()==out.loops.size());
    for(auto& loop:out.loops){q.Step();loop.enclosing=out.single_pass->parents[loop.protocol.value];}
  } else if(out.NeedsEnclosure() || (evaluation && evaluation->phis)) {
    std::pmr::vector<std::uint8_t> ready(control.skeleton.loops.size(),0,&q.memory);
    nearest.resize(control.skeleton.loops.size());
    std::pmr::vector<LoopId> path(&q.memory);
    for(std::uint32_t l=0;l<nearest.size();++l) {
      if(ready[l])continue;std::optional<LoopId> current=LoopId{l};path.clear();
      while(current) {
        q.Step();q.Require(current->value<nearest.size());if(ready[current->value])break;
        q.Require(path.size()<nearest.size());
        path.push_back(*current);current=control.skeleton.loops[current->value].parent;
      }
      auto parent=current?nearest[current->value]:std::nullopt;
      for(auto p=path.size();p!=0;--p) {
        q.Step();const auto id=path[p-1].value;
        if(out.wrappers[id])parent=IteratorProtocolId{*out.wrappers[id]};
        nearest[id]=parent;ready[id]=1;
      }
    }
    if (out.NeedsEnclosure()) for(auto& loop:out.loops) {
      q.Step();const auto parent=control.skeleton.loops[loop.loop->value].parent;
      loop.enclosing=parent?nearest[parent->value]:std::nullopt;
    }
  }
  for(const auto& node:control.skeleton.nodes) {
    q.Step();const auto* transfer=std::get_if<LoopTransfer>(&node.synthetic);
    if(!transfer || transfer->kind!=LoopTransferKind::kBreak || !out.wrappers[transfer->loop.value])continue;
    const auto i=*out.wrappers[transfer->loop.value];const auto* edge=std::get_if<EdgeId>(&transfer->source);
    if(!edge || edge->value>=control.arcs.size() || control.arcs[edge->value].edge!=out.loops[i].exhausted)out.loops[i].exhaustion_only=false;
  }
  CloseTransferIndex close_transfers(control,q);
  // A single indexed port census, not a scan of the full table per entry.
  std::uint32_t count=0, close_row=0;
  for(std::uint32_t n=0;n<control.units.size();++n) {
    q.Step();const auto* unit=std::get_if<ProtocolCloseUnit>(&control.units[n]);if(!unit)continue;
    q.Require(unit->protocol.value<out.loops.size());
    const auto first=count;
    bool closed_return = out.completion_ports && unit->pending.kind == PendingCompletionKind::kReturn;
    for (std::uint32_t p = 0; p < unit->port_count; ++p) {
      q.Step();
      q.Require(count < out.ports.size());
      const auto& port = plan.events.ports[count];
      q.Require(port.unit == ControlNodeId{n} && port.protocol == unit->protocol &&
          port.entry == unit->entry && port.pending == unit->pending);
      closed_return &= port.outcome.outcome.BypassesGuard();
      out.ports[count++] = port;
    }
    q.Require(count>first);
    q.Require(unit->entry.source.value<raw_blocks.size() && raw_blocks[unit->entry.source.value]);
    const auto& block=g.blocks[raw_blocks[unit->entry.source.value]->value];std::optional<EdgeId> edge;
    for(std::uint32_t e=0;e<block.edge_count;++e){q.Step();const EdgeId id{block.first_edge.value+e};if(g.edges[id.value].successor==unit->entry.successor){q.Require(!edge);edge=id;}}
    q.Require(edge);std::optional<ForOfExitPayload> payload;
    if(const auto* v=std::get_if<SsaValueId>(&unit->pending.payload)){q.Require(v->value<g.input.values.size());payload=g.input.values[v->value];}
    else if(unit->pending.kind==PendingCompletionKind::kReturn && std::holds_alternative<std::monostate>(unit->pending.payload))payload=ForOfUndefined{};
    auto* placed=out.closes.Place({n},close_row++,{unit->protocol,unit->entry,unit->pending,first,count-first,*edge,payload});
    q.Require(placed);
    auto& close=*placed;
    close.closed_return = closed_return;
    close.requires_finalizer = unit->continuation == CloseContinuationPlacement::kRequiresFinalizer;
    out.retained_close_count += close.requires_finalizer;
    const bool breaking = unit->pending.kind == PendingCompletionKind::kBreak;
    const bool iterator_exit = breaking && unit->pending.target ==
        CompletionTarget{source.ownership.Summary().iterations[unit->protocol.value].exit};
    if (breaking && close_transfers.BindLabel(g, *unit, {n}, iterator_exit, close)) continue;
    const auto single_pass = breaking && out.single_pass && out.single_pass->scopes[unit->protocol.value];
    if (single_pass && close_transfers.Find(out, {n}, close) == ControlId{n}) close.transfer = ControlId{n};
    if (unit->pending.kind == PendingCompletionKind::kContinue ||
        (breaking && !iterator_exit)) {
      if (const auto transfer = close_transfers.Find(out,{n},close); transfer && transfer->value != n) {
        const auto& jump=std::get<LoopTransfer>(control.skeleton.nodes[transfer->value].synthetic);
        const auto& target = control.skeleton.loops[jump.loop.value];
        const auto destination = breaking ? target.exit : std::optional{target.header};
        const auto kind = breaking ? LoopTransferKind::kBreak : LoopTransferKind::kContinue;
        if (jump.kind == kind && !out.wrappers[jump.loop.value]) {
          const auto phase = close_transfers.EntryPhase(destination);
          if (phase && unit->pending.target==CompletionTarget{g.phases[phase->value].input}) {
            close.transfer=transfer;
            close.enclosing_transfer = ForOfLoopResume{jump.kind, jump.loop};
          }
        }
      }
    }
    if (out.loops[unit->protocol.value].lowering == ForOfLowering::kArkInlineClose &&
        (unit->pending.kind==PendingCompletionKind::kBreak || unit->pending.kind==PendingCompletionKind::kContinue)) {
      if (!close.transfer) close.transfer = close_transfers.Find(out, ControlId{n}, close);
      if (!close.transfer && iterator_exit && !close.requires_finalizer &&
          close_transfers.IsLocalJoin({n}, *unit, out.loops[unit->protocol.value]))
        close.transfer = ControlId{n};
      q.Require(close.transfer || close.requires_finalizer);
    }

  }
  q.Require(count==out.ports.size() && close_row==close_count);
  std::pmr::vector<ControlId> reverse_order(&q.memory);
  IndexPrivateThrowRoutes(g, raw_blocks, out, reverse_order, q);
  if (evaluation) {
    std::pmr::vector<const PhiBundle*> bundles(&q.memory);
    IndexExitCopies(g, source, *evaluation, raw_blocks, nodes, reverse_order, bundles, nearest,
        plan, out, close_raw, close_transfers, q);
    IndexExhaustionSteps(g, source, *evaluation, raw_blocks, bundles, out, q);
  }
  for (const auto& route : plan.yield_returns) {
    q.Step();
    const auto& loop = out.loops[route.protocol.value];
    auto* close = out.closes[route.close.value];
    q.Require(close && !close->closed_return && !close->requires_finalizer &&
        loop.lowering == ForOfLowering::kLanguage && !loop.enclosing &&
        (out.close_stages.transfers.empty() || !out.close_stages.transfers[route.close.value]));
    close->yield = route.yield;
  }
  out.allocated_bytes=out.loops.capacity()*sizeof(ForOfEmissionLoop)+out.wrappers.capacity()*sizeof(out.wrappers[0])+out.closes.Bytes()+out.ports.capacity()*sizeof(ForOfClosePort)+out.close_blocks.capacity()+out.forwarding.regions.capacity()*sizeof(out.forwarding.regions[0])+(out.forwarding.blocks.capacity()+out.forwarding.operations.capacity()+out.forwarding.exits.capacity())*sizeof(std::optional<TryId>)+out.forwarding.close_enclosures.capacity()*sizeof(TryId)+out.forwarding.closed_dispatches.capacity()*sizeof(ProtocolForwarding::ClosedDispatch);
  out.allocated_bytes += out.throw_routes.capacity() * sizeof(out.throw_routes[0]) +
      out.excluded_close_throws.capacity() +
      out.close_stages.entries.capacity() * sizeof(out.close_stages.entries[0]) +
      out.close_stages.assignments.capacity() * sizeof(out.close_stages.assignments[0]) +
      out.close_stages.before.capacity() * sizeof(out.close_stages.before[0]) +
      out.close_stages.coverage.capacity() * sizeof(ForOfCloseStageCoverage) +
      out.close_stages.retained_throws.capacity() * sizeof(ForOfStageEntry) +
      out.close_stages.transfers.capacity() + out.exit_copies.private_slots.capacity() +
      StepStageBytes(out.step_stages) +
      out.exit_copies.private_phis.capacity() +
      out.exit_copies.offsets.capacity() * sizeof(std::uint32_t) +
      out.exit_copies.routes.capacity() * sizeof(ForOfTransferCopies) +
      out.exit_copies.transfers.capacity() * sizeof(out.exit_copies.transfers[0]) +
      out.exit_copies.exhaustion_offsets.capacity() * sizeof(std::uint32_t) +
      out.exit_copies.exhaustion_steps.capacity() * sizeof(ForOfExhaustionStep) +
      out.exit_copies.exhaustion_roots.capacity() +
      out.exit_copies.edges.capacity() * sizeof(ForOfCopyPlacement);
  out.peak_bytes=q.memory.Peak();out.work=q.initial-q.left;return out;
}
}
const ForOfCloseStageSite* ForOfEmissionView::SourceStage(analysis::OpId operation) const {
  if (close_stages.before.empty()) return nullptr;
  const auto& stage = close_stages.before[operation.value];
  if (!stage || std::ranges::binary_search(omitted_guard_saves, operation)) return nullptr;
  return &*stage;
}
void ForOfEmissionView::BindSelectionGuards(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const SelectionRegion> selections, TreeCheckBudget& budget) {
  if (close_stages.before.empty() || !evaluation.cells) return;
  RequireTree(omitted_guard_saves.empty(), TreeStructureError::kOwnership);
  std::size_t count = 0;
  for (const auto& region : selections) {
    budget.Step(region.initialized_guards.size() + 1);
    count += region.initialized_guards.size();
  }
  if (!count) return;
  // Shared close entries and loop-step setup both borrow physical writes.
  // Index their existing assignment ordinals before considering elision.
  std::vector<std::uint32_t> borrowed;
  const auto borrowers = close_stages.coverage.size() + step_stages.slots.size();
  budget.Admit(borrowers, sizeof(std::uint32_t));
  borrowed.reserve(borrowers);
  budget.Admit(borrowed.capacity() - borrowers, sizeof(std::uint32_t));
  for (const auto& coverage : close_stages.coverage) {
    budget.Step();
    const auto& range = close_stages.entries[coverage.owner.value];
    if (range.count) borrowed.push_back(range.first);
  }
  for (const auto& slot : step_stages.slots) {
    budget.Step();
    if (slot.setup == LoopStepSave::kClose) borrowed.push_back(slot.setup_assignment);
  }
  const auto less = [&](auto a, auto b) { budget.Step(); return a < b; };
  std::ranges::sort(borrowed, less);
  for (const auto& region : selections) for (const auto guard : region.initialized_guards) {
    budget.Step();
    const auto& stage = close_stages.before[guard.value];
    if (!stage || stage->execution != guard ||
        evaluation.operations[guard.value].kind != EvaluationKind::kCellGuard) continue;
    const auto& range = close_stages.entries[stage->unit.value];
    const auto use = std::ranges::lower_bound(borrowed, range.first, less);
    if (use != borrowed.end() && *use - range.first < range.count) continue;
    const auto edge = StageEntry(stage->unit).edge;
    if (graph.phases[graph.edges[edge.value].source.value].operation != guard ||
        !IsInitializedCellGuard(graph, *evaluation.cells, guard)) continue;
    if (omitted_guard_saves.empty()) {
      budget.Admit(count, sizeof(analysis::OpId));
      omitted_guard_saves.reserve(count);
      budget.Admit(omitted_guard_saves.capacity() - count, sizeof(analysis::OpId));
    }
    omitted_guard_saves.push_back(guard);
  }
  std::ranges::sort(omitted_guard_saves, [&](auto a, auto b) { budget.Step(); return a < b; });
  budget.Step(omitted_guard_saves.size());
  const auto repeated = std::ranges::unique(omitted_guard_saves);
  omitted_guard_saves.erase(repeated.begin(), repeated.end());
  const auto scratch_bytes = borrowed.capacity() * sizeof(std::uint32_t);
  std::vector<std::uint32_t>{}.swap(borrowed);
  budget.Release(scratch_bytes);
  allocated_bytes += omitted_guard_saves.capacity() * sizeof(analysis::OpId);
}
ForOfStageEntry ForOfEmissionView::StageEntry(ControlId unit) const {
  if (const auto* close = closes[unit.value]) return {unit, close->edge, close->protocol};
  const auto& retained = close_stages.retained_throws;
  const auto at = std::ranges::lower_bound(retained, unit, {}, &ForOfStageEntry::unit);
  assert(at != retained.end() && at->unit == unit);
  return *at;
}
std::variant<ForOfEmissionView,ForOfIterationFailure> BuildForOfEmissionView(
    const analysis::ValueProgram& g,const ForOfEvaluationInput& i,const ForOfEvaluationPlan& p,
    analysis::SemanticBudget b, const EvaluationPlan* evaluation) {
  Quota q(b);try{return Build(g,i,p,q,evaluation);}catch(const ForOfIterationFailure& f){return f;}
  catch(const std::bad_alloc&){return ForOfIterationFailure{Error::kResourceLimit};}
  catch(const std::length_error&){return ForOfIterationFailure{Error::kResourceLimit};}
}
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEmissionView(
    const analysis::ValueProgram& g,const ForOfEvaluationInput& i,const ForOfEvaluationPlan& p,
    const ForOfEmissionView& view,analysis::SemanticBudget b, const EvaluationPlan* evaluation) {
  auto built=BuildForOfEmissionView(g,i,p,b,evaluation);if(const auto* f=std::get_if<ForOfIterationFailure>(&built))return *f;
  const auto& actual=std::get<ForOfEmissionView>(built);const auto cost=view.loops.size()+view.wrappers.size()+view.closes.size()+view.closes.Rows().size()+view.ports.size()+view.close_blocks.size()+view.throw_routes.size()+view.forwarding.regions.size()+view.forwarding.blocks.size()+view.forwarding.operations.size()+view.forwarding.exits.size()+view.forwarding.close_enclosures.size()+view.forwarding.closed_dispatches.size();
  const auto& copies = view.exit_copies;
  // Lexical lifetime verification checks the control view with no phi plan.
  // Copy placement is checked only against its additional evaluation input.
  const auto copy_cost = evaluation ? copies.offsets.size() + copies.routes.size() +
      copies.transfers.size() + copies.edges.size() + view.excluded_close_throws.size() + view.close_stages.entries.size() +
      view.close_stages.assignments.size() + view.close_stages.before.size() + view.close_stages.coverage.size() +
      view.close_stages.retained_throws.size() + view.close_stages.transfers.size() + copies.private_slots.size() + copies.private_phis.size() +
      view.step_stages.edges.size() + view.step_stages.slots.size() + view.step_stages.demands.size() +
      copies.exhaustion_offsets.size() + copies.exhaustion_steps.size() + copies.exhaustion_roots.size() : 0;
  if(cost>b.work-actual.work || copy_cost>b.work-actual.work-cost)return ForOfIterationFailure{Error::kWorkLimit};
  if (actual.retained_close_count != view.retained_close_count) return ForOfIterationFailure{Error::kCorrespondence};
  if (evaluation && actual.step_stages != view.step_stages) return ForOfIterationFailure{Error::kCorrespondence};
  if (evaluation && actual.excluded_close_throws != view.excluded_close_throws)
    return ForOfIterationFailure{Error::kCorrespondence};
  if(actual.single_pass!=view.single_pass || actual.continuations!=view.continuations || actual.completion_ports!=view.completion_ports || !(actual.forwarding==view.forwarding) || actual.loops!=view.loops || actual.wrappers!=view.wrappers || actual.closes!=view.closes || actual.ports!=view.ports || actual.close_blocks!=view.close_blocks || actual.throw_routes!=view.throw_routes || (evaluation && (actual.exit_copies!=copies || actual.close_stages!=view.close_stages)))return ForOfIterationFailure{Error::kCorrespondence};
  return actual.work+cost+copy_cost;
}
}
