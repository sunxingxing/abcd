// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_dominance.h"
#include "flow_initialization_cuts.h"
#include "method_performance.h"
#include "tree_checks.h"
#include "recovery_scratch.h"
#include "live_bindings.h"
#include <algorithm>
#include <tuple>
#include <limits>
#include <stdexcept>
namespace abcd::source {
namespace {
enum class InitializationOutput {kProofs,kRequestedProofs,kEquations};
template <class Visit>
void VisitInitializationDefinitions(const RecoveryFlow& flow, Visit visit) {
  for (const auto& definition : flow.definitions) {
    switch (definition.kind) {
      case FlowDefinitionKind::kRestParameter:
      case FlowDefinitionKind::kParameter:
      case FlowDefinitionKind::kCatch:
      case FlowDefinitionKind::kClassInner:
      case FlowDefinitionKind::kFunctionSelf:
      case FlowDefinitionKind::kIterationCopy:
        break;
      case FlowDefinitionKind::kUndefined:
      case FlowDefinitionKind::kInitializer:
        if (!definition.declaration) continue;
        RequireTree(definition.binding.value < flow.bindings.size(), TreeStructureError::kOwnership);
        if (definition.declaration != flow.bindings[definition.binding.value].declaration) continue;
        break;
      case FlowDefinitionKind::kAssignment:
      case FlowDefinitionKind::kUpdate:
      case FlowDefinitionKind::kUndefinedStore:
        continue;
    }
    RequireTree(definition.binding.value < flow.bindings.size() && definition.point.value < flow.events.size(),
                TreeStructureError::kOwnership);
    visit(definition, definition.kind != FlowDefinitionKind::kIterationCopy);
  }
}
// True only when this very census also supplies every reachable generator.
// A caller-provided placement order carries no such certificate.
bool PrepareInitializationOrder(const RecoveryFlow& flow, FlowInitializationOrder& result,
    const RecoveryTopology* shared = nullptr, FlowDominanceCache* local = nullptr) {
  result.declarations.resize(flow.bindings.size());
  bool exact_generators = true;
  VisitInitializationDefinitions(flow, [&](const FlowDefinition& definition, bool declaration) {
    if (!declaration) {
      exact_generators = false;  // An iteration copy is not a placement anchor.
      return;
    }
    auto& anchor = result.declarations[definition.binding.value];
    if (anchor && *anchor != definition.point) exact_generators = false;
    anchor = definition.point;
  });
  auto checked = local ? local->Take(flow) : std::nullopt;
  if (checked) {
    result.order = std::move(*checked);
  } else if (shared) {
    result.order = FlowDominance{shared->ShareTree(), &flow, flow.TopologyStamp(), flow.entry, shared->VerifiedLinks()};
  } else {
    auto analyzed = AnalyzeFlowDominance(flow);
    if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) throw *error;
    result.order = std::get<FlowDominance>(std::move(analyzed));
  }
  const auto& nodes = result.order.Tree().nodes;
  // An anchor describes placement. Completion still depends on scope and
  // loop resets, which can deactivate the same lexical unit and begin another.
  for (std::size_t i = 0; i < flow.bindings.size(); ++i) {
    const auto& binding = flow.bindings[i];
    const auto* unit = std::get_if<ScopeBindingLifetime>(&binding.lifetime);
    const auto allocation = binding.allocation ? binding.allocation : unit ? std::optional{unit->enter} : std::nullopt;
    const auto declaration = result.declarations[i];
    if (flow.BindingUnit(SymbolId{static_cast<std::uint32_t>(i)}) == FlowUnitCapability::kUnmodeled ||
        (allocation && declaration && !result.order.Dominates(*allocation, *declaration))) {
      if (declaration) exact_generators = false;
      result.declarations[i].reset();
    } else if (exact_generators && declaration && !nodes[declaration->value].begin) {
      // Placement may retain a disconnected point. It cannot generate a value.
      exact_generators = false;
    }
  }
  return exact_generators;
}
std::variant<FlowInitializations,TreeStructureError> PrepareInitializations(
    const RecoveryFlow& flow,std::span<const LiveBinding> queries,
    InitializationOutput output, FlowInitializationProgram* equations, FlowInitializationOrder* order = nullptr,
    const RecoveryTopology* shared = nullptr, FlowDominanceCache* local = nullptr,
    FlowInitializationBuffers* buffers = nullptr,
    FlowObservationLayout layout = FlowObservationLayout::kExplicit,
    std::vector<RecoveryTopology::Location>* capture = nullptr) {
  try {
    PhaseArena memory;FlowInitializations result;
    LiveBindings roots(flow.events.size(), flow.bindings.size(), &memory);
    bool exact_generators = false;
    if (order) {
      RequireTree(order->order.Matches(flow), TreeStructureError::kOwnership);
      static_cast<FlowInitializationOrder&>(result) = std::move(*order);
    } else {
      exact_generators = PrepareInitializationOrder(flow, result, shared, local);
    }
    // Verified heads also serve the first snapshot. Capture detaches the
    // predecessor column while it records the candidate's adjacency heads.
    const auto direct_inputs = !shared
        ? FlowReachability::PhysicalHeads::Check(flow, result.order) : std::nullopt;
    const auto census = !shared && !direct_inputs && output == InitializationOutput::kEquations
        ? InitializationCensus::kReachableIncoming : InitializationCensus::kNone;
    auto proof=FindFlowInitializationCertificates(flow,result.order,result.declarations,census,buffers);
    if(const auto* error=std::get_if<TreeStructureError>(&proof))throw *error;
    auto& certified=std::get<FlowInitializationCertificates>(proof);
    auto& incoming = certified.incoming;
    const auto& parents = shared ? shared->Index()->incoming : incoming;
    const auto size = flow.events.size();
    const auto& nodes = result.order.Tree().nodes;
    const auto reached = [&](FlowPoint point) {
      return nodes[point.value].begin != 0;
    };
    const auto capture_read = [&](LiveBinding fact) {
      const auto& event = flow.events[fact.point.value];
      return event.initialized_capture_read && event.read == fact.binding;
    };
    // Cuts hold on the conservative graph, so either answer is independent
    // of the subset of completions activated by the joint solver. A failed
    // cut leaves the obligation to the usual reset-aware block equations.
    const auto at_cut = [&](LiveBinding fact) -> std::optional<FlowInitializationValue> {
      RequireTree(fact.point.value < size && fact.binding.value < flow.bindings.size(),
                  TreeStructureError::kOwnership);
      if (!reached(fact.point)) return FlowInitializationValue::kInitialized;
      const auto presence = flow.BindingPresence(fact.binding, fact.point, FlowScopePhase::kAfter);
      if (presence != FlowUnitPresence::kActive && presence != FlowUnitPresence::kCompletionOnly)
        return FlowInitializationValue::kUninitialized;
      if (capture_read(fact)) return FlowInitializationValue::kInitialized;
      if (certified.clear[fact.binding.value] &&
          result.order.Dominates(*result.declarations[fact.binding.value], fact.point))
        return FlowInitializationValue::kInitialized;
      return {};
    };
    FlowInitializationProgram program;
    program.owner = &flow;
    program.topology = flow.TopologyStamp();
    program.events = size;
    program.completions = flow.edges.size();
    const auto publish_program = [&] {
      FlowReachability::IncomingColumn column;
      if (shared) column = shared->Index();
      else if (direct_inputs) column = *direct_inputs;
      else column = std::move(incoming);
      program.reachability = FlowReachability::FromDominance(
          flow, result.order, std::move(column), buffers ? &buffers->points : nullptr);
      if (buffers) {
        certified.clear.clear();
        buffers->clear_flags.swap(certified.clear);
      }
      *equations = std::move(program);
    };
    if (output == InitializationOutput::kEquations) {
      RequireTree(equations != nullptr, TreeStructureError::kOwnership);
      if (buffers) {
        program.clauses.swap(buffers->clauses);
        program.observations.swap(buffers->observations);
        program.clauses.clear();
        program.observations.clear();
      }
    }
    const auto observe = [&](FlowInitializationInput input) {
      if (program.observations.empty()) {
        if (layout == FlowObservationLayout::kInitializedPrefix) {
          const auto* literal = std::get_if<FlowInitializationValue>(&input);
          if (literal && *literal == FlowInitializationValue::kInitialized) {
            ++program.initialized_prefix;
            return;
          }
        }
        program.observations.reserve(flow.references.size() - program.initialized_prefix);
      }
      program.observations.push_back(input);
    };
    if (output == InitializationOutput::kEquations &&
        [&] {
          for (std::size_t i = 0; i < flow.references.size(); ++i) {
            const auto& reference = flow.references[i];
            const auto answer = at_cut({reference.point, reference.binding});
            if (!answer) return false;
            observe(*answer);
          }
          return true;
        }()) {
      // Invocation-only certificates can bypass the edge census.
      if (!direct_inputs && parents.empty()) {
        incoming.resize(size);
        for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
          const auto& edge = flow.edges[i];
          if (edge.active && reached(edge.from) && reached(edge.to)) incoming[edge.to.value].Add(i);
        }
      }
      publish_program();
      return result;
    }
    const auto sort_completed = [&] {
      std::sort(result.completed.begin(), result.completed.end(), [&](LiveBinding left, LiveBinding right) {
        return left < right;
      });
      result.completed.erase(std::unique(result.completed.begin(), result.completed.end()), result.completed.end());
    };
    std::pmr::vector<LiveBinding> remaining_queries(&memory);
    if (output == InitializationOutput::kRequestedProofs) {
      result.completed.resize(queries.size());
      std::size_t known = 0;
      for (const auto fact : queries) {
        const auto answer = at_cut(fact);
        if (!answer) {
          remaining_queries.push_back(fact);
          continue;
        }
        if (*answer == FlowInitializationValue::kUninitialized) continue;
        result.completed[known++] = fact;
      }
      result.completed.resize(known);
      if (remaining_queries.empty()) {
        sort_completed();
        return result;
      }
      queries = remaining_queries;
    }
    // Classical basic blocks contract straight-line control, never recovery
    // admission. Unit-context changes remain boundaries. Indexed local gen/kill
    // avoids B * instruction walks through implicit multi-binding copy clauses.
    // A block is identified by its first event. Heads are discovered in
    // ascending point order, preserving the order of the action indices.
    using Location = RecoveryTopology::Location;
    std::pmr::vector<Location> temporary(&memory);
    std::span<const Location> locations;
    // An active successor of a reached event is necessarily reached. A
    // validated outgoing chain therefore answers uniqueness directly.
    // Incoming edges can still originate in disconnected components.
    const bool linked = result.order.verified_links;
    std::pmr::vector<SoleFlowEdge> outgoing(&memory);
    if (!linked) outgoing.resize(size);
    const bool need_incoming = !direct_inputs && parents.empty();
    if (need_incoming) incoming.resize(size);
    if (need_incoming || !linked) {
      for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
        const auto& edge = flow.edges[i];
        if (edge.active && reached(edge.from) && reached(edge.to)) {
          if (need_incoming) incoming[edge.to.value].Add(i);
          if (!linked) outgoing[edge.from.value].Add(i);
        }
      }
    }
    const auto sole_predecessor = [&](std::size_t point) -> FlowLink {
      return direct_inputs ? direct_inputs->Only(point) : parents[point].Only();
    };
    const auto sole_successor = [&](FlowPoint point) -> FlowLink {
      if (!linked) return outgoing[point.value].Only();
      const auto head = flow.events[point.value].outgoing;
      return head && !flow.edges[*head].outgoing ? head : FlowLink{};
    };
    const auto transition=[&](FlowPoint point) {
      if(!flow.scopes)return false;
      if(point.value<flow.scopes->events.size()&&flow.scopes->events[point.value].before!=flow.scopes->events[point.value].after)return true;
      return point.value<flow.scopes->loop_events.size()&&flow.scopes->loop_events[point.value].before!=flow.scopes->loop_events[point.value].after;
    };
    const auto linear=[&](std::uint32_t index) {
      const auto& edge = flow.edges[index];
      const auto from = edge.from, to = edge.to;
      if (to == flow.entry || transition(from) || transition(to)) return false;
      if(flow.scopes) {
        if(from.value<flow.scopes->events.size()&&to.value<flow.scopes->events.size()&&flow.scopes->events[from.value].after!=flow.scopes->events[to.value].before)return false;
        if(from.value<flow.scopes->loop_events.size()&&to.value<flow.scopes->loop_events.size()&&flow.scopes->loop_events[from.value].after!=flow.scopes->loop_events[to.value].before)return false;
      }
      return true;
    };
    using BindingAction = std::tuple<SymbolId, FlowPoint, std::uint32_t>;
    using ScopeAction = std::tuple<ScopeId, FlowPoint, std::uint32_t>;
    using LoopAction = std::tuple<StmtId, FlowPoint, std::uint32_t>;
    std::pmr::vector<ScopeAction> scope_resets(&memory);
    std::pmr::vector<LoopAction> loop_resets(&memory);
    const auto index_reset = [&](std::size_t i, Location at) {
      const auto& event = flow.events[i];
      if (event.scope && event.ResetsScopeUnit())
        scope_resets.emplace_back(*event.scope, *at.block, at.offset);
      if (event.loop_environment && event.ResetsLoopUnit())
        loop_resets.emplace_back(*event.loop_environment, *at.block, at.offset);
    };
    // Exact topology fixes reachability, edge IDs and structural degrees.
    // An interior point already has a sole parent with a sole exit. At a
    // head, also check for a formerly blocked edge that now joins blocks.
    const auto reuse_blocks = [&] {
      if (!shared || shared->Blocks().size() != size) return false;
      const auto prior = shared->Blocks();
      for (std::size_t i = 0; i < size; ++i) {
        const auto at = prior[i];
        if (!at.block) continue;
        const auto parent = sole_predecessor(i);
        if (at.offset) {
          if (!parent || !linear(*parent)) return false;
        } else if (parent && sole_successor(flow.edges[*parent].from) == parent && linear(*parent)) {
          return false;
        }
        index_reset(i, at);
      }
      locations = prior;
      return true;
    };
    if (!reuse_blocks()) {
      // A mismatching prefix may already have collected current resets.
      scope_resets.clear();
      loop_resets.clear();
      std::span<Location> rows;
      if (capture) {
        capture->resize(size);
        rows = *capture;
      } else {
        temporary.resize(size);
        rows = temporary;
      }
      // Index resets while walking each block. Unique assignments and the
      // reachability census also reject a reachable cycle with no block head.
      std::size_t reachable_count = 0, assigned = 0;
      for (std::size_t i = 0; i < size; ++i) {
        const FlowPoint first{static_cast<std::uint32_t>(i)};
        if (!reached(first)) continue;
        ++reachable_count;
        if (rows[i].block) continue;
        const auto parent = sole_predecessor(i);
        if (parent) {
          // An already assigned predecessor would have consumed this event
          // in its own walk if the boundary were linear.
          const auto from = flow.edges[*parent].from;
          if (!rows[from.value].block && sole_successor(from) == parent && linear(*parent)) continue;
        }
        auto point = first;
        std::uint32_t offset = 0;
        while (true) {
          RequireTree(!rows[point.value].block, TreeStructureError::kOwnership);
          rows[point.value] = {first, offset};
          ++assigned;
          index_reset(point.value, rows[point.value]);
          const auto next = sole_successor(point);
          if (!next || sole_predecessor(flow.edges[*next].to.value) != next || !linear(*next)) break;
          point = flow.edges[*next].to;
          ++offset;
        }
      }
      RequireTree(assigned == reachable_count, TreeStructureError::kOwnership);
      locations = rows;
    }

