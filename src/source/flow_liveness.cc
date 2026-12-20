// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "method_performance.h"
#include "flow_liveness.h"
#include "flow_kind_scratch.h"
#include "projection_analyses.h"
#include "flow_definition_index.h"
#include "live_bindings.h"
#include <algorithm>
#include <stdexcept>
namespace abcd::source {
void LiveBindingFacts::Prepare(std::size_t count, std::size_t points,
    std::optional<std::size_t> bindings) {
  const auto reserve = [&]<class T>(std::vector<T>& target, std::size_t size) {
    target.reserve(size);
  };
  if (bindings && *bindings && *bindings - 1 <= std::numeric_limits<std::uint16_t>::max() &&
      count <= std::numeric_limits<std::uint32_t>::max() && count) {
    const auto samples = (count - 1) / LiveBindingView::kFactsPerSample + 1;
    // The row ends and samples must fit within the actual one-word savings,
    // including a conservative upper bound of one row per input point.
    if (points && samples <= count / 2 &&
        points <= (std::uint64_t{count} * sizeof(std::uint16_t) -
            std::uint64_t{samples} * sizeof(std::uint32_t)) / sizeof(std::uint32_t)) {
      auto& rows = facts_.emplace<Rows>();
      reserve(rows.bindings, count);
      reserve(rows.ends, points);
      reserve(rows.samples, samples);
      return;
    }
  }
  if (bindings && *bindings && points) {
    const auto shift = std::bit_width(*bindings - 1);
    if (shift + std::bit_width(points - 1) <= std::numeric_limits<std::uint32_t>::digits) {
      const auto mask = static_cast<std::uint32_t>((std::uint64_t{1} << shift) - 1);
      auto& packed = facts_.emplace<Packed>(Packed{{}, static_cast<unsigned>(shift), mask});
      reserve(packed.words, count);
      return;
    }
  }
  reserve(facts_.emplace<std::vector<LiveBinding>>(), count);
}
namespace {
enum class Roots { kAllReads, kObservable };
struct LivenessResult { FlowLiveness liveness; std::vector<std::uint8_t> retained; };
std::variant<LivenessResult,TreeStructureError> Solve(
    const RecoveryFlow& flow,Roots roots, std::span<const LiveBinding> queries = {}, const FlowDefinitionIndex* batches = nullptr, bool initializer = false,
    const BindingActions* actions = nullptr,
    const detail::Request<detail::FullBindingPaths>* shared = nullptr,
    const detail::ProjectionInputs* solved = nullptr) {
  const MethodPerformanceScope performance(MethodPhase::kLiveness, true);
  using Error=TreeStructureError;
  try {
    PhaseArena memory;LivenessResult result;
    auto* storage = solved ? solved->storage : nullptr;
    if (storage) {
      result.liveness.live_definitions.swap(roots == Roots::kAllReads
          ? storage->live_definitions : storage->demanded_definitions);
      if (roots == Roots::kObservable) result.retained.swap(storage->retained_regions);
    }
    result.liveness.live_definitions.resize(flow.definitions.size());
    // Value-only completion graphs can name bindings without a lexical table.
    const auto bindings = flow.bindings.empty() ? std::nullopt : std::optional{flow.bindings.size()};
    LiveBindings facts(flow.events.size(), bindings, &memory);
    LiveBindings unavailable(flow.events.size(), bindings, &memory);
    std::pmr::vector<LiveBinding> pending(&memory);
    // Only discarded reads wait for region activation. Keep each region's
    // first read inline and link additional reads in reverse input order.
    struct DeferredRead { FlowOptionalId<FlowPoint> point; FlowLink next; };
    std::pmr::vector<DeferredRead> heads(&memory), extra(&memory);
    if(roots==Roots::kObservable) {
      result.retained.resize(flow.discarded.size());
      heads.resize(flow.discarded.size());
    }
    if (roots == Roots::kAllReads && solved && &solved->Projection().flow == &flow)
      result.liveness.reachable = solved->TakeReachability();
    if(roots==Roots::kAllReads && result.liveness.reachable.empty()) {
      if (storage) {
        result.liveness.reachable.swap(storage->work_reached);
        result.liveness.reachable.clear();
      }
      result.liveness.reachable.resize(flow.events.size());
      std::pmr::vector<FlowPoint> reachable(&memory);
      if(!flow.events.empty()){
        RequireTree(flow.entry.value<flow.events.size(),Error::kTarget);
        result.liveness.reachable[flow.entry.value]=1;reachable.push_back(flow.entry);
      }
      while(!reachable.empty()){
        const auto point=reachable.back();reachable.pop_back();
        for(auto edge=flow.events[point.value].outgoing;edge;edge=flow.edges[*edge].outgoing){
          const auto target=flow.edges[*edge].to;
          RequireTree(target.value<flow.events.size(),Error::kTarget);
          if(!result.liveness.reachable[target.value]){result.liveness.reachable[target.value]=1;reachable.push_back(target);}
        }
      }
    }
    const auto add=[&](LiveBinding fact){if(facts.Insert(fact))pending.push_back(fact);};
    if(roots==Roots::kAllReads)for(const auto& input:flow.captured_inputs) {
      RequireTree(input.value.point.value<flow.events.size()&&input.value.binding.value<flow.bindings.size(),Error::kOwnership);
      add({input.value.point,input.value.binding});
    }
    if(roots==Roots::kAllReads)for(const auto& definition:flow.definitions) {
      if(!definition.copy)continue;
      RequireTree(definition.point.value<flow.events.size()&&definition.copy->value<flow.bindings.size(),Error::kOwnership);
      // Normal-result equality queries the source's current value immediately
      // before successful copy commit. It is not an executed GetValue read:
      // observable demand must never seed this proof-only query.
      add({definition.point,*definition.copy});
    }
    if (roots == Roots::kAllReads) for (const auto query : queries) {
      RequireTree(query.point.value < flow.events.size() && query.binding.value < flow.bindings.size(), Error::kOwnership);
      add(query);
    }
    const auto retain=[&](DiscardedId id) {
      if(result.retained[id.value])return;
      result.retained[id.value]=1;
      auto read = heads[id.value];
      while (read.point) {
        add({*read.point, *flow.events[read.point->value].read});
        if (!read.next) break;
        read = extra[*read.next];
      }
    };
    const auto retain_definition = [&](FlowDefinitionId id, const FlowEvent& event) {
      auto& live = result.liveness.live_definitions[id.value];
      if (live) return;
      live = 1;
      if (const auto& input = flow.definitions[id.value].input) {
        RequireTree(input->point.value < flow.events.size() && input->binding.value < flow.bindings.size(), Error::kOwnership);
        add({input->point, input->binding});
      }
      if (roots == Roots::kObservable && event.discarded) retain(*event.discarded);
    };
    const auto seed_read = [&](FlowPoint point, const FlowEvent& event) {
      // Implicit value transport is demanded by its destination definition,
      // never by merely constructing a copied environment with dead values.
      if (event.kind == FlowEventKind::kCopyInput) return;
      if(roots==Roots::kObservable && event.discarded) {
        RequireTree(event.discarded->value < heads.size(), Error::kOwnership);
        auto& head = heads[event.discarded->value];
        if (head.point) {
          const FlowLink previous{extra.size()};
          extra.push_back(head);
          head.next = previous;
        }
        head.point = point;
      } else add({point,*event.read});
    };
    if (solved && solved->read_layout == FlowReadLayout::kEmittedReferences) {
      RequireTree(&solved->Projection().flow == &flow, Error::kOwnership);
      for (const auto& ref : flow.references) {
        if (ref.kind != FlowReferenceKind::kRead) continue;
        RequireTree(ref.point.value < flow.events.size(), Error::kOwnership);
        const auto& event = flow.events[ref.point.value];
        RequireTree(event.read == ref.binding, Error::kOwnership);
        seed_read(ref.point, event);
      }
    } else {
      for (std::size_t i = 0; i < flow.events.size(); ++i)
        if (flow.events[i].read)
          seed_read(FlowPoint{static_cast<std::uint32_t>(i)}, flow.events[i]);
    }
    if(roots==Roots::kObservable)for(std::size_t i=0;i<flow.discarded.size();++i) {
      if(flow.discarded[i].effect==ExpressionEvaluation::kRequired)retain({static_cast<std::uint32_t>(i)});
    }
    // Both kinds of verified catch snapshot retain the physical write even
    // when the optimized normal path has no read of the saved value.
    const auto retain_stage = [&](FlowPoint point) {
      RequireTree(point.value < flow.events.size(), Error::kOwnership);
      const auto& event = flow.events[point.value];
      RequireTree(event.definition && event.definition->value < flow.definitions.size() &&
          flow.definitions[event.definition->value].point == point, Error::kOwnership);
      retain_definition(*event.definition, event);
    };
    if (roots == Roots::kObservable) {
      for (const auto& boundary : flow.stage_boundaries) {
        if (boundary.kind == FlowStageBoundaryKind::kStage) retain_stage(boundary.point);
      }
      for (const auto& boundary : flow.result_stage_boundaries) {
        if (boundary.write) retain_stage(boundary.point);
      }
    }
    if(roots==Roots::kObservable)for(const auto& point:flow.original_exception_evaluations) {
      if(!point)continue;
      RequireTree(point->value<flow.events.size(),Error::kOwnership);
      if(const auto region=flow.events[point->value].discarded)retain(*region);
    }
    if(roots==Roots::kObservable&&!flow.original_evaluation_demand.empty()) {
      const auto& values=flow.original_evaluation_demand;
      for(const auto& event:flow.events) {
        if(!event.expression || !event.discarded)continue;
        RequireTree(event.expression->value<values.size(),Error::kOwnership);
        if(values[event.expression->value])retain(*event.discarded);
      }
    }
    // Both analyses share gen/kill and exception-edge traversal. Observable
    // roots discover def-use dependencies on demand, without materializing a
    // potentially dense read/definition product. Regions activate only once.
    // Value/copy equations consume point facts only for private bindings;
    // interference consumes temporaries. Other bindings need definitions,
    // entry/reset uses and unavailable transfers, all explicit at boundaries.
    std::optional<BindingPaths> local;
    const BindingPaths* paths = nullptr;
    // Direct propagation avoids building and sorting a forest on short
    // flows. This crossover selects a representation only: both walks run
    // to convergence. Larger flows index only on a live observable fact.
    const bool use_paths = (initializer || roots == Roots::kObservable) &&
        flow.events.size() > kDirectBindingFlowSize && !flow.bindings.empty();
    while (!pending.empty()) {
      auto fact = pending.back();
      pending.pop_back();
      const bool summarize=use_paths && fact.binding.value<flow.bindings.size() && flow.bindings[fact.binding.value].exposure==FlowBindingExposure::kObservable &&
          flow.bindings[fact.binding.value].kind!=BindingKind::kCompilerTemporary;
      const auto transfer_binding = flow.TransferForBinding(fact.binding);
      const auto jump=[&] {
        if(!summarize)return true;
        if (!paths) {
          if (shared) paths = &shared->Get().paths;
          else if (actions) paths = &local.emplace(flow, *actions);
          else paths = &local.emplace(flow, BindingActions(flow));
        }
        const auto from=paths->Source(fact,false);
        if(from==fact)return true;
        const auto first=flow.events[fact.point.value].incoming;
        if(!first || transfer_binding(flow.edges[*first])!=FlowUnitTransfer::kPreserved)return true;
        fact=from;
        return facts.Insert(fact);
      };
      if(!jump())continue;
      auto edge = flow.events[fact.point.value].incoming;
      while (edge) {
        const auto& link = flow.edges[*edge];
        edge = link.incoming;
        const auto predecessor = link.from;
        const auto& event = flow.events[predecessor.value];
        const auto transfer = transfer_binding(link);
        if (transfer != FlowUnitTransfer::kPreserved && roots == Roots::kAllReads) unavailable.Insert(fact);
        if (transfer == FlowUnitTransfer::kEnded) {
          if (flow.ResetsBinding(fact.binding, predecessor)) facts.Insert({predecessor, fact.binding});
          continue;
        }
        const auto definition = batches ? FlowOptionalId<FlowDefinitionId>{batches->Find(predecessor, fact.binding)}
                                        : event.definition;
        if (definition && flow.definitions[definition->value].binding == fact.binding) {
          retain_definition(*definition, event);
        } else if (edge) {
          add({predecessor, fact.binding});
        } else if (facts.Insert({predecessor, fact.binding})) {
          // The last new predecessor would be popped immediately. Follow it
          // directly, keeping earlier pending facts in the same LIFO order.
          fact.point = predecessor;
          if(!jump())break;
          edge = flow.events[fact.point.value].incoming;
        }
      }
    }
    local.reset();
    if(roots==Roots::kAllReads) {
      facts.Publish(result.liveness.live_in);
      unavailable.Publish(result.liveness.unavailable);
    }
    return result;
  } catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
detail::FullBindingPaths::Result detail::FullBindingPaths::Build(const ProjectionInputs& in) {
  const auto& p = in.Projection();
  if (auto paths = in.TakeLivenessPaths()) return {std::move(*paths), in.path_spare};
  const auto build = [&](const BindingActions& actions) -> Result {
    return {BindingPaths(p.flow, actions, {}, {}, in.path_spare), in.path_spare};
  };
  return p.binding_actions ? build(*p.binding_actions) : build(BindingActions(p.flow));
}

namespace {
void ReturnRows(std::vector<std::uint8_t>& rows, std::vector<std::uint8_t>& spare) noexcept {
  rows.clear();
  if (rows.capacity() > spare.capacity()) spare.swap(rows);
}
}  // namespace

template<> detail::LiveResult<FlowLiveness>::~LiveResult() {
  if (!spare) return;
  ReturnRows(live_definitions, spare->live_definitions);
  // TakeReachability may have moved the joint solver's output into this
  // slot. Return only capacity, never the proof or a candidate's bits.
  ReturnRows(reachable, spare->work_reached);
}
template<> detail::LiveResult<FlowDemand>::~LiveResult() {
  if (!spare) return;
  ReturnRows(definitions, spare->demanded_definitions);
  ReturnRows(retained, spare->retained_regions);
}

detail::AllReads::Result detail::AllReads::Build(const ProjectionInputs& in, const Request<FullBindingPaths>& paths) {
  const auto& p = in.Projection();
  auto solved = Solve(p.flow, Roots::kAllReads, {}, nullptr, true, nullptr, &paths, &in);
  if (const auto* error = std::get_if<TreeStructureError>(&solved)) throw *error;
  in.cost.live_facts += std::get<LivenessResult>(solved).liveness.live_in.size();
  return {std::move(std::get<LivenessResult>(solved).liveness), in.storage};
}

detail::ObservableDemand::Result detail::ObservableDemand::Build(const ProjectionInputs& in, const Request<FullBindingPaths>& paths) {
  const auto& p = in.Projection();
  auto solved = Solve(p.flow, Roots::kObservable, {}, nullptr, false, nullptr, &paths, &in);
  if (const auto* error = std::get_if<TreeStructureError>(&solved)) throw *error;
  auto facts = std::get<LivenessResult>(std::move(solved));
  return {FlowDemand{std::move(facts.liveness.live_definitions), std::move(facts.retained), &p.flow}, in.storage};
}

std::variant<FlowLiveness,TreeStructureError> AnalyzeInitializerLiveness(const RecoveryFlow& flow, const BindingActions* actions) {
  auto solved=Solve(flow,Roots::kAllReads,{},nullptr,true,actions);
  if(const auto* error=std::get_if<TreeStructureError>(&solved))return *error;
  return std::move(std::get<LivenessResult>(solved).liveness);
}
std::variant<FlowLiveness,TreeStructureError> AnalyzeFlowLiveness(
    const RecoveryFlow& flow, std::span<const LiveBinding> queries) {
  auto solved=Solve(flow,Roots::kAllReads,queries);
  if(const auto* error=std::get_if<TreeStructureError>(&solved))return *error;
  return std::move(std::get<LivenessResult>(solved).liveness);
}
std::variant<FlowLiveness,TreeStructureError> AnalyzeFlowLiveness(
    const RecoveryFlow& flow,const FlowDefinitionIndex& batches,
    std::span<const LiveBinding> queries) {
  auto solved=Solve(flow,Roots::kAllReads,queries,&batches);
  if(const auto* error=std::get_if<TreeStructureError>(&solved))return *error;
  return std::move(std::get<LivenessResult>(solved).liveness);
}
std::variant<FlowDemand,TreeStructureError> AnalyzeFlowDemand(
    const RecoveryFlow& flow) {
  return AnalyzeInitializerDemand(flow, nullptr);
}
std::variant<FlowDemand,TreeStructureError> AnalyzeInitializerDemand(
    const RecoveryFlow& flow, const BindingActions* actions) {
  auto solved=Solve(flow,Roots::kObservable,{},nullptr,false,actions);
  if(const auto* error=std::get_if<TreeStructureError>(&solved))return *error;
  auto facts=std::get<LivenessResult>(std::move(solved));
  return FlowDemand{std::move(facts.liveness.live_definitions),std::move(facts.retained),&flow};
}
}
