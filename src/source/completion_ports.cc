// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "completion_ports.h"
#include "protocol_performance.h"

#include <algorithm>
#include <bit>
#include <new>
#include <map>
#include <functional>
#include <stdexcept>
#include <tuple>

#include "exception_topology.h"
#include "abcd/analysis/detail/prepaid_shared.h"
#include "../analysis/value_phi.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = CompletionPortError;
void Need(bool valid, Error error) {
  if (!valid) throw CompletionPortFailure{error};
}
class Quota {
 public:
  explicit Quota(SemanticBudget b) : initial_(b), left_(b) {}
  void Step(std::uint64_t n = 1) {
    Need(n <= left_.work, Error::kWorkLimit); left_.work -= n;
  }
  void Admit(std::size_t n, std::size_t width = 1) {
    Need(n <= left_.bytes / width, Error::kResourceLimit); left_.bytes -= n * width;
  }
  template<class T> void Reserve(std::vector<T>& v, std::size_t n) {
    Admit(n, sizeof(T)); v.reserve(n); Admit(v.capacity() - n, sizeof(T));
  }
  template<class T> void Size(std::vector<T>& v, std::size_t n) {
    Step(n); Reserve(v, n); v.resize(n);
  }
  template<class T> void Push(std::vector<T>& v,T item) {
    if(v.size()==v.capacity())Reserve(v,v.empty()?1:v.size()*2);
    v.push_back(std::move(item));
  }
  SemanticBudget Remaining() const { return left_; }
  std::uint64_t Work() const { return initial_.work - left_.work; }
 private:
  SemanticBudget initial_, left_;
};
template<class T> struct PortAllocator {
  using value_type=T;
  Quota* quota;
  explicit PortAllocator(Quota& q):quota(&q){}
  template<class U>PortAllocator(const PortAllocator<U>& other):quota(other.quota){}
  T* allocate(std::size_t n){quota->Admit(n,sizeof(T));return std::allocator<T>{}.allocate(n);}
  void deallocate(T* p,std::size_t n){std::allocator<T>{}.deallocate(p,n);}
  template<class U>bool operator==(const PortAllocator<U>&)const{return true;}
};
struct PortPairLess {
  Quota* quota;
  template<class Pair> bool operator()(const Pair& a, const Pair& b) const {
    quota->Step(); return a < b;
  }
};
// The exception-forwarding analysis proves value identity, inertness and
// termination. Index its reachable paths once using the original CFG, with
// separate cuts for each throw. Ordinary entry into a shared Catch is a source
// of fresh activation even when a different predecessor has already closed.
class RelayGraph {
 public:
  RelayGraph(const ValueProgram& graph, const PhasedValueInput& input,
      const ExceptionPlan& plan, const CloseCompletionSummary& summary,
      const CompletionPorts& out, bool has_relay_guards, Quota& quota)
      : graph_(graph), flow_(input.flow), out_(out), q_(quota) {
    std::vector<std::uint8_t> excluded, close;
    q_.Size(excluded, plan.regions.size());
    q_.Size(close, input.flow.nodes.size());
    for (const auto& region : summary.regions) {
      for (const auto id : region.boundary->regions) { q_.Step(); excluded[id.value] = 1; }
    }
    for (const auto& member : out.members) { q_.Step(); close[member.node.value] = 1; }
    q_.Size(catches_, input.flow.nodes.size());
    for (std::uint32_t r = 0; r < plan.regions.size(); ++r) {
      q_.Step();
      const auto& binding = plan.regions[r].binding;
      if (excluded[r] || plan.layout.regions[r].inactive || !binding) continue;
      const auto node = graph.phases[binding->block.value].input;
      if (!close[node.value]) catches_[node.value] = binding->block;
    }
    bool has_candidates = has_relay_guards;
    for (const auto& exit : out.exits) { q_.Step(); has_candidates |= Catch(exit).has_value(); }
    if (!has_candidates) return;

    auto identities = AnalyzeValueIdentities(graph, q_.Remaining());
    if (const auto* error = std::get_if<ValueSimplifyError>(&identities))
      throw CompletionPortFailure{*error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
          *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kInput};
    const auto& ids = std::get<ValueIdentities>(identities);
    q_.Admit(ids.allocated_bytes); q_.Step(ids.work);
    auto analyzed = AnalyzeExceptionForwarding(graph, q_.Remaining(), ids.canonical);
    if (const auto* error = std::get_if<ForInFailure>(&analyzed))
      throw CompletionPortFailure{error->kind == ForInError::kWorkLimit ? Error::kWorkLimit :
          error->kind == ForInError::kResourceLimit ? Error::kResourceLimit : Error::kInput};
    const auto& forwarding = std::get<ExceptionForwarding>(analyzed);
    q_.Admit(forwarding.blocks.capacity(), sizeof(forwarding.blocks[0])); q_.Step(forwarding.work);
    for (std::uint32_t r = 0; r < plan.regions.size(); ++r) {
      q_.Step();
      const auto& binding = plan.regions[r].binding;
      if (excluded[r] || !binding) continue;
      const auto node = graph.phases[binding->block.value].input;
      if (catches_[node.value] && !forwarding.ForCatch(*binding, ids.canonical)) catches_[node.value].reset();
    }
    std::vector<std::uint8_t> active;
    q_.Size(active, graph.blocks.size());
    q_.Size(next_, graph.edges.size());
    q_.Size(relayed_, out.entries.size());
    q_.Size(independent_, out.entries.size());
    std::vector<WorkBlockId> pending;
    q_.Reserve(pending, graph.blocks.size());
    const auto add = [&](WorkBlockId block) {
      if (active[block.value]) return;
      Need(!close[graph.phases[block.value].input.value] && forwarding.blocks[block.value], Error::kCoverage);
      active[block.value] = true; pending.push_back(block);
    };
    for (const auto& exit : out.exits) { q_.Step(); if (const auto start = Catch(exit)) add(*start); }
    for (std::size_t at = 0; at < pending.size(); ++at) {
      q_.Step(); const auto block = pending[at];
      for (const auto& edge : Edges(block)) {
        q_.Step(); const auto destination = Destination(edge);
        next_[&edge - graph.edges.data()] = destination;
        if (!destination) continue;
        if (const auto* next = std::get_if<WorkBlockId>(&*destination)) add(*next);
        if (const auto* entry = std::get_if<CompletionEntryIndex>(&*destination)) relayed_[entry->value] = 1;
      }
    }
    // One multipoint traversal discovers which physical rethrows can also be
    // reached from code outside the completion forest.
    std::vector<std::uint8_t> fresh;
    q_.Size(fresh, graph.blocks.size()); pending.clear();
    const auto start = [&](WorkBlockId block) {
      if (!fresh[block.value]) { fresh[block.value] = true; pending.push_back(block); }
    };
    for (const auto& edge : graph.edges) {
      q_.Step(); const auto& source = graph.phases[edge.source.value];
      if (active[edge.target.value] && !active[edge.source.value] && !close[source.input.value] &&
          source.reachability == PhaseReachability::kReachable) start(edge.target);
    }
    for (std::size_t at = 0; at < pending.size(); ++at) {
      q_.Step();
      for (const auto& edge : Edges(pending[at])) {
        q_.Step(); const auto& destination = Next(edge);
        if (!destination) continue;
        if (const auto* next = std::get_if<WorkBlockId>(&*destination)) start(*next);
        if (const auto* entry = std::get_if<CompletionEntryIndex>(&*destination)) independent_[entry->value] = 1;
      }
    }
  }
  std::optional<WorkBlockId> Catch(const CompletionPortExit& exit) const {
    if (exit.next_entry || exit.original.pending.kind != PendingCompletionKind::kThrow) return {};
    const auto* target = std::get_if<ExceptionNodeId>(&exit.original.pending.target);
    const auto* edge = std::get_if<CompletionEdge>(&exit.original.exit);
    if (!target || !edge || target->value >= catches_.size()) return {};
    const auto& source = flow_.nodes[edge->source.value];
    const auto& arc = source.successors[edge->successor];
    if (arc.kind != ExceptionArcKind::kException || arc.target != *target) return {};
    return catches_[target->value];
  }
  bool OnlyContinuation(std::uint32_t entry) const {
    return !relayed_.empty() && relayed_[entry] && !independent_[entry];
  }
  bool Forwards(ExceptionNodeId catcher) const {
    return catches_[catcher.value].has_value();
  }
  const std::optional<CompletionPosition>& Next(const WorkEdge& edge) const {
    return next_[&edge - graph_.edges.data()];
  }
  std::span<const WorkEdge> Edges(WorkBlockId block) const {
    const auto& original = graph_.blocks[block.value];
    return std::span(graph_.edges).subspan(original.first_edge.value, original.edge_count);
  }
  ExceptionNodeId Node(WorkBlockId block) const { return graph_.phases[block.value].input; }
 private:
  std::optional<CompletionPosition> Destination(const WorkEdge& edge) {
    if (edge.kind != FlowEdgeKind::kException) return CompletionPosition{edge.target};
    const CompletionEdge original{Node(edge.source), edge.successor};
    const auto it = std::lower_bound(out_.entries.begin(), out_.entries.end(), original,
        [&](const auto& entry, auto key) { q_.Step(); return entry.original.edge < key; });
    if (it != out_.entries.end() && it->original.edge == original) {
      Need(it->original.pending.kind == PendingCompletionKind::kThrow, Error::kPayload);
      return CompletionPosition{CompletionEntryIndex{static_cast<std::uint32_t>(it - out_.entries.begin())}};
    }
    if (const auto next = catches_[Node(edge.target).value]) return CompletionPosition{*next};
    return {};
  }
  const ValueProgram& graph_;
  const ExceptionFlow& flow_;
  const CompletionPorts& out_;
  Quota& q_;
  std::vector<std::optional<WorkBlockId>> catches_;
  std::vector<std::optional<CompletionPosition>> next_;
  std::vector<std::uint8_t> relayed_, independent_;
};
bool ClosedReturn(const CompletionPortEntry& entry) {
  return entry.closed_guard && !entry.catcher &&
      entry.original.pending.kind == PendingCompletionKind::kReturn &&
      std::holds_alternative<CompletionCaller>(entry.original.pending.target);
}
void Qualify(CompletionPorts& out, std::size_t protocols, RelayGraph& relay,
    std::span<const ClosedGateSelection> gates, std::span<const ClosedGateArrival> arrivals, Quota& q) {
  using Pair=std::pair<std::uint32_t,std::uint32_t>;
  using Item=std::pair<const Pair,std::uint32_t>;
  std::map<Pair,std::uint32_t,PortPairLess,PortAllocator<Item>> additions{PortPairLess{&q},PortAllocator<Item>{q}};
  using StateKey = std::pair<CompletionPosition, std::uint32_t>;
  using StateItem = std::pair<const StateKey, std::uint32_t>;
  std::map<StateKey,std::uint32_t,PortPairLess,PortAllocator<StateItem>> states{PortPairLess{&q},PortAllocator<StateItem>{q}};
  q.Push(out.closed,CompletionClosedNode{});q.Push(out.closed,CompletionClosedNode{});
  const auto depth=std::bit_width(protocols);
  const auto contains=[&](std::uint32_t root,std::uint32_t protocol) {
    for(auto d=depth;d && root;--d){q.Step();Need(root<out.closed.size(),Error::kActivation);const auto& node=out.closed[root];root=(protocol>>(d-1))&1?node.right:node.left;}
    return root!=0;
  };
  const auto add_node=[&](auto&& self,std::uint32_t root,std::uint32_t protocol,unsigned d)->std::uint32_t {
    q.Step();if(!d)return 1;
    Need(root<out.closed.size(),Error::kActivation);auto node=out.closed[root];
    if((protocol>>(d-1))&1)node.right=self(self,node.right,protocol,d-1);
    else node.left=self(self,node.left,protocol,d-1);
    Need(out.closed.size()<UINT32_MAX,Error::kResourceLimit);
    const auto result=static_cast<std::uint32_t>(out.closed.size());q.Push(out.closed,node);return result;
  };
  const auto add=[&](std::uint32_t root,std::uint32_t protocol) {
    const Pair key{root,protocol};if(const auto found=additions.find(key);found!=additions.end())return found->second;
    const auto result=add_node(add_node,root,protocol,static_cast<unsigned>(depth));additions.emplace(key,result);return result;
  };
  const auto state=[&](CompletionPosition position,std::uint32_t closed) {
    const CompletionPortEntry* entry = nullptr;
    bool closed_on_entry = false;
    if (const auto* index = std::get_if<CompletionEntryIndex>(&position)) {
      Need(index->value < out.entries.size(), Error::kEntry);
      entry = &out.entries[index->value];
      Need(entry->protocol.value < protocols, Error::kInput);
      // The close that initiated this chain may follow an earlier, separate
      // close of the next protocol. Import the verified SSA guard at THIS
      // original edge, in addition to closes witnessed in the chain.
      // The bit lives through verified close members or inert rethrows only.
      // A retained catch ends the chain before arbitrary code can reacquire.
      closed_on_entry = entry->disposition == CompletionPortDisposition::kContinuation && entry->closed_guard;
      if (closed_on_entry) {
        Need(ClosedReturn(*entry) ||
            (entry->catcher && entry->original.pending.kind == PendingCompletionKind::kThrow), Error::kActivation);
        if (!contains(closed, entry->protocol.value)) closed = add(closed, entry->protocol.value);
      }
    }
    const StateKey key{position,closed};if(const auto found=states.find(key);found!=states.end())return found->second;
    Need(out.qualified.size()<UINT32_MAX,Error::kResourceLimit);
    const auto id=static_cast<std::uint32_t>(out.qualified.size());
    const bool executes = entry && !closed_on_entry && !contains(closed, entry->protocol.value);
    q.Push(out.qualified,CompletionQualifiedPort{position,closed,executes,0,0});states.emplace(key,id);return id;
  };
  q.Size(out.roots,out.entries.size());
  for(std::uint32_t e=0;e<out.entries.size();++e) {
    q.Step();
    const auto& entry = out.entries[e];
    if (entry.disposition == CompletionPortDisposition::kAction)
      out.roots[e] = state(CompletionEntryIndex{e}, 0);
    else if (entry.disposition == CompletionPortDisposition::kClosedThrow ||
        entry.disposition == CompletionPortDisposition::kClosedReturn) {
      Need(entry.disposition == CompletionPortDisposition::kClosedReturn ? ClosedReturn(entry) :
          entry.closed_guard && entry.original.pending.kind == PendingCompletionKind::kThrow, Error::kPayload);
      out.roots[e] = state(CompletionEntryIndex{e}, add(0, entry.protocol.value));
    }
  }
  const auto expand = [&](std::size_t first) {
    for(std::size_t at=first;at<out.qualified.size();++at) {
      q.Step();const auto route=out.qualified[at];
      const auto append = [&](CompletionQualifiedTransition transition) {
        Need(out.transitions.size()<UINT32_MAX,Error::kResourceLimit);
        q.Push(out.transitions, transition); ++out.qualified[at].count;
      };
      out.qualified[at].first=static_cast<std::uint32_t>(out.transitions.size());
      if (const auto* block = std::get_if<WorkBlockId>(&route.position)) {
        const auto edges = relay.Edges(*block);
        const auto node = relay.Node(*block);
        if (edges.empty()) append({CompletionCallerExit{node}, {}});
        for (const auto& edge : edges) {
          q.Step(); std::optional<std::uint32_t> next;
          if (const auto position = relay.Next(edge)) next = state(*position, route.closed);
          append({CompletionEdge{node, edge.successor}, next});
        }
        continue;
      }
      const auto index = std::get<CompletionEntryIndex>(route.position).value;
      const auto& entry=out.entries[index];
      const auto closed=route.executes?add(route.closed,entry.protocol.value):route.closed;
      const bool closed_return = !route.executes && ClosedReturn(entry);
      Need(route.executes || closed_return || entry.original.pending.kind == PendingCompletionKind::kThrow,
          Error::kActivation);
      for(auto p=out.first_exit[index];p<out.first_exit[index+1];++p) {
        q.Step();const auto& exit=out.exits[p];const auto& outcome=exit.original.outcome;
        const bool bypass=outcome.BypassesGuard();
        Need(bypass || (outcome.kind!=CloseOutcomeKind::kUnproved && outcome.kind!=CloseOutcomeKind::kGuardBypass),
            Error::kActivation);
        if(bypass==route.executes)continue;
        if(bypass)Need(exit.original.pending==entry.original.pending,Error::kActivation);
        if (closed_return)
          Need(!exit.next_entry && std::holds_alternative<CompletionCaller>(exit.original.pending.target),
              Error::kActivation);
        std::optional<std::uint32_t> next;
        if(exit.next_entry)next=state(CompletionEntryIndex{*exit.next_entry},closed);
        else if (const auto block = relay.Catch(exit)) next = state(*block, closed);
        append({CompletionExitIndex{p}, next});
      }
      Need(out.qualified[at].count!=0,Error::kCoverage);
    }
  };
  expand(0);
  out.ordinary_qualified_count = out.qualified.size();
  for (const auto& gate : gates) {
    if (!relay.Forwards(gate.catcher)) continue;
    const auto arrival = std::lower_bound(arrivals.begin(), arrivals.end(), gate.selector,
        [&](const auto& arm, auto selector) { q.Step(); return arm.selector < selector; });
    if (arrival == arrivals.end() || arrival->selector != gate.selector) continue;
    const auto entry = std::lower_bound(out.entries.begin(), out.entries.end(), gate.dispatch,
        [&](const auto& row, auto edge) { q.Step(); return row.original.edge < edge; });
    Need(entry != out.entries.end() && entry->original.edge == gate.dispatch && entry->catcher &&
        entry->original.pending.kind == PendingCompletionKind::kThrow, Error::kEntry);
    if (entry->disposition != CompletionPortDisposition::kAction &&
        entry->disposition != CompletionPortDisposition::kContinuation) continue;
    const auto index = static_cast<std::uint32_t>(entry - out.entries.begin());
    const auto root = state(CompletionEntryIndex{index}, add(0, entry->protocol.value));
    q.Push(out.relay_gates, CompletionRelayGate{gate, root});
  }
  expand(out.ordinary_qualified_count);
  if (!out.relay_gates.empty()) {
    q.Reserve(out.closed_gate_arrivals, arrivals.size());
    out.closed_gate_arrivals.assign(arrivals.begin(), arrivals.end());
    q.Step(arrivals.size());
  }
  std::vector<std::uint32_t> incoming;
  q.Size(incoming, out.qualified.size());
  q.Reserve(out.order, out.qualified.size());
  const auto order = [&](std::uint32_t first, std::uint32_t end) {
    for (auto id = first; id < end; ++id) {
      q.Step(); const auto& route = out.qualified[id];
      for (auto a = route.first; a < route.first + route.count; ++a) {
        q.Step();
        if (const auto next = out.transitions[a].next; next && *next >= first && *next < end) ++incoming[*next];
      }
    }
    const auto offset = out.order.size();
    for (auto id = first; id < end; ++id) {
      q.Step(); if (!incoming[id]) out.order.push_back(id);
    }
    for (auto i = offset; i < out.order.size(); ++i) {
      q.Step(); const auto& route = out.qualified[out.order[i]];
      for (auto a = route.first; a < route.first + route.count; ++a) {
        q.Step();
        if (const auto next = out.transitions[a].next; next && *next >= first && *next < end && !--incoming[*next])
          out.order.push_back(*next);
      }
    }
  };
  // A relay-only state can share an ordinary suffix. Order that suffix as
  // before so its independent copy proof visits the same ordinary routes.
  const auto split = static_cast<std::uint32_t>(out.ordinary_qualified_count);
  const auto end = static_cast<std::uint32_t>(out.qualified.size());
  if (split != end) order(split, end);
  order(0, split);
  Need(out.order.size() == out.qualified.size(), Error::kOrder);
}
template<class T>std::optional<Error> LimitCause(const T& failure) {
  if constexpr(std::is_enum_v<T>) {
    if constexpr(requires{T::kResourceLimit;})if(failure==T::kResourceLimit)return Error::kResourceLimit;
    if constexpr(requires{T::kWorkLimit;})if(failure==T::kWorkLimit)return Error::kWorkLimit;
  } else if constexpr(requires{std::variant_size<T>::value;}) {
    return std::visit([](const auto& value){return LimitCause(value);},failure);
  } else {
    if constexpr(requires{failure.kind;})if(const auto limit=LimitCause(failure.kind))return limit;
    if constexpr(requires{failure.cause;})if(const auto limit=LimitCause(failure.cause))return limit;
    if constexpr(requires{failure.single_pass;})if(failure.single_pass)if(const auto limit=LimitCause(*failure.single_pass))return limit;
  }
  return {};
}
Error Cause(CloseCompletionError e, Error otherwise) {
  return e == CloseCompletionError::kResourceLimit ? Error::kResourceLimit :
      e == CloseCompletionError::kWorkLimit ? Error::kWorkLimit : otherwise;
}
ProtectionContextId Context(const std::optional<CatchScope>& scope) {
  return {scope ? 1 + 2 * scope->region.value +
      (scope->part == CatchPart::kHandler ? 1u : 0u) : 0};
}
CompletionPorts Project(const abc::MethodBody& body, abc::ProfileId profile,
    const ValueProgram& graph, const PhasedValueInput& input,
    const ExceptionPlan& plan, const IteratorKeys& keys,
    const IteratorProtocolScan& scan, const ExceptionControlRegionFailure& refused,
    SemanticBudget budget, SourceContract contract, bool verification,
    std::optional<OriginalCloseCompletion>* shared_facts) {
  MethodPerformanceScope performance(MethodPhase::kPortSolve);
  if (performance) performance.Analysis(ProtocolPerformanceInput(graph, input,
      CompletionReplay::kAllProtocols, refused.region, &refused.exits), verification);
  Quota q(budget);
  Need(refused.kind == ExceptionControlError::kMultipleExits &&
      refused.region.value < plan.regions.size(), Error::kInput);
  // A typed failure is an activation boundary, never a proof assumption.
  // An exit can be a physical edge or a nested try's continuation. Check
  // the witness form here and rely on the control replay for its ownership.
  for (const auto& exit : refused.exits) {
    q.Step();
    Need(exit.target.value < graph.phases.size() &&
        exit.continuation.value < graph.phases.size(), Error::kEntry);
    const auto* e = std::get_if<EdgeId>(&exit.source);
    if (!e) {
      const auto nested = std::get<TryId>(exit.source);
      Need(nested != refused.region && nested.value < plan.regions.size() &&
          !exit.from && exit.target == exit.continuation, Error::kEntry);
      continue;
    }
    Need(e->value < graph.edges.size(), Error::kEntry);
    const auto& raw = graph.edges[e->value];
    Need(exit.from == raw.source && exit.target == raw.target, Error::kEntry);
    Need(raw.source.value < graph.phases.size() && raw.target.value < graph.phases.size() &&
        raw.kind != FlowEdgeKind::kException, Error::kEntry);
  }
  Need(refused.exits[0].continuation != refused.exits[1].continuation, Error::kEntry);
  // Retain the output indexes while delegated replays are live. Admission
  // happens before either allocation or the legacy control query.
  CompletionPorts out{keys.method, graph.revision, graph.cfg_revision,
      refused.region, refused.exits};
  q.Size(out.enclosing_handlers, plan.regions.size());
  q.Size(out.protection, 1 + 2 * plan.regions.size());
  q.Size(out.contexts, input.flow.nodes.size());
  // Exit witnesses may name an effect-free jump AFTER the protected range.
  // Replay the ordinary owner instead of inventing an interval admission rule.
  // A failed control query exposes no telemetry: prepay its bounded grant.
  constexpr std::uint64_t kControlWorkPerInput = 4096;
  const auto count=std::uint64_t(graph.blocks.size())+graph.edges.size()+plan.regions.size()+1;
  Need(count<=UINT32_MAX,Error::kResourceLimit);
  const auto grant=std::min(q.Remaining().work,kControlWorkPerInput*count*(1+std::bit_width(count)));
  auto legacy=BuildExceptionControl(body,graph,input,plan,{q.Remaining().bytes,grant},
      nullptr, {}, {}, TryExitMode::kSingleContinuation);
  q.Step(grant);
  if(const auto limit=LimitCause(legacy))throw CompletionPortFailure{*limit};
  const auto* original=std::get_if<ExceptionControlRegionFailure>(&legacy);
  Need(original && original->kind==ExceptionControlError::kMultipleExits &&
      original->region==refused.region && original->exits==refused.exits,Error::kEntry);
  bool needs_ports = false;
  for (const auto& r : scan.regions) {
    q.Step(); needs_ports |= r.region == refused.region &&
        r.role == IteratorRegionRole::kReturnProtection;
  }
  const auto check_obligations = [&](const CloseCompletionSummary& summary) {
    for (const auto& entry : summary.entries) {
      q.Step();
      for (const auto obligation : {CloseObligation::kGuard, CloseObligation::kReference,
                                    CloseObligation::kPriority}) {
        const auto& fact = entry.obligations[static_cast<std::size_t>(obligation)];
        Need(fact.state == CloseProofState::kVerified && !fact.missing, Error::kPriority);
      }
    }
  };
  std::optional<OriginalCloseCompletion> local;
  auto& facts = shared_facts ? *shared_facts : local;
  if (!facts) {
    auto built = BuildOriginalCloseCompletion(body, profile, graph, input, plan,
        keys, scan, q.Remaining(), contract);
    if (const auto* failure = std::get_if<CloseCompletionFailure>(&built))
      throw CompletionPortFailure{Cause(failure->kind, Error::kPriority), {}, {}, *failure};
    facts.emplace(std::get<OriginalCloseCompletion>(std::move(built)));
    q.Step(facts->work);
    const auto& summary = facts->summary;
    // The raw protocol proof retains the actual step callee and closed-state
    // stores. A pinned Ark reentry can compose with nested closes. Each
    // qualified port still checks which guard arm executes, and the source
    // verifier must prove that re-lowering replays every resume.
    for (const auto& advance : summary.mixed_advances) {
      q.Step();
      if (!SupportsArkAdvance(advance, contract))
        throw CompletionPortFailure{Error::kPriority, {}, {}, NativeCloseAdvanceFailure(advance)};
    }
  }
  // The original summary and entry evidence coexist with this projection.
  q.Admit(CloseCompletionBytes(facts->summary));
  q.Admit(CloseEntryBytes(facts->entries));
  check_obligations(facts->summary);
  const auto& summary = facts->summary;
  const auto& closes = facts->entries;
  out.activation=original->exception_region;
  for (std::uint32_t r = 0; r < plan.regions.size(); ++r) {
    q.Step(); const auto parent = Context(plan.layout.regions[r].parent);
    for (const auto part : {CatchPart::kProtected, CatchPart::kHandler}) {
      const CatchScope scope{{r}, part};
      out.protection[Context(scope).value] = {parent, scope};
    }
  }
  for (const auto& r : scan.regions) if (r.role == IteratorRegionRole::kEnclosingHandler) {
    q.Step();
    out.enclosing_handlers[r.region.value] = 1;
  }
  ControlQuota projection(q.Remaining());
  auto scopes = ProjectExceptionScopes(graph, plan, {}, projection);
  q.Step(q.Remaining().work - projection.RemainingWork());
  q.Admit(q.Remaining().bytes - projection.Remaining().bytes);
  for (std::uint32_t b = 0; b < graph.phases.size(); ++b) {
    q.Step(); out.contexts[graph.phases[b].input.value] = Context(scopes[b]);
  }
  std::size_t entry_count = 0, exit_count = 0, member_count = 0;
  for (const auto& c : closes.closes) { q.Step(); entry_count += c.entries.size(); }
  for (const auto& r : summary.regions) {
    q.Step(); Need(r.outcomes.has_value(), Error::kPriority);
    exit_count += r.outcomes->leaving.size();
    member_count += r.members.size();
  }
  q.Reserve(out.entries, entry_count); q.Reserve(out.exits, exit_count);
  q.Reserve(out.members, member_count);
  for (const auto& r : summary.regions) {
    Need(r.boundary.has_value(), Error::kCoverage);
    const auto& boundary = *r.boundary;
    if (boundary.entry_coverage != CloseProofState::kVerified ||
        boundary.port_coverage != CloseProofState::kVerified ||
        boundary.private_state != CloseProofState::kVerified) {
      CompletionPortFailure failure{Error::kCoverage};
      if (const auto& missing = boundary.missing) {
        // The close proof already identified the first missing obligation.
        // Keep its source witness when the caller attempts port recovery.
        failure.cause = *missing;
        if (const auto node = missing->node; node && node->value < input.flow.nodes.size()) {
          const auto& site = input.flow.instructions[input.flow.nodes[node->value].instruction.value];
          failure.location = TreeLocation{.method = keys.method,
              .pc = site.origin.value_or(site.pc), .working_pc = site.pc};
        }
      }
      throw failure;
    }
    for (const auto& m : r.members) {
    q.Step(); Need(m.role != CloseMemberRole::kUnproved, Error::kCoverage);
    out.members.push_back({m.node, r.protocol, r.read,m.role});
  }}
  std::sort(out.members.begin(), out.members.end(), [&](const auto& a, const auto& b) { q.Step(); return a < b; });
  out.members.erase(std::unique(out.members.begin(), out.members.end()), out.members.end());
  // One immutable instruction-range index serves every body query. Do not
  // scan the complete port inventory once per protected range.
  q.Reserve(out.range_members,out.members.size());
  for(const auto& member:out.members) {
    q.Step();out.range_members.push_back({input.flow.nodes[member.node.value].instruction,member.node});
  }
  std::sort(out.range_members.begin(),out.range_members.end(),[&](const auto& a,const auto& b){q.Step();return a<b;});
  out.range_members.erase(std::unique(out.range_members.begin(),out.range_members.end()),out.range_members.end());
  for (const auto& c : closes.closes)
    for (std::uint32_t i = 0; i < c.entries.size(); ++i) {
      q.Step(); const auto& e = c.entries[i];
      // An ordinary try can be the first rejected region even when the
      // transfer that needs composition belongs to another protected range.
      // Use the verified original entry. The refusal's two witness edges
      // need not lead directly to it. Placement still checks every route.
      const auto kind = e.entry.pending.kind;
      needs_ports |= kind == PendingCompletionKind::kReturn || kind == PendingCompletionKind::kBreak ||
                     kind == PendingCompletionKind::kContinue;
      out.entries.push_back({c.protocol, c.read, i, e.entry, e.origin, e.catcher,
          CompletionPortDisposition::kAction, e.closed_guard});
    }
  std::sort(out.entries.begin(), out.entries.end(), [&](const auto& a, const auto& b) {
    q.Step(); return a.original.edge < b.original.edge;
  });
  for (std::size_t i = 1; i < out.entries.size(); ++i) {
    q.Step(); Need(out.entries[i-1].original.edge != out.entries[i].original.edge, Error::kEntry);
  }
  for (const auto& region : summary.regions) {
    for (const auto& range : region.boundary->protected_ranges) {
      q.Step();
      for (const auto edge : range.closed_dispatch) {
        const auto entry = std::lower_bound(out.entries.begin(), out.entries.end(), edge,
            [&](const auto& row, auto key) { q.Step(); return row.original.edge < key; });
        Need(entry != out.entries.end() && entry->original.edge == edge &&
            entry->protocol == region.protocol && entry->original.pending.kind == PendingCompletionKind::kThrow,
            Error::kEntry);
        entry->disposition = CompletionPortDisposition::kClosedThrow;
      }
    }
  }
  Need(needs_ports || summary.has_nested_acquisition, Error::kCoverage);
  Need(summary.regions.size() == closes.closes.size(), Error::kCorrespondence);
  for (std::size_t index = 0; index < summary.regions.size(); ++index) {
    q.Step();
    const auto& r = summary.regions[index];
    const auto& close = closes.closes[index];
    Need(close.protocol == r.protocol && close.read == r.read, Error::kCorrespondence);
    std::optional<bool> returns_keep_selection;
    for (const auto& p : r.outcomes->leaving) {
      q.Step(); const auto source = std::visit([](const auto& x) { return x.source; }, p.exit);
      CompletionPortExit port{r.protocol, r.read, p, out.contexts[source.value], {0}};
      if (const auto* edge = std::get_if<CompletionEdge>(&p.exit)) {
        const auto& n = input.flow.nodes[edge->source.value];
        Need(edge->successor < n.successor_count, Error::kEntry);
        port.target = out.contexts[n.successors[edge->successor].target.value];
        const auto next = std::lower_bound(out.entries.begin(), out.entries.end(), *edge,
            [&](const auto& a, auto b) { q.Step(); return a.original.edge < b; });
        if (next != out.entries.end() && next->original.edge == *edge) {
          Need(next->protocol != r.protocol || next->read != r.read, Error::kOrder);
          if(next->original.pending.kind!=p.pending.kind)throw CompletionPortFailure{Error::kPayload,*edge};
          // For a Throw both tables name the same physical exceptional edge;
          // Catch defines its transported payload on the other side.
          if (p.pending.kind != PendingCompletionKind::kThrow && next->original.pending.payload != p.pending.payload) {
            // The outer close can retain the merge whose exact incoming arm
            // was selected at the inner close's entry. No member edge may
            // re-enter that merge between the two ports.
            if (p.pending.kind != PendingCompletionKind::kReturn || !close.return_merge ||
                next->original.pending.payload != CompletionPayload{*close.return_merge} ||
                close.continuation != n.successors[edge->successor].target ||
                p.entry >= close.entries.size() || close.entries[p.entry].entry.pending != p.pending ||
                next->original.pending.target != p.pending.target)
              throw CompletionPortFailure{Error::kPayload, *edge};
            if (!returns_keep_selection) {
              Need(close.return_merge->value < input.ssa.Values().size(), Error::kCorrespondence);
              const auto& origin = input.ssa.Values()[close.return_merge->value].origin;
              const auto* phi = std::get_if<PhiValue>(&origin);
              Need(phi != nullptr, Error::kCorrespondence);
              returns_keep_selection = std::ranges::none_of(r.edges, [&](CompletionEdge local) {
                q.Step();
                return input.flow.nodes[local.source.value].successors[local.successor].target.value == phi->block.value;
              });
            }
            if (!*returns_keep_selection) throw CompletionPortFailure{Error::kPayload, *edge};
          }
          const auto& op = input.flow.instructions[n.instruction.value].operation;
          if (std::holds_alternative<ThrowOperation>(op)) {
            const auto reads = input.ssa.Reads(edge->source);
            Need(reads.size() == 1, Error::kPayload); port.binding = reads[0].value;
          }
          port.next_entry = static_cast<std::uint32_t>(next - out.entries.begin());
        }
      }
      out.exits.push_back(port);
    }
  }
  RelayGraph relay(graph, input, plan, summary, out, !closes.closed_gate_arrivals.empty(), q);
  std::vector<std::uint32_t> incoming;
  q.Size(incoming,out.entries.size());
  for(const auto& p:out.exits)if(p.next_entry){q.Step();++incoming[*p.next_entry];}
  for(std::size_t e=0;e<out.entries.size();++e) {
    q.Step(1+std::bit_width(out.members.size()));
    const auto source=out.entries[e].original.edge.source;
    const auto found=std::lower_bound(out.members.begin(),out.members.end(),CompletionPortMember{source,{},{}},
        [](const auto& a,const auto& b){return a<b;});
    if(found!=out.members.end() && found->node==source) {
      auto& entry=out.entries[e];
      if(incoming[e]){entry.disposition=CompletionPortDisposition::kContinuation;continue;}
      const auto& node=input.flow.nodes[source.value];
      bool comparison=false,infeasible=false;
      for(auto it=found;it!=out.members.end() && it->node==source;++it) {
        q.Step();comparison|=it->role==CloseMemberRole::kComparison;
        infeasible|=it->role==CloseMemberRole::kInfeasible;
      }
      if(comparison && node.phase==ExceptionPhase::kBefore &&
          node.successors[entry.original.edge.successor].kind==ExceptionArcKind::kException)
        entry.disposition=CompletionPortDisposition::kExcludedComparison;
      else if(infeasible)entry.disposition=CompletionPortDisposition::kInfeasible;
      else throw CompletionPortFailure{Error::kCoverage,entry.original.edge};
    } else if (out.entries[e].disposition != CompletionPortDisposition::kClosedThrow &&
        relay.OnlyContinuation(static_cast<std::uint32_t>(e))) {
      out.entries[e].disposition = CompletionPortDisposition::kContinuation;
    } else if (ClosedReturn(out.entries[e])) {
      out.entries[e].disposition = CompletionPortDisposition::kClosedReturn;
    }
  }
  std::vector<std::tuple<OpId,std::uint32_t,std::uint32_t>> ordinals;
  q.Reserve(ordinals,out.entries.size());
  for(std::uint32_t e=0;e<out.entries.size();++e){q.Step();ordinals.emplace_back(out.entries[e].read,out.entries[e].entry,e);}
  std::sort(ordinals.begin(),ordinals.end(),[&](const auto& a,const auto& b){q.Step();return a<b;});
  q.Size(out.first_exit,out.entries.size()+1);
  for(auto& p:out.exits) {
    q.Step(1+std::bit_width(ordinals.size()));
    const auto it=std::lower_bound(ordinals.begin(),ordinals.end(),std::tuple{p.read,p.original.entry,0u});
    Need(it!=ordinals.end() && std::get<0>(*it)==p.read && std::get<1>(*it)==p.original.entry,Error::kEntry);
    p.entry=std::get<2>(*it);++out.first_exit[p.entry+1];
  }
  std::sort(out.exits.begin(),out.exits.end(),[&](const auto& a,const auto& b){q.Step();return std::tie(a.entry,a.original)<std::tie(b.entry,b.original);});
  for(std::size_t e=1;e<out.first_exit.size();++e){q.Step();out.first_exit[e]+=out.first_exit[e-1];}
  q.Reserve(out.gates,closes.closes.size());
  for(const auto& close:closes.closes) {
    q.Step();
    if(!close.state_write) {
      // There is no closed-state write. Register guards name the read slot.
      out.gates.push_back({close.protocol,close.read,close.predicate,{},{},close.state_slot});
      continue;
    }
    const auto definition=input.ssa.Write(*close.state_write);Need(definition.has_value(),Error::kActivation);
    const auto* slot=std::get_if<abc::RegisterId>(&input.ssa.Values()[definition->value].slot);
    // State() proved the store; register allocation may place it elsewhere.
    Need(slot!=nullptr,Error::kActivation);
    out.gates.push_back({close.protocol,close.read,close.predicate,close.state_write,*definition,*slot});
  }
  Qualify(out, scan.candidates.size(), relay, closes.closed_gate_selections, closes.closed_gate_arrivals, q);
  // One sparse def-use closure for all payloads. A phi input keeps its real
  // predecessor; no canonical value is equated across dynamic loop executions.
  std::vector<std::uint8_t> seen;
  std::vector<SsaValueId> pending;
  std::vector<ExceptionNodeId> before;
  q.Size(seen,input.ssa.Values().size()); q.Reserve(pending,seen.size());
  q.Size(before,input.flow.instructions.size());
  for(std::uint32_t n=0;n<input.flow.nodes.size();++n) {
    q.Step();const auto& node=input.flow.nodes[n];
    if(node.phase==ExceptionPhase::kBefore)before[node.instruction.value]={n};
  }
  const auto add=[&](SsaValueId value) {
    q.Step();Need(value.value<seen.size(),Error::kPayload);
    if(!seen[value.value]){seen[value.value]=1;pending.push_back(value);}
  };
  const auto seed=[&](const CompletionPayload& payload) {
    if(const auto* value=std::get_if<SsaValueId>(&payload))add(*value);
  };
  for(const auto& e:out.entries){seed(e.original.pending.payload);if(e.original.binding)add(*e.original.binding);}
  for(const auto& e:out.exits){seed(e.original.pending.payload);if(e.binding)add(*e.binding);}
  q.Reserve(out.definitions,seen.size());
  q.Reserve(out.payloads,input.ssa.AllInputs().size()+input.ssa.AllReads().size());
  for(std::size_t i=0;i<pending.size();++i) {
    q.Step();const auto id=pending[i];const auto& value=input.ssa.Values()[id.value];
    CompletionPayloadDefinition definition{id,CompletionDefinitionKind::kEntry,{}};
    if(std::holds_alternative<PhiValue>(value.origin)) {
      definition.kind=CompletionDefinitionKind::kPhi;
      for(const auto& arm:input.ssa.Inputs(id)) {
        q.Step();const auto* edge=std::get_if<SsaEdge>(&arm.edge);
        Need(edge,Error::kPayload);
        out.payloads.push_back(CompletionPayloadPhi{id,arm.value,{{edge->source.value},edge->successor}});
        add(arm.value);
      }
    } else if(const auto* origin=std::get_if<InstructionValue>(&value.origin)) {
      const ExceptionNodeId point{origin->instruction.value};
      Need(point.value<input.flow.nodes.size(),Error::kPayload);
      const auto& node=input.flow.nodes[point.value];definition.point=point;
      definition.kind=node.phase==ExceptionPhase::kCatch?CompletionDefinitionKind::kCatch:CompletionDefinitionKind::kCommit;
      Need(node.phase==ExceptionPhase::kCatch || node.phase==ExceptionPhase::kCommit,Error::kPayload);
      if(const auto* assignment=std::get_if<ScalarAssignment>(&input.flow.instructions[node.instruction.value].operation);
          assignment && std::holds_alternative<ScalarValue>(assignment->expression)) {
        const auto reads=input.ssa.Reads(before[node.instruction.value]);
        Need(reads.size()<=1,Error::kPayload);
        if(!reads.empty()) {
          out.payloads.push_back(CompletionPayloadCopy{id,reads[0].value,point});add(reads[0].value);
        }
      }
    }
    out.definitions.push_back(definition);
  }
  // Keep every original normal exit of return protection separately. In
  // particular call-success/handler -> selection is NOT missing -> bypass.
  std::vector<std::optional<TryId>> protected_by;
  q.Size(protected_by, input.flow.instructions.size());
  for (const auto& r : scan.regions) if (r.role == IteratorRegionRole::kReturnProtection) {
    const auto& range = plan.layout.regions[r.region.value].body;
    for (auto i = range.begin.value; i < range.end.value; ++i) {
      q.Step(); Need(!protected_by[i] || *protected_by[i] == r.region, Error::kProtection);
      protected_by[i] = r.region;
    }
  }
  q.Reserve(out.resumes, graph.edges.size());
  for (std::uint32_t n = 0; n < input.flow.nodes.size(); ++n) {
    q.Step(); const auto& node = input.flow.nodes[n];
    const auto region = protected_by[node.instruction.value]; if (!region) continue;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      q.Step(); const auto& a = node.successors[e];
      if (a.kind == ExceptionArcKind::kException ||
          protected_by[input.flow.nodes[a.target.value].instruction.value] == region) continue;
      Need(out.resumes.size()<out.resumes.capacity(),Error::kResourceLimit);
      out.resumes.push_back({*region, {{n}, e}, a.target, out.contexts[n], out.contexts[a.target.value]});
    }
  }
  const auto bytes = [](const auto& v) { return v.capacity() * sizeof(typename std::decay_t<decltype(v)>::value_type); };
  out.allocated_bytes = bytes(out.protection) + bytes(out.contexts) + bytes(out.entries) +
      bytes(out.range_members) + bytes(out.exits) + bytes(out.resumes) + bytes(out.enclosing_handlers) + bytes(out.members) + bytes(out.definitions) + bytes(out.payloads) + bytes(out.first_exit) + bytes(out.order) + bytes(out.gates) + bytes(out.closed) + bytes(out.qualified) + bytes(out.transitions) + bytes(out.roots) +
      bytes(out.relay_gates) + bytes(out.closed_gate_arrivals);
  out.work = q.Work();
  performance.Measure({}, out.allocated_bytes, out.work);
  return out;
}
std::variant<CompletionPorts, CompletionPortFailure> RunCompletionPorts(
    const abc::MethodBody& b, abc::ProfileId p, const ValueProgram& g,
    const PhasedValueInput& in, const ExceptionPlan& r, const IteratorKeys& k,
    const IteratorProtocolScan& s, const ExceptionControlRegionFailure& f,
    SemanticBudget budget, SourceContract contract, bool verification,
    std::optional<OriginalCloseCompletion>* shared_facts = nullptr) {
  try { return Project(b,p,g,in,r,k,s,f,budget,contract,verification,shared_facts); }
  catch (const CompletionPortFailure& error) { return error; }
  catch (const ControlError error) { return CompletionPortFailure{error == ControlError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit}; }
  catch (const ExceptionControlError) { return CompletionPortFailure{Error::kProtection}; }
  catch (const std::bad_alloc&) { return CompletionPortFailure{Error::kResourceLimit}; }
  catch (const std::length_error&) { return CompletionPortFailure{Error::kResourceLimit}; }
}
}  // namespace
std::variant<CompletionPorts, CompletionPortFailure> DeriveCompletionPorts(
    const abc::MethodBody& b, abc::ProfileId p, const ValueProgram& g,
    const PhasedValueInput& in, const ExceptionPlan& r, const IteratorKeys& k,
    const IteratorProtocolScan& s, const ExceptionControlRegionFailure& f,
    SemanticBudget budget, SourceContract contract) {
  return RunCompletionPorts(b,p,g,in,r,k,s,f,budget,contract,false);
}
namespace {
std::variant<std::uint64_t, CompletionPortFailure> VerifyProjection(const CompletionPorts& supplied,
    const CompletionPorts& expected, SemanticBudget budget) {
  const auto fail = [](Error e) { return CompletionPortFailure{e}; };
  const auto cost = supplied.protection.size() + supplied.contexts.size() + supplied.enclosing_handlers.size() +
      supplied.range_members.size()+supplied.entries.size() + supplied.exits.size() + supplied.resumes.size() + supplied.members.size() + supplied.definitions.size() + supplied.payloads.size()+supplied.first_exit.size()+supplied.order.size()+supplied.gates.size()+supplied.closed.size()+supplied.qualified.size()+supplied.transitions.size()+supplied.roots.size() +
      supplied.relay_gates.size() + supplied.closed_gate_arrivals.size();
  if (cost > budget.work - expected.work) return fail(Error::kWorkLimit);
  if (supplied.method != expected.method || supplied.revision != expected.revision ||
      supplied.cfg_revision != expected.cfg_revision || supplied.activation!=expected.activation) return fail(Error::kInput);
  if (supplied.protection != expected.protection || supplied.contexts != expected.contexts ||
      supplied.enclosing_handlers != expected.enclosing_handlers) return fail(Error::kProtection);
  if (supplied.entries != expected.entries) return fail(Error::kEntry);
  if (supplied.exits != expected.exits) return fail(Error::kPayload);
  if (supplied.definitions != expected.definitions || supplied.payloads != expected.payloads) return fail(Error::kPayload);
  if(supplied.gates!=expected.gates)return fail(Error::kActivation);
  if (supplied.relay_gates != expected.relay_gates ||
      supplied.closed_gate_arrivals != expected.closed_gate_arrivals) return fail(Error::kActivation);
  if(supplied.first_exit!=expected.first_exit || supplied.order!=expected.order || supplied.closed!=expected.closed || supplied.qualified!=expected.qualified || supplied.transitions!=expected.transitions || supplied.roots!=expected.roots)return fail(Error::kOrder);
  if (supplied.ordinary_qualified_count != expected.ordinary_qualified_count) return fail(Error::kOrder);
  if (supplied.resumes != expected.resumes || supplied.members != expected.members || supplied.range_members!=expected.range_members) return fail(Error::kCoverage);
  return expected.work + cost;
}
}  // namespace
std::variant<std::uint64_t, CompletionPortFailure> VerifyCompletionPorts(
    const abc::MethodBody& b, abc::ProfileId p, const ValueProgram& g,
    const PhasedValueInput& in, const ExceptionPlan& r, const IteratorKeys& k,
    const IteratorProtocolScan& s, const CompletionPorts& supplied,
    SemanticBudget budget, SourceContract contract) {
  const ExceptionControlRegionFailure original{ExceptionControlError::kMultipleExits,
      supplied.refused_region, supplied.refused_exits,supplied.activation};
  auto built = RunCompletionPorts(b,p,g,in,r,k,s,original,budget,contract,true);
  if (const auto* error = std::get_if<CompletionPortFailure>(&built)) return *error;
  const auto& expected = std::get<CompletionPorts>(built);
  return VerifyProjection(supplied, expected, budget);
}