    // Most bindings have one reachable generator. Store its event directly.
    // Only repeated generators (e.g. iteration copies) need an ordered
    // predecessor search. Equal points are idempotent in that search.
    std::pmr::vector<FlowOptionalId<FlowPoint>> generators(&memory);
    std::pmr::vector<bool> multiple(&memory);
    std::pmr::vector<BindingAction> initializations(&memory);
    if (!exact_generators) {
      generators.resize(flow.bindings.size());
      VisitInitializationDefinitions(flow, [&](const FlowDefinition& definition, bool) {
        const auto binding = definition.binding;
        const auto point = definition.point;
        if (!reached(point)) return;
        auto& first = generators[binding.value];
        if (!first) {
          first = point;
          return;
        }
        if (first == point) return;
        if (multiple.empty()) multiple.resize(generators.size());
        multiple[binding.value] = true;
        const auto at = locations[point.value];
        initializations.emplace_back(binding, *at.block, at.offset);
      });
    }
    const auto sorted=[&](auto& actions){std::sort(actions.begin(),actions.end(),[&](const auto& a,const auto& b){return a<b;});};
    sorted(initializations);sorted(scope_resets);sorted(loop_resets);
    const auto last=[&](const auto& actions,auto unit,Location at)->std::optional<std::uint32_t> {
      const auto key=std::tuple{unit,*at.block,at.offset};
      auto found=std::upper_bound(actions.begin(),actions.end(),key,[&](const auto& a,const auto& b){return a<b;});
      if(found==actions.begin())return {};--found;
      if(std::get<0>(*found)!=unit||std::get<1>(*found)!=*at.block)return {};return std::get<2>(*found);
    };
    const auto local=[&](LiveBinding fact,const auto& constant,const auto& dependency) {
      if(!reached(fact.point)){constant(true);return;}
      const bool initialized_capture = capture_read(fact);
      const auto generator = exact_generators ? result.declarations[fact.binding.value]
          : static_cast<std::optional<FlowPoint>>(generators[fact.binding.value]);
      if (!initialized_capture && !generator) { constant(false); return; }
      const auto& binding=flow.bindings[fact.binding.value];const auto at=locations[fact.point.value];
      const auto presence=flow.BindingPresence(fact.binding,fact.point,FlowScopePhase::kAfter);
      if(presence!=FlowUnitPresence::kActive&&presence!=FlowUnitPresence::kCompletionOnly){constant(false);return;}
      if(initialized_capture){constant(true);return;}
      std::optional<std::uint32_t> reset;
      if(const auto allocation=binding.allocation;allocation&&reached(*allocation)) {
        const auto site=locations[allocation->value];if(site.block==at.block&&site.offset<=at.offset)reset=site.offset;
      }
      const auto update_reset=[&](std::optional<std::uint32_t> site){if(site&&(!reset||*reset<*site))reset=site;};
      if(const auto* unit=std::get_if<ScopeBindingLifetime>(&binding.lifetime))
        update_reset(last(scope_resets,unit->scope,at));
      if(const auto* unit=std::get_if<LoopBindingLifetime>(&binding.lifetime))
        update_reset(last(loop_resets,unit->loop,at));
      const auto site = locations[generator->value];
      if (site.block == at.block && site.offset <= at.offset && (!reset || site.offset >= *reset)) {
        constant(true);
        return;
      }
      if (!multiple.empty() && multiple[fact.binding.value]) {
        const auto initialized = last(initializations, fact.binding, at);
        if (initialized && (!reset || *initialized >= *reset)) { constant(true); return; }
      }
      if(reset){constant(false);return;}
      if(certified.clear[fact.binding.value]&&result.order.Dominates(*result.declarations[fact.binding.value],fact.point)){constant(true);return;}
      dependency(LiveBinding{*at.block, fact.binding});
    };
    // Discovery order is also the program's stable state numbering. Keep
    // only IDs in the probing table. A collision must match both the block
    // entry and the binding before it can reuse a state.
    std::pmr::vector<LiveBinding> states(&memory);
    std::pmr::vector<FlowLink> index(&memory);
    const auto slot = [&](LiveBinding fact) {
      std::uint64_t key = (std::uint64_t{fact.point.value} << 32) | fact.binding.value;
      key ^= key >> 30;
      key *= 0xbf58476d1ce4e5b9ULL;
      key ^= key >> 27;
      key *= 0x94d049bb133111ebULL;
      key ^= key >> 31;
      auto pos = static_cast<std::size_t>(key) & (index.size() - 1);
      while (index[pos] && states[*index[pos]] != fact)
        pos = (pos + 1) & (index.size() - 1);
      return pos;
    };
    const auto intern = [&](LiveBinding fact) -> FlowInitializationId {
      RequireTree(fact.point.value < size && fact.binding.value < flow.bindings.size(),
                  TreeStructureError::kOwnership);
      if (index.empty()) index.resize(16);
      auto pos = slot(fact);
      if (index[pos]) return {*index[pos]};
      if (states.size() >= index.size() - index.size() / 4) {
        RequireTree(index.size() <= index.max_size() / 2, TreeStructureError::kResourceLimit);
        index.assign(index.size() * 2, FlowLink{});
        for (std::size_t i = 0; i < states.size(); ++i) index[slot(states[i])] = FlowLink{i};
        pos = slot(fact);
      }
      const FlowLink id{states.size()};
      states.push_back(fact);
      index[pos] = id;
      return {*id};
    };
    const auto literal = [](bool initialized) {
      return initialized ? FlowInitializationValue::kInitialized : FlowInitializationValue::kUninitialized;
    };
    const auto observation = [&](LiveBinding fact) {
      FlowInitializationInput input;
      local(fact, [&](bool value) { input = literal(value); },
            [&](LiveBinding source) { input = intern(source); });
      return input;
    };
    const auto root = [&](LiveBinding fact) { roots.Insert(fact); };
    if (output == InitializationOutput::kEquations) {
      // Earlier cuts are independent of executable completions. Preserve
      // the certified prefix when one later reference needs a block state.
      const auto certified_count = program.initialized_prefix + program.observations.size();
      for (std::size_t i = certified_count; i < flow.references.size(); ++i) {
        const auto& reference = flow.references[i];
        RequireTree(reference.point.value < size && reference.binding.value < flow.bindings.size(),
                    TreeStructureError::kOwnership);
        observe(observation({reference.point, reference.binding}));
      }
    }
    // The joint solver observes this program through the reference table.
    // Standalone placement proofs also query definition and transport points.
    if (output == InitializationOutput::kProofs) {
      for(const auto& reference:flow.references){root({reference.point,reference.binding});}
      for (std::size_t i = 0; i < size; ++i) {
        if (flow.events[i].read)
          root({FlowPoint{static_cast<std::uint32_t>(i)}, *flow.events[i].read});
      }
      for (const auto& definition : flow.definitions) {
        root({definition.point, definition.binding});
        if (definition.input) root({definition.input->point, definition.input->binding});
      }
    }
    for (const auto fact : queries) {
      root(fact);
    }
    // Block-entry states form an intersection lattice. Starting at true,
    // entry/reset/unknown transfer counterexamples propagate once. A reachable
    // ungrounded cycle always has such an incoming source; gen cuts are explicit.
    struct Observation { LiveBinding fact; FlowInitializationInput input; };
    std::pmr::vector<Observation> observations(&memory);
    observations.reserve(roots.Size());
    roots.ForEach([&](LiveBinding fact) { observations.push_back({fact, observation(fact)}); });
    roots.Clear();
    // Both consumers discover the same states and inspect every physical
    // transfer. Only the joint solver needs to retain completion guards.
    const auto discover = [&](auto emit) {
      for (std::size_t i = 0; i < states.size(); ++i) {
        // Interning a predecessor can relocate the state vector.
        const auto fact = states[i];
        const FlowInitializationId target{static_cast<std::uint32_t>(i)};
        bool predecessor = false;
        if (fact.point != flow.entry) {
          for (auto edge = flow.events[fact.point.value].incoming; edge; edge = flow.edges[*edge].incoming) {
            const auto& link = flow.edges[*edge];
            if (!reached(link.from)) continue;
            predecessor = true;
            const FlowInitializationInput input =
                flow.TransferBinding(fact.binding, link) == FlowUnitTransfer::kPreserved
                    ? observation({link.from, fact.binding}) : FlowInitializationInput{literal(false)};
            emit(target, input, edge);
          }
        }
        if (!predecessor) emit(target, literal(false), FlowLink{});
      }
      program.states = states.size();
      std::pmr::vector<LiveBinding>(&memory).swap(states);
      std::pmr::vector<FlowLink>(&memory).swap(index);
    };
    if (output == InitializationOutput::kEquations) {
      discover([&](FlowInitializationId target, FlowInitializationInput input, FlowLink edge) {
        program.clauses.push_back({target, input, edge});
      });
      publish_program();
      return result;
    }

