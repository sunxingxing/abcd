// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "protocol_region_ownership.h"
#include "control_skeleton.h"
#include <algorithm>
#include <new>
#include <stdexcept>
namespace abcd::source {
VerifiedProtocolRegionOwnership::BodyIdentity::BodyIdentity(const abc::MethodBody& body)
    : instructions(body.instructions.data()), tries(body.tries.data()), handlers(body.handlers.data()),
      instruction_count(body.instructions.size()), try_count(body.tries.size()), handler_count(body.handlers.size()) {}
VerifiedProtocolRegionOwnership::InputIdentity::InputIdentity(const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input, const ExceptionPlan& plan)
    : revision(graph.revision), cfg(graph.cfg_revision), operations(graph.ops.data()), edges(graph.edges.data()),
      values(graph.values.data()), flow(&input.flow), ssa(&input.ssa), facts(input.values.Facts().data()),
      guarded(input.values.GuardedPayloads().get()), regions(plan.regions.data()), transfers(plan.transfers.data()),
      frame(input.frame) {}
bool VerifiedProtocolRegionOwnership::MatchesPrepared(const abc::MethodBody& body,
    const analysis::ValueProgram& graph, const analysis::PhasedValueInput& input, const ExceptionPlan& plan) const {
  if (!prepared_) return false;
  const BodyIdentity source(body);
  return body_ == source && input_ == InputIdentity(graph, input, plan);
}
VerifiedProtocolRegionOwnership::ControlInput::ControlInput(const abc::MethodBody& body,
    const analysis::ValueProgram& graph, const analysis::PhasedValueInput& input,
    const ExceptionPlan& regions, const ExceptionControl& control)
    : body(&body), graph(&graph), regions(&regions), control(&control), flow(&input.flow),
      ssa(&input.ssa), environments(&input.environments), values(&input.values),
      proof(&input.proof), frame(&input.frame) {}
bool VerifiedProtocolRegionOwnership::MatchesCheckedControl(const abc::MethodBody& body,
    const analysis::ValueProgram& graph, const analysis::PhasedValueInput& input,
    const ExceptionPlan& regions, const ExceptionControl& control) const {
  return checked_control_ && *checked_control_ == ControlInput(body, graph, input, regions, control) &&
      input_.revision == graph.revision && input_.cfg == graph.cfg_revision;
}
std::variant<VerifiedProtocolRegionOwnership, CloseCompletionFailure> VerifyProtocolRegionOwnership(
    const abc::MethodBody& body, abc::ProfileId profile, const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input, const ExceptionPlan& plan, IteratorKeys keys,
    IteratorProtocolScan scan, CloseCompletionSummary summary,
    analysis::SemanticBudget budget, SourceContract contract, const VerifiedCompletionPorts* verified_ports) {
  using namespace analysis;
  try {
    // This stage intentionally requires the external-Hole premise. Earlier
    // contracts retain ordinary exception control even for a coincidental proof.
    if (ExternalExceptionNoHole(contract) != ExternalExceptionPolicy::kNoHoleV1 ||
        scan.candidates.empty() || summary.iterations.size()!=scan.candidates.size())
      return CloseCompletionFailure{CloseCompletionError::kInput};
    ControlQuota quota(budget);
    for(const auto& advance:summary.mixed_advances) {
      quota.Work();
      if(!SupportsArkAdvance(advance,contract))
        return NativeCloseAdvanceFailure(advance);
    }
    // Occurrence coverage is checked separately from flags: an omitted close
    // or acquisition cannot authorize partial projection of the method.
    std::vector<std::uint8_t> owned, excluded, retained, close_blocks, close_nodes;
    std::vector<std::pair<IteratorProtocolId, OpId>> regions;
    quota.Size(owned,plan.regions.size());quota.Size(excluded,plan.regions.size());quota.Size(retained,plan.regions.size());
    quota.Size(close_blocks,graph.blocks.size());quota.Size(close_nodes,input.flow.nodes.size());
    quota.Size(regions, summary.regions.size());
    for (std::size_t i=0; i<summary.regions.size(); ++i) {
      quota.Work(); const auto& r=summary.regions[i];
      if (r.protocol.value>=summary.iterations.size() || !r.boundary || !r.outcomes ||
          r.boundary->missing || r.boundary->entry_coverage!=CloseProofState::kVerified ||
          r.boundary->port_coverage!=CloseProofState::kVerified ||
          r.boundary->private_state!=CloseProofState::kVerified ||
          r.boundary->region_coverage!=CloseProofState::kVerified) {
        CloseCompletionFailure failure{CloseCompletionError::kOwnership,r.protocol,r.read};
        if (r.boundary && r.boundary->missing) {
          const auto& missing = *r.boundary->missing;
          // Keep the boundary's first failed check. This seal still owns the
          // refusal and never uses the witness to admit a protocol region.
          failure.node = missing.node;
          failure.edge = missing.edge;
          failure.ownership_gap = missing.ownership_gap;
          failure.region = missing.region;
        }
        return failure;
      }
      for(const auto& member:r.members){quota.Work();if(member.node.value>=close_nodes.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};close_nodes[member.node.value]=1;}
      regions[i]={r.protocol,r.read};
      for (const auto id:r.boundary->enclosures) {
        quota.Work();if(id.value>=excluded.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
        excluded[id.value]=true;retained[id.value]=true;
      }
      for(const auto id:r.boundary->regions) {
        quota.Work();if(id.value>=owned.size())return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
        owned[id.value]=true;
      }
    }
    std::sort(regions.begin(),regions.end(),[&](const auto& a,const auto& b){quota.Work();return a<b;});
    for(std::size_t i=1;i<regions.size();++i) {
      quota.Work(); if(regions[i-1]==regions[i])return CloseCompletionFailure{CloseCompletionError::kCorrespondence};
    }
    for(std::size_t b=0;b<graph.phases.size();++b){quota.Work();close_blocks[b]=close_nodes[graph.phases[b].input.value];}
    std::vector<std::uint8_t> entered;quota.Size(entered,owned.size());std::copy(owned.begin(),owned.end(),entered.begin());
    for(std::uint32_t r=0;r<owned.size();++r){
      quota.Work();
      if(owned[r] && retained[r]) {
        CloseCompletionFailure failure{CloseCompletionError::kNested};failure.region=TryId{r};return failure;
      }
      excluded[r]|=owned[r];
    }
    for(const auto& e:summary.entries) {
      quota.Work();
      for(const auto& obligation:e.obligations) {
        quota.Work(); if(obligation.state!=CloseProofState::kVerified || obligation.missing)
          return obligation.missing.value_or(CloseCompletionFailure{CloseCompletionError::kOwnership,e.protocol,e.read});
      }
    }
    // The forwarding projection may share a protected range with separately
    // owned close code. Admit that claim only after replaying all boundaries.
    auto checked = VerifyCloseCompletion(body, profile, graph, input, plan, keys, scan, summary, quota.Remaining(), contract, verified_ports);
    if (const auto* failure = std::get_if<CloseCompletionFailure>(&checked)) return *failure;
    quota.Work(std::get<std::uint64_t>(checked));
    ProtocolForwarding forwarding;
    bool ordinary=false;for(std::size_t r=0;r<owned.size();++r){quota.Work();ordinary|=!excluded[r] && !plan.layout.regions[r].inactive;}
    if(ordinary){
    std::vector<TryId> bodies;
    {std::size_t count=0;for(const auto& r:summary.regions){quota.Work();for(const auto& range:r.boundary->protected_ranges)count+=range.role==ProtectedRangeRole::kLoopBody;}
     quota.Size(bodies,count);count=0;for(const auto& r:summary.regions)for(const auto& range:r.boundary->protected_ranges)if(range.role==ProtectedRangeRole::kLoopBody)bodies[count++]=range.region;}
    auto forwarded=AnalyzeProtocolForwarding(graph,plan,input.flow.nodes,excluded,close_blocks,quota.Remaining(),retained,entered,bodies,&summary);
    if(const auto* f=std::get_if<ForInFailure>(&forwarded)){
      CloseCompletionFailure failure{f->kind==ForInError::kWorkLimit?CloseCompletionError::kWorkLimit:f->kind==ForInError::kResourceLimit?CloseCompletionError::kResourceLimit:CloseCompletionError::kOwnership};
      if(f->block)for(std::uint32_t r=0;r<plan.regions.size();++r){quota.Work();if(plan.regions[r].handler==*f->block || (plan.regions[r].binding && plan.regions[r].binding->block==*f->block)){failure.region=TryId{r};break;}}
      return failure;
    }
    forwarding=std::get<ProtocolForwarding>(std::move(forwarded));
    quota.Admit(forwarding.allocated_bytes,1);quota.Work(forwarding.work);
    }
    for (const auto& region:summary.regions) for (const auto id:region.boundary->forwarding_enclosures) {
      quota.Work();
      if (id.value>=forwarding.regions.size() || !forwarding.regions[id.value]) {
        CloseCompletionFailure failure{CloseCompletionError::kOwnership,region.protocol,region.read};
        failure.region=id;
        return failure;
      }
    }
    return VerifiedProtocolRegionOwnership(std::move(summary), std::move(keys), std::move(scan),
        std::move(forwarding), profile, contract, budget.work - quota.RemainingWork(),
        VerifiedProtocolRegionOwnership::BodyIdentity(body),
        VerifiedProtocolRegionOwnership::InputIdentity(graph, input, plan));
  } catch(ControlError error) {
    return CloseCompletionFailure{error==ControlError::kWorkLimit?CloseCompletionError::kWorkLimit:CloseCompletionError::kResourceLimit};
  } catch(const std::bad_alloc&) {return CloseCompletionFailure{CloseCompletionError::kResourceLimit};
  } catch(const std::length_error&) {return CloseCompletionFailure{CloseCompletionError::kResourceLimit};}
}
}
