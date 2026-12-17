// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/completion_relation.h"
#include "abcd/corpus/abc_file.h"
#include "../../support/analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>
#include <optional>
#include <string_view>

using namespace abcd;
using namespace abcd::analysis;
using test::Check;
namespace {
struct Original {
  const abc::MethodBody& body;
  const ExceptionFlow& flow;
  const ExceptionSsa& ssa;
  ExceptionNodeId Node(unsigned pc,ExceptionPhase phase) const {
    for(std::uint32_t n=0;n<flow.nodes.size();++n)
      if(flow.nodes[n].phase==phase && flow.instructions[flow.nodes[n].instruction.value].pc.value==pc) return {n};
    Check(false);return {};
  }
  CompletionEdge Into(unsigned pc,unsigned destination,ExceptionPhase phase=ExceptionPhase::kCommit) const {
    const auto source=Node(pc,phase);
    for(std::uint8_t e=0;e<flow.nodes[source.value].successor_count;++e) {
      const auto& target=flow.nodes[flow.nodes[source.value].successors[e].target.value];
      if(flow.instructions[target.instruction.value].pc.value==destination) return {source,e};
    }
    Check(false);return {};
  }
  std::vector<CompletionExit> Cut(unsigned begin,unsigned end) const {
    std::vector<CompletionExit> exits;
    for(std::uint32_t n=0;n<flow.nodes.size();++n) {
      const auto& node=flow.nodes[n];const auto pc=flow.instructions[node.instruction.value].pc.value;
      if(pc<begin || pc>=end) continue;
      for(std::uint8_t e=0;e<node.successor_count;++e) {
        const auto target=flow.instructions[flow.nodes[node.successors[e].target.value].instruction.value].pc.value;
        if(target<begin || target>=end) exits.push_back(CompletionEdge{{n},e});
      }
      if((node.exception && !node.exception->target) ||
          (node.phase==ExceptionPhase::kCommit && std::holds_alternative<ReturnOperation>(flow.instructions[node.instruction.value].operation)))
        exits.push_back(CompletionCallerExit{{n}});
    }
    return exits;
  }
};
// Independent ark_disasm locations for the two builds of iterator_protocol.
// PC offsets are relative to the first instruction in each method.
struct CloseSites {
  unsigned predecessor, begin, end, hole;
  std::array<unsigned,3> origins;
  unsigned compare, rethrow, check, exit;
};
struct Layout {
  CloseSites on_break, on_return;
  unsigned returned_value, handler, after_loop;
  unsigned thrown, catch_begin, catch_end, suppressed, propagated;
  std::optional<unsigned> absent_return_break;
};
constexpr Layout baseline{
  {85,87,158,100,{105,114,121},139,146,150,155},
  {176,178,249,191,{196,205,212},230,237,241,248},
  61,251,312,72,76,134,123,132,std::nullopt};
constexpr Layout optimized{
  {75,77,156,93,{98,105,113},141,148,150,153},
  {161,163,244,178,{183,190,197},221,232,234,243},
  60,244,282,53,55,93,87,91,108};

void Entry(const abc::MethodBody& body,abc::ProfileId profile,const abc::FrameLayout& frame,
    const ExceptionFlow& flow,const ExceptionSsa& ssa,abc::EntityOffset method,
    CompletionEntry entry,const Layout& layout) {
  const bool returning=entry.pending.kind==PendingCompletionKind::kReturn;
  const bool throwing=entry.pending.kind==PendingCompletionKind::kThrow;
  const auto& sites=returning?layout.on_return:layout.on_break;
  const auto begin=throwing?layout.catch_begin:sites.begin;
  const auto end=throwing?layout.catch_end:sites.end;
  const Original original{body,flow,ssa};const std::array entries{entry};const auto cuts=original.Cut(begin,end);
  auto analyzed=AnalyzeCompletionRelation(body,profile,frame.registers,flow,ssa,entries,cuts);
  if(auto* f=std::get_if<CompletionRelationFailure>(&analyzed)) {
    std::cerr<<"method "<<method.value<<" relation "<<unsigned(f->kind)<<" node "<<(f->node?f->node->value:UINT32_MAX)<<'\n';Check(false);
  }
  const auto& relation=std::get<CompletionRelation>(analyzed);
  Check(relation.arrivals.size()==1 && !relation.leaving.empty());
  Check(std::holds_alternative<CompletionRelationCost>(VerifyCompletionRelation(body,profile,frame.registers,flow,ssa,entries,cuts,relation)));
  // Independent fixed-fixture oracle for EVERY raw exit tuple. This is the
  // raw may relation: the unknown Hole comparison also keeps a Hole throw.
  // These extra possibilities must not be advertised as native-close proof.
  std::vector<CompletionLeaving> expected;
  const auto caller=[&](unsigned pc) {
    expected.push_back({0,CompletionCallerExit{original.Node(pc,ExceptionPhase::kBefore)},entry.pending});
  };
  if(throwing) { caller(layout.suppressed);caller(layout.propagated); }
  else {
    const auto handler=original.Node(layout.handler,ExceptionPhase::kCatch);
    for(const auto origin:sites.origins)
      expected.push_back({0,original.Into(sites.rethrow,layout.handler,ExceptionPhase::kBefore),
        {PendingCompletionKind::kThrow,CompletionExceptionValue{original.Node(origin,ExceptionPhase::kBefore)},
          handler}});
    expected.push_back({0,original.Into(sites.rethrow,layout.handler,ExceptionPhase::kBefore),
      {PendingCompletionKind::kThrow,*ssa.Write(original.Node(sites.hole,ExceptionPhase::kCommit)),
        handler}});
    for(const auto pc:{sites.compare,sites.check})
      expected.push_back({0,original.Into(pc,layout.handler,ExceptionPhase::kBefore),
        {PendingCompletionKind::kThrow,CompletionExceptionValue{original.Node(pc,ExceptionPhase::kBefore)},
          handler}});
    if(returning) expected.push_back({0,CompletionCallerExit{original.Node(sites.exit,ExceptionPhase::kCommit)},entry.pending});
    else {
      expected.push_back({0,original.Into(sites.exit,layout.after_loop),entry.pending});
      // O1 bypasses the shared jump when the iterator has no return method.
      if(layout.absent_return_break)
        expected.push_back({0,original.Into(*layout.absent_return_break,layout.after_loop),entry.pending});
    }
  }
  std::sort(expected.begin(),expected.end());
  Check(relation.leaving==expected);
  auto bad=relation;bad.leaving[0].pending.payload=CompletionEntryPayload{77};
  Check(std::holds_alternative<CompletionRelationFailure>(VerifyCompletionRelation(body,profile,frame.registers,flow,ssa,entries,cuts,bad)));
  std::cout<<"method="<<method.value<<" close-entry="<<begin<<" states="<<relation.states<<" exits="<<relation.leaving.size()<<'\n';
}
}
int main(int argc,char** argv) {
  Check(argc==2 || (argc==3 && std::string_view(argv[2])=="--o1"));
  const auto& layout=argc==3?optimized:baseline;
  const auto file=std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  const auto fingerprint=std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header=std::get<abc::Header>(abc::ParseHeader(std::span(fingerprint.prefix).first(fingerprint.prefix_size),fingerprint.size));
  const auto metadata=std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
  unsigned tested=0;
  for(const auto& method:metadata.methods) {
    if(method.offset.value!=423 && method.offset.value!=451) continue;
    const auto body=std::get<abc::MethodBody>(abc::DecodeMethodBody(*file,header.profile,*method.code));
    const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,method.code->arguments,{}));
    const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,header.profile,frame.registers, {}, &frame));
    const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
    const Original original{body,flow,ssa};
    if(method.offset.value==451) {
      const auto thrown=ssa.Reads(original.Node(layout.thrown,ExceptionPhase::kBefore))[0].value;
      Entry(body,header.profile,frame,flow,ssa,method.offset,
        {original.Into(layout.thrown,layout.catch_begin,ExceptionPhase::kBefore),{PendingCompletionKind::kThrow,thrown,CompletionCaller{}}},layout);
    } else {
      Entry(body,header.profile,frame,flow,ssa,method.offset,
        {original.Into(layout.on_break.predecessor,layout.on_break.begin),{PendingCompletionKind::kBreak,{},original.Node(layout.after_loop,ExceptionPhase::kBefore)}},layout);
      const auto returned=ssa.Write(original.Node(layout.returned_value,ExceptionPhase::kCommit)).value();
      Entry(body,header.profile,frame,flow,ssa,method.offset,
        {original.Into(layout.on_return.predecessor,layout.on_return.begin),{PendingCompletionKind::kReturn,returned,CompletionCaller{}}},layout);
    }
    ++tested;
  }
  Check(tested==2);
}