    // Standalone proofs intersect all reachable inputs. Build the reverse
    // index directly, without a heap-backed intermediate clause program.
    struct Dependency { std::uint32_t target; FlowLink next; };
    std::pmr::vector<Dependency> dependencies(&memory);
    std::pmr::vector<FlowLink> heads(&memory);
    std::pmr::vector<std::uint8_t> failed(&memory);
    std::pmr::vector<std::uint32_t> rejected(&memory);
    const auto reject = [&](std::uint32_t id) {
      if (failed[id]) return;
      failed[id] = 1;
      rejected.push_back(id);
    };
    failed.resize(states.size());
    discover([&](FlowInitializationId target, FlowInitializationInput input, FlowLink) {
      // Observing an incoming edge may have interned a new block entry.
      if (failed.size() < states.size()) failed.resize(states.size());
      if (failed[target.value]) return;
      if (const auto* value = std::get_if<FlowInitializationValue>(&input)) {
        if (*value == FlowInitializationValue::kUninitialized) reject(target.value);
        return;
      }
      const auto source = std::get<FlowInitializationId>(input).value;
      if (source == target.value) return;
      if (failed[source]) {
        reject(target.value);
        return;
      }
      if (source >= heads.size()) heads.resize(states.size());
      auto& head = heads[source];
      // All inputs of one target arrive together, so even nonconsecutive
      // parallel inputs from this source see the same most recent target.
      if (head && dependencies[*head].target == target.value) return;
      const FlowLink next{dependencies.size()};
      dependencies.push_back({target.value, head});
      head = next;
    });
    while (!rejected.empty()) {
      const auto source = rejected.back();
      rejected.pop_back();
      if (source >= heads.size()) continue;
      for (auto edge = heads[source]; edge; edge = dependencies[*edge].next)
        reject(dependencies[*edge].target);
    }
    auto completed = result.completed.size();
    if (output == InitializationOutput::kRequestedProofs) {
      result.completed.resize(completed + observations.size());
    } else {
      result.completed.resize(observations.size());
    }
    for(const auto& query:observations) {
      const bool initialized=std::holds_alternative<FlowInitializationValue>(query.input)?
          std::get<FlowInitializationValue>(query.input)==FlowInitializationValue::kInitialized:
          !failed[std::get<FlowInitializationId>(query.input).value];
      if(initialized)result.completed[completed++]=query.fact;
    }
    result.completed.resize(completed);
    if (output == InitializationOutput::kRequestedProofs) sort_completed();
    return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}  // namespace
