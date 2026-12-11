// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_topology.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace abcd::source {
namespace {
using namespace analysis;
struct ControlScope {
  TryId region; CatchPart part;
  auto operator<=>(const ControlScope&) const = default;
};
using Scope = std::optional<ControlScope>;
Scope ScopeOf(std::optional<CatchScope> s) {
  if(s)return ControlScope{s->region,s->part};
  return {};
}
template<class T> void Require(const T& ok, ExceptionControlError error = ExceptionControlError::kStructure) {
  if (!ok) throw error;
}
struct Entry {
  Scope parent;
  ControlId body;
  TryId region;
};
struct EnclosedTopology {
  ExceptionTopology topology;
  std::vector<CatchRegion> regions;
  std::vector<TryId> order;
};
constexpr auto kOrdinaryArms = 2;
using NormalPorts = std::array<std::optional<ControlId>, kOrdinaryArms>;
// The ordinary wrapper algorithm consumes a sealed graph, not the implementation
// edges of its statements. Both builder and verifier rebuild this projection
// from original identities. Close outcome/exception ports remain in mapping.
class Enclosure {
 public:
  Enclosure(ExceptionTopology base, const ExceptionPlan& plan,
      const ValueProgram& graph, std::span<const CloseIterationBoundary> iterations,
      std::vector<std::optional<ControlId>> protected_entries, ControlQuota& quota)
      : topology_(std::move(base)), plan_(plan), graph_(graph), iterations_(iterations),
        protected_entries_(std::move(protected_entries)), q_(quota) {}
  EnclosedTopology Build() {
    const auto count = topology_.blocks.size(), regions = plan_.regions.size();
    Require(count < UINT32_MAX && regions < UINT32_MAX-count && topology_.edges.size()<UINT32_MAX,
        ExceptionControlError::kResourceLimit);
    // Sparse summary admission bounds nested propagation as well as storage.
    // This is a resource arena limit, never a successful semantic truncation.
    constexpr std::size_t kCompletionSlotsPerInput = 8;
    Require(count+regions<=UINT32_MAX-topology_.edges.size(),ExceptionControlError::kResourceLimit);
    const auto input_size=count+regions+topology_.edges.size();
    Require(input_size<=SIZE_MAX/kCompletionSlotsPerInput,ExceptionControlError::kResourceLimit);
    max_ports_=input_size*kCompletionSlotsPerInput;
    q_.Size(scopes_, count); q_.Size(parents_, regions); q_.Size(wrappers_, regions);
    q_.Size(phase_, graph_.blocks.size());
    q_.Size(exits_, regions); q_.Size(topology_.ports, regions);q_.Size(normal_ports_,regions);
    q_.Size(entries_, regions);
    std::vector<std::uint8_t> retained;q_.Size(retained,regions);
    for(std::uint32_t r=0;r<regions;++r){q_.Work();retained[r]=Ordinary({r});}
    auto projected_scopes=ProjectExceptionScopes(graph_,plan_,retained,q_);
    std::size_t entry_count = 0;
    for (const auto r : plan_.layout.source_order) {
      q_.Work();
      const auto p = plan_.layout.regions[r.value].parent;
      parents_[r.value] = p ? Resolve(ScopeOf(p)) : Scope{};
    }
    for (std::uint32_t n=0;n<count;++n) {
      q_.Work();
      if (const auto* phase=std::get_if<PhaseControlUnit>(&topology_.mapping.units[n])) {
        phase_[phase->block.value]=ControlId{n};
        scopes_[n]=ScopeOf(projected_scopes[phase->block.value]);
      }
    }
    // Catch bindings have their own arm, even if a child try starts at the
    // same instruction. Resolve only through retained ordinary enclosures.
    for (const auto r : plan_.layout.source_order) {
      q_.Work();const auto& region=plan_.regions[r.value];
      if (region.binding && phase_[region.binding->block.value])
        scopes_[phase_[region.binding->block.value]->value]=Resolve(ControlScope{r,CatchPart::kHandler});
    }
    // Borrow projected scopes through the index used for original close
    // entries; the original phase already owns its input identity.
    std::vector<std::optional<WorkBlockId>> input_phase;
    std::size_t raw_count=0;
    for (const auto& p:graph_.phases){q_.Work();raw_count=std::max(raw_count,std::size_t(p.input.value)+1);}
    q_.Size(input_phase,raw_count);
    for (std::uint32_t b=0;b<graph_.phases.size();++b) {
      q_.Work();input_phase[graph_.phases[b].input.value]=WorkBlockId{b};
    }
    for (std::uint32_t n=0;n<count;++n)if(auto* close=std::get_if<ProtocolCloseUnit>(&topology_.mapping.units[n])) {
      q_.Work();Require(close->entry.source.value<input_phase.size() && input_phase[close->entry.source.value]);
      scopes_[n]=ScopeOf(projected_scopes[input_phase[close->entry.source.value]->value]);
      if (topology_.blocks[n].completion != ControlCompletion::kAfterClose) continue;
      Require(close->protocol.value < iterations_.size());
      const auto header = iterations_[close->protocol.value].loop_header;
      if (!header) {
        const auto& block = topology_.blocks[n];
        Require(block.arc_count == 1 && close->pending.kind == PendingCompletionKind::kBreak);
        const auto target = topology_.edges[block.first_arc.value].target;
        Require(scopes_[n] && scopes_[n] == scopes_[target.value],
            ExceptionControlError::kCrossEntry);
        // There is no loop boundary to assign. Keep the physical continuation
        // in its original arm so the finalizer proof can verify the pending return.
        close->continuation = CloseContinuationPlacement::kRequiresFinalizer;
        topology_.blocks[n].completion = ControlCompletion::kOrdinary;
        continue;
      }
      if (header->value >= input_phase.size() || !input_phase[header->value]) continue;
      const auto projected = phase_[input_phase[header->value]->value];
      if (!projected) continue;
      // This projection already owns the exact original phase mapping.
      // Retain only the protocol anchor needed after these indexes expire.
      if (topology_.close_headers.empty()) q_.Size(topology_.close_headers, iterations_.size());
      topology_.close_headers[close->protocol.value] = ControlNodeId{projected->value};
    }
    next_=static_cast<std::uint32_t>(count);
    for (const auto r:plan_.layout.source_order) {
      q_.Work();if(!Ordinary(r))continue;
      wrappers_[r.value]=ControlId{next_++};
      const auto body=Body(r);
      Require(body && plan_.regions[r.value].binding);
      entries_[entry_count++]={parents_[r.value],*body,r};
    }
    entries_.resize(entry_count);
    std::sort(entries_.begin(),entries_.end(),[&](const auto& a,const auto& b){q_.Work();return std::tie(a.parent,a.body)<std::tie(b.parent,b.body);});
    for(std::size_t i=1;i<entries_.size();++i){q_.Work();Require(entries_[i-1].parent!=entries_[i].parent || entries_[i-1].body!=entries_[i].body,ExceptionControlError::kCrossEntry);}
    Index();
    for(const auto& edge:topology_.edges) {
      q_.Work();const auto owner=scopes_[edge.source.value];
      if(owner && Leaves(*owner,{edge.target.value}))Exit(owner->region,{edge.target.value});
    }
    for(auto i=plan_.layout.source_order.size();i!=0;--i) {
      q_.Work();const auto r=plan_.layout.source_order[i-1];if(!Ordinary(r))continue;
      auto& exits=exits_[r.value];
      std::sort(exits.begin(),exits.end(),[&](auto a,auto b){q_.Work();return a<b;});
      exits.erase(std::unique(exits.begin(),exits.end()),exits.end());
      if(const auto p=parents_[r.value])for(auto e:exits){q_.Work();if(Leaves(*p,e))Exit(p->region,e);}
    }
    std::size_t capacity=next_;
    for(std::size_t r=0;r<exits_.size();++r) {
      q_.Work();
      auto& ports=normal_ports_[r];
      constexpr auto parts=std::tuple_size_v<NormalPorts>;
      Require(exits_[r].size()<=(UINT32_MAX-capacity)/parts,ExceptionControlError::kResourceLimit);
      capacity+=parts*exits_[r].size();
      q_.Size(ports,exits_[r].size());
    }
    // The owner keeps every original node and arc ID. Allocate only room for
    // new wrappers and their bounded exits, before taking any row references.
    Extend(topology_.blocks,capacity);Extend(topology_.mapping.units,capacity);Extend(topology_.owners,capacity);
    const auto original_roots=topology_.entries.size();
    Require(original_roots);
    const auto entry=topology_.entries.front();
    Require(entries_.size()<=(UINT32_MAX-original_roots)/kOrdinaryArms,ExceptionControlError::kResourceLimit);
    Extend(topology_.entries,original_roots+kOrdinaryArms*entries_.size());
    for(std::size_t i=0;i<original_roots;++i) {
      q_.Work();const auto root=topology_.entries[i];topology_.entries[i]=Target(root,scopes_[root.value]);
    }
    // The file entry enters a wrapper if the try starts at the first phase.
    topology_.entries[0]=Target(entry,{});
    auto roots=original_roots;
    // BuildProtocolTopology assigned each node's dense arc range and each
    // source ordinal. Enclosure changes only targets, including when two
    // distinct original edges use the same completion port.
    for(std::uint32_t n=0;n<count;++n) {
      q_.Work();topology_.owners[n]=scopes_[n]?std::optional{scopes_[n]->region}:std::nullopt;
      const auto& block=topology_.blocks[n];
      for(std::size_t a=0;a<block.arc_count;++a) {
        q_.Work();const auto index=block.first_arc.value+a;auto& edge=topology_.edges[index];
        const auto origin=topology_.mapping.arcs[index].edge;
        std::optional<TryExitSource> source;
        if(origin)source=*origin;
        else if(const auto* close=std::get_if<ProtocolCloseUnit>(&topology_.mapping.units[n])) {
          // A synthetic continuation is the completion of this ORIGINAL
          // entry-qualified native exit, not an implementation close edge.
          const auto phase=input_phase[close->entry.source.value];Require(phase);
          const auto& block=graph_.blocks[phase->value];
          for(std::uint32_t e=0;e<block.edge_count;++e){q_.Work();const EdgeId id{block.first_edge.value+e};if(graph_.edges[id.value].successor==close->entry.successor){Require(!source);source=id;}}
          Require(source);
        }
        edge.target={Target({edge.target.value},scopes_[n],source).value};
      }
    }
    for(const auto r:plan_.layout.source_order) {
      q_.Work();if(!Ordinary(r))continue;
      const auto wrapper=*wrappers_[r.value];const auto& region=plan_.regions[r.value];
      const auto entry=*Body(r);
      const auto body=Target(entry,ControlScope{r,CatchPart::kProtected});
      const auto handler=phase_[region.binding->block.value];Require(handler);
      const auto* original=std::get_if<PhaseControlUnit>(&topology_.mapping.units[entry.value]);Require(original);
      topology_.mapping.units[wrapper.value]=TryControlUnit{r};
      topology_.mapping.regions[r.value]=TryControlRegion{wrapper,body,*handler,original->block,{}};
      topology_.owners[wrapper.value]=parents_[r.value]?std::optional{parents_[r.value]->region}:std::nullopt;
      q_.Size(topology_.ports[r.value],exits_[r.value].size());
      for(std::size_t i=0;i<exits_[r.value].size();++i) {
        q_.Work();const auto e=exits_[r.value][i];const auto& unit=topology_.mapping.units[e.value];
        const auto* phase=std::get_if<PhaseControlUnit>(&unit);Require(phase);
        topology_.ports[r.value][i]={phase->block,{Target(e,parents_[r.value],r).value}};
      }
      // Loop/try composition sorts and indexes ports by ORIGINAL phase target.
      std::sort(topology_.ports[r.value].begin(),topology_.ports[r.value].end(),[&](const auto& a,const auto& b){q_.Work();return a.target<b.target;});
      topology_.entries[roots++]=body;topology_.entries[roots++]=*handler;
    }
    for(std::size_t n=count;n<next_;++n){q_.Work();topology_.blocks[n].first_arc={static_cast<std::uint32_t>(topology_.edges.size())};}
    topology_.blocks.resize(next_);topology_.mapping.units.resize(next_);topology_.owners.resize(next_);
    std::vector<bool> seen;q_.Size(seen,next_);std::size_t unique=0;
    for(std::size_t i=0;i<roots;++i){q_.Work();const auto r=topology_.entries[i];Require(r.value<seen.size());if(!seen[r.value]){seen[r.value]=true;topology_.entries[unique++]=r;}}
    topology_.entries.resize(unique);
    // The shared ordinary try/loop composer receives a lexical layout with
    // only retained ordinary wrappers. Their exits use the same lexical
    // transfer proof as ordinary tries without an iterator. Parent links
    // skip certified protocol dispatch, whose outcomes remain in the mapping.
    std::vector<CatchRegion> regions_layout;
    std::vector<TryId> order;
    q_.Size(regions_layout,plan_.layout.regions.size());
    q_.Size(order,entries_.size());
    std::copy(plan_.layout.regions.begin(),plan_.layout.regions.end(),regions_layout.begin());
    std::size_t rcount=0;
    for(const auto r:plan_.layout.source_order){q_.Work();if(Ordinary(r)){order[rcount++]=r;if(parents_[r.value])regions_layout[r.value].parent=CatchScope{parents_[r.value]->region,parents_[r.value]->part};else regions_layout[r.value].parent.reset();}}
    return {std::move(topology_), std::move(regions_layout), std::move(order)};
  }
 private:
  template<class T>
  void Extend(std::vector<T>& rows,std::size_t count) {
    if(count>rows.capacity()) {
      // The input was admitted already. Its old allocation overlaps reserve.
      q_.Admit(count,sizeof(T));
      q_.Work(rows.size());
      rows.reserve(count);
      q_.Admit(rows.capacity()-count,sizeof(T));
    }
    if(count>rows.size())q_.Work(count-rows.size());
    rows.resize(count);
  }
  bool Ordinary(TryId r) const {return topology_.mapping.region_roles[r.value]==ExceptionRegionRole::kOrdinaryTry;}
  std::optional<ControlId> Body(TryId region) const {
    const auto original = phase_[plan_.regions[region.value].body.value];
    if (original || protected_entries_.empty()) return original;
    return protected_entries_[region.value];
  }
  Scope Resolve(Scope scope) const {
    if(!scope || Ordinary(scope->region))return scope;
    return parents_[scope->region.value];
  }
  void Index() {
    q_.Size(begin_,plan_.regions.size());q_.Size(end_,plan_.regions.size());
    struct Visit{TryId region;bool leave;};
    std::vector<Visit> stack;std::vector<std::optional<TryId>> heads,siblings;
    q_.Size(stack,2*entries_.size());q_.Size(heads,plan_.regions.size()+1);q_.Size(siblings,plan_.regions.size());
    for(const auto& e:entries_){q_.Work();const auto p=e.parent?e.parent->region.value:plan_.regions.size();siblings[e.region.value]=heads[p];heads[p]=e.region;}
    std::size_t size=0,stamp=0;
    for(auto r=heads.back();r;r=siblings[r->value])stack[size++]={*r,false};
    while(size){q_.Work();const auto v=stack[--size];if(v.leave){end_[v.region.value]=stamp;continue;}begin_[v.region.value]=stamp++;stack[size++]={v.region,true};for(auto r=heads[v.region.value];r;r=siblings[r->value])stack[size++]={*r,false};}
  }
  bool Leaves(ControlScope scope,ControlId target) const {
    const auto owner=scopes_[target.value];
    const bool inside=owner && begin_[scope.region.value]<=begin_[owner->region.value] && begin_[owner->region.value]<end_[scope.region.value];
    return !inside || (scope.part==CatchPart::kHandler && Body(scope.region)==target);
  }
  void Exit(TryId r,ControlId target) {
    Require(port_count_<max_ports_,ExceptionControlError::kResourceLimit);++port_count_;
    auto& exits=exits_[r.value];
    if(exits.size()==exits.capacity()){const auto n=exits.empty()?1:exits.size()*2;q_.Admit(n,sizeof(ControlId));exits.reserve(n);}
    exits.push_back(target);
  }
  ControlId Target(ControlId node,Scope scope,std::optional<TryExitSource> source={}) {
    if(scopes_[node.value]==scope)return node;
    const auto e=std::lower_bound(entries_.begin(),entries_.end(),std::pair{scope,node},[&](const auto& a,const auto& b){q_.Work();return std::pair{a.parent,a.body}<b;});
    if(e!=entries_.end() && e->parent==scope && e->body==node)return *wrappers_[e->region.value];
    Require(source && scope && Leaves(*scope,node),ExceptionControlError::kCrossEntry);
    const auto* phase=std::get_if<PhaseControlUnit>(&topology_.mapping.units[node.value]);Require(phase);
    const auto& exits=exits_[scope->region.value];
    const auto at=std::lower_bound(exits.begin(),exits.end(),node,[&](auto a,auto b){q_.Work();return a<b;});
    Require(at!=exits.end() && *at==node);
    auto& port=normal_ports_[scope->region.value][at-exits.begin()][scope->part==CatchPart::kProtected?0:1];
    if(port)return *port;
    Require(next_<topology_.mapping.units.size(),ExceptionControlError::kResourceLimit);
    // One completion-keyed normal port, with EVERY incoming original arc
    // retained above. Edge-specific terminal copies would spuriously give
    // the native loop two different exits (exhaustion versus native break).
    // TryId denotes the region summary, not a fabricated original edge.
    const ControlId id{next_++};port=id;
    topology_.mapping.units[id.value]=TryExitUnit{scope->region,scope->part,scope->region,phase->block};topology_.owners[id.value]=scope->region;return id;
  }
  ExceptionTopology topology_;const ExceptionPlan& plan_;const ValueProgram& graph_;
  std::span<const CloseIterationBoundary> iterations_;
  std::vector<std::optional<ControlId>> protected_entries_;
  ControlQuota& q_;
  std::vector<Scope> scopes_,parents_;
  std::vector<std::optional<ControlId>> wrappers_,phase_;
  std::vector<std::vector<ControlId>> exits_;
  std::vector<std::vector<NormalPorts>> normal_ports_;
  std::vector<Entry> entries_;
  std::vector<std::size_t> begin_,end_;
  std::size_t port_count_=0,max_ports_=0;
  std::uint32_t next_=0;
};
}
ExceptionTopology ComposeOrdinaryEnclosures(ExceptionTopology base, const ExceptionPlan& plan,
    const ValueProgram& graph, std::span<const CloseIterationBoundary> iterations,
    ControlQuota& quota, std::size_t* peak_bytes, const CompletionPorts* completion_ports,
    const ProtocolForwarding& forwarding, std::vector<std::optional<ControlId>> protected_entries) {
  const auto grant = quota.Remaining();
  ControlQuota wrapping(grant);
  wrapping.Admit(ControlTopologyBytes(base, wrapping), 1);
  wrapping.Admit(protected_entries.capacity(), sizeof(std::optional<ControlId>));
  wrapping.Admit(1, sizeof(Enclosure));
  auto enclosed = Enclosure(std::move(base), plan, graph, iterations, std::move(protected_entries), wrapping).Build();
  // Superseded growth buffers and wrapping indexes die before loop discovery.
  // The same topology and the new lexical layout remain charged together.
  ControlQuota composition({grant.bytes, wrapping.RemainingWork()});
  composition.Admit(ControlTopologyBytes(enclosed.topology, composition), 1);
  composition.Admit(enclosed.regions.capacity(), sizeof(CatchRegion));
  composition.Admit(enclosed.order.capacity(), sizeof(TryId));
  const auto before_loops = composition.Remaining();
  std::size_t loop_peak = 0;
  ComposeExceptionLoops(enclosed.topology, {enclosed.order, enclosed.regions, completion_ports, &forwarding}, graph, composition,
      TryExitMode::kLexical, peak_bytes ? &loop_peak : nullptr);
  if (peak_bytes) *peak_bytes = std::max(grant.bytes - wrapping.Remaining().bytes,
      grant.bytes - before_loops.bytes + loop_peak);
  quota.Work(grant.work - composition.RemainingWork());
  quota.Admit(ControlTopologyBytes(enclosed.topology, quota), 1);
  return std::move(enclosed.topology);
}
}  // namespace abcd::source
