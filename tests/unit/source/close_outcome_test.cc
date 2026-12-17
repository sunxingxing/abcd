// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/close_completion.h"
#include "../../../src/analysis/completion_relation_inputs.h"
#include "abcd/analysis/close_outcome_relation.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>
#include <optional>
#include <string_view>

using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
using test::Check;
namespace {
ExceptionNodeId Node(const ExceptionFlow& flow, unsigned pc, ExceptionPhase phase) {
  for(std::uint32_t n=0;n<flow.nodes.size();++n)
    if(flow.nodes[n].phase==phase && flow.instructions[flow.nodes[n].instruction.value].pc.value==pc) return {n};
  Check(false);return {};
}
enum class Mutation { kNone,kRegisters,kSplitDone,kNonNullish,kNull,kAliasSentinel,kNotEqual,kStrictEqual,kStrictNotEqual };
// Offsets checked against ark_disasm for iterator_protocol. Keep the expected
// invocation and sentinel branch independent of the outcome analysis.
struct Sites {
  unsigned read, call;
  std::optional<unsigned> sentinel;
};
struct Layout {
  std::array<Sites,3> ordinary;
  Sites throwing;
  unsigned done, throw_done, pad, throw_pad, undefined, comparison, sentinel_load, alias_register, sentinel_compare;
  unsigned first_register, second_register;
};
constexpr Layout baseline{
  {{{105,121,142},{196,212,233},{271,287,{}}}}, {96,112,{}},
  56,56,97,89,113,114,130,10,139,7,15};
constexpr Layout optimized{
  {{{98,113,144},{183,197,224},{255,269,{}}}}, {66,80,{}},
  55,41,90,64,104,105,139,3,141,1,2};
void Method(const Layout& layout,const IteratorKeyInput& file,const abc::MethodInfo& method,unsigned padding=0,Mutation mutation=Mutation::kNone) {
  auto body=std::get<abc::MethodBody>(abc::DecodeMethodBody(file.file,file.header.profile,*method.code));
  if(mutation==Mutation::kSplitDone) {
    const auto end=body.instructions.back().offset.value+body.instructions.back().decoded.size;
    const auto at=std::find_if(body.instructions.begin(),body.instructions.end(),[&](const auto& i){return i.offset.value==(method.offset.value==423?layout.done:layout.throw_done);});
    const auto target=*at->branch_target;
    auto jump=test::Body({0x98,0,0,0,0}).instructions.front();jump.offset={end};
    jump.branch_target=target;
    jump.decoded.branch_delta=std::int64_t(jump.branch_target->value)-end;
    jump.decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*jump.decoded.branch_delta);
    at->branch_target=abc::CodeOffset{end};at->decoded.branch_delta=std::int64_t(end)-at->offset.value;
    at->decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*at->decoded.branch_delta);
    body.instructions.push_back(jump);
  }
  if(mutation!=Mutation::kNone)for(auto& i:body.instructions) {
    if(i.offset.value==layout.undefined && (mutation==Mutation::kNonNullish || mutation==Mutation::kNull))
      i.decoded=test::Body({static_cast<std::uint8_t>(mutation==Mutation::kNull?0x01:0x02)}).instructions.front().decoded;
    if(i.offset.value==layout.sentinel_load && mutation==Mutation::kAliasSentinel)i.decoded.operands[0].raw_bits=layout.alias_register;
    if(i.offset.value==layout.comparison) {
      if(mutation==Mutation::kNotEqual)i.decoded.opcode=abc::Opcode::kNOTEQ_IMM8_V8;
      if(mutation==Mutation::kStrictEqual)i.decoded.opcode=abc::Opcode::kSTRICTEQ_IMM8_V8;
      if(mutation==Mutation::kStrictNotEqual)i.decoded.opcode=abc::Opcode::kSTRICTNOTEQ_IMM8_V8;
    }
    if(mutation==Mutation::kRegisters)for(auto& operand:i.decoded.operands)
      if(operand.kind==abc::OperandKind::kRegister) {
        const auto first=layout.first_register,second=layout.second_register;
        if(operand.raw_bits==first)operand.raw_bits=second;else if(operand.raw_bits==second)operand.raw_bits=first;
      }
  }

  if(padding) {
    // Grow the actually traversed close path, not merely an unreachable or
    // pre-entry prefix. Test-only PCs identify the existing fixture boundary.
    const auto at=method.offset.value==423?layout.pad:layout.throw_pad;
    const auto shift=[&](std::uint32_t pc){return pc>=at?pc+padding:pc;};
    for(auto& i:body.instructions) {
      i.offset.value=shift(i.offset.value);
      if(i.branch_target){i.branch_target->value=shift(i.branch_target->value);i.decoded.branch_delta=std::int64_t(i.branch_target->value)-i.offset.value;}
    }
    for(auto& t:body.tries){const auto end=shift(t.offset.value+t.length);t.offset.value=shift(t.offset.value);t.length=end-t.offset.value;}
    for(auto& h:body.handlers){const auto end=shift(h.offset.value+h.length);h.offset.value=shift(h.offset.value);h.length=end-h.offset.value;}
    const auto nop=test::Body({0xd5}).instructions.front();
    const auto pos=std::lower_bound(body.instructions.begin(),body.instructions.end(),at,[](const auto& i,unsigned pc){return i.offset.value<pc;});
    const auto first=pos-body.instructions.begin();body.instructions.insert(pos,padding,nop);
    for(unsigned i=0;i<padding;++i)body.instructions[first+i].offset={at+i};
  }
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,method.code->arguments,{}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,file.header.profile,frame.registers, {},&frame));

  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  std::vector<EntryValueFact> entries;
  for(std::uint32_t v=0;v<ssa.Values().size();++v)
    if(std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
      if(const auto* reg=std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);reg && reg->value>=method.code->registers)
        entries.push_back({{v},ValueKinds::Language()});
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,
      PendingExceptionValues::kLanguage,{}, {},CallResultValues::kLanguage,FrameReceiver::kInitialized));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values,nullptr,ExceptionInputDomain::kHoleTransport));
  const PhasedValueInput input{flow,ssa,env,values,proof,frame};
  const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto keys=std::get<IteratorKeys>(ResolveIteratorKeys(file,method.offset,graph));
  const auto scan=std::get<IteratorProtocolScan>(ScanIteratorProtocols(graph,input,regions,keys));
  const auto derived=std::get<CloseEntries>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan));
  if (method.offset.value == 423 && (mutation == Mutation::kNone ||
      mutation == Mutation::kRegisters || mutation == Mutation::kSplitDone)) {
    auto summary = std::get<CloseCompletionSummary>(AnalyzeCloseCompletion(
        body, file.header.profile, graph, input, regions, keys, scan));
    unsigned bypassed = 0, taken = 0;
    CloseMember* reached_throw = nullptr;
    for (auto& region : summary.regions) {
      if (!region.outcomes) continue;
      const auto& events = region.outcomes->events;
      for (auto& member : region.members) {
        const auto& phase = flow.nodes[member.node.value];
        if (phase.phase != ExceptionPhase::kBefore || member.role != CloseMemberRole::kCompletion)
          continue;
        if (!std::holds_alternative<ThrowOperation>(flow.instructions[phase.instruction.value].operation))
          continue;
        const bool visited = std::ranges::binary_search(events, member.node, {}, &CloseEventFact::node);
        Check(member.infeasible != visited);
        if (visited) {
          ++taken;
          reached_throw = &member;
        } else {
          ++bypassed;
        }
      }
    }
    Check(bypassed > 0 && taken > 0 && reached_throw);
    const auto verify = [&] {
      return VerifyCloseCompletion(body, file.header.profile, graph, input, regions, keys, scan, summary);
    };
    Check(std::holds_alternative<std::uint64_t>(verify()));
    reached_throw->infeasible = true;
    Check(std::get<CloseCompletionFailure>(verify()).kind == CloseCompletionError::kCorrespondence);
  }
  const CompletionRelationInputs inputs(body, file.header.profile, frame.registers,
      flow, ssa, CompletionReplay::kAwaits, CloseOutcomeQuery{}.exceptions);
  for(const auto& c:derived.closes) {
    const auto read=graph.phases[graph.ops[c.read.value].block.value].input;
    const auto read_offset=flow.instructions[flow.nodes[read.value].instruction.value].pc.value-padding;
    const auto rows=method.offset.value==423?std::span<const Sites>(layout.ordinary):std::span<const Sites>(&layout.throwing,1);
    const auto site=std::ranges::find(rows,read_offset,&Sites::read);
    Check(site!=rows.end());
    std::optional<ExceptionNodeId> call;
    for(std::uint32_t o=0;o<graph.ops.size();++o) {
      const auto& v=graph.ops[o];if(!std::holds_alternative<ValueInvoke>(v.operation))continue;
      // Test oracle locates the actual fixture call independently by its PC.
      const auto n=graph.phases[v.block.value].input;
      const auto pc=flow.instructions[flow.nodes[n.value].instruction.value].pc.value;
      if(pc==site->call+padding)call=n;
    }
    Check(call.has_value());
    std::vector<CompletionEntry> incoming;for(const auto& e:c.entries)incoming.push_back(e.entry);
    auto analyzed=AnalyzeCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits);
    Check(std::holds_alternative<CloseOutcomeRelation>(analyzed));
    const auto& relation=std::get<CloseOutcomeRelation>(analyzed);
    const CloseOutcomeQuery query{read, *call};
    const auto shared = std::get<CloseOutcomeRelation>(AnalyzeCloseOutcomeRelation(
        body, file.header.profile, frame.registers, flow, ssa, query, incoming, c.exits, CompletionReplay::kAwaits, &inputs));
    Check(shared.arrivals == relation.arrivals && shared.leaving == relation.leaving &&
          shared.events == relation.events && shared.comparisons == relation.comparisons &&
          shared.catch_payloads == relation.catch_payloads);
    Check(std::holds_alternative<CompletionRelationCost>(VerifyCloseOutcomeRelation(
        body, file.header.profile, frame.registers, flow, ssa, query, incoming, c.exits,
        relation, CompletionReplay::kAwaits, &inputs)));
    auto other_policy = query;
    other_policy.exceptions = query.exceptions == ExternalExceptionPolicy::kPinnedRuntime
        ? ExternalExceptionPolicy::kNoHoleV1 : ExternalExceptionPolicy::kPinnedRuntime;
    Check(std::get<CompletionRelationFailure>(AnalyzeCloseOutcomeRelation(
        body, file.header.profile, frame.registers, flow, ssa, other_policy, incoming,
        c.exits, CompletionReplay::kAwaits, &inputs)).kind == CompletionRelationError::kInput);
    if(method.offset.value==423 && mutation==Mutation::kNone &&
        flow.instructions[flow.nodes[read.value].instruction.value].pc.value==layout.ordinary.back().read+padding) {
      const auto& guard=flow.nodes[c.predicate.value];
      Check(guard.successor_count==2);
      const auto bypass=std::find_if(guard.successors.begin(),
          guard.successors.begin()+guard.successor_count,
          [](const auto& edge){return edge.kind==ExceptionArcKind::kTaken;});
      Check(bypass!=guard.successors.begin()+guard.successor_count);
      const CloseOutcomeQuery guarded{read,*call,ExternalExceptionPolicy::kPinnedRuntime,
          CompletionEdge{c.predicate,static_cast<std::uint8_t>(bypass-guard.successors.begin())}};
      Check(c.guard_bypass==guarded.guard_bypass);
      const auto replay=AnalyzeCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,
          guarded,incoming,c.exits);
      Check(std::holds_alternative<CloseOutcomeRelation>(replay));
      const auto& observed=std::get<CloseOutcomeRelation>(replay);
      const auto skipped=std::find_if(observed.leaving.begin(),observed.leaving.end(),
          [](const auto& exit){return exit.outcome.kind==CloseOutcomeKind::kGuardBypass;});
      Check(skipped!=observed.leaving.end());
      Check(skipped->outcome.gap==CloseOutcomeGap::kNone && skipped->outcome.event==c.predicate &&
          !skipped->outcome.exception && skipped->pending==incoming[skipped->entry].pending);
      Check(std::holds_alternative<CompletionRelationCost>(VerifyCloseOutcomeRelation(body,
          file.header.profile,frame.registers,flow,ssa,guarded,incoming,c.exits,observed)));
      auto wrong_arm=guarded;
      wrong_arm.guard_bypass->successor=static_cast<std::uint8_t>(1-guarded.guard_bypass->successor);
      Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,
          file.header.profile,frame.registers,flow,ssa,wrong_arm,incoming,c.exits,observed)));
      auto wrong_entries=derived;
      wrong_entries.closes[&c-derived.closes.data()].guard_bypass=*wrong_arm.guard_bypass;
      Check(std::get<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,
          regions,keys,scan,wrong_entries)).kind==CloseEntryError::kCorrespondence);
      auto nonbranch=guarded;
      nonbranch.guard_bypass=CompletionEdge{read,0};
      Check(std::get<CompletionRelationFailure>(AnalyzeCloseOutcomeRelation(body,file.header.profile,
          frame.registers,flow,ssa,nonbranch,incoming,c.exits)).kind==CompletionRelationError::kInput);
      const PendingCompletion pending_return{PendingCompletionKind::kReturn,SsaValueId{3},CompletionCaller{}};
      auto nonthrow=*skipped;
      nonthrow.pending=pending_return;
      Check(ClosePriorityMismatch(pending_return,nonthrow)==ClosePriorityReason::kGuardBypass);
    }
    if(!padding && mutation==Mutation::kNone) {
      // Entry order cannot turn a path-local fact into an all-state proof.
      auto reversed=incoming;std::reverse(reversed.begin(),reversed.end());
      const auto replay=AnalyzeCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},reversed,c.exits);
      Check(std::holds_alternative<CloseOutcomeRelation>(replay));
      Check(std::get<CloseOutcomeRelation>(replay).events==relation.events);
    }
    if(incoming.front().pending.kind!=PendingCompletionKind::kThrow)Check(!relation.comparisons.empty());
    const auto verified=VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,relation);
    Check(std::holds_alternative<CompletionRelationCost>(verified));
    constexpr auto kNativeKinds=static_cast<unsigned>(CloseOutcomeKind::kPrimitiveResult);
    std::array<bool,kNativeKinds+1> kinds{};
    std::vector<CompletionLeaving> projection;
    bool sentinel=false;
    for(const auto& x:relation.leaving) {
      const auto kind=static_cast<unsigned>(x.outcome.kind);
      if(kind<kinds.size())kinds[kind]=true;
      sentinel|=x.outcome.gap==CloseOutcomeGap::kSentinelPath;
      projection.push_back({x.entry,x.exit,x.pending});
      if(x.outcome.kind==CloseOutcomeKind::kGetterThrow || x.outcome.kind==CloseOutcomeKind::kCallThrow ||
          x.outcome.kind==CloseOutcomeKind::kPrimitiveResult) {
        Check(x.outcome.event && x.outcome.exception);
        Check(*x.outcome.exception==CompletionPayload{CompletionExceptionValue{*x.outcome.event}});
      }
      if(incoming[x.entry].pending.kind!=PendingCompletionKind::kThrow &&
          (x.outcome.kind==CloseOutcomeKind::kGetterThrow || x.outcome.kind==CloseOutcomeKind::kCallThrow) &&
          (x.pending.kind!=PendingCompletionKind::kThrow || x.pending.payload!=*x.outcome.exception))
        Check(x.outcome.gap==CloseOutcomeGap::kSentinelPath);
      if(x.outcome.gap==CloseOutcomeGap::kNone &&
          (x.outcome.kind==CloseOutcomeKind::kSuccessObject || x.outcome.kind==CloseOutcomeKind::kMissingOrNullish))
        Check(x.pending==incoming[x.entry].pending);
      if(!padding && mutation==Mutation::kNone)
      std::cout<<"m="<<method.offset.value<<" read="<<flow.instructions[flow.nodes[read.value].instruction.value].pc.value
        <<" entry="<<x.entry<<" kind="<<unsigned(x.pending.kind)<<" outcome="<<unsigned(x.outcome.kind)
        <<" event="<<(x.outcome.event?flow.instructions[flow.nodes[x.outcome.event->value].instruction.value].pc.value:UINT32_MAX)
        <<" gap="<<unsigned(x.outcome.gap)<<'\n';
    }
    std::sort(projection.begin(),projection.end());projection.erase(std::unique(projection.begin(),projection.end()),projection.end());
    Check(std::includes(c.relation.leaving.begin(),c.relation.leaving.end(),projection.begin(),projection.end()));
    const auto read_pc=flow.instructions[flow.nodes[read.value].instruction.value].pc.value;
    const bool ordinary=mutation==Mutation::kNone || mutation==Mutation::kRegisters || mutation==Mutation::kSplitDone || mutation==Mutation::kNull;
    if(method.offset.value==423 && !padding && read_pc==layout.ordinary.front().read) {
      const auto fact_at=[&](unsigned pc){return std::find_if(relation.comparisons.begin(),relation.comparisons.end(),[&](const auto& f){
        return flow.instructions[flow.nodes[f.node.value].instruction.value].pc.value==pc;});};
      const auto nullish=fact_at(layout.comparison);
      Check((nullish!=relation.comparisons.end())==(mutation!=Mutation::kNonNullish));
      if(nullish!=relation.comparisons.end())Check(nullish->kind==ComparisonProofKind::kNullishOperand);
      if(mutation==Mutation::kAliasSentinel)Check(fact_at(layout.sentinel_compare)==relation.comparisons.end());
      else {
        const auto hole=fact_at(layout.sentinel_compare);Check(hole!=relation.comparisons.end());
        Check(hole->left==ComparisonDomain::kHole && hole->right==ComparisonDomain::kHole && hole->equal==true);
      }
      const auto bad_pc=mutation==Mutation::kNonNullish?layout.comparison:layout.sentinel_compare;
      Check(std::any_of(relation.leaving.begin(),relation.leaving.end(),[&](const auto& x){
        return x.outcome.gap==CloseOutcomeGap::kOtherException && x.outcome.event &&
          flow.instructions[flow.nodes[x.outcome.event->value].instruction.value].pc.value==bad_pc;}));
    }
    if(ordinary && incoming.front().pending.kind!=PendingCompletionKind::kThrow) {
      for(unsigned k=1;k<kinds.size();++k)Check(kinds[k]);
      Check(sentinel);
      for(const auto& x:relation.leaving)if(x.outcome.gap==CloseOutcomeGap::kSentinelPath) {
        Check(x.outcome.uncertain_at.has_value());
        Check(flow.instructions[flow.nodes[x.outcome.uncertain_at->value].instruction.value].pc.value==site->sentinel.value()+padding);
      }
      const auto uncertain=std::find_if(relation.leaving.begin(),relation.leaving.end(),[](const auto& x){return x.outcome.gap==CloseOutcomeGap::kSentinelPath;});
      auto cleared=relation;cleared.leaving[uncertain-relation.leaving.begin()].outcome.gap=CloseOutcomeGap::kNone;
      Check(std::get<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,cleared)).kind==CompletionRelationError::kCorrespondence);
      // A caught close error must keep the throwing site's identity, not the
      // entry's Break/Return payload. The conservative Hole branch is labelled.
      for(const auto kind:{CloseOutcomeKind::kGetterThrow,CloseOutcomeKind::kCallThrow,CloseOutcomeKind::kPrimitiveResult}) {
        const auto good=std::find_if(relation.leaving.begin(),relation.leaving.end(),[&](const auto& x){
          return x.outcome.kind==kind && x.pending.kind==PendingCompletionKind::kThrow &&
              x.outcome.exception && x.pending.payload==*x.outcome.exception;});
        Check(good!=relation.leaving.end());
        auto replaced=relation;
        replaced.leaving[good-relation.leaving.begin()].pending.payload=incoming[good->entry].pending.payload;
        Check(std::get<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,replaced)).kind==CompletionRelationError::kCorrespondence);
      }
      const auto primitive=std::find_if(relation.leaving.begin(),relation.leaving.end(),[](const auto& x){return x.outcome.kind==CloseOutcomeKind::kPrimitiveResult;});
      auto success=relation;success.leaving[primitive-relation.leaving.begin()].outcome.kind=CloseOutcomeKind::kSuccessObject;
      Check(std::get<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,success)).kind==CompletionRelationError::kCorrespondence);
    }
    auto bad=relation;Check(!bad.leaving.empty());
    if(!bad.comparisons.empty()) {
      bad.comparisons.front().left=bad.comparisons.front().left==ComparisonDomain::kUnknown?ComparisonDomain::kHole:ComparisonDomain::kUnknown;
      Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,bad)));
    }
    bad=relation;
    bad.leaving[0].outcome.kind=bad.leaving[0].outcome.kind==CloseOutcomeKind::kSuccessObject?
        CloseOutcomeKind::kPrimitiveResult:CloseOutcomeKind::kSuccessObject;
    Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,bad)));
    bad=relation;bad.leaving[0].outcome.exception=incoming[bad.leaving[0].entry].pending.payload;
    Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,bad)));
    bad=relation;bad.leaving[0].pending.payload=CompletionEntryPayload{99};
    Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits,bad)));

    Check(std::holds_alternative<CloseOutcomeRelation>(AnalyzeCloseOutcomeRelation(body,file.header.profile,frame.registers,flow,ssa,{read,*call},incoming,c.exits)));
  }

}
void PriorityTable() {
  for(const auto kind:{PendingCompletionKind::kBreak,PendingCompletionKind::kContinue,PendingCompletionKind::kReturn}) {
    PendingCompletion entry{kind,{},ExceptionNodeId{9}};
    if(kind==PendingCompletionKind::kReturn){entry.payload=SsaValueId{3};entry.target=CompletionCaller{};}
    CloseOutcomeLeaving bypass{0,CompletionCallerExit{{12}},entry,
        {CloseOutcomeKind::kGuardBypass,ExceptionNodeId{5},{}}};
    Check(ClosePriorityMismatch(entry,bypass)==ClosePriorityReason::kGuardBypass);
    Check(!ClosePriorityMismatch(entry,bypass,CloseActivationProof::kCompletionPorts));
    bypass.pending.target=ExceptionNodeId{19};
    Check(ClosePriorityMismatch(entry,bypass,CloseActivationProof::kCompletionPorts)==
        ClosePriorityReason::kExpectedOriginal);
    bypass.outcome.event.reset();
    Check(ClosePriorityMismatch(entry,bypass,CloseActivationProof::kCompletionPorts)==
        ClosePriorityReason::kGuardBypass);
    for(const auto outcome:{CloseOutcomeKind::kSuccessObject,CloseOutcomeKind::kMissingOrNullish,
        CloseOutcomeKind::kGetterThrow,CloseOutcomeKind::kCallThrow,CloseOutcomeKind::kPrimitiveResult}) {
      CloseOutcomeLeaving x{0,CompletionCallerExit{{12}},entry,{outcome,ExceptionNodeId{5},{}}};
      if(outcome==CloseOutcomeKind::kGetterThrow || outcome==CloseOutcomeKind::kCallThrow || outcome==CloseOutcomeKind::kPrimitiveResult) {
        x.outcome.exception=CompletionExceptionValue{{5}};
        x.pending={PendingCompletionKind::kThrow,*x.outcome.exception,CompletionCaller{}};
      }
      Check(!ClosePriorityMismatch(entry,x));
      auto bad=x;
      if(x.outcome.exception) {
        bad.pending.payload=entry.payload;
        Check(ClosePriorityMismatch(entry,bad)==(outcome==CloseOutcomeKind::kPrimitiveResult?
            ClosePriorityReason::kExpectedTypeError:ClosePriorityReason::kExpectedCloseError));
        bad=x;bad.outcome.exception=entry.payload;
        Check(ClosePriorityMismatch(entry,bad).has_value());
        bad=x;bad.outcome.kind=CloseOutcomeKind::kSuccessObject;
        Check(ClosePriorityMismatch(entry,bad)==ClosePriorityReason::kExpectedOriginal);
      } else {
        bad.pending={PendingCompletionKind::kThrow,CompletionExceptionValue{{5}},CompletionCaller{}};
        Check(ClosePriorityMismatch(entry,bad)==ClosePriorityReason::kExpectedOriginal);
      }
      bad=x;bad.outcome.gap=CloseOutcomeGap::kSentinelPath;
      Check(ClosePriorityMismatch(entry,bad)==ClosePriorityReason::kSentinelPath);
    }
  }
  const PendingCompletion thrown{PendingCompletionKind::kThrow,SsaValueId{7},CompletionCaller{}};
  CloseOutcomeLeaving x{0,CompletionCallerExit{{12}},thrown,{CloseOutcomeKind::kGetterThrow,ExceptionNodeId{5},CompletionExceptionValue{{5}}}};
  Check(!ClosePriorityMismatch(thrown,x));x.pending.payload=*x.outcome.exception;
  Check(ClosePriorityMismatch(thrown,x)==ClosePriorityReason::kExpectedOriginal);
}

}
int main(int argc,char** argv) {
  Check(argc==2 || (argc==3 && std::string_view(argv[2])=="--o1"));PriorityTable();
  const auto& layout=argc==3?optimized:baseline;
  const auto file=std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  const auto hash=std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header=std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size));
  const auto index=std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
  unsigned tested=0;
  for(const auto& method:index.methods) if(method.offset.value==423 || method.offset.value==451) {
    ++tested;
    Method(layout,{*file,header,index},method);
    Method(layout,{*file,header,index},method,0,Mutation::kRegisters);
    Method(layout,{*file,header,index},method,0,Mutation::kSplitDone);
    for(unsigned n:{200,201,400,800})Method(layout,{*file,header,index},method,n);
    if(method.offset.value==423)for(const auto m:{Mutation::kNonNullish,Mutation::kNull,Mutation::kAliasSentinel,
        Mutation::kNotEqual,Mutation::kStrictEqual,Mutation::kStrictNotEqual})Method(layout,{*file,header,index},method,0,m);

  }
  Check(tested==2);
}