std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow) {
  return PrepareInitializations(flow,{},InitializationOutput::kProofs,nullptr);
}
std::variant<FlowInitializations,TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow,std::span<const LiveBinding> queries) {
  return PrepareInitializations(flow,queries,InitializationOutput::kProofs,nullptr);
}
std::variant<FlowInitializationOrder, TreeStructureError> AnalyzeFlowInitializationOrder(
    const RecoveryFlow& flow) {
  try {
    FlowInitializationOrder result;
    PrepareInitializationOrder(flow, result);
    return result;
  } catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
std::variant<FlowInitializations, TreeStructureError> AnalyzeFlowInitializations(
    const RecoveryFlow& flow, std::span<const LiveBinding> queries, FlowInitializationOrder&& order) {
  return PrepareInitializations(flow, queries, InitializationOutput::kProofs, nullptr, &order);
}
std::variant<FlowInitializations, TreeStructureError> AnalyzeFlowInitializationQueries(
    const RecoveryFlow& flow, std::span<const LiveBinding> queries, FlowInitializationOrder&& order) {
  return PrepareInitializations(flow, queries, InitializationOutput::kRequestedProofs, nullptr, &order);
}
std::variant<FlowInitializationProgram,TreeStructureError> BuildFlowInitializationProgram(
    const RecoveryFlow& flow, std::optional<FlowInitializationOrder>* retain, RecoveryTopology* topology,
    FlowDominanceCache* local, FlowInitializationBuffers* buffers, FlowObservationLayout layout) {
  if (retain) retain->reset();
  const MethodPerformanceScope performance(MethodPhase::kFlowInitialization, true);
  FlowInitializationProgram result;
  if (flow.references.empty() && flow.entry.value < flow.events.size()) {
    result.owner = &flow;
    result.topology = flow.TopologyStamp();
    result.events = flow.events.size();
    result.completions = flow.edges.size();
    return result;
  }
  // Check before PrepareInitializationOrder takes the verifier's tree.
  // Independent calls and changed revisions still compare both edge lists.
  const auto prior = local && topology ? local->PriorMatch(flow, *topology) : std::nullopt;
  const auto* shared = topology && (prior ? *prior : topology->Matches(flow)) ? topology : nullptr;
  // Allocate a persistent column only for a topology being published or
  // a matching one whose earlier references were all answered by cuts.
  std::vector<RecoveryTopology::Location> blocks;
  const bool capture = topology && (!topology->Index() || (shared && shared->Blocks().empty()));
  auto prepared=PrepareInitializations(flow,{},InitializationOutput::kEquations,&result,nullptr,shared,
      local,buffers,layout,capture ? &blocks : nullptr);
  if(const auto* error=std::get_if<TreeStructureError>(&prepared))return *error;
  if (topology && !shared)
    topology->Capture(flow, std::get<FlowInitializations>(prepared).order, result.reachability, buffers);
  if (capture && topology->Index() && !blocks.empty()) topology->blocks_ = std::move(blocks);
  if (retain) retain->emplace(std::get<FlowInitializations>(std::move(prepared)));
  return result;
}
}  // namespace abcd::source