VerifiedCompletionPorts::VerifiedCompletionPorts(std::shared_ptr<const CompletionPorts> ports, CloseEntries entries,
    std::vector<OriginalCloseOutcome> outcomes,
    const abc::MethodBody& body, abc::ProfileId profile, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& plan, const IteratorKeys& keys,
    const IteratorProtocolScan& scan, SourceContract contract, std::size_t bytes, std::uint64_t work)
    : ports_(std::move(ports)), entries_(std::move(entries)), outcomes_(std::move(outcomes)),
      body_(body), input_(graph, input, plan), profile_(profile),
      contract_(contract), key_uses_(keys.uses.data()), candidates_(scan.candidates.data()),
      regions_(scan.regions.data()), bytes_(bytes), work_(work) {}
bool VerifiedCompletionPorts::Matches(const CompletionPorts& ports, const abc::MethodBody& body,
    abc::ProfileId profile, const ValueProgram& graph, const PhasedValueInput& input, const ExceptionPlan& plan,
    const IteratorKeys& keys, const IteratorProtocolScan& scan, SourceContract contract) const {
  return ports_.get() == &ports && ports.method == keys.method && ports.method == scan.method &&
      profile_ == profile && contract_ == contract && body_ == VerifiedProtocolRegionOwnership::BodyIdentity(body) &&
      input_ == VerifiedProtocolRegionOwnership::InputIdentity(graph, input, plan) &&
      key_uses_ == keys.uses.data() && candidates_ == scan.candidates.data() && regions_ == scan.regions.data();
}
std::variant<VerifiedCompletionPorts, CompletionPortFailure> VerifiedCompletionPorts::Build(
    const abc::MethodBody& body, abc::ProfileId profile, const ValueProgram& graph,
    const PhasedValueInput& input, const ExceptionPlan& plan, const IteratorKeys& keys,
    const IteratorProtocolScan& scan, const ExceptionControlRegionFailure& refused,
    SemanticBudget budget, SourceContract contract) {
  try {
    std::optional<OriginalCloseCompletion> original;
    auto proposed = RunCompletionPorts(body, profile, graph, input, plan, keys, scan,
        refused, budget, contract, false, &original);
    if (const auto* failure = std::get_if<CompletionPortFailure>(&proposed)) return *failure;
    auto& ports = std::get<CompletionPorts>(proposed);
    const auto verification_budget = SemanticBudget{budget.bytes - ports.allocated_bytes, budget.work - ports.work};
    const ExceptionControlRegionFailure activation{ExceptionControlError::kMultipleExits,
        ports.refused_region, ports.refused_exits, ports.activation};
    const auto checked = [&]() -> std::variant<std::uint64_t, CompletionPortFailure> {
      const auto rebuilt = RunCompletionPorts(body, profile, graph, input, plan, keys, scan,
          activation, verification_budget, contract, true, &original);
      if (const auto* failure = std::get_if<CompletionPortFailure>(&rebuilt)) return *failure;
      return VerifyProjection(ports, std::get<CompletionPorts>(rebuilt), verification_budget);
    }();
    if (const auto* failure = std::get_if<CompletionPortFailure>(&checked)) return *failure;
    const auto work = ports.work + std::get<std::uint64_t>(checked);
    auto retained = ports.allocated_bytes + CloseEntryBytes(original->entries);
    Quota quota({budget.bytes - retained, budget.work - work});
    quota.Admit(CloseCompletionBytes(original->summary));
    std::vector<OriginalCloseOutcome> outcomes;
    quota.Reserve(outcomes, original->summary.regions.size());
    for (auto& region : original->summary.regions) {
      quota.Step();
      Need(region.call && region.outcomes, Error::kCorrespondence);
      const auto& relation = *region.outcomes;
      retained += relation.arrivals.capacity() * sizeof(CompletionArrival) +
          relation.leaving.capacity() * sizeof(CloseOutcomeLeaving) +
          relation.comparisons.capacity() * sizeof(NonThrowingComparison) +
          relation.catch_payloads.capacity() * sizeof(CatchPayloadFact) +
          relation.events.capacity() * sizeof(CloseEventFact);
      outcomes.push_back({region.protocol, region.read, *region.call, std::move(*region.outcomes)});
    }
    retained += outcomes.capacity() * sizeof(OriginalCloseOutcome);
    auto entries = std::move(original->entries);
    original.reset();
    detail::IdfScratch memory{budget.bytes - retained};
    std::size_t bytes = 0;
    auto frozen = std::allocate_shared<const CompletionPorts>(
        detail::PrepaidSharedAllocator<CompletionPorts>{memory, bytes}, std::move(ports));
    return VerifiedCompletionPorts(std::move(frozen), std::move(entries), std::move(outcomes), body, profile,
        graph, input, plan, keys, scan, contract, retained + bytes, work + quota.Work());
  } catch (const CompletionPortFailure& failure) { return failure; }
  catch (const std::bad_alloc&) { return CompletionPortFailure{Error::kResourceLimit}; }
  catch (const std::length_error&) { return CompletionPortFailure{Error::kResourceLimit}; }
}
std::optional<CompletionPortError> CompletionPortLimit(const CompletionPortFailure& failure) {
  return LimitCause(failure);
}
bool CompletionPortOwns(const CompletionPorts& ports,ExceptionNodeId node,IteratorProtocolId protocol) {
  const auto found=std::lower_bound(ports.members.begin(),ports.members.end(),
      CompletionPortMember{node,protocol,{},CloseMemberRole::kScalar},
      [](const auto& a,const auto& b){return a<b;});
  return found!=ports.members.end() && found->node==node && found->protocol==protocol;
}
}  // namespace abcd::source
