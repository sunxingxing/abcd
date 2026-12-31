// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "close_completion.h"
#include "close_flow_index.h"
#include "flow_cycles.h"
#include "protocol_performance.h"
#include "close_boundary.h"
#include "close_loop_body.h"
#include "exception_forwarding.h"
#include "completion_ports.h"

#include "../analysis/completion_relation_inputs.h"
#include "../analysis/value_phi.h"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace abcd::source {
using namespace analysis;
bool CloseReturnRoots::Stable(const RegisterValue& root) {
  const auto& origin = root.origin;
  if (std::holds_alternative<MethodEntry>(origin)) return true;
  const auto* phi = std::get_if<PhiValue>(&origin);
  if (!phi) return false;
  return Acyclic(phi->block.value);
}
bool CloseReturnRoots::StableAt(ValueId root, ExceptionNodeId entry,
    const DominatorTree& dom) {
  if (root.value >= values_.size()) return false;
  if (Stable(values_[root.value])) return true;
  const auto* write = std::get_if<InstructionValue>(&values_[root.value].origin);
  if (!write || write->instruction.value >= flow_.nodes.size() ||
      flow_.nodes[write->instruction.value].phase != ExceptionPhase::kCommit ||
      entry.value >= dom.nodes.size() || !dom.Dominates({write->instruction.value}, {entry.value}) ||
      !Acyclic(entry.value)) return false;
  if (Acyclic(write->instruction.value)) return true;
  // The definition dominates this one-shot entry, so it cannot run again
  // after entry. A copy from an older evaluation would have to cross a
  // backedge in the same identity class, through a loop-carried SSA phi.
  // Index such merges only on the first return with a cyclic producer.
  if (carried_.empty()) {
    if (!ids_ || ids_->canonical.size() != values_.size()) return false;
    carried_.resize(values_.size());
    for (std::size_t i = 0; i < values_.size(); ++i) {
      const auto* phi = std::get_if<PhiValue>(&values_[i].origin);
      if (phi && !Acyclic(phi->block.value)) carried_[ids_->canonical[i].value] = true;
    }
  }
  return !carried_[root.value];
}
bool CloseReturnRoots::Acyclic(std::uint32_t node) {
  // Use every edge of the original exceptional SSA flow. A loop elsewhere
  // can carry a copy without re-evaluating the definition.
  if (!cyclic_) {
    auto cycles = AnalyzeFlowCycles(flow_);
    if (const auto* error = std::get_if<TreeStructureError>(&cycles))
      throw CloseCompletionFailure{*error == TreeStructureError::kResourceLimit ?
          CloseCompletionError::kResourceLimit : CloseCompletionError::kInput};
    cyclic_ = std::move(std::get<FlowCycles>(cycles).cyclic);
  }
  return node < cyclic_->size() && !(*cyclic_)[node];
}
namespace {
struct Checks {
  std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
  void Require(bool b,CloseCompletionError kind=CloseCompletionError::kCorrespondence) {
    if(!b)throw CloseCompletionFailure{kind};
  }
  template<class T> void Reserve(std::vector<T>& v,std::size_t count) {
    Require(count<=UINT32_MAX,CloseCompletionError::kResourceLimit);
    v.reserve(count);
  }
};
CloseCompletionFailure EntryFailure(const CloseEntryFailure& entry) {
  const auto kind = entry.kind == CloseEntryError::kResourceLimit ? CloseCompletionError::kResourceLimit :
      entry.kind == CloseEntryError::kWorkLimit ? CloseCompletionError::kWorkLimit : CloseCompletionError::kCompletion;
  return CloseCompletionFailure{kind, entry.protocol, entry.read, {}, entry.node, {}, entry};
}
class Proof {
 public:
  Proof(const abc::MethodBody& body,abc::ProfileId profile,const ValueProgram& g,const PhasedControlInput& in,
      const ExceptionPlan& plan,const IteratorKeys& keys,const IteratorProtocolScan& scan,bool verify,SourceContract contract,const CompletionPorts* ports,CompletionReplay replay,
      const CloseEntries* original_entries, std::span<const OriginalCloseOutcome> original_outcomes,
      CloseFlowIndex* index):body_(body),profile_(profile),g_(g),in_(in),plan_(plan),keys_(keys),scan_(scan),
      before_(&q_.memory),commit_(&q_.memory),op_(&q_.memory),calls_(&q_.memory),
      pred_offsets_(&q_.memory),preds_(&q_.memory),marks_(&q_.memory),body_ports_(&q_.memory),body_members_(&q_.memory),body_member_nodes_(&q_.memory),verify_(verify),contract_(contract),ports_(ports),replay_(ports?CompletionReplay::kAllProtocols:replay),
      original_outcomes_(original_outcomes) {
    const auto n=std::uint64_t(in.flow.nodes.size())+g.uses.size()+g.values.size()+scan.regions.size()+1;
    q_.Require(n<=UINT32_MAX,CloseCompletionError::kResourceLimit);
    if (original_entries) {
      entries_ = original_entries;
    } else {
      auto derived = verify_ ? DeriveCheckedCloseEntries(body, profile, g, in, plan, keys, scan, replay_) :
          DeriveCloseEntries(body, profile, g, in, plan, keys, scan, replay_);
      if(const auto* f=std::get_if<CloseEntryFailure>(&derived))Fail(*f);
      owned_entries_=std::get<CloseEntries>(std::move(derived));

      entries_ = &owned_entries_;
    }
    q_.Require(original_outcomes_.empty() || original_outcomes_.size() == entries_->closes.size());
    if (index) {
      ids_ = std::move(index->identities);
      before_ = std::move(index->before);
      commit_ = std::move(index->commit);
      pred_offsets_ = std::move(index->offsets);
      preds_ = std::move(index->incoming);
    } else {
      auto ids=AnalyzeValueIdentities(g);
      if(const auto* f=std::get_if<ValueSimplifyError>(&ids))
        q_.Require(false,*f==ValueSimplifyError::kResourceLimit?CloseCompletionError::kResourceLimit:
            *f==ValueSimplifyError::kWorkLimit?CloseCompletionError::kWorkLimit:CloseCompletionError::kInput);
      ids_=std::get<ValueIdentities>(std::move(ids));
      IndexFlow();
    }
    if (ports_) {
      auto forwarding=AnalyzeExceptionForwarding(g_,ids_.canonical);
      if(const auto* error=std::get_if<ForInFailure>(&forwarding))
        q_.Require(false,error->kind==ForInError::kWorkLimit?CloseCompletionError::kWorkLimit:
            error->kind==ForInError::kResourceLimit?CloseCompletionError::kResourceLimit:CloseCompletionError::kInput);
      forwarding_.emplace(std::get<ExceptionForwarding>(std::move(forwarding)));
    }
    IndexOperations();
    BodyDominance(index);
  }
  CloseCompletionSummary Run(CloseFrameArrivals* frame_arrivals = nullptr) {
    CloseCompletionSummary out{keys_.method,g_.revision,g_.cfg_revision};out.replay=replay_;
    std::size_t count=0;for(const auto& c:entries_->closes){count+=c.entries.size();}
    q_.Reserve(out.entries,count);q_.Reserve(out.regions,entries_->closes.size());
    // Close semantics first, body boundaries second. Every inline copy must
    // have complete guard/reference/priority/event evidence before it can be
    // treated as a protocol boundary by another copy's body-wrapper proof.
    std::pmr::vector<CloseObligationResult> references(&q_.memory);
    std::pmr::vector<LandingExit> landing_exits(&q_.memory);
    std::optional<CompletionRelationInputs> outcome_inputs;
    for (std::size_t i = 0; i < entries_->closes.size(); ++i) {
      const auto& c = entries_->closes[i];
      auto region=Members(c);
      auto reference=Reference(c,region);
      if (reference.state == CloseProofState::kVerified) {
        if (original_outcomes_.empty()) Outcomes(c, region, outcome_inputs);
        else CopyOutcomes(original_outcomes_[i], region);
        RefineMembers(region);
      }
      references.push_back(reference);out.regions.push_back(std::move(region));
    }
    if (outcome_inputs && !frame_arrivals) {
      outcome_inputs.reset();
    }
    for(std::size_t r=0;r<entries_->closes.size();++r) {
      const auto& c=entries_->closes[r];const auto& region=out.regions[r];
      bool valid=references[r].state==CloseProofState::kVerified && region.outcomes.has_value();
      for(std::uint32_t i=0;i<c.entries.size();++i){valid&=Priority(c,i,region).state==CloseProofState::kVerified;}
      for(const auto& member:region.members){valid&=member.role!=CloseMemberRole::kUnproved;}
      if(!valid)continue;
      // Flat replay has no qualified transition table. Index exceptional
      // outcomes by the original entering edge, never by handler proximity.
      if (!ports_) for (const auto& leaving : region.outcomes->leaving) {
        const auto* edge = std::get_if<CompletionEdge>(&leaving.exit);
        if (!edge) continue;
        const auto& arc = Node(edge->source).successors[edge->successor];
        if (arc.kind == ExceptionArcKind::kException)
          catch_exits_.push_back({{c.protocol, c.entries[leaving.entry].entry.edge}, arc.target});
      }
      for(const auto& entry:c.entries){body_ports_.push_back({c.protocol,entry.entry.edge});}
      for(const auto& member:region.members){body_members_.push_back({c.protocol,member.node});}
      if (replay_ == CompletionReplay::kAllProtocols)
        AddLandingExits(c, *region.outcomes, landing_exits);
    }
    Sort(body_ports_);Sort(body_members_);Sort(catch_exits_);
    body_ports_.erase(std::unique(body_ports_.begin(),body_ports_.end()),body_ports_.end());
    body_members_.erase(std::unique(body_members_.begin(),body_members_.end()),body_members_.end());
    for(const auto& member:body_members_){body_member_nodes_.push_back(member.node);}
    Sort(body_member_nodes_);
    body_member_nodes_.erase(std::unique(body_member_nodes_.begin(),body_member_nodes_.end()),body_member_nodes_.end());
    const auto closed_landings = ClosedLandings(landing_exits);
    std::pmr::vector<CloseObligationResult> ownerships(&q_.memory);ownerships.reserve(entries_->closes.size());
    for(std::size_t r=0;r<entries_->closes.size();++r){
      ownerships.push_back(Ownership(entries_->closes[r],out.regions[r],closed_landings));
    }
    ReconcileForwarding(out.regions);
    // True nesting, not acquisition count: a protocol is nested when its
    // acquisition lies in another protocol's independently derived loop body.
    // Sequential loops verify separately; nested CURRENT-completion chaining
    // is not certified, so nested protocols keep the obligation missing.
    std::pmr::vector<std::uint8_t> nested(scan_.candidates.size(),0,&q_.memory);
    if(scan_.candidates.size()>1) {
      std::pmr::vector<std::pair<ExceptionNodeId,std::uint32_t>> acquisitions(&q_.memory);acquisitions.reserve(scan_.candidates.size());
      for(std::uint32_t p=0;p<scan_.candidates.size();++p){acquisitions.push_back({scan_.candidates[p].acquisition.before,p});}
      Sort(acquisitions);
      bool derived=true;
      for(std::size_t r=0;r<entries_->closes.size();++r) {
        const auto& region=out.regions[r];const auto owner=entries_->closes[r].protocol.value;
        if(!region.boundary){derived=false;continue;}
        bool body=false;
        for(const auto& range:region.boundary->protected_ranges) {
          if(range.role!=ProtectedRangeRole::kLoopBody)continue;body=true;
          for(const auto node:range.ordinary) {
            auto it=std::lower_bound(acquisitions.begin(),acquisitions.end(),std::pair{node,0u});
            for (; it != acquisitions.end() && it->first == node; ++it) {
              if (it->second == owner) continue;
              nested[it->second] = nested[owner] = 1;
              out.has_nested_acquisition |= ownerships[r].state == CloseProofState::kVerified;
            }
          }
        }
        derived&=body;
      }
      if(!derived)std::fill(nested.begin(),nested.end(),1);
    }
    for(std::size_t r=0;r<entries_->closes.size();++r) {
      const auto& c=entries_->closes[r];auto& region=out.regions[r];
      const auto& ownership=ownerships[r];
      for(std::uint32_t i=0;i<c.entries.size();++i) {
        CloseCompletionEntry e{c.protocol,c.read,c.entries[i].entry.edge,c.entries[i].entry.pending};
        e.retained_continuation=c.entries[i].retained_continuation;
        At(e,CloseObligation::kGuard)={CloseProofState::kVerified,{}};
        At(e,CloseObligation::kReference)=references[r];
        At(e,CloseObligation::kPriority)=Priority(c,i,region);
        At(e,CloseObligation::kOwnership)=ownership;
        if(!nested[c.protocol.value] || (ports_ && ownership.state==CloseProofState::kVerified))At(e,CloseObligation::kNested)={CloseProofState::kVerified,{}};
        else At(e,CloseObligation::kNested)=Missing(c,CloseCompletionError::kNested,{},i);
        out.entries.push_back(std::move(e));
      }
    }
    if (entries_ == &owned_entries_) {
      out.iterations = std::move(owned_entries_.iterations);
      out.mixed_advances = std::move(owned_entries_.mixed_advances);
    } else {
      q_.Reserve(out.iterations, entries_->iterations.size());
      q_.Reserve(out.mixed_advances, entries_->mixed_advances.size());
      out.iterations.assign(entries_->iterations.begin(), entries_->iterations.end());
      out.mixed_advances.assign(entries_->mixed_advances.begin(), entries_->mixed_advances.end());
    }
    if (frame_arrivals) FrameArrivals(*frame_arrivals, out, outcome_inputs);
    return out;
  }
 private:
  void FrameArrivals(CloseFrameArrivals& query, const CloseCompletionSummary& summary,
      const std::optional<CompletionRelationInputs>& inputs) {
    struct Arrival {
      CompletionEdge edge;
      std::optional<FrameCloseArrivalKind> kind;
    };
    auto selected = query.frames.Before(query.join);
    if (!selected) return;
    const auto incoming = query.frames.Inputs(*selected);
    std::pmr::vector<Arrival> arrivals(&q_.memory);
    arrivals.reserve(incoming.size());
    for (const auto& input : incoming) {
      if (const auto* edge = std::get_if<EnvironmentFrameEdge>(&input.edge);
          edge && edge->kind == ExceptionArcKind::kException &&
          in_.flow.nodes[edge->source.value].successors[edge->ordinal].target == query.join)
        arrivals.push_back({{edge->source, edge->ordinal}, {}});
    }
    if (arrivals.empty()) return;
    std::sort(arrivals.begin(), arrivals.end(), [&](auto a, auto b) { return a.edge < b.edge; });
    std::pmr::vector<Arrival> other(&q_.memory);
    const auto classify = [&](CompletionEdge edge, FrameCloseArrivalKind kind) {
      const auto& source = in_.flow.nodes[edge.source.value];
      const auto& arc = source.successors[edge.successor];
      if (arc.target != query.join) {
        if (arc.kind != ExceptionArcKind::kException || !query.frames.After(edge.source) ||
            in_.flow.nodes[arc.target.value].phase != ExceptionPhase::kCatch) return true;
        const auto frame = query.frames.Before(arc.target);
        if (!frame) return true;
        const auto* phi = std::get_if<EnvironmentFramePhi>(&query.frames.Definition(*frame));
        if (phi && phi->phase == arc.target && query.frames.Inputs(*frame).size() > 1)
          other.push_back({edge, kind});
        return true;
      }
      const auto found = std::lower_bound(arrivals.begin(), arrivals.end(), edge,
          [&](const auto& a, auto b) { return a.edge < b; });
      if (found == arrivals.end() || found->edge != edge) return true;
      if (found->kind && *found->kind != kind) return false;
      found->kind = kind;
      return true;
    };
    for (const auto& region : summary.regions) {
      if (!region.outcomes || !region.boundary || region.boundary->entry_coverage != CloseProofState::kVerified) continue;
      for (const auto& member : region.members) {
        if (member.role != CloseMemberRole::kComparison) continue;
        const auto& node = in_.flow.nodes[member.node.value];
        for (std::uint8_t e = 0; e < node.successor_count; ++e)
          if (node.successors[e].kind == ExceptionArcKind::kException &&
              !classify({member.node, e}, FrameCloseArrivalKind::kNonThrowingComparison)) return;
      }
      for (const auto& port : region.boundary->ports) {
        if (port.pending.kind != PendingCompletionKind::kThrow || port.outcome.gap != CloseOutcomeGap::kNone) continue;
        const auto kind = port.outcome.kind;
        if (kind != CloseOutcomeKind::kGetterThrow && kind != CloseOutcomeKind::kCallThrow &&
            kind != CloseOutcomeKind::kPrimitiveResult) continue;
        if (const auto* edge = std::get_if<CompletionEdge>(&port.exit);
            edge && !classify(*edge, FrameCloseArrivalKind::kCloseFailure)) return;
      }
    }
    const auto count = std::ranges::count_if(arrivals, [&](const auto& arrival) { return arrival.kind.has_value(); });
    auto& result = query.arrivals;
    q_.Reserve(result, count);
    const auto append = [&](auto& target, const auto& arrival) {
      if (!arrival.kind) return;
      const auto& site = in_.flow.instructions[in_.flow.nodes[arrival.edge.source.value].instruction.value];
      target.push_back({site.origin.value_or(site.pc), *arrival.kind, arrival.edge.source, arrival.edge.successor});
    };
    for (const auto& arrival : arrivals) append(result, arrival);
    // Keep the primary result even if another handler has conflicting roles.
    std::sort(other.begin(), other.end(), [&](auto a, auto b) { return a.edge < b.edge; });
    const auto distinct = std::unique(other.begin(), other.end(), [&](auto a, auto b) {
      return a.edge == b.edge && a.kind == b.kind;
    });
    other.erase(distinct, other.end());
    const auto conflict = std::adjacent_find(other.begin(), other.end(), [&](auto a, auto b) {
      return a.edge == b.edge;
    });
    if (conflict == other.end()) {
      q_.Reserve(query.other_arrivals, other.size());
      for (const auto& arrival : other) append(query.other_arrivals, arrival);
    }
    if (!inputs) return;
    std::pmr::vector<CompletionEntry> entries(&q_.memory);
    std::pmr::vector<ExceptionNodeId> sources(&q_.memory);
    entries.reserve(result.size());
    sources.reserve(result.size());
    for (const auto& arrival : result) {
      if (arrival.kind == FrameCloseArrivalKind::kCloseFailure) {
        entries.push_back({{arrival.source, arrival.successor}, {}});
        sources.push_back(arrival.source);
      }
    }
    if (entries.empty()) return;
    const auto frames = query.frames.VerifyEntryFrames(sources);
    const auto* frame_work = std::get_if<std::uint64_t>(&frames);
    if (!frame_work) return;
    const auto checked = ProveTerminalScopeExit(body_, profile_, in_.frame.registers, in_.flow, in_.ssa,
        entries, replay_, *inputs);
    if (const auto* cost = std::get_if<CompletionRelationCost>(&checked)) {
      query.terminal_scope_exit = true;
    }
  }
  struct LandingExit {
    ExceptionNodeId target;
    IteratorProtocolId protocol;
    CompletionEdge original;
    auto operator<=>(const LandingExit&) const = default;
  };
  void AddLandingExits(const DerivedClose& close, const CloseOutcomeRelation& outcomes,
      std::pmr::vector<LandingExit>& result) {
    if (body_dom_.nodes.empty() || !close.state_write || !close.entries.front().retained_continuation)
      return;
    for (const auto& leaving : outcomes.leaving) {
      const auto& incoming = close.entries[leaving.entry].entry.pending;
      const auto* target = std::get_if<ExceptionNodeId>(&incoming.target);
      const auto* edge = std::get_if<CompletionEdge>(&leaving.exit);
      if (!target || !edge || incoming != leaving.pending || incoming.kind != PendingCompletionKind::kBreak) continue;
      const auto& arc = Node(edge->source).successors[edge->successor];
      // A chained close ends here at the enclosing close's original entry.
      // The pending transfer still names its eventual destination.
      if (arc.kind == ExceptionArcKind::kException ||
          (arc.target != *target && arc.target != close.continuation)) continue;
      const auto& outcome = leaving.outcome;
      if (outcome.BypassesGuard() || (outcome.gap == CloseOutcomeGap::kNone &&
          (outcome.kind == CloseOutcomeKind::kSuccessObject || outcome.kind == CloseOutcomeKind::kMissingOrNullish)))
        result.push_back({arc.target, close.protocol, *edge});
    }
  }
  std::pmr::vector<ClosedBodyLanding> ClosedLandings(std::pmr::vector<LandingExit>& exits) {
    std::pmr::vector<ClosedBodyLanding> result(&q_.memory);
    if (exits.empty()) return result;
    Sort(exits);
    exits.erase(std::unique(exits.begin(), exits.end()), exits.end());
    for (auto first = exits.begin(); first != exits.end();) {
      const auto target = first->target;
      const auto after_target = std::upper_bound(first, exits.end(), target,
          [&](auto key, const auto& exit) { return key < exit.target; });
      const auto& landing = body_dom_.nodes[target.value];
      const auto dominates = [&](ExceptionNodeId site) {
        return body_dom_.Dominates({target.value}, {site.value});
      };
      if (landing.begin) {
        // There is no fresh entry within a dominator subtree. Compare the
        // exact external incoming-edge count once per target, even when
        // several acquisitions have separately qualified exits into it.
        const auto external = [&](CompletionEdge edge) {
          return body_dom_.nodes[edge.source.value].begin && !dominates(edge.source);
        };
        std::size_t incoming = 0;
        for (auto i = pred_offsets_[target.value]; i < pred_offsets_[target.value + 1]; ++i) {
          incoming += external(preds_[i]);
        }
        for (auto group = first; incoming && group != after_target;) {
          const auto protocol = group->protocol;
          const auto after_protocol = std::upper_bound(group, after_target, protocol,
              [&](auto key, const auto& exit) { return key < exit.protocol; });
          const auto acquire = scan_.candidates[protocol.value].acquisition.before;
          if (!dominates(acquire) && !dominates(entries_->iterations[protocol.value].advance)) {
            const auto covered = std::count_if(group, after_protocol, [&](const auto& exit) {
              return external(exit.original);
            });
            if (static_cast<std::size_t>(covered) == incoming)
              result.push_back({protocol, landing.begin, landing.end});
          }
          group = after_protocol;
        }
      }
      first = after_target;
    }
    Sort(result);
    // Maximal dominator subtrees suffice. Keep disjoint intervals per
    // protocol so that body coverage uses one predecessor query.
    auto write = result.begin();
    for (const auto landing : result) {
      if (write != result.begin() && std::prev(write)->protocol == landing.protocol &&
          std::prev(write)->end >= landing.end) continue;
      *write++ = landing;
    }
    result.erase(write, result.end());
    return result;
  }
  [[noreturn]] void Fail(const CloseEntryFailure& f) {
    throw EntryFailure(f);
  }
  static CloseObligationResult& At(CloseCompletionEntry& e,CloseObligation o) {return e.obligations[static_cast<std::size_t>(o)];}
  CloseObligationResult Missing(const DerivedClose& c,CloseCompletionError reason,
      std::optional<ExceptionNodeId> node={},std::optional<std::uint32_t> entry={},
      std::optional<CompletionEdge> edge={}) const {
    return {CloseProofState::kMissing,CloseCompletionFailure{reason,c.protocol,c.read,entry,node,edge}};
  }
  const ExceptionNode& Node(ExceptionNodeId n) const {return in_.flow.nodes[n.value];}
  const SemanticInstruction& Instruction(ExceptionNodeId n) const {return in_.flow.instructions[Node(n).instruction.value];}
  ValueId Identity(ValueId v) const {return ids_.canonical[v.value];}
  std::optional<ValueId> Use(OpId op,OperandRole role) {
    const auto& o=g_.ops[op.value];std::optional<ValueId> result;
    for(std::uint32_t i=0;i<o.use_count;++i) {
      const auto& u=g_.uses[o.first_use.value+i];if(u.role!=role)continue;
      const auto* value=std::get_if<ValueId>(&u.operand);
      if(!value || result)return {};result=Identity(*value);
    }
    return result;
  }
  void BodyDominance(CloseFlowIndex* index) {
    // One original entry-dominance index per method, shared by all body wrappers.
    // Verification rebuilds it from immutable arcs, never from certificate flags.
    bool needed=false;for(const auto& r:scan_.regions){needed|=r.role==IteratorRegionRole::kEnclosingHandler;}
    if (!needed) {
      if (index) index->dominance = {};
      return;
    }
    if (index) {
      body_dom_ = std::move(index->dominance);
      return;
    }
    auto built=BuildExceptionDominators(in_.flow, {});
    if(const auto* f=std::get_if<DominatorError>(&built))throw CloseCompletionFailure{*f==DominatorError::kResourceLimit?CloseCompletionError::kResourceLimit:
        *f==DominatorError::kWorkLimit?CloseCompletionError::kWorkLimit:CloseCompletionError::kCorrespondence};
    body_dom_=std::get<DominatorTree>(std::move(built));
  }
  void IndexFlow() {
    before_.resize(in_.flow.instructions.size());commit_.resize(in_.flow.instructions.size());
    pred_offsets_.resize(in_.flow.nodes.size()+1);
    for(std::uint32_t n=0;n<in_.flow.nodes.size();++n) {
      const auto& node=Node({n});
      if(node.phase==ExceptionPhase::kBefore)before_[node.instruction.value]=ExceptionNodeId{n};
      if(node.phase==ExceptionPhase::kCommit)commit_[node.instruction.value]=ExceptionNodeId{n};
      for(std::uint8_t e=0;e<node.successor_count;++e){++pred_offsets_[node.successors[e].target.value+1];}
    }
    for(std::size_t n=1;n<pred_offsets_.size();++n){pred_offsets_[n]+=pred_offsets_[n-1];}
    preds_.resize(pred_offsets_.back());std::pmr::vector<std::uint32_t> cursor(pred_offsets_,&q_.memory);
    for(std::uint32_t n=0;n<in_.flow.nodes.size();++n)for(std::uint8_t e=0;e<Node({n}).successor_count;++e) {
      preds_[cursor[Node({n}).successors[e].target.value]++]={{n},e};
    }
  }
  void IndexOperations() {
    op_.resize(in_.flow.instructions.size());marks_.resize(in_.flow.nodes.size());
    calls_.resize(g_.values.size());
    for(std::uint32_t o=0;o<g_.ops.size();++o) {
      const auto& v=g_.ops[o];const auto node=g_.phases[v.block.value].input;
      q_.Require(Node(node).phase==ExceptionPhase::kBefore);op_[Node(node).instruction.value]=OpId{o};
      if(std::holds_alternative<ValueInvoke>(v.operation))if(const auto callee=Use({o},OperandRole::kCallee)) {
        auto& call=calls_[callee->value];if(call.count++==0)call.op=OpId{o};
      }
    }
  }
  bool Cut(const std::pmr::vector<CompletionEdge>& cuts,CompletionEdge e) {
    return std::binary_search(cuts.begin(),cuts.end(),e);
  }
  CloseCompletionRegion Members(const DerivedClose& c) {
    CloseCompletionRegion r{c.protocol,c.read};r.iteration=c.iteration;
    std::pmr::vector<CompletionEdge> cuts(&q_.memory);
    std::pmr::vector<ExceptionNodeId> callers(&q_.memory),queue(&q_.memory);
    for(const auto& x:c.exits){if(const auto* e=std::get_if<CompletionEdge>(&x))cuts.push_back(*e);else callers.push_back(std::get<CompletionCallerExit>(x).source);}
    Sort(cuts);Sort(callers);
    const auto stamp=++generation_;q_.Require(stamp!=0,CloseCompletionError::kResourceLimit);
    const auto add=[&](ExceptionNodeId n){if(marks_[n.value]!=stamp){marks_[n.value]=stamp;queue.push_back(n);}};
    for(const auto& e:c.entries)add(Node(e.entry.edge.source).successors[e.entry.edge.successor].target);
    std::pmr::vector<CompletionEdge> edges(&q_.memory);
    for(std::size_t n=0;n<queue.size();++n) {
      const auto id=queue[n];const auto& node=Node(id);
      const bool terminal=std::binary_search(callers.begin(),callers.end(),id);
      for(std::uint8_t e=0;e<node.successor_count;++e) {
        const CompletionEdge edge{id,e};edges.push_back(edge);
        if(!terminal && !Cut(cuts,edge))add(node.successors[e].target);
      }
    }
    Sort(queue);Sort(edges);q_.Reserve(r.members,queue.size());q_.Reserve(r.edges,edges.size());
    for(auto n:queue){r.members.push_back({n,Role(c,n)});}r.edges.assign(edges.begin(),edges.end());
    return r;
  }
  template<class T> void Sort(std::pmr::vector<T>& v) {
    std::sort(v.begin(),v.end(),[&](const T& a,const T& b){return a<b;});
  }
  CloseMemberRole Role(const DerivedClose& c,ExceptionNodeId n) {
    const auto& node=Node(n);if(node.phase==ExceptionPhase::kCatch)return CloseMemberRole::kCatch;
    const auto op=op_[node.instruction.value];if(!op)return CloseMemberRole::kUnproved;
    if(*op==c.read)return CloseMemberRole::kReturnRead;
    const auto& v=g_.ops[op->value];
    if(const auto* invoke=std::get_if<ValueInvoke>(&v.operation)) {
      const auto callee=Use(*op,OperandRole::kCallee);
      if(g_.ops[c.read.value].result && callee==Identity(*g_.ops[c.read.value].result) &&
          invoke->receiver==InvokeReceiver::kExplicit && invoke->arguments==0)return CloseMemberRole::kReturnCall;
      return CloseMemberRole::kUnproved;
    }
    if(std::holds_alternative<ValueObjectCheck>(v.operation)) {
      const auto& read=g_.ops[c.read.value];
      if(read.result) {
        const auto call=calls_[Identity(*read.result).value];
        if(call.count==1 && call.op) {
          const auto result=g_.ops[call.op->value].result;
          // A phi that also contains an initialized undefined is not the
          // call result without an edge-qualified successful-call proof.
          if(result && Use(*op,OperandRole::kInput)==Identity(*result))return CloseMemberRole::kResultCheck;
        }
      }
      return CloseMemberRole::kUnproved;
    }
    if((std::get_if<ValueThrow>(&v.operation)&&std::get<ValueThrow>(v.operation).kind==ThrowKind::kValue)||std::holds_alternative<ValueReturn>(v.operation))return CloseMemberRole::kCompletion;
    if(v.normal==LanguageEffect::kNone && v.before_throw==LanguageEffect::kNone && v.exceptional==ExceptionalCompletion::kImpossible)
      return CloseMemberRole::kScalar;
    // Unknown comparisons may execute user code. Keeping their exit relation
    // conservative is not permission to absorb their effect into IteratorClose.
    return CloseMemberRole::kUnproved;
  }
  bool LexicalScopeExit(ExceptionNodeId before) {
    const auto* bound = in_.Bound();
    if (!bound || replay_ != CompletionReplay::kAllProtocols) return false;
    const auto commit = commit_[Node(before).instruction.value];
    if (!commit || Node(*commit).successor_count != 1) return false;
    const auto& edge = Node(*commit).successors[0];
    if (edge.kind == ExceptionArcKind::kException) return false;
    const auto& environments = bound->environments;
    if (commit->value >= environments.before.size() || edge.target.value >= environments.before.size())
      return false;
    const auto unobserved = [&](ExceptionNodeId node) {
      return node.value < environments.unobserved.size() && environments.unobserved[node.value];
    };
    // The environment owner already discharged the actual Commit edge.
    // A local pop leads to its original parent, or to a continuation with
    // no frame observer. A demand-only path must still supply the popped frame.
    if (const auto current = environments.before[commit->value]) {
      const auto* id = std::get_if<EnvironmentId>(&*current);
      const auto* frame = id ? environments.environments.Find(*id) : nullptr;
      return frame && (environments.before[edge.target.value] == frame->parent ||
                       unobserved(edge.target));
    }
    const auto& demand = environments.demand;
    return demand && commit->value < demand->local_pops.size() &&
        unobserved(*commit) && unobserved(edge.target) &&
        demand->local_pops[commit->value].value_or(0) > 0;
  }
  void RefineMembers(CloseCompletionRegion& r) {
    q_.Require(r.outcomes.has_value());
    // The replay visits every original entry. Check both its ordinary events
    // and captured return tails before marking a Before event unreachable.
    const auto& facts = r.outcomes->events;
    const auto& return_members = r.outcomes->return_members;
    for (auto& m : r.members) {
      const bool before_phase = Node(m.node).phase == ExceptionPhase::kBefore;
      if (!before_phase && m.role != CloseMemberRole::kUnproved) continue;
      const auto before = before_[Node(m.node).instruction.value];
      if (!before) continue;
      const auto fact = std::ranges::lower_bound(facts, *before, {}, &CloseEventFact::node);
      if (fact == facts.end() || fact->node != *before) {
        if (std::ranges::binary_search(return_members, *before)) continue;
        m.infeasible = before_phase;
        if (m.role == CloseMemberRole::kUnproved) m.role = CloseMemberRole::kInfeasible;
      } else if(m.role==CloseMemberRole::kUnproved && fact->proved)switch(fact->kind) {
        case CloseEventKind::kComparison:m.role=CloseMemberRole::kComparison;break;
        case CloseEventKind::kResultCheck:m.role=CloseMemberRole::kResultCheck;break;
        case CloseEventKind::kScalar:m.role=CloseMemberRole::kScalar;break;
        case CloseEventKind::kReturnAwait:m.role=CloseMemberRole::kReturnAwait;break;
        case CloseEventKind::kLexicalScopeExit:
          if (LexicalScopeExit(*before)) m.role = CloseMemberRole::kLexicalScopeExit;
          break;
        case CloseEventKind::kOther:break;
      }
    }
  }
  CloseObligationResult Reference(const DerivedClose& c,CloseCompletionRegion& r) {
    const auto& read=g_.ops[c.read.value];
    if(!read.result || c.protocol.value>=scan_.candidates.size())return Missing(c,CloseCompletionError::kReference);
    const auto base=Use(c.read,OperandRole::kBase);
    const auto iterator=Identity(scan_.candidates[c.protocol.value].iterator);
    if(!base || *base!=iterator)return Missing(c,CloseCompletionError::kReference);
    const auto call=calls_[Identity(*read.result).value];
    if(call.count!=1 || !call.op)return Missing(c,CloseCompletionError::kReference);
    r.call=call.op;
    const auto* invoke=std::get_if<ValueInvoke>(&g_.ops[call.op->value].operation);
    if(!invoke || invoke->receiver!=InvokeReceiver::kExplicit || invoke->arguments!=0 ||
        Use(*call.op,OperandRole::kReceiver)!=iterator)return Missing(c,CloseCompletionError::kReference);
    const auto call_node=g_.phases[g_.ops[call.op->value].block.value].input;
    const auto found=std::lower_bound(r.members.begin(),r.members.end(),call_node,
        [&](const CloseMember& m,ExceptionNodeId n){return m.node<n;});
    if(found==r.members.end() || found->node!=call_node)return Missing(c,CloseCompletionError::kReference,call_node);
    if (c.await) {
      const auto await = std::lower_bound(r.members.begin(), r.members.end(), *c.await,
          [&](const CloseMember& member, ExceptionNodeId node) { return member.node < node; });
      if (await == r.members.end() || await->node != *c.await)
        return Missing(c, CloseCompletionError::kReference, *c.await);
    }
    return {CloseProofState::kVerified,{}};
  }
  void Outcomes(const DerivedClose& c, CloseCompletionRegion& r,
                std::optional<CompletionRelationInputs>& inputs) {
    q_.Require(r.call.has_value());
    std::pmr::vector<CompletionEntry> incoming(&q_.memory);
    for(const auto& e:c.entries){incoming.push_back(e.entry);}
    const CloseOutcomeQuery query{g_.phases[g_.ops[c.read.value].block.value].input,
        g_.phases[g_.ops[r.call->value].block.value].input,ExternalExceptionNoHole(contract_),c.guard_bypass,c.await};
    const auto fail_relation = [&](const CompletionRelationFailure& failure) {
      throw CloseCompletionFailure{
          failure.kind == CompletionRelationError::kResourceLimit ? CloseCompletionError::kResourceLimit :
          failure.kind == CompletionRelationError::kWorkLimit ? CloseCompletionError::kWorkLimit : CloseCompletionError::kCorrespondence,
          c.protocol, c.read, failure.entry, failure.node, failure.edge};
    };
    if (!inputs) {
      try {
        inputs.emplace(body_, profile_, in_.frame.registers, in_.flow, in_.ssa,
                       replay_, query.exceptions);
      } catch (const CompletionRelationFailure& failure) {
        fail_relation(failure);
      } catch (const RawEventFailure& failure) {
        throw CloseCompletionFailure{
            failure.kind == RawEventError::kResourceLimit ? CloseCompletionError::kResourceLimit :
            failure.kind == RawEventError::kWorkLimit ? CloseCompletionError::kWorkLimit :
                                                      CloseCompletionError::kCorrespondence,
            c.protocol, c.read};
      }
    }
    auto result=AnalyzeCloseOutcomeRelation(body_,profile_,in_.frame.registers,in_.flow,in_.ssa,
        query,incoming,c.exits,replay_,
        &*inputs);
    if(const auto* failure=std::get_if<CompletionRelationFailure>(&result)) fail_relation(*failure);
    r.outcomes=std::get<CloseOutcomeRelation>(std::move(result));
    if(verify_) {
      const auto verified=VerifyCloseOutcomeRelation(body_,profile_,in_.frame.registers,in_.flow,in_.ssa,
          query,incoming,c.exits,*r.outcomes,replay_,
          &*inputs);
      if(const auto* failure=std::get_if<CompletionRelationFailure>(&verified)) fail_relation(*failure);
      const auto cost=std::get<CompletionRelationCost>(verified);
    }
    NormalizeFrameReturns(c,r.outcomes->leaving);
  }
  void CopyOutcomes(const OriginalCloseOutcome& original, CloseCompletionRegion& region) {
    q_.Require(original.protocol == region.protocol && original.read == region.read &&
        original.call == region.call);
    auto& relation = region.outcomes.emplace();
    const auto copy = [&](auto& target, const auto& data) {
      q_.Reserve(target, data.size());
      target.assign(data.begin(), data.end());
    };
    // The matched certificate independently checked the original relation.
    // Port-aware membership and ownership are still rederived below.
    copy(relation.arrivals, original.relation.arrivals);
    copy(relation.leaving, original.relation.leaving);
    copy(relation.comparisons, original.relation.comparisons);
    copy(relation.catch_payloads, original.relation.catch_payloads);
    copy(relation.events, original.relation.events);
    copy(relation.return_members, original.relation.return_members);
  }
  void NormalizeFrameReturns(const DerivedClose& close,std::vector<CloseOutcomeLeaving>& exits) {
    bool changed=false;
    for(auto& exit:exits) {
      const auto& incoming=close.entries[exit.entry].entry.pending;
      if(incoming.kind!=PendingCompletionKind::kReturn || exit.pending.kind!=incoming.kind ||
          exit.pending.target!=incoming.target || exit.pending.payload==incoming.payload)continue;
      const auto* earlier=std::get_if<SsaValueId>(&incoming.payload);
      const auto* returned=std::get_if<SsaValueId>(&exit.pending.payload);
      if(!earlier || !returned)continue;
      const auto root=Identity(ValueId{earlier->value});
      if(Identity(ValueId{returned->value})!=root ||
          !g_.values[root.value].domain.IsLanguage() ||
          !return_roots_.StableAt(root,close.entries[exit.entry].entry.edge.source,body_dom_))continue;
      exit.pending.payload=incoming.payload;
      changed=true;
    }
    if(!changed)return;
    std::sort(exits.begin(),exits.end(),[&](const auto& a,const auto& b){return a<b;});
    exits.erase(std::unique(exits.begin(),exits.end(),[&](const auto& a,const auto& b){return a==b;}),exits.end());
  }
  const MixedIteratorAdvance* MixedAdvance(IteratorProtocolId protocol) {
    const auto& advances=entries_->mixed_advances;
    const auto found=std::lower_bound(advances.begin(),advances.end(),protocol,
        [&](const auto& advance,IteratorProtocolId key){return advance.protocol<key;});
    return found!=advances.end() && found->protocol==protocol && found->sources==AdvanceCalleeSources::kProtocolReads
        ? &*found : nullptr;
  }
  CloseObligationResult PriorityGap(const DerivedClose& c,std::uint32_t entry,ClosePriorityReason reason,
      std::optional<ExceptionNodeId> node={},std::optional<CloseOutcomeGap> gap={}) {
    auto result=Missing(c,CloseCompletionError::kClosePriority,node,entry);
    result.missing->priority=reason;result.missing->outcome_gap=gap;return result;
  }
  CloseObligationResult Priority(const DerivedClose& c,std::uint32_t entry,const CloseCompletionRegion& r) {
    const auto& pending=c.entries[entry].entry.pending;bool leaves=false;
    if(pending.kind!=PendingCompletionKind::kThrow) {
      if(!r.outcomes)return PriorityGap(c,entry,ClosePriorityReason::kOutcomeUnproved);
      const auto& exits=r.outcomes->leaving;
      const auto first=std::lower_bound(exits.begin(),exits.end(),entry,
          [&](const CloseOutcomeLeaving& a,std::uint32_t b){return a.entry<b;});
      bool covered=false;std::optional<CloseObligationResult> missing;
      // A resumed compiler loop can already be closed. Check that its raw
      // bypass preserves the pending action, leaving activation to the port
      // proof. The native ownership seal continues to reject mixed advances.
      const auto activation=MixedAdvance(c.protocol) ? CloseActivationProof::kArkInline :
          replay_==CompletionReplay::kAllProtocols ? CloseActivationProof::kCompletionPorts :
          CloseActivationProof::kStandalone;
      for(auto it=first;it!=exits.end() && it->entry==entry;++it) {
        covered=true;
        if(const auto mismatch=ClosePriorityMismatch(pending,*it,activation);mismatch && !missing) {
          const auto& outcome=it->outcome;
          missing=PriorityGap(c,entry,*mismatch,outcome.uncertain_at?outcome.uncertain_at:outcome.event,
              outcome.gap==CloseOutcomeGap::kNone?std::nullopt:std::optional{outcome.gap});
        }
      }
      if(missing)return *missing;
      if(!covered)return PriorityGap(c,entry,ClosePriorityReason::kMissingExit);
      return {CloseProofState::kVerified,{}};
    }
    // Partition by entry instead of rescanning the complete relation per entry.
    const auto begin=std::lower_bound(c.relation.leaving.begin(),c.relation.leaving.end(),entry,
        [&](const CompletionLeaving& a,std::uint32_t b){return a.entry<b;});
    for(auto it=begin;it!=c.relation.leaving.end() && it->entry==entry;++it) {
      leaves=true;if(it->pending==pending)continue;
      return Missing(c,CloseCompletionError::kClosePriority,{},entry);
    }
    // An exit-free cycle is not evidence that a close completes or propagates.
    if(!leaves)return Missing(c,CloseCompletionError::kCompletion,{},entry);
    return {CloseProofState::kVerified,{}};
  }
  CloseObligationResult Ownership(const DerivedClose& c,CloseCompletionRegion& r,
      std::span<const ClosedBodyLanding> closed_landings) {
    if(!r.outcomes)return Missing(c,CloseCompletionError::kOwnership);
    if (!boundary_graph_) {
      try {
        boundary_graph_.emplace(body_, profile_, in_.flow, in_.frame.registers, replay_, c);
      } catch (const RawEventFailure& failure) {
        throw CloseCompletionFailure{failure.kind == RawEventError::kResourceLimit ? CloseCompletionError::kResourceLimit :
            failure.kind == RawEventError::kWorkLimit ? CloseCompletionError::kWorkLimit : CloseCompletionError::kCorrespondence,
            c.protocol, c.read};
      }
    }
    const CloseBodyIndex body_index{&in_.flow,before_,commit_,&body_dom_,body_ports_,body_members_,ports_,replay_,body_member_nodes_,
        forwarding_?&*forwarding_:nullptr,ids_.canonical,MixedAdvance(c.protocol),closed_landings,catch_exits_};
    auto proof=ProveCloseBoundary(body_,profile_,in_.flow,in_.frame.registers,plan_,scan_,c,r,verify_,&body_index,
        &*boundary_graph_);
    if(const auto* f=std::get_if<CloseCompletionFailure>(&proof))throw *f;
    r.boundary=std::get<CloseBoundaryProof>(std::move(proof));
    if(r.boundary->missing)return {CloseProofState::kMissing,r.boundary->missing};
    for(const auto& m:r.members) {
      if(m.role==CloseMemberRole::kUnproved) {
        auto missing=Missing(c,CloseCompletionError::kOwnership,m.node);
        missing.missing->ownership_gap=CloseOwnershipGap::kEventCoverage;return missing;
      }
    }
    return {CloseProofState::kVerified,{}};
  }

