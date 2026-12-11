// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/close_boundary.h"
#include "../../../src/source/close_loop_body.h"
#include "../../../src/source/exception_forwarding.h"
#include "../../../src/analysis/value_phi.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
using test::Check;
namespace {
constexpr auto kProfile=abc::ProfileId::kDynamic1206;
constexpr std::uint64_t kFrame=32;
enum class Change { kNone,kDeadCopy,kDeadCopyChain,kLiveCopyChain,kLiveOut,kAccLiveOut,kForeignCopy,kKilled,kExternalEntry,kUserTry,kUserTryObservation,kForgedUserTry,kDropExit,kWrapperTail,kWrapperEffect };
void Case(unsigned padding,Change change,bool relocated_tail=false) {
  // Entry nop; private guard write; private code; port; continuation. These
  // are raw boundary unit tests, not claimed iterator acquisition evidence.
  std::vector<std::uint8_t> bytes{0xd5};
  const bool wrapped=change==Change::kWrapperTail || change==Change::kWrapperEffect;
  unsigned entry_pc=0;
  unsigned early_tail_pc=0;
  unsigned early_exit_pc=0;
  unsigned effect_pc=0;
  const auto emit_jump=[&] {
    const auto pc=static_cast<unsigned>(bytes.size());
    bytes.insert(bytes.end(),{0x4e,0,0}); // jmp imm16
    return pc;
  };
  const auto target=[&](unsigned from,unsigned to) {
    const auto offset=static_cast<std::uint16_t>(to-from);
    bytes[from+1]=static_cast<std::uint8_t>(offset);
    bytes[from+2]=static_cast<std::uint8_t>(offset>>8);
  };
  if(relocated_tail) {
    Check(wrapped);
    const auto start=emit_jump();
    early_tail_pc=static_cast<unsigned>(bytes.size());
    bytes.insert(bytes.end(),{0x44,0x21});
    effect_pc=static_cast<unsigned>(bytes.size());
    if(change==Change::kWrapperEffect)bytes.insert(bytes.end(),{0x29,0});
    early_exit_pc=emit_jump();
    target(start,static_cast<unsigned>(bytes.size()));
  }
  const auto protection_start=static_cast<unsigned>(bytes.size());
  if (wrapped) {
    // A live dispatch outside the close gives this wrapper a real handler.
    bytes.insert(bytes.end(),{static_cast<std::uint8_t>(abc::Opcode::kCALLARG0_IMM8),0});
    entry_pc=static_cast<unsigned>(bytes.size());
    bytes.push_back(0xd5);
  }
  auto first_pc=static_cast<unsigned>(bytes.size());
  if(change==Change::kUserTryObservation)
    bytes.insert(bytes.end(),{static_cast<std::uint8_t>(abc::Opcode::kCALLARG0_IMM8),0});
  const auto observation_end=static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(),{0x02,0x61,0});
  const auto boundary_pc=static_cast<unsigned>(bytes.size());
  // A spill of an entry value through the accumulator kills the private
  // definition without starting a new private value.
  if(change==Change::kForeignCopy)bytes.insert(bytes.end(),{0x60,2,0x61,0});
  // The separate loop wrapper ends before register-only restores. Replacing
  // one tail operation with a call must still require protection evidence.
  if(wrapped)bytes.insert(bytes.end(),{0x44,0x21,0x44,0x12});
  if(!relocated_tail && change==Change::kWrapperEffect) {
    effect_pc=static_cast<unsigned>(bytes.size());
    bytes.insert(bytes.end(),{0x29,0});
  }
  bytes.insert(bytes.end(),padding+1,0xd5);
  if(relocated_tail)target(emit_jump(),early_tail_pc);
  const auto port_pc=static_cast<unsigned>(bytes.size());
  if(relocated_tail)target(early_exit_pc,port_pc);
  auto last_pc=relocated_tail?early_exit_pc:port_pc-1;
  if(change==Change::kKilled){bytes.push_back(0x02);bytes.push_back(0x61);bytes.push_back(0);}
  if(change==Change::kDeadCopy || change==Change::kDeadCopyChain || change==Change::kLiveCopyChain || change==Change::kLiveOut || change==Change::kKilled){bytes.push_back(0x60);bytes.push_back(0);}
  if(change==Change::kDeadCopyChain || change==Change::kLiveCopyChain)bytes.insert(bytes.end(),{0x61,1,0x60,1});
  bytes.push_back((change==Change::kAccLiveOut || change==Change::kLiveOut || change==Change::kLiveCopyChain ||
      change==Change::kForeignCopy)?0x64:0x65);
  const auto handler_pc=static_cast<unsigned>(bytes.size());
  const bool protected_body=wrapped || change==Change::kUserTry || change==Change::kUserTryObservation || change==Change::kForgedUserTry;
  if(protected_body)bytes.insert(bytes.end(),{0x61,1,0x65});
  auto body=test::Body(bytes);
  if(protected_body) {
    abc::TryRegion user;user.offset={wrapped?protection_start:first_pc};
    user.length=wrapped?boundary_pc-protection_start:change==Change::kUserTryObservation?observation_end-first_pc:1;
    user.handler_count=1;
    abc::CatchHandler handler;handler.offset={handler_pc};handler.length=3;
    body.tries.push_back(user);body.handlers.push_back(handler);
  }
  if(change==Change::kExternalEntry) {
    // A live bypass goes into the middle of the private region.
    std::vector<std::uint8_t> extra{0x4f,5,0x02,0x61,0,0xd5,0xd5,0x65};
    body=test::Body(extra);first_pc=2;last_pc=6;
  }
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,kProfile,kFrame));
  IdfQuota work{kDefaultSemanticWork};
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,kFrame,work));
  const auto node=[&](unsigned pc,ExceptionPhase phase) {
    for(std::uint32_t n=0;n<flow.nodes.size();++n)if(flow.nodes[n].phase==phase && flow.instructions[flow.nodes[n].instruction.value].pc.value==pc)return ExceptionNodeId{n};
    Check(false);return ExceptionNodeId{};
  };
  const auto first=node(first_pc,ExceptionPhase::kBefore);
  const auto last=node(last_pc,ExceptionPhase::kCommit);
  CompletionEdge entry{node(entry_pc,ExceptionPhase::kCommit),0};
  if(change==Change::kExternalEntry) {
    const auto& source=flow.nodes[entry.source.value];
    for(std::uint8_t e=0;e<source.successor_count;++e)if(source.successors[e].target==first)entry.successor=e;
  }
  DerivedClose close{};
  close.entries.push_back({{entry,{PendingCompletionKind::kBreak,{},flow.nodes[last.value].successors[0].target}},entry.source});
  close.exits.push_back(CompletionEdge{last,0});
  if(change==Change::kWrapperEffect)close.exits.push_back(CompletionCallerExit{node(effect_pc,ExceptionPhase::kBefore)});
  if(change==Change::kUserTryObservation) {
    const auto& observed=flow.nodes[first.value];
    for(std::uint8_t e=0;e<observed.successor_count;++e)
      if(observed.successors[e].kind==ExceptionArcKind::kException)close.exits.push_back(CompletionEdge{first,e});
    Check(close.exits.size()==2);
  }
  CloseCompletionRegion region{};
  // Derive the actual reachability from the entry to the exit cut, rather
  // than a PC-ordered window (the production builder supplies the same cut).
  std::vector<bool> seen(flow.nodes.size());std::vector<ExceptionNodeId> todo{first};seen[first.value]=true;
  for(std::size_t i=0;i<todo.size();++i)if(todo[i]!=last)for(std::uint8_t e=0;e<flow.nodes[todo[i].value].successor_count;++e) {
    if(change==Change::kUserTryObservation && CompletionExit{CompletionEdge{todo[i],e}}==close.exits.back())continue;
    const auto next=flow.nodes[todo[i].value].successors[e].target;
    if(!seen[next.value]){seen[next.value]=true;todo.push_back(next);}
  }
  std::sort(todo.begin(),todo.end());for(const auto n:todo)region.members.push_back({n,CloseMemberRole::kScalar});
  const std::array incoming{close.entries[0].entry};
  const auto relation=std::get<CompletionRelation>(AnalyzeCompletionRelation(body,kProfile,kFrame,flow,ssa,incoming,close.exits));
  region.outcomes.emplace();for(const auto& leaving:relation.leaving)
    region.outcomes->leaving.push_back({leaving.entry,leaving.exit,leaving.pending,{}});
  if(change==Change::kDropExit)close.exits.clear();
  ExceptionPlan plan;IteratorProtocolScan scan;
  if(protected_body) {
    plan.layout=std::get<ExceptionRegions>(BuildExceptionRegions(body,flow));
    plan.regions.resize(plan.layout.regions.size());
    if(change==Change::kForgedUserTry) {
      IteratorRegionCandidate forged{};forged.region={0};forged.role=IteratorRegionRole::kReturnProtection;
      scan.regions.push_back(forged);
      region.members.front().role=CloseMemberRole::kReturnRead; // forged semantic role is insufficient too
    }
    if(wrapped) {
      IteratorRegionCandidate wrapper{};wrapper.region={0};wrapper.role=IteratorRegionRole::kEnclosingHandler;
      wrapper.read.operation={1};scan.regions.push_back(wrapper);
    }
  }
  const CloseBodyIndex index{&flow,{},{},nullptr,{},{}};
  const auto run=[&](SemanticBudget budget={},bool reverse=false){return ProveCloseBoundary(body,kProfile,flow,kFrame,plan,scan,close,region,budget,reverse,wrapped?&index:nullptr);};
  const auto result=run();
  if(change==Change::kDropExit){Check(std::holds_alternative<CloseCompletionFailure>(result));return;}
  Check(std::holds_alternative<CloseBoundaryProof>(result));
  const auto& proof=std::get<CloseBoundaryProof>(result);
  if(wrapped) {
    Check(proof.entry_coverage==CloseProofState::kVerified && proof.port_coverage==CloseProofState::kVerified);
    Check(proof.regions.empty() && proof.protected_ranges.empty());
    Check(proof.missing.has_value()==(change==Change::kWrapperEffect));
    if(proof.missing)Check(proof.missing->ownership_gap==CloseOwnershipGap::kUserTry);
    else {
      Check(proof.region_coverage==CloseProofState::kVerified && proof.private_state==CloseProofState::kVerified);
      Check(std::holds_alternative<CloseBoundaryProof>(run({proof.peak_bytes,proof.work})));
      std::cout<<"wrapper-tail "<<padding<<" bytes="<<proof.peak_bytes<<" work="<<proof.work<<'\n';
    }
    Check(proof.missing==std::get<CloseBoundaryProof>(run({},true)).missing);
    return;
  }
  if(change==Change::kLiveCopyChain || change==Change::kLiveOut || change==Change::kAccLiveOut || change==Change::kUserTryObservation || change==Change::kExternalEntry) {
    Check(proof.missing.has_value());
    if(change==Change::kLiveCopyChain || change==Change::kLiveOut || change==Change::kAccLiveOut)Check(proof.missing->ownership_gap==CloseOwnershipGap::kLiveOut);
    if(change==Change::kUserTryObservation)Check(proof.missing->ownership_gap==CloseOwnershipGap::kUserTry);
    if(change==Change::kExternalEntry)Check(proof.missing->kind==CloseCompletionError::kExternalEntry);
  } else Check(!proof.missing);
  Check(proof.entry_coverage==(change==Change::kExternalEntry?CloseProofState::kMissing:CloseProofState::kVerified));
  Check(proof.port_coverage==CloseProofState::kVerified);
  Check(proof.private_state==((change==Change::kLiveCopyChain || change==Change::kLiveOut || change==Change::kAccLiveOut)?CloseProofState::kMissing:CloseProofState::kVerified));
  if(change==Change::kUserTry || change==Change::kForgedUserTry) {
    Check(plan.layout.regions[0].inactive.has_value());
    Check(proof.regions.empty() && proof.enclosures.empty() &&
          proof.forwarding_enclosures.empty() && proof.protected_ranges.empty());
    Check(proof.region_coverage==CloseProofState::kVerified);
  }
  const auto reversed=std::get<CloseBoundaryProof>(run({},true));
  Check(proof.ports==reversed.ports && proof.unreachable_entries==reversed.unreachable_entries && proof.private_slots==reversed.private_slots && proof.missing==reversed.missing);
  Check(proof.private_slots==std::vector<ClosePrivateSlot>{{},{abc::RegisterId{0}}});
  Check(!proof.ports.empty());
  if(change==Change::kNone) {
    Check(std::holds_alternative<CloseBoundaryProof>(run({proof.peak_bytes,proof.work})));
    Check(std::get<CloseCompletionFailure>(run({proof.peak_bytes-1,proof.work})).kind==CloseCompletionError::kResourceLimit);
    Check(std::get<CloseCompletionFailure>(run({proof.peak_bytes,proof.work-1})).kind==CloseCompletionError::kWorkLimit);
    std::cout<<padding<<" bytes="<<proof.peak_bytes<<" work="<<proof.work<<'\n';
  }
}
void MissingExceptionEdge() {
  auto body=test::Body({0x29,0,0x65,0x61,0,0x65});
  abc::TryRegion region;region.offset={0};region.length=2;region.handler_count=1;
  abc::CatchHandler handler;handler.offset={3};handler.length=3;
  body.tries.push_back(region);body.handlers.push_back(handler);
  auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,kProfile,kFrame));
  bool changed=false;
  for(auto& node:flow.nodes)if(node.phase==ExceptionPhase::kBefore && flow.instructions[node.instruction.value].pc.value==0) {
    Check(node.successor_count==2);--node.successor_count;changed=true;
  }
  Check(changed);
  const auto result=ProveCloseBoundary(body,kProfile,flow,kFrame,{}, {}, {}, {}, {},false);
  Check(std::get<CloseCompletionFailure>(result).kind==CloseCompletionError::kCorrespondence);
}
enum class ForwardingHandler { kSame, kSplit, kReplace, kEffect };
void ForwardingProtection(ForwardingHandler kind, unsigned copies, bool enclosing = false) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr std::array<std::uint8_t, 2> kThrowBytes{
      static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)};
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDTRUE)};
  const abc::CodeOffset original{static_cast<std::uint32_t>(bytes.size())};
  bytes.insert(bytes.end(), kThrowBytes.begin(), kThrowBytes.end());
  const abc::CodeOffset handler_pc{static_cast<std::uint32_t>(bytes.size())};
  bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 0, byte(Op::kPOPLEXENV)});
  for (unsigned i = 0; i < copies; ++i)
    bytes.insert(bytes.end(), {byte(Op::kMOV_V8_V8), 1, 0, byte(Op::kMOV_V8_V8), 0, 1});
  if (kind == ForwardingHandler::kEffect) {
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0, byte(Op::kCALLARG0_IMM8), 0});
  }
  if (kind == ForwardingHandler::kReplace) bytes.push_back(byte(Op::kLDNULL));
  else bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 0});
  if (kind == ForwardingHandler::kSplit) {
    bytes.insert(bytes.end(), {byte(Op::kJEQZ_IMM8), 2 + kThrowBytes.size()});
    bytes.insert(bytes.end(), kThrowBytes.begin(), kThrowBytes.end());
  }
  bytes.insert(bytes.end(), kThrowBytes.begin(), kThrowBytes.end());
  const auto cleanup_end = static_cast<std::uint32_t>(bytes.size());
  if (enclosing) bytes.push_back(byte(Op::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion protected_throw;
  protected_throw.offset = original;
  protected_throw.length = kThrowBytes.size();
  protected_throw.handler_count = 1;
  body.tries.push_back(protected_throw);
  abc::CatchHandler handler;
  handler.offset = handler_pc;
  handler.length = cleanup_end - handler_pc.value;
  body.handlers.push_back(handler);
  if (enclosing) {
    abc::TryRegion outer = protected_throw;
    outer.length = cleanup_end - original.value;
    outer.first_handler = 1;
    body.tries.push_back(outer);
    handler.offset = {cleanup_end};
    handler.length = 1;
    body.handlers.push_back(handler);
  }

  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 3, {}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, kProfile, frame.registers));
  IdfQuota quota(kDefaultSemanticWork);
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, quota));
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}, quota, {}, PendingExceptionValues::kLanguage));
  const auto checked = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, checked, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto plan = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto forwarding = std::get<ExceptionForwarding>(AnalyzeExceptionForwarding(graph));
  const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
  Check(plan.regions.size() == (enclosing ? 2 : 1) && plan.regions.front().binding);
  const auto binding = *plan.regions.front().binding;
  const bool same = kind == ForwardingHandler::kSame || kind == ForwardingHandler::kSplit;
  const auto route = forwarding.ForCatch(binding, identities.canonical);
  Check(route.has_value() == same);
  if (route) {
    Check(route->destination.has_value() == enclosing);
    if (enclosing) Check(route->destination->entry == plan.regions[1].binding->block);
  }

  ExceptionNodeId throwing, previous;
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    const auto pc = flow.instructions[node.instruction.value].pc;
    if (pc == original && node.phase == ExceptionPhase::kBefore) throwing = {n};
    if (pc.value + 1 == original.value && node.phase == ExceptionPhase::kCommit) previous = {n};
  }
  const CompletionEdge exit{throwing, 0};
  Check(flow.nodes[throwing.value].successor_count == 1 &&
        flow.nodes[throwing.value].successors[0].kind == ExceptionArcKind::kException);
  const auto original_catch = flow.nodes[throwing.value].successors[0].target;
  Check(flow.nodes[original_catch.value].phase == ExceptionPhase::kCatch);
  DerivedClose close{};
  const CompletionEntry incoming{{previous, 0},
      {PendingCompletionKind::kThrow, *ssa.Write(previous), CompletionCaller{}}};
  close.entries.push_back({incoming, previous});
  close.exits.push_back(exit);
  CloseCompletionRegion region{};
  region.members.push_back({throwing, CloseMemberRole::kScalar});
  const auto relation = std::get<CompletionRelation>(AnalyzeCompletionRelation(
      body, kProfile, frame.registers, flow, ssa, std::span(&incoming, 1), close.exits));
  region.outcomes.emplace();
  for (const auto& leaving : relation.leaving)
    region.outcomes->leaving.push_back({leaving.entry, leaving.exit, leaving.pending, {}});
  const CloseBodyIndex index{&flow, {}, {}, nullptr, {}, {}, nullptr,
      CompletionReplay::kAwaits, {}, &forwarding, identities.canonical};
  const auto result = ProveCloseBoundary(
      body, kProfile, flow, frame.registers, plan, {}, close, region, {}, false, &index);
  const auto& proof = std::get<CloseBoundaryProof>(result);
  Check(proof.ports.size() == 1 && proof.ports.front().exit == CompletionExit{exit});
  // An outer ordinary handler still owns its protection independently. The
  // inner forwarding certificate cannot admit the outer user range.
  Check(proof.missing.has_value() == (!same || enclosing));
  if (proof.missing) Check(proof.missing->ownership_gap == CloseOwnershipGap::kUserTry);
  Check(proof.forwarding_enclosures.size() == (same ? 1 : 0) && proof.enclosures.empty());
  if (same) Check(proof.forwarding_enclosures.front() == TryId{0});
}
}
int main() {
  MissingExceptionEdge();
  for (const auto kind : {ForwardingHandler::kSame, ForwardingHandler::kReplace, ForwardingHandler::kEffect})
    for (const unsigned copies : {0U, 1U, 201U}) ForwardingProtection(kind, copies);
  ForwardingProtection(ForwardingHandler::kSplit, 1);
  ForwardingProtection(ForwardingHandler::kSplit, 1, true);
  Case(0,Change::kWrapperTail);Case(0,Change::kWrapperEffect);
  Case(0,Change::kWrapperTail,true);Case(0,Change::kWrapperEffect,true);
  for(const auto change:{Change::kNone,Change::kDeadCopy,Change::kDeadCopyChain,Change::kLiveCopyChain,Change::kLiveOut,Change::kAccLiveOut,Change::kForeignCopy,Change::kKilled,Change::kExternalEntry,Change::kUserTry,Change::kUserTryObservation,Change::kForgedUserTry,Change::kDropExit})Case(0,change);
  for(unsigned n:{200,201,400,800}){Case(n,Change::kNone);Case(n,Change::kDeadCopyChain);Case(n,Change::kLiveCopyChain);Case(n,Change::kWrapperTail);Case(n,Change::kWrapperTail,true);}
}
