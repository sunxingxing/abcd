// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Read-only standalone certificate diagnostic. No production admission hook.
#include "../../../src/source/close_completion.h"
#include "../../../src/source/exception_control.h"
#include "../../../src/source/for_of_evaluation.h"
#include "../../../src/source/for_of_emission.h"
#include "../../../src/source/forward_control.h"
#include "../../../src/source/exception_forwarding.h"
#include "../../../src/analysis/value_edits.h"
#include "abcd/source/async_completion.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/exception_captures.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/abc/call_type.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <iostream>
#include <algorithm>
#include <type_traits>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
struct Refused {};
enum class ExtraAdvanceInput { kParameter, kLiteral };
void AddAdvanceInput(abc::MethodBody& body, const abc::FrameLayout& frame, ExtraAdvanceInput input) {
  // This fixture's first zero-argument receiver call is the step. Route the
  // original choose-false edge through a foreign definition of its callee.
  // Initial-next and throwing-close paths still reach the same invocation.
  const auto step=std::find_if(body.instructions.begin(),body.instructions.end(),[](const auto& instruction) {
    return instruction.decoded.opcode==abc::Opcode::kCALLTHIS0_IMM8_V8;
  });
  test::Check(step!=body.instructions.end() && step!=body.instructions.begin());
  const auto& load=*(step-1);
  test::Check(load.decoded.opcode==abc::Opcode::kLDA_V8);
  const auto slot=static_cast<std::uint8_t>(load.decoded.operands[0].raw_bits);
  const auto choose=std::find_if(step+1,body.instructions.end(),[](const auto& instruction) {
    return instruction.decoded.opcode==abc::Opcode::kCALLARG1_IMM8_V8;
  });
  test::Check(choose!=body.instructions.end() && body.instructions.end()-choose>2);
  const auto backedge=choose+2;
  test::Check(backedge->branch_target && (backedge->decoded.opcode==abc::Opcode::kJNEZ_IMM8 ||
      backedge->decoded.opcode==abc::Opcode::kJNEZ_IMM16));
  test::Check(backedge+1!=body.instructions.end());
  const auto destination=*backedge->branch_target;
  const auto insertion=(backedge+1)->offset.value;
  auto offset=insertion;
  test::Check(frame.parameters!=0 && frame.first_parameter.value<=UINT8_MAX);
  const auto first=static_cast<std::uint8_t>(frame.first_parameter.value);
  constexpr std::uint8_t kMov=0x45,kLoadUndefined=0x00,kStore=0x61,kJump=0x98;
  auto tail=input==ExtraAdvanceInput::kParameter
      ? test::Body({kMov,slot,first,kJump,0,0,0,0})
      : test::Body({kLoadUndefined,kStore,slot,kJump,0,0,0,0});
  for(auto& instruction:tail.instructions) {
    instruction.offset=abc::CodeOffset{offset};
    offset+=instruction.decoded.size;
  }
  const auto shift=[&](std::uint32_t pc){return pc<insertion?pc:pc+offset-insertion;};
  const auto branch=[](abc::BodyInstruction& instruction,abc::CodeOffset target) {
    instruction.branch_target=target;
    const auto delta=std::int64_t(target.value)-instruction.offset.value;
    auto& operand=instruction.decoded.operands.front();
    const auto limit=std::int64_t{1}<<(operand.width_bits-1);
    test::Check(delta>=-limit && delta<limit);
    instruction.decoded.branch_delta=delta;
    operand.raw_bits=static_cast<std::uint64_t>(delta)&(static_cast<std::uint64_t>(limit)*2-1);
  };
  for(auto& instruction:body.instructions) {
    instruction.offset={shift(instruction.offset.value)};
    if(instruction.branch_target)branch(instruction,{shift(instruction.branch_target->value)});
  }
  const auto shift_range=[&](auto& range) {
    const auto end=shift(range.offset.value+range.length);
    range.offset={shift(range.offset.value)};
    range.length=end-range.offset.value;
  };
  for(auto& region:body.tries)shift_range(region);
  for(auto& handler:body.handlers)shift_range(handler);
  // The inverted branch continues to the close. Its fallthrough now has the
  // inserted definition and the original choose-false continuation.
  backedge->decoded.opcode=backedge->decoded.opcode==abc::Opcode::kJNEZ_IMM8
      ?abc::Opcode::kJEQZ_IMM8:abc::Opcode::kJEQZ_IMM16;
  branch(*backedge,{offset});
  branch(tail.instructions.back(),{shift(destination.value)});
  body.instructions.insert(backedge+1,tail.instructions.begin(),tail.instructions.end());
}
template<class T,class...U>T Take(std::variant<U...> value,const char* stage) {
  if(auto* p=std::get_if<T>(&value))return std::move(*p);
  std::cout<<"stage="<<stage<<" alternative="<<value.index();
  std::visit([](const auto& f){
    if constexpr(std::is_enum_v<std::decay_t<decltype(f)>>)std::cout<<" enum="<<unsigned(f);
    if constexpr(requires{f.kind;})std::cout<<" kind="<<unsigned(f.kind);
    if constexpr(requires{f.region.has_value();})if(f.region)std::cout<<" region="<<f.region->value;
    if constexpr(requires{f.operation.has_value();})if(f.operation)std::cout<<" op="<<f.operation->value;
    if constexpr(requires{f.cause.kind;})std::cout<<" cause="<<unsigned(f.cause.kind);
    if constexpr(requires{f.cause.pc.value;})std::cout<<" cause-pc="<<f.cause.pc.value;
    if constexpr(requires{f.relation.has_value();})if(f.relation)std::cout<<" relation="<<unsigned(f.relation->kind);
    if constexpr(requires{f.node.has_value();})if(f.node)std::cout<<" node="<<f.node->value;
    if constexpr(requires{f.pc;}) {if constexpr(requires{f.pc.value;})std::cout<<" pc="<<f.pc.value;else if(f.pc)std::cout<<" pc="<<f.pc->value;}
  },value);std::cout<<'\n';throw Refused{};
}
int main(int argc,char**argv) {
  test::Check(argc>=3);
  try {
    auto file=Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]),"file");
    auto hash=Take<corpus::FileFingerprint>(file->Fingerprint(),"fingerprint");
    auto header=Take<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size),"header");
    const auto probe=argc>3?std::string_view(argv[3]):std::string_view{};
    const bool nested_control = probe == "--nested-control";
    abc::MetadataBudget metadata_budget;
    // The sample method is tiny compared with the whole file's metadata.
    constexpr std::size_t kCorpusIndexBytes = 256 * 1024 * 1024;
    if (nested_control || probe == "--awaited-iteration") metadata_budget.bytes = kCorpusIndexBytes;
    auto index=Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header,metadata_budget),"metadata");
    if(std::string_view(argv[2])=="--acquisitions") {
      std::size_t methods=0,refused=0,acquisitions=0;
      for(const auto& m:index.methods)if(m.code) {
        ++methods;
        auto decoded=abc::DecodeMethodBody(*file,header.profile,*m.code);
        if(!std::holds_alternative<abc::MethodBody>(decoded)) {
          ++refused;std::cout<<"inventory-decode-refusal method="<<m.offset.value<<'\n';continue;
        }
        if(const auto* b=std::get_if<abc::MethodBody>(&decoded))for(const auto& i:b->instructions) {
          const auto lifted=LiftIteratorInstruction(i.decoded,std::uint64_t{m.code->registers}+m.code->arguments);
          if(const auto* a=std::get_if<AcquireIterator>(&lifted);a && a->mode==IteratorMode::kSync) {
            ++acquisitions;
            std::cout<<"acquisition method="<<m.offset.value<<" record="<<m.owner_offset.value<<" pc="<<i.offset.value<<" name="<<m.name<<'\n';
          }
        }
      }
      std::cout<<"inventory methods="<<methods<<" decode-refusals="<<refused<<" acquisitions="<<acquisitions<<'\n';
      return refused?1:0;
    }
    const auto entity=std::stoul(argv[2]);
    const auto method=std::find_if(index.methods.begin(),index.methods.end(),[&](const auto& m){return m.offset.value==entity;});
    test::Check(method!=index.methods.end() && method->code);
    const auto call=Take<abc::CallType>(abc::ReadCallType(*file,header,index,method->annotations),"calltype");
    const auto frame=Take<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,method->code->arguments,abc::DecodeCallFlags(call.value)),"frame");
    auto body=Take<abc::MethodBody>(abc::DecodeMethodBody(*file,header.profile,*method->code),"body");
    if(probe=="--mixed-advance-parameter")AddAdvanceInput(body,frame,ExtraAdvanceInput::kParameter);
    if(probe=="--mixed-advance-literal")AddAdvanceInput(body,frame,ExtraAdvanceInput::kLiteral);
    std::vector<abc::CodeOffset> origins;std::vector<AwaitSite> awaits;
    if((argc>4 && std::string_view(argv[4])=="--async") || (argc>3 && std::string_view(argv[3])=="--async"))
      body=Take<abc::MethodBody>(ProveAsyncCompletion(body,frame,64*1024*1024,&origins,&awaits,header.profile,ResourceFailureScope::kExcluded),"async");
    auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,header.profile,frame.registers,{},awaits,&frame),"flow");
    for(std::size_t i=0;i<origins.size();++i)flow.instructions[i].origin=origins[i];
    IdfQuota quota{kDefaultSemanticWork};
    auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers,quota),"ssa");
    std::vector<EntryValueFact> entry;
    for(std::uint32_t v=0;v<ssa.Values().size();++v)if(std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
      if(const auto* reg=std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);reg && reg->value>=method->code->registers)
        entry.push_back({{v},ValueKinds::Language()});
    auto env=Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow),"environments");
    // These are the SAME conditional premises as PhasedBody, not filled-in
    // Language facts: the ordinary source owner must still close captures and
    // transitive closure writes. This probe never publishes source/ownership.
    auto locals=Take<ExceptionLocals>(ProveExceptionLocals(flow,env,{}, {},ClosureWrites::kLanguage),"locals");
    auto captures=Take<ExceptionCaptures>(PlanExceptionCaptures(flow,env),"captures");
    auto modules=Take<ExceptionModules>(ProveExceptionModules(flow,ssa),"modules");
    std::vector<ExceptionLoadFact> loads=locals.loads;
    loads.insert(loads.end(),captures.loads.begin(),captures.loads.end());
    loads.insert(loads.end(),modules.loads.begin(),modules.loads.end());
    auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entry,quota,{},PendingExceptionValues::kLanguage,loads, {},CallResultValues::kLanguage,FrameReceiver::kUnknown,kSourceArithmetic),"values");
    auto checked=VerifyExceptionInputs(flow,ssa,env,values,kDefaultSemanticWork,nullptr,ExceptionInputDomain::kHoleTransport);
    if(const auto* failed=std::get_if<ExceptionInputFailure>(&checked);failed && failed->kind==ExceptionInputError::kInternalValue) {
      values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entry,quota,{},PendingExceptionValues::kLanguage,loads, {},CallResultValues::kLanguage,FrameReceiver::kUnknown,kSourceArithmetic,ExceptionThrowRefinement::kGuardedNonHole),"refined-values");
      checked=VerifyExceptionInputs(flow,ssa,env,values,kDefaultSemanticWork,nullptr,ExceptionInputDomain::kHoleTransport);
    }
    if(const auto* f=std::get_if<ExceptionInputFailure>(&checked)) {
      std::cout<<"input-failure kind="<<unsigned(f->kind)<<" working-pc="<<f->pc.value;
      if(f->node) {
        std::cout<<" node="<<f->node->value;
        const auto& site=flow.instructions[flow.nodes[f->node->value].instruction.value];
        if(site.origin)std::cout<<" original-pc="<<site.origin->value;
      }
      if(f->value) {
        std::cout<<" value="<<f->value->value;
        const auto& origin=ssa.Values()[f->value->value].origin;
        if(const auto* site=std::get_if<InstructionValue>(&origin))std::cout<<" defined-pc="<<flow.instructions[flow.nodes[site->instruction.value].instruction.value].pc.value;
        if(std::holds_alternative<PhiValue>(origin))std::cout<<" phi=1";
        for(auto kind:{VmValueKind::kLanguage,VmValueKind::kHole,VmValueKind::kEnvironment,VmValueKind::kOtherInternal,VmValueKind::kPropertyEnumerator})
          if(values.Facts()[f->value->value].Contains(kind))std::cout<<" category="<<unsigned(kind);
      }
      std::cout<<'\n';
    }
    auto proof=Take<ExceptionInputProof>(std::move(checked),"inputs");
    PhasedValueInput input{flow,ssa,env,values,proof,frame};
    auto graph=Take<ValueProgram>(ImportPhasedValues(input),"import");
    auto plan=Take<ExceptionPlan>(BuildExceptionPlan(body,graph,input),"plan");
    if (nested_control) {
      const auto control = Take<ExceptionControl>(BuildExceptionControl(body, graph, input, plan), "control");
      (void)Take<std::uint64_t>(VerifyExceptionControl(body, graph, input, plan, control), "verify-control");
      test::Check(control.skeleton.forward_regions != nullptr);
      const auto& forward = *control.skeleton.forward_regions;
      const auto pc = [&](WorkBlockId block) {
        return flow.instructions[graph.phases[block.value].instruction.value].pc.value;
      };
      for (const auto& node : control.skeleton.nodes) {
        const auto* jump = std::get_if<RegionTransfer>(&node.synthetic);
        if (!jump || jump->scope.value >= forward.layout.scopes.size()) continue;
        const auto* source = std::get_if<WorkBlockId>(&jump->source);
        if (!source || source->value >= control.units.size()) continue;
        const auto* port = std::get_if<TryExitUnit>(&control.units[source->value]);
        if (!port) continue;
        const auto target = forward.regions[jump->scope.value].target;
        test::Check(target && target->value < control.units.size());
        std::cout << "verified nested exit try=" << port->region.value
                  << " target-pc=" << pc(port->target);
        if (const auto* edge = std::get_if<EdgeId>(&port->source)) {
          const auto& original = graph.edges[edge->value];
          test::Check(original.target == port->target);
          std::cout << " source-pc=" << pc(original.source) << " edge=" << edge->value;
        }
        std::cout << '\n';
      }
      return 0;
    }
    if(argc>3 && std::string_view(argv[3])=="--boundary")for(std::uint32_t t=0;t<plan.layout.regions.size();++t) {
      const auto& r=plan.layout.regions[t];
      std::cout<<"plan-try="<<t<<" body="<<flow.instructions[r.body.begin.value].pc.value<<" handler="<<flow.instructions[r.handler.begin.value].pc.value<<" inactive="<<r.inactive.has_value()<<'\n';
    }
    auto keys=Take<IteratorKeys>(ResolveIteratorKeys({*file,header,index},method->offset,graph),"keys");
    auto scan=Take<IteratorProtocolScan>(ScanIteratorProtocols(graph,input,plan,keys),"scan");
    std::cout<<"method="<<entity<<" acquisitions="<<scan.candidates.size()<<" regions="<<plan.regions.size()<<'\n';
    if (probe == "--awaited-iteration") {
      const auto entries = Take<CloseEntries>(DeriveCloseEntries(body, header.profile,
          graph, input, plan, keys, scan), "awaited-entries");
      (void)Take<std::uint64_t>(VerifyCloseEntries(body, header.profile, graph, input, plan,
          keys, scan, entries), "awaited-entries-verifier");
      const auto pc = [&](ExceptionNodeId node) {
        const auto& site = flow.instructions[flow.nodes[node.value].instruction.value];
        return site.origin.value_or(site.pc).value;
      };
      unsigned async_steps = 0;
      for (const auto& candidate : scan.candidates) {
        const auto& acquisition = std::get<ValueIteratorAcquire>(graph.ops[candidate.acquisition.operation.value].operation);
        const auto& step = entries.iterations[candidate.id.value];
        test::Check(step.await.has_value() == (acquisition.mode == IteratorMode::kAsync));
        if (step.await) {
          ++async_steps;
          test::Check(step.value.has_value());
          std::cout << "advance call=" << pc(step.advance) << " await=" << pc(*step.await)
                    << " value=" << pc(*step.value) << '\n';
        }
      }
      test::Check(async_steps > 0);
      auto forged = entries;
      const auto suspended = std::ranges::find_if(forged.iterations,
          [](const auto& step) { return step.await.has_value(); });
      suspended->await.reset();
      test::Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(
          body, header.profile, graph, input, plan, keys, scan, forged)));
      const auto summary = Take<CloseCompletionSummary>(AnalyzeCloseCompletion(body, header.profile,
          graph, input, plan, keys, scan, {}, SourceContract::kLanguageSourceV4), "awaited-summary");
      const auto identity = Take<ForOfIdentityIndex>(IndexOriginalForOfValues(graph, input, keys, scan,
          summary), "awaited-advance-identity");
      for (const auto& loop : identity.loops) {
        const auto& step = entries.iterations[loop.protocol.value];
        test::Check(loop.await.has_value() == step.await.has_value());
        if (loop.await) {
          test::Check(graph.phases[graph.ops[loop.await->value].block.value].input == *step.await);
          test::Check(identity.values[loop.result.value] == ForOfMember{loop.protocol, ForOfRole::kAdvanceAwait});
        }
      }
      unsigned async_closes = 0, close_rejections = 0, preserved_throws = 0, replaced_completions = 0;
      for (const auto& close : entries.closes) {
        if (!close.await) continue;
        ++async_closes;
        const auto region = std::ranges::find_if(summary.regions,
            [&](const auto& value) { return value.read == close.read; });
        test::Check(region != summary.regions.end() && region->call && region->outcomes);
        const auto before = [&](OpId op) { return graph.phases[graph.ops[op.value].block.value].input; };
        const CloseOutcomeQuery query{before(close.read), before(*region->call),
            ExternalExceptionPolicy::kNoHoleV1, close.guard_bypass, close.await};
        std::cout << "close call=" << pc(query.call) << " await=" << pc(*query.await) << '\n';
        std::vector<CompletionEntry> incoming;
        for (const auto& entry : close.entries) incoming.push_back(entry.entry);
        const auto relation = Take<CloseOutcomeRelation>(AnalyzeCloseOutcomeRelation(body, header.profile,
            frame.registers, flow, ssa, query, incoming, close.exits), "awaited-outcomes");
        test::Check(std::ranges::any_of(relation.events, [&](const auto& event) {
          return event.node == close.await && event.kind == CloseEventKind::kReturnAwait && event.proved;
        }));
        (void)Take<CompletionRelationCost>(VerifyCloseOutcomeRelation(body, header.profile,
            frame.registers, flow, ssa, query, incoming, close.exits, relation), "awaited-outcomes-verifier");
        auto other_await = query;
        other_await.await = close.iteration.await;
        test::Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(body,
            header.profile, frame.registers, flow, ssa, other_await, incoming, close.exits, relation)));
        for (const auto& exit : relation.leaving) {
          if (exit.outcome.kind != CloseOutcomeKind::kAwaitReject) continue;
          ++close_rejections;
          test::Check(exit.outcome.event == close.await && exit.outcome.exception ==
              CompletionPayload{CompletionExceptionValue{*close.await}});
          const auto& entry = incoming[exit.entry].pending;
          test::Check(!ClosePriorityMismatch(entry, exit));
          if (entry.kind == PendingCompletionKind::kThrow) ++preserved_throws;
          else ++replaced_completions;
        }
      }
      test::Check(!async_closes || close_rejections);
      std::cout << "awaited iteration verified steps=" << async_steps << " closes=" << async_closes
                << " rejections=" << close_rejections << " preserved-throws=" << preserved_throws
                << " replaced-completions=" << replaced_completions << '\n';
      return 0;
    }
    if(argc>3 && (std::string_view(argv[3])=="--members" || std::string_view(argv[3])=="--boundary"))for(const auto& r:scan.regions) {
      const auto& x=plan.layout.regions[r.region.value];
      std::cout<<"try="<<r.region.value<<" protocol="<<r.protocol.value<<" role="<<unsigned(r.role)<<" body="<<flow.instructions[x.body.begin.value].pc.value<<" handler="<<flow.instructions[x.handler.begin.value].pc.value<<" body-end-site="<<x.body.end.value<<" handler-end-site="<<x.handler.end.value<<" read="<<r.read.working_pc.value<<'\n';
    }
    if(argc>3 && std::string_view(argv[3])=="--boundary") {
      auto derived=DeriveCloseEntries(body,header.profile,graph,input,plan,keys,scan);
      if(const auto* f=std::get_if<CloseEntryFailure>(&derived);f && f->node) {
        const auto& site=flow.instructions[flow.nodes[f->node->value].instruction.value];
        std::cout<<"entry-witness original="<<site.origin.value_or(site.pc).value<<" working="<<site.pc.value<<'\n';
      }
      auto entries=Take<CloseEntries>(std::move(derived),"entries");
      const auto pc=[&](ExceptionNodeId n){return flow.instructions[flow.nodes[n.value].instruction.value].pc.value;};
      std::vector<bool> live(flow.nodes.size());std::vector<ExceptionNodeId> pending;
      live[0]=true;pending.push_back({0});
      for(std::size_t i=0;i<pending.size();++i)for(std::uint8_t e=0;e<flow.nodes[pending[i].value].successor_count;++e) {
        const auto n=flow.nodes[pending[i].value].successors[e].target;if(!live[n.value]){live[n.value]=true;pending.push_back(n);}
      }
      for(std::uint32_t n=0;n<flow.nodes.size();++n) {
        const auto& node=flow.nodes[n];if(node.phase!=ExceptionPhase::kCommit || !std::holds_alternative<ObjectCheck>(flow.instructions[node.instruction.value].operation))continue;
        std::cout<<" resultcheck="<<pc({n})<<" reachable="<<live[n];
        for(std::uint8_t e=0;e<node.successor_count;++e)std::cout<<" ->"<<pc(node.successors[e].target);
        std::cout<<'\n';
      }

      for(const auto& c:entries.closes) {
        std::cout<<"BOUNDARY read="<<flow.instructions[flow.nodes[graph.phases[graph.ops[c.read.value].block.value].input.value].instruction.value].pc.value<<" exhausted="<<pc(c.iteration.exhausted.source)<<"->"<<pc(flow.nodes[c.iteration.exhausted.source.value].successors[c.iteration.exhausted.successor].target)<<'\n';
        if(c.continuation)std::cout<<" next-close="<<pc(*c.continuation)<<'\n';
        for(const auto& e:c.entries) {
          std::cout<<" derived-entry="<<pc(e.entry.edge.source)<<":"<<unsigned(e.entry.edge.successor)
              <<"->"<<pc(flow.nodes[e.entry.edge.source.value].successors[e.entry.edge.successor].target)
              <<" completion="<<unsigned(e.entry.pending.kind);
          if(const auto* value=std::get_if<SsaValueId>(&e.entry.pending.payload))std::cout<<" payload=V"<<value->value;
          std::cout<<'\n';
        }
        for(const auto& e:c.exits)std::visit([&](const auto& x){
          std::cout<<" exit="<<pc(x.source)<<" phase="<<unsigned(flow.nodes[x.source.value].phase);
          if constexpr(requires{x.successor;})std::cout<<"->"<<pc(flow.nodes[x.source.value].successors[x.successor].target);
          std::cout<<'\n';
        },e);
      }
    }
    auto result=AnalyzeCloseCompletion(body,header.profile,graph,input,plan,keys,scan,{},SourceContract::kLanguageSourceV4);
    if(probe=="--mixed-advance-parameter" || probe=="--mixed-advance-literal") {
      if(const auto* failure=std::get_if<CloseCompletionFailure>(&result)) {
        test::Check(failure->derivation && failure->derivation->kind==CloseEntryError::kAdvanceIdentity);
        test::Check(failure->derivation->advance_sources==AdvanceCalleeSources::kUnproved);
      } else {
        const auto& summary=std::get<CloseCompletionSummary>(result);
        test::Check(summary.mixed_advances.size()==1 && summary.mixed_advances.front().sources==AdvanceCalleeSources::kUnproved);
        test::Check(std::ranges::none_of(summary.regions,[](const auto& region) {
          return region.boundary && region.boundary->advance_callee;
        }));
        const auto identity=IndexOriginalForOfValues(graph,input,keys,scan,summary);
        test::Check(std::get<ForOfIdentityFailure>(identity).kind==ForOfIdentityError::kIdentity);
      }
      std::cout<<"verified foreign advance input\n";
      return 0;
    }
    if(auto* f=std::get_if<CloseCompletionFailure>(&result)) {
      std::cout<<"failure="<<unsigned(f->kind);
      if(f->derivation) {
        std::cout<<" derivation="<<unsigned(f->derivation->kind);
        if(f->derivation->relation)std::cout<<" relation="<<unsigned(f->derivation->relation->kind);
      }
      const auto n=f->node?f->node:(f->derivation?f->derivation->node:std::nullopt);
      if(n) {
        const auto& instruction=flow.instructions[flow.nodes[n->value].instruction.value];
        std::cout<<" node="<<n->value<<" pc="<<instruction.origin.value_or(instruction.pc).value<<" working-pc="<<instruction.pc.value;
        if(instruction.origin)std::cout<<" original-pc="<<instruction.origin->value;
        if(f->derivation && f->derivation->relation) {
          RawEventArena arena({});RawEventGraph raw(body,arena);
          const auto dispatch=raw.Select(header.profile);raw.Allocate();raw.Connect(dispatch,header.profile,frame.registers);
          const auto& source=flow.nodes[n->value];
          const auto phase=source.phase==ExceptionPhase::kBefore?0U:source.phase==ExceptionPhase::kCommit?1U:2U;
          const auto& event=raw.Nodes()[source.instruction.value*RawEventGraph::kPhases+phase];
          std::cout<<" raw-successors="<<unsigned(event.count)<<" flow-successors="<<unsigned(source.successor_count)
            <<" raw-unknown="<<event.unknown;
          for(std::uint8_t i=0;i<source.successor_count;++i)std::cout<<" flow-target="<<flow.instructions[flow.nodes[source.successors[i].target.value].instruction.value].pc.value;
          for(std::uint8_t i=0;i<event.count;++i)std::cout<<" raw-target="<<raw.Pc(event.next[i]).value;
        }
      }
      std::cout<<'\n';return 0;
    }
    if(argc>3 && (std::string_view(argv[3])=="--control" || std::string_view(argv[3])=="--evaluation")) {
      auto sealed=VerifyProtocolRegionOwnership(body,header.profile,graph,input,plan,
          keys,scan,std::get<CloseCompletionSummary>(std::move(result)),{},SourceContract::kLanguageSourceV4);
      if(const auto* f=std::get_if<CloseCompletionFailure>(&sealed);f && f->region) {
        const auto& r=plan.layout.regions[f->region->value];
        const auto& b=flow.instructions[r.body.begin.value];const auto& h=flow.instructions[r.handler.begin.value];
        std::cout<<"unowned-try="<<f->region->value<<" body="<<b.origin.value_or(b.pc).value<<" working-body="<<b.pc.value
          <<" handler="<<h.origin.value_or(h.pc).value<<" working-handler="<<h.pc.value<<'\n';
        const auto forwarded=AnalyzeExceptionForwarding(graph);
        if(const auto* proof=std::get_if<ExceptionForwarding>(&forwarded)) {
          const auto handler=plan.regions[f->region->value].handler;
          std::cout<<"unowned-handler-forwarding="<<proof->blocks[handler.value].has_value()<<'\n';
        }
      }
      if(const auto* f=std::get_if<CloseCompletionFailure>(&sealed);f && f->read && f->read->value<graph.ops.size()) {
        const auto& op=graph.ops[f->read->value];const auto& origin=graph.origins[op.origin.value];
        const auto& instruction=flow.instructions[graph.phases[op.block.value].instruction.value];
        std::cout<<"ownership-read="<<f->read->value<<" pc="<<instruction.origin.value_or(instruction.pc).value<<" working-pc="<<origin.pc.value;
        if(f->entry)std::cout<<" entry="<<*f->entry;
        if(f->protocol)std::cout<<" protocol="<<f->protocol->value;
        std::cout<<'\n';
      }
      auto owner=Take<VerifiedProtocolRegionOwnership>(std::move(sealed),"ownership");
      auto control=Take<ExceptionControl>(BuildExceptionControl(body,graph,input,plan,{},&owner),"control");
      Take<std::uint64_t>(VerifyExceptionControl(body,graph,input,plan,control,{},&owner),"control-verify");
      if(std::string_view(argv[3])=="--evaluation") {
        const ForOfEvaluationInput source{body,input,plan,control,owner,SourceContract::kLanguageSourceV4};
        auto evaluation=Take<ForOfEvaluationPlan>(BuildForOfEvaluationPlan(graph,source),"evaluation");
        Take<std::uint64_t>(VerifyForOfEvaluationPlan(graph,source,evaluation),"verify-evaluation");
        std::cout<<"evaluation-verified\n";
      }
      std::cout<<"protocol-control units="<<control.units.size()<<" loops="<<control.skeleton.loops.size()<<'\n';return 0;
    }
    const auto& summary=std::get<CloseCompletionSummary>(result);
    if(probe=="--mixed-advance" || probe=="--stale-mixed-advance") {
      test::Check(!summary.mixed_advances.empty());
      Take<std::uint64_t>(VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,summary,{},SourceContract::kLanguageSourceV4),"mixed-advance-verify");
      const auto identity=Take<ForOfIdentityIndex>(IndexOriginalForOfValues(graph,input,keys,scan,summary),"mixed-advance-identity");
      const auto references=Take<std::vector<ForOfReference>>(ProveOriginalForOfReferences(graph,identity,summary),"mixed-advance-references");
      if(probe=="--stale-mixed-advance") {
        // Two distinct close reads can reach the same step. Make one arm
        // carry the older cached next while the other still carries return.
        test::Check(identity.loops.size()==1);
        const auto& loop=identity.loops.front();
        const auto advance_callee=loop.advance_callee.value();
        std::vector<OpId> writers;
        for(const auto& r:references)if(r.value==advance_callee && r.root!=loop.next)writers.push_back(r.root);
        test::Check(writers.size()==2);
        const auto writer=writers.front();
        const auto replaced=identity.canonical[graph.ops[writer.value].result->value];
        const auto previous=graph.ops[loop.next.value].result.value();
        auto mutated=graph;
        unsigned changed=0;
        for(std::uint32_t u=0;u<graph.uses.size();++u) {
          const auto& use=graph.uses[u];
          const auto* phi=std::get_if<ValueId>(&use.owner);
          const auto* input_value=std::get_if<ValueId>(&use.operand);
          if(use.life!=ValueLife::kLive || !phi || !input_value ||
              identity.canonical[input_value->value]!=replaced)continue;
          const auto& target=identity.values[phi->value];
          if(!target || target->role!=ForOfRole::kAdvanceCallee)continue;
          test::Check(!ReplaceUse(mutated,{u},previous));
          ++changed;
        }
        test::Check(changed!=0);
        const auto stale_index=Take<ForOfIdentityIndex>(
            IndexOriginalForOfValues(mutated,input,keys,scan,summary),"stale-advance-static");
        const auto stale=ProveOriginalForOfReferences(mutated,stale_index,summary);
        const auto& failure=std::get<ForOfIterationFailure>(stale);
        test::Check(failure.kind==ForOfIterationError::kIdentity && failure.operation==writer);
        const auto owner=Take<VerifiedProtocolRegionOwnership>(VerifyProtocolRegionOwnership(
            body,header.profile,graph,input,plan,keys,scan,summary,{},kSourceContract),"ark-close-owner");
        const auto control=Take<ExceptionControl>(
            BuildExceptionControl(body,graph,input,plan,{},&owner),"ark-close-control");
        const ForOfEvaluationInput source{body,input,plan,control,owner,kSourceContract};
        const auto evaluation=Take<ForOfEvaluationPlan>(BuildForOfEvaluationPlan(graph,source),"ark-close-evaluation");
        auto view=Take<ForOfEmissionView>(BuildForOfEmissionView(graph,source,evaluation),"ark-close-view");
        Take<std::uint64_t>(VerifyForOfEmissionView(graph,source,evaluation,view),"ark-close-view-verify");
        ForOfEmissionClose* jump=nullptr;
        for(std::size_t unit=0;unit<view.closes.size();++unit) {
          auto* close=view.closes[unit];
          if(close && close->transfer){jump=close;break;}
        }
        test::Check(jump!=nullptr);
        jump->transfer.reset();
        const auto omitted_transfer=VerifyForOfEmissionView(graph,source,evaluation,view);
        test::Check(std::get<ForOfIterationFailure>(omitted_transfer).kind==ForOfIterationError::kCorrespondence);
        std::cout<<"verified stale advance input\n";
        return 0;
      }
      auto forged=summary;
      forged.mixed_advances.front().callee=forged.mixed_advances.front().receiver;
      const auto verified=VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,forged,{},SourceContract::kLanguageSourceV4);
      test::Check(std::get<CloseCompletionFailure>(verified).kind==CloseCompletionError::kCorrespondence);
      forged.mixed_advances.clear();
      const auto omitted=VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,forged,{},SourceContract::kLanguageSourceV4);
      test::Check(std::get<CloseCompletionFailure>(omitted).kind==CloseCompletionError::kCorrespondence);
      forged=summary;
      forged.mixed_advances.front().sources=AdvanceCalleeSources::kUnproved;
      const auto sources=VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,forged,{},SourceContract::kLanguageSourceV4);
      test::Check(std::get<CloseCompletionFailure>(sources).kind==CloseCompletionError::kCorrespondence);
      const auto sealed=VerifyProtocolRegionOwnership(body,header.profile,graph,input,plan,keys,scan,summary,{},SourceContract::kLanguageSourceV4);
      const auto& rejected=std::get<CloseCompletionFailure>(sealed);
      test::Check(rejected.derivation && rejected.derivation->kind==CloseEntryError::kAdvanceIdentity);
      forged=summary;
      bool removed_advance=false;
      for(auto& region:forged.regions)if(region.boundary && region.boundary->advance_callee) {
        region.boundary->advance_callee.reset();
        test::Check(!region.boundary->enclosures.empty());
        removed_advance=true;
      }
      test::Check(removed_advance);
      const auto ungrounded=ProveOriginalForOfReferences(graph,identity,forged);
      test::Check(std::get<ForOfIterationFailure>(ungrounded).kind==ForOfIterationError::kIdentity);
      const auto live_out=VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,forged,{},SourceContract::kLanguageSourceV4);
      test::Check(std::get<CloseCompletionFailure>(live_out).kind==CloseCompletionError::kCorrespondence);
      for(const auto& mixed:summary.mixed_advances) {
        test::Check(mixed.sources==AdvanceCalleeSources::kProtocolReads);
        const auto& loop=identity.loops.at(mixed.protocol.value);
        const ForOfMember member{mixed.protocol,ForOfRole::kAdvanceCallee};
        test::Check(loop.advance==mixed.call.operation && loop.advance_callee==mixed.callee && loop.next==mixed.cached_next);
        test::Check(identity.values.at(mixed.callee.value)==member &&
            identity.values.at(loop.cached_next.value)==ForOfMember{mixed.protocol,ForOfRole::kCachedNext});
        const auto& step=graph.ops[loop.advance.value];
        std::optional<UseId> callee_use;
        for(auto u=step.first_use.value;u<step.first_use.value+step.use_count;++u) {
          if(graph.uses[u].role!=OperandRole::kCallee)continue;
          test::Check(!callee_use && identity.uses.at(u)==member);
          callee_use=UseId{u};
        }
        test::Check(callee_use.has_value());
        const auto reaches_step=[&](const ForOfReference& reference) {
          return reference.protocol==mixed.protocol && reference.use==*callee_use && reference.value==mixed.callee;
        };
        test::Check(std::ranges::any_of(references,[&](const auto& reference) {
          return reaches_step(reference) && reference.root==loop.next;
        }));
        test::Check(std::ranges::any_of(references,[&](const auto& reference) {
          return reaches_step(reference) && reference.root!=loop.next &&
              std::ranges::any_of(summary.regions,[&](const auto& r) {
                return r.protocol==mixed.protocol && r.read==reference.root &&
                    r.boundary && r.boundary->advance_callee==mixed.call.before;
              });
        }));
        const auto resume=std::ranges::find_if(summary.regions,[&](const auto& r) {
          return r.protocol==mixed.protocol && r.boundary && r.boundary->advance_callee==mixed.call.before;
        });
        test::Check(resume!=summary.regions.end() && resume->boundary->private_state==CloseProofState::kVerified);
        test::Check(resume->boundary->region_coverage==CloseProofState::kVerified && !resume->boundary->missing);
        test::Check(std::ranges::all_of(summary.entries,[&](const auto& entry) {
          return entry.read!=resume->read ||
              entry.obligations[static_cast<std::size_t>(CloseObligation::kPriority)].state==CloseProofState::kVerified;
        }));
        const auto has_bypass=std::ranges::any_of(summary.regions,[&](const auto& r) {
          return r.protocol==mixed.protocol && r.outcomes && std::ranges::any_of(r.outcomes->leaving,[](const auto& exit) {
            return exit.outcome.BypassesGuard();
          });
        });
        test::Check(has_bypass);
        std::cout<<"verified mixed advance pc="<<mixed.call.pc.value_or(mixed.call.working_pc).value<<'\n';
      }
      return 0;
    }
    if(argc>3 && std::string_view(argv[3])=="--closed-forwarding") {
      std::vector<std::uint8_t> owned(flow.nodes.size());
      for(const auto& r:summary.regions)for(const auto& m:r.members)owned[m.node.value]=1;
      std::vector<CompletionExit> cuts;
      for(std::uint32_t n=0;n<flow.nodes.size();++n) {
        const auto& x=flow.nodes[n];const auto& site=flow.instructions[x.instruction.value];
        if(x.phase==ExceptionPhase::kBefore && x.exception&&!x.exception->target)cuts.push_back(CompletionCallerExit{{n}});
        if(x.phase==ExceptionPhase::kCommit&&std::holds_alternative<ReturnOperation>(site.operation))cuts.push_back(CompletionCallerExit{{n}});
        for(std::uint8_t e=0;e<x.successor_count;++e)if(x.successors[e].kind==ExceptionArcKind::kException&&!owned[x.successors[e].target.value])cuts.push_back(CompletionEdge{{n},e});
      }
      for(const auto& r:summary.regions)if(r.outcomes) {
        std::optional<ExceptionNodeId> read,call;
        for(const auto& m:r.members)if(flow.nodes[m.node.value].phase==ExceptionPhase::kBefore){if(m.role==CloseMemberRole::kReturnRead)read=m.node;if(m.role==CloseMemberRole::kReturnCall)call=m.node;}
        if(!read||!call)continue;
        for(const auto start:{*read,*call})for(std::uint8_t e=0;e<flow.nodes[start.value].successor_count;++e)if(flow.nodes[start.value].successors[e].kind==ExceptionArcKind::kException) {
          const auto pc=flow.instructions[flow.nodes[start.value].instruction.value].pc.value;
          const std::array entries{CompletionEntry{{start,e},{PendingCompletionKind::kThrow,CompletionExceptionValue{start},CompletionCaller{}}}};
          auto answer=AnalyzeCloseOutcomeRelation(body,header.profile,frame.registers,flow,ssa,{*read,*call,ExternalExceptionPolicy::kNoHoleV1},entries,cuts);
          std::cout<<"FORWARD pc="<<pc;
          if(const auto* f=std::get_if<CompletionRelationFailure>(&answer)){std::cout<<" failure="<<unsigned(f->kind)<<'\n';continue;}
          const auto& proof=std::get<CloseOutcomeRelation>(answer);std::cout<<" exits="<<proof.leaving.size();
          for(const auto& x:proof.leaving)std::cout<<" kind="<<unsigned(x.pending.kind)<<" same="<<(x.pending.payload==entries[0].pending.payload)<<" caller="<<std::holds_alternative<CompletionCaller>(x.pending.target);
          std::cout<<'\n';
          for(const auto& x:proof.events)if(!x.proved && !std::holds_alternative<ThrowOperation>(flow.instructions[flow.nodes[x.node.value].instruction.value].operation))std::cout<<" effect="<<flow.instructions[flow.nodes[x.node.value].instruction.value].pc.value<<'\n';
        }
      }
    }

    Take<std::uint64_t>(VerifyCloseCompletion(body,header.profile,graph,input,plan,keys,scan,summary,{},SourceContract::kLanguageSourceV4),"verify");
    for(const auto& e:summary.entries) {
      std::cout<<"protocol="<<e.protocol.value<<" read="<<flow.instructions[flow.nodes[graph.phases[graph.ops[e.read.value].block.value].input.value].instruction.value].pc.value<<" entry="<<flow.instructions[flow.nodes[e.source.source.value].instruction.value].pc.value<<" completion="<<unsigned(e.pending.kind);
      if(const auto* value=std::get_if<SsaValueId>(&e.pending.payload))std::cout<<" payload=V"<<value->value;
      if(const auto* target=std::get_if<ExceptionNodeId>(&e.pending.target))std::cout<<" target="<<flow.instructions[flow.nodes[target->value].instruction.value].pc.value;
      for(std::size_t o=0;o<e.obligations.size();++o) {
        const auto& x=e.obligations[o];std::cout<<" obligation"<<o<<'='<<unsigned(x.state);
        if(x.missing) {std::cout<<':'<<unsigned(x.missing->kind);if(x.missing->region)std::cout<<"[try="<<x.missing->region->value<<"]";if(x.missing->ownership_gap)std::cout<<"[ownership-gap="<<unsigned(*x.missing->ownership_gap)<<']';if(x.missing->node)std::cout<<'@'<<flow.instructions[flow.nodes[x.missing->node->value].instruction.value].pc.value;if(x.missing->edge){const auto edge=*x.missing->edge;const auto& a=flow.nodes[edge.source.value];const auto& b=flow.nodes[a.successors[edge.successor].target.value];std::cout<<" edge="<<flow.instructions[a.instruction.value].pc.value<<":"<<unsigned(a.phase)<<":"<<unsigned(edge.successor)<<"->"<<flow.instructions[b.instruction.value].pc.value<<":"<<unsigned(b.phase);}}
      }std::cout<<'\n';
    }
    if(argc>3 && std::string_view(argv[3])=="--boundary")for(const auto& r:summary.regions)if(r.boundary) {
      std::cout<<" boundary-read="<<flow.instructions[flow.nodes[graph.phases[graph.ops[r.read.value].block.value].input.value].instruction.value].pc.value
        <<" entry-proof="<<unsigned(r.boundary->entry_coverage)<<" port-proof="<<unsigned(r.boundary->port_coverage)
        <<" private-proof="<<unsigned(r.boundary->private_state)<<" region-proof="<<unsigned(r.boundary->region_coverage)
        <<" ports="<<r.boundary->ports.size()<<" private="<<r.boundary->private_slots.size()<<" dead-entry-edges="<<r.boundary->unreachable_entries.size()<<'\n';
      for(const auto& split:r.boundary->protected_ranges) {
        std::cout<<" split-try="<<split.region.value<<" role="<<unsigned(split.role)<<" ordinary="<<split.ordinary.size()
          <<" transport="<<split.transport.size()<<" dispatch="<<split.dispatch.size()<<" exits="<<split.exits.size();
        if(split.missing) {
          std::cout<<" gap="<<unsigned(*split.missing->ownership_gap);
          if(split.missing->node)std::cout<<" pc="<<flow.instructions[flow.nodes[split.missing->node->value].instruction.value].pc.value;
        }
        std::cout<<'\n';
      }
      for(const auto edge:r.boundary->unreachable_entries) {
        const auto& a=flow.nodes[edge.source.value];const auto& b=flow.nodes[a.successors[edge.successor].target.value];
        std::cout<<" dead-edge="<<flow.instructions[a.instruction.value].pc.value<<":"<<unsigned(a.phase)<<"->"<<flow.instructions[b.instruction.value].pc.value<<":"<<unsigned(b.phase)<<'\n';
      }
    }
    if(argc>3 && std::string_view(argv[3])=="--members")for(const auto& r:summary.regions) {
      std::cout<<"REGION read="<<flow.instructions[flow.nodes[graph.phases[graph.ops[r.read.value].block.value].input.value].instruction.value].pc.value<<'\n';
      for(const auto& m:r.members)std::cout<<" member="<<m.node.value<<" pc="<<flow.instructions[flow.nodes[m.node.value].instruction.value].pc.value<<" phase="<<unsigned(flow.nodes[m.node.value].phase)<<" role="<<unsigned(m.role)<<'\n';
    }
  }catch(const Refused&){return 0;}
}