  void ReconcileForwarding(std::span<CloseCompletionRegion> regions) {
    if (!forwarding_) return;
    std::pmr::vector<std::uint8_t> forwarded(plan_.regions.size(),0,&q_.memory);
    for (const auto& region:regions) if (region.boundary) {
      for (const auto id:region.boundary->forwarding_enclosures) {
        forwarded[id.value]=true;
      }
    }
    // A handler has one role in the method. A close wholly inside the range
    // could initially accept it as an ordinary enclosure; a different close
    // that crosses the range requires the already-verified forwarding role.
    for (auto& region:regions) if (region.boundary) {
      auto& boundary=*region.boundary;
      const auto is_forwarded=[&](TryId id) { return forwarded[id.value]; };
      const auto moved=std::count_if(boundary.enclosures.begin(),boundary.enclosures.end(),is_forwarded);
      if (!moved) continue;
      auto& enclosures=boundary.forwarding_enclosures;
      const auto required=enclosures.size()+static_cast<std::size_t>(moved);
      if (required>enclosures.capacity()) {
        q_.Reserve(enclosures,required);
      }
      std::erase_if(boundary.enclosures,[&](TryId id) {
        if (!is_forwarded(id)) return false;
        enclosures.push_back(id);
        return true;
      });
      std::sort(enclosures.begin(),enclosures.end(),[&](TryId a,TryId b) { return a<b; });
    }
  }

  const abc::MethodBody& body_;abc::ProfileId profile_;const ValueProgram& g_;const PhasedControlInput& in_;
  const ExceptionPlan& plan_;const IteratorKeys& keys_;const IteratorProtocolScan& scan_;
  Checks q_;
  CloseEntries owned_entries_;const CloseEntries* entries_;ValueIdentities ids_;DominatorTree body_dom_;
  std::optional<CloseBoundaryGraph> boundary_graph_;
  std::optional<ExceptionForwarding> forwarding_;
  std::pmr::vector<std::optional<ExceptionNodeId>> before_,commit_;
  std::pmr::vector<std::optional<OpId>> op_;
  struct Calls {std::uint32_t count=0;std::optional<OpId> op;};
  std::pmr::vector<Calls> calls_;
  std::pmr::vector<std::uint32_t> pred_offsets_;
  std::pmr::vector<CompletionEdge> preds_;
  CloseReturnRoots return_roots_{in_.flow,in_.ssa.Values(),ids_};
  std::pmr::vector<std::uint32_t> marks_;
  std::pmr::vector<CloseBodyPort> body_ports_;
  std::pmr::vector<CloseCatchExit> catch_exits_{&q_.memory};
  std::pmr::vector<CloseBodyMember> body_members_;
  std::pmr::vector<ExceptionNodeId> body_member_nodes_;
  std::uint32_t generation_=0;
  bool verify_;
  SourceContract contract_;
  const CompletionPorts* ports_;
  CompletionReplay replay_;
  std::span<const OriginalCloseOutcome> original_outcomes_;
};
std::variant<CloseCompletionSummary,CloseCompletionFailure> Build(const abc::MethodBody& body,abc::ProfileId profile,
    const ValueProgram& g,const PhasedControlInput& in,const ExceptionPlan& plan,const IteratorKeys& keys,
    const IteratorProtocolScan& scan,bool verify,SourceContract contract,
    std::shared_ptr<const CompletionPorts> ports,CompletionReplay replay, const VerifiedCompletionPorts* verified_ports, const CloseEntries* original_entries = nullptr,
    CloseFrameArrivals* frame_arrivals = nullptr, CloseFlowIndex* index = nullptr) {
  MethodPerformanceScope performance(MethodPhase::kCloseSolve);
  try {
    std::span<const OriginalCloseOutcome> original_outcomes;
    const auto* bound = in.Bound();
    if (ports && !bound) return CloseCompletionFailure{CloseCompletionError::kInput};
    if (ports && verified_ports && verified_ports->Matches(*ports, body, profile, g, *bound, plan, keys, scan, contract)) {
      original_entries = &verified_ports->OriginalEntries();
      original_outcomes = verified_ports->OriginalOutcomes();
    } else if (ports) {
      auto checked=VerifyCompletionPorts(body,profile,g,*bound,plan,keys,scan,*ports,contract);
      if(const auto* e=std::get_if<CompletionPortFailure>(&checked))return CloseCompletionFailure{
        e->kind==CompletionPortError::kResourceLimit?CloseCompletionError::kResourceLimit:
        e->kind==CompletionPortError::kWorkLimit?CloseCompletionError::kWorkLimit:CloseCompletionError::kCorrespondence};
    }
    if (performance) performance.Analysis(ProtocolPerformanceInput(g, in,
        ports ? CompletionReplay::kAllProtocols : replay,
        ports ? std::optional{ports->refused_region} : std::nullopt,
        ports ? &ports->refused_exits : nullptr), verify);
    auto result=Proof(body,profile,g,in,plan,keys,scan,verify,contract,ports.get(),replay,
        original_entries,original_outcomes,index).Run(frame_arrivals);
    result.completion_ports=std::move(ports);return result;
  }
  catch(const CloseCompletionFailure& f){return f;}
  catch(const std::bad_alloc&){return CloseCompletionFailure{CloseCompletionError::kResourceLimit};}
  catch(const std::length_error&){return CloseCompletionFailure{CloseCompletionError::kResourceLimit};}
}
}
CloseCompletionFailure NativeCloseAdvanceFailure(const MixedIteratorAdvance& mixed) {
  const auto cause=NativeAdvanceFailure(mixed);
  return {CloseCompletionError::kCompletion,cause.protocol,cause.read,{},cause.node,{},cause};
}
std::optional<analysis::TryId> CloseFailureHandler(const analysis::ExceptionFlow& flow,
    analysis::PendingCompletionKind incoming, const analysis::CloseOutcomeLeaving& leaving) {
  using namespace analysis;
  if (incoming == PendingCompletionKind::kThrow || leaving.pending.kind != PendingCompletionKind::kThrow)
    return {};
  const auto* edge = std::get_if<CompletionEdge>(&leaving.exit);
  if (!edge || edge->source.value >= flow.nodes.size()) return {};
  const auto& source = flow.nodes[edge->source.value];
  if (edge->successor >= source.successor_count || !source.exception || !source.exception->target) return {};
  return source.exception->target->region;
}

std::optional<ClosePriorityReason> ClosePriorityMismatch(const analysis::PendingCompletion& entry,
    const analysis::CloseOutcomeLeaving& leaving,CloseActivationProof activation) {
  using namespace analysis;
  if (leaving.outcome.gap == CloseOutcomeGap::kMissingAwait)
    return ClosePriorityReason::kOutcomeUnproved;
  if(entry.kind==PendingCompletionKind::kThrow)
    return leaving.pending==entry?std::nullopt:std::optional{ClosePriorityReason::kExpectedOriginal};
  const auto& outcome=leaving.outcome;
  if(outcome.gap!=CloseOutcomeGap::kNone)return outcome.gap==CloseOutcomeGap::kSentinelPath?
      ClosePriorityReason::kSentinelPath:ClosePriorityReason::kOutcomeUnproved;
  switch(outcome.kind) {
    case CloseOutcomeKind::kGuardBypass:
      // A raw guard arm can exist before activation is known. The full
      // port proof qualifies that edge, and Ark inline close models it
      // directly. Standalone recovery has neither proof.
      if(activation==CloseActivationProof::kStandalone || !outcome.BypassesGuard())
        return ClosePriorityReason::kGuardBypass;
      return leaving.pending==entry?std::nullopt:std::optional{ClosePriorityReason::kExpectedOriginal};
    case CloseOutcomeKind::kUncheckedReturn:case CloseOutcomeKind::kUnproved:
      return ClosePriorityReason::kOutcomeUnproved;
    case CloseOutcomeKind::kSuccessObject:case CloseOutcomeKind::kMissingOrNullish:
      return leaving.pending==entry?std::nullopt:std::optional{ClosePriorityReason::kExpectedOriginal};
    case CloseOutcomeKind::kGetterThrow:case CloseOutcomeKind::kCallThrow:case CloseOutcomeKind::kAwaitReject:
    case CloseOutcomeKind::kPrimitiveResult: {
      const auto reason=outcome.kind==CloseOutcomeKind::kPrimitiveResult?
          ClosePriorityReason::kExpectedTypeError:ClosePriorityReason::kExpectedCloseError;
      if(!outcome.event || !outcome.exception ||
          *outcome.exception!=CompletionPayload{CompletionExceptionValue{*outcome.event}} ||
          leaving.pending.kind!=PendingCompletionKind::kThrow || leaving.pending.payload!=*outcome.exception)return reason;
      return {};
    }
  }
  std::terminate();
}
std::variant<CloseCompletionSummary, CloseCompletionFailure> AnalyzeNativeCloseCompletion(
    const abc::MethodBody& body, abc::ProfileId profile, const ValueProgram& graph,
    const PhasedControlInput& input, const ExceptionPlan& plan, const IteratorKeys& keys,
    const IteratorProtocolScan& scan, SourceContract contract, CloseEntries& entries) {
  constexpr auto replay = CompletionReplay::kAwaits;
  std::optional<CloseFlowIndex> index;
  auto derived = DiscoverNativeCloseEntries(body, profile, graph, input, plan, keys, scan, nullptr, index);
  if (const auto* error = std::get_if<CloseEntryFailure>(&derived)) return EntryFailure(*error);
  entries = std::get<CloseEntries>(std::move(derived));
  return Build(body, profile, graph, input, plan, keys, scan, false, contract, {}, replay, nullptr, &entries, nullptr, &*index);
}
std::variant<CloseCompletionSummary,CloseCompletionFailure> AnalyzeCloseCompletion(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& g,const PhasedControlInput& in,const ExceptionPlan& plan,
    const IteratorKeys& keys,const IteratorProtocolScan& scan,SourceContract contract,
    std::shared_ptr<const CompletionPorts> ports,CompletionReplay replay, const VerifiedCompletionPorts* verified_ports,
    CloseFrameArrivals* frame_arrivals) {
  return Build(body,profile,g,in,plan,keys,scan,false,contract,std::move(ports),replay,verified_ports,
      nullptr,frame_arrivals);
}
namespace {
std::variant<std::uint64_t, CloseCompletionFailure> CheckSummary(
    const CloseCompletionSummary& expected, const CloseCompletionSummary& supplied) {
  if(expected.method!=supplied.method || expected.revision!=supplied.revision || expected.cfg_revision!=supplied.cfg_revision ||
      expected.replay!=supplied.replay || expected.entries.size()!=supplied.entries.size() ||
      expected.regions.size()!=supplied.regions.size() || expected.iterations.size()!=supplied.iterations.size() ||
      expected.mixed_advances.size()!=supplied.mixed_advances.size() ||
      expected.has_nested_acquisition!=supplied.has_nested_acquisition)
    return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
  for(std::size_t i=0;i<expected.mixed_advances.size();++i) {
    if(expected.mixed_advances[i]!=supplied.mixed_advances[i])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
  }
  for(std::size_t i=0;i<expected.iterations.size();++i) {
    if(expected.iterations[i]!=supplied.iterations[i])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
  }
  for(std::size_t i=0;i<expected.entries.size();++i) {
    if(expected.entries[i]!=supplied.entries[i])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
  }
  for(std::size_t i=0;i<expected.regions.size();++i) {
    const auto& a=expected.regions[i];const auto& b=supplied.regions[i];
    if(a.protocol!=b.protocol || a.read!=b.read || a.call!=b.call || a.iteration!=b.iteration || a.members.size()!=b.members.size() || a.edges.size()!=b.edges.size())
      return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    if(a.boundary.has_value()!=b.boundary.has_value())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    if(a.boundary) {
      if(a.boundary->entry_coverage!=b.boundary->entry_coverage || a.boundary->port_coverage!=b.boundary->port_coverage ||
          a.boundary->private_state!=b.boundary->private_state || a.boundary->region_coverage!=b.boundary->region_coverage ||
          a.boundary->advance_callee!=b.boundary->advance_callee ||
          a.boundary->missing!=b.boundary->missing || a.boundary->ports.size()!=b.boundary->ports.size() ||
          a.boundary->unreachable_entries.size()!=b.boundary->unreachable_entries.size() ||
          a.boundary->forwarding_enclosures.size()!=b.boundary->forwarding_enclosures.size() ||
          a.boundary->enclosures.size()!=b.boundary->enclosures.size() || a.boundary->private_slots.size()!=b.boundary->private_slots.size() || a.boundary->regions.size()!=b.boundary->regions.size() || a.boundary->protected_ranges.size()!=b.boundary->protected_ranges.size())
        return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      const auto equal=[&](const auto& x,const auto& y)->std::optional<CloseCompletionFailure> {
        for(std::size_t k=0;k<x.size();++k) {
          if(x[k]!=y[k])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
        }
        return {};
      };
      if(const auto f=equal(a.boundary->ports,b.boundary->ports))return *f;
      if(const auto f=equal(a.boundary->unreachable_entries,b.boundary->unreachable_entries))return *f;
      if(const auto f=equal(a.boundary->private_slots,b.boundary->private_slots))return *f;
      if(const auto f=equal(a.boundary->regions,b.boundary->regions))return *f;
      if(const auto f=equal(a.boundary->enclosures,b.boundary->enclosures))return *f;
      if(const auto f=equal(a.boundary->forwarding_enclosures,b.boundary->forwarding_enclosures))return *f;
      for(std::size_t r=0;r<a.boundary->protected_ranges.size();++r) {
        const auto& x=a.boundary->protected_ranges[r];const auto& y=b.boundary->protected_ranges[r];
        if(x.region!=y.region || x.role!=y.role || x.missing!=y.missing || x.ordinary.size()!=y.ordinary.size() ||
            x.transport.size()!=y.transport.size() || x.protocol.size()!=y.protocol.size() || x.dispatch.size()!=y.dispatch.size() ||
            x.closed_dispatch.size()!=y.closed_dispatch.size() || x.exits.size()!=y.exits.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
        if(const auto f=equal(x.ordinary,y.ordinary))return *f;
        if(const auto f=equal(x.transport,y.transport))return *f;
        if(const auto f=equal(x.protocol,y.protocol))return *f;
        if(const auto f=equal(x.dispatch,y.dispatch))return *f;
        if(const auto f=equal(x.closed_dispatch,y.closed_dispatch))return *f;
        if(const auto f=equal(x.exits,y.exits))return *f;
      }
    }
    if(a.outcomes.has_value()!=b.outcomes.has_value())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    if(a.outcomes) {
      if(a.outcomes->arrivals.size()!=b.outcomes->arrivals.size() || a.outcomes->leaving.size()!=b.outcomes->leaving.size())
        return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      if (a.outcomes->return_members != b.outcomes->return_members)
        return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      if(a.outcomes->catch_payloads.size()!=b.outcomes->catch_payloads.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      for(std::size_t e=0;e<a.outcomes->catch_payloads.size();++e) {
        if(a.outcomes->catch_payloads[e]!=b.outcomes->catch_payloads[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      }
      if(a.outcomes->events.size()!=b.outcomes->events.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      for(std::size_t e=0;e<a.outcomes->events.size();++e) {
        if(a.outcomes->events[e]!=b.outcomes->events[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      }
      if(a.outcomes->comparisons.size()!=b.outcomes->comparisons.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      for(std::size_t e=0;e<a.outcomes->comparisons.size();++e) {
        if(a.outcomes->comparisons[e]!=b.outcomes->comparisons[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      }
      for(std::size_t e=0;e<a.outcomes->arrivals.size();++e) {
        if(a.outcomes->arrivals[e]!=b.outcomes->arrivals[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      }
      for(std::size_t e=0;e<a.outcomes->leaving.size();++e) {
        if(a.outcomes->leaving[e]!=b.outcomes->leaving[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
      }
    }
    for(std::size_t m=0;m<a.members.size();++m) {
      if(a.members[m]!=b.members[m])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    }
    for(std::size_t e=0;e<a.edges.size();++e) {
      if(a.edges[e]!=b.edges[e])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    }
  }
  return std::uint64_t{};
}
}  // namespace

std::variant<std::uint64_t,CloseCompletionFailure> VerifyCloseCompletion(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& g,const PhasedControlInput& in,const ExceptionPlan& plan,
    const IteratorKeys& keys,const IteratorProtocolScan& scan,const CloseCompletionSummary& supplied,SourceContract contract, const VerifiedCompletionPorts* verified_ports,
    const CloseEntries* native_entries) {
  std::optional<CloseEntries> checked;
  std::optional<CloseFlowIndex> index;
  if (native_entries) {
    if (supplied.completion_ports || verified_ports || supplied.replay != CompletionReplay::kAwaits)
      return CloseCompletionFailure{CloseCompletionError::kInput};
    auto reverse = DiscoverNativeCloseEntries(body, profile, g, in, plan, keys, scan, native_entries, index);
    if (const auto* error = std::get_if<CloseEntryFailure>(&reverse)) return EntryFailure(*error);
    checked.emplace(std::get<CloseEntries>(std::move(reverse)));
  }
  auto rebuilt=Build(body,profile,g,in,plan,keys,scan,true,contract,supplied.completion_ports,supplied.replay,verified_ports,
      checked ? &*checked : nullptr, nullptr, index ? &*index : nullptr);
  if(const auto* f=std::get_if<CloseCompletionFailure>(&rebuilt))return *f;
  return CheckSummary(std::get<CloseCompletionSummary>(rebuilt), supplied);
}

std::variant<OriginalCloseCompletion, CloseCompletionFailure> BuildOriginalCloseCompletion(
    const abc::MethodBody& body, abc::ProfileId profile, const ValueProgram& graph,
    const PhasedControlInput& input, const ExceptionPlan& plan, const IteratorKeys& keys,
    const IteratorProtocolScan& scan, SourceContract contract) {
  constexpr auto replay = CompletionReplay::kAllProtocols;
  auto derived = DeriveCheckedCloseEntries(body, profile, graph, input, plan, keys, scan, replay);
  if (const auto* error = std::get_if<CloseEntryFailure>(&derived)) return EntryFailure(*error);
  auto& entries = std::get<CloseEntries>(derived);

  // The raw projection has no supplied summary. Build it once and
  // independently verify each outcome relation inside that build, before
  // normalizing it for consumers. Ports are deliberately unavailable here.
  auto built = Build(body, profile, graph, input, plan, keys, scan, true, contract, {}, replay, nullptr, &entries);
  if (const auto* error = std::get_if<CloseCompletionFailure>(&built)) return *error;
  auto& summary = std::get<CloseCompletionSummary>(built);
  return OriginalCloseCompletion{std::move(summary), std::move(entries), {}};
}
}  // namespace abcd::source
