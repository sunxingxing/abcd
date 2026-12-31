// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Read-only standalone certificate diagnostic. No production admission hook.
#include "../../../src/source/close_completion.h"
#include "../../../src/source/exception_control.h"
#include "../../../src/source/exception_topology.h"
#include "abcd/source/async_completion.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/exception_captures.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/abc/call_type.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <iostream>
#include <algorithm>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
struct Refused {};
void CompactedAccessScope() {
  ExceptionTopology topology;
  topology.mapping.units = {PhaseControlUnit{{3}}, PhaseControlUnit{{9}}, PhaseControlUnit{{17}}};
  topology.loops.loops = {NaturalLoop{{0}, {}}, NaturalLoop{{1}, LoopId{0}}};
  topology.loops.owners = {LoopId{0}, LoopId{1}, std::nullopt};
  topology.mapping.loop_scope = ControlLoopScopeDemand{{0}, {9}};
  VerifyLoopScopeDemand(topology);
  topology.mapping.loop_scope = ControlLoopScopeDemand{{1}, {3}, true};
  VerifyLoopScopeDemand(topology);
  // Unknown phases and headers cannot certify an exclusion. Neither
  // can a natural member of the loop or one of its nested loops.
  for (const auto demand : {ControlLoopScopeDemand{{0}, {1}}, ControlLoopScopeDemand{{0}, {17}},
                            ControlLoopScopeDemand{{1}, {3}}, ControlLoopScopeDemand{{0}, {1}, true},
                            ControlLoopScopeDemand{{2}, {17}, true}, ControlLoopScopeDemand{{1}, {9}, true},
                            ControlLoopScopeDemand{{0}, {9}, true}}) {
    topology.mapping.loop_scope = demand;
    try {
      VerifyLoopScopeDemand(topology);
      test::Check(false);
    } catch (ExceptionControlError error) {
      test::Check(error == ExceptionControlError::kStructure);
    }
  }
}
void NestedExitPropagation() {
  // Each exit of the innermost body crosses every enclosing try. All
  // (region, destination) pairs are real output, even with a small CFG.
  constexpr std::uint32_t depth = 64, exits = 64;
  constexpr auto outside = exits + 2 * depth, count = outside + exits;
  ValueProgram graph;
  graph.blocks.resize(count);
  ExceptionPlan plan;
  plan.layout.scopes.resize(count);
  ExceptionTopology base;
  base.blocks.resize(count);
  base.owners.resize(count);
  base.entries.push_back({0});
  base.mapping.regions.resize(depth);
  base.mapping.region_roles.assign(depth, ExceptionRegionRole::kOrdinaryTry);
  for (std::uint32_t r = 0; r < depth; ++r) {
    const auto handler = outside - r - 1;
    const WorkBlockId caught{handler};
    plan.regions.push_back({{r}, caught, CatchBinding{caught, {}}});
    CatchRegion region{{{r}, {handler}}, {{handler}, {handler + 1}}, {r}};
    if (r) region.parent = CatchScope{{r - 1}, CatchPart::kProtected};
    plan.layout.regions.push_back(region);
    plan.layout.source_order.push_back({r});
    plan.layout.scopes[handler] = CatchScope{{r}, CatchPart::kHandler};
    base.entries.push_back({handler});
  }
  for (std::uint32_t b = 0; b < count; ++b) {
    graph.phases.emplace_back(ExceptionNodeId{b}, InputSiteId{b},
        b >= depth + exits && b < outside ? ExceptionPhase::kCatch : ExceptionPhase::kBefore);
    base.mapping.units.emplace_back(PhaseControlUnit{{b}});
    auto& block = base.blocks[b];
    block.first_arc = {static_cast<std::uint32_t>(base.edges.size())};
    auto& raw = graph.blocks[b];
    raw.first_edge = {static_cast<std::uint32_t>(graph.edges.size())};
    if (b >= depth + exits) continue;
    plan.layout.scopes[b] = CatchScope{{std::min(b, depth - 1)}, CatchPart::kProtected};
    const auto link = [&](std::uint32_t dest, FlowEdgeKind kind) {
      const EdgeId id{static_cast<std::uint32_t>(graph.edges.size())};
      graph.edges.push_back({{b}, {dest}, kind, raw.edge_count++});
      base.edges.push_back({{b}, {dest}, kind, block.arc_count++});
      base.mapping.arcs.push_back({id});
    };
    if (b < depth) {
      link(b + 1, FlowEdgeKind::kFallthrough);
      graph.edges.push_back({{b}, {outside - b - 1}, FlowEdgeKind::kTaken, raw.edge_count++});
      continue;
    }
    link(outside + b - depth, FlowEdgeKind::kTaken);
    if (b + 1 < depth + exits) link(b + 1, FlowEdgeKind::kFallthrough);
  }
  plan.transfers.resize(graph.edges.size());
  for (std::uint32_t r = 0; r < depth; ++r) plan.transfers[2 * r + 1] = RaiseTransfer{{r}};
  const auto enclosed = ComposeOrdinaryEnclosures(std::move(base), plan, graph, {}, nullptr,
      ProtocolForwarding{});
  test::Check(enclosed.ports.size() == depth);
  for (const auto& ports : enclosed.ports) {
    test::Check(ports.size() == exits);
    for (std::uint32_t i = 0; i < exits; ++i)
      test::Check(ports[i].target == WorkBlockId{outside + i});
  }
}
void SharedExitAtCapacity() {
  // The protected/handler paths leave at the same continuation. Source order
  // encounters both port slots before the second protected edge needs its
  // existing port. Distinct original edge IDs must survive the shared port.
  constexpr WorkBlockId entry{0}, first{1}, handler{2}, repeated{3}, join{4};
  const CatchScope protected_scope{{0}, CatchPart::kProtected}, catch_scope{{0}, CatchPart::kHandler};
  ValueProgram graph;
  graph.blocks = {{{}, 0, {0}, 2}, {{}, 0, {2}, 2}, {{}, 0, {4}, 1},
                  {{}, 0, {5}, 1}, {{}, 0, {6}, 0}};
  graph.edges = {{entry, first, FlowEdgeKind::kTaken, 0},
                 {entry, repeated, FlowEdgeKind::kFallthrough, 1},
                 {first, join, FlowEdgeKind::kTaken, 0},
                 {first, handler, FlowEdgeKind::kFallthrough, 1},
                 {handler, join, FlowEdgeKind::kFallthrough, 0},
                 {repeated, join, FlowEdgeKind::kTaken, 0}};
  const EdgeId protected_edge{2}, raise{3}, handler_edge{4}, repeated_edge{5};
  ExceptionPlan plan;
  plan.regions = {{entry, handler, CatchBinding{handler, {}}}};
  plan.layout.regions = {{{{0}, {4}}, {{2}, {3}}, {}, {}, {}, {}}};
  plan.layout.source_order = {{0}};
  plan.layout.scopes = {protected_scope, protected_scope, catch_scope, protected_scope, {}};
  plan.transfers.resize(graph.edges.size());
  plan.transfers[raise.value] = RaiseTransfer{{0}};
  ExceptionTopology base;
  base.blocks.resize(graph.blocks.size());
  base.owners.resize(graph.blocks.size());
  base.entries = {{entry.value}, {handler.value}};
  base.mapping.regions.resize(1);
  base.mapping.region_roles = {ExceptionRegionRole::kOrdinaryTry};
  for (std::uint32_t b=0; b<graph.blocks.size(); ++b) {
    graph.phases.emplace_back(ExceptionNodeId{b}, InputSiteId{b},
        b == handler.value ? ExceptionPhase::kCatch : ExceptionPhase::kBefore);
    base.mapping.units.emplace_back(PhaseControlUnit{{b}});
    auto& block = base.blocks[b];
    block.first_arc = {static_cast<std::uint32_t>(base.edges.size())};
    const auto& raw = graph.blocks[b];
    for (std::size_t e=raw.first_edge.value; e<raw.first_edge.value+raw.edge_count; ++e) {
      if (e == raise.value) continue;
      const auto& edge = graph.edges[e];
      base.edges.push_back({{b}, {edge.target.value}, edge.kind, block.arc_count++});
      base.mapping.arcs.push_back({EdgeId{static_cast<std::uint32_t>(e)}});
    }
  }

  const auto enclosed = ComposeOrdinaryEnclosures(std::move(base), plan, graph, {}, nullptr,
      ProtocolForwarding{});
  const auto target = [&](EdgeId original) {
    const auto arc = std::ranges::find_if(enclosed.mapping.arcs,
        [&](const auto& mapped) { return mapped.edge == original; });
    test::Check(arc != enclosed.mapping.arcs.end());
    return enclosed.edges[arc-enclosed.mapping.arcs.begin()].target;
  };
  const auto from_protected = target(protected_edge), from_handler = target(handler_edge);
  test::Check(target(repeated_edge) == from_protected && from_protected != from_handler);
  const auto& p = std::get<TryExitUnit>(enclosed.mapping.units[from_protected.value]);
  const auto& h = std::get<TryExitUnit>(enclosed.mapping.units[from_handler.value]);
  test::Check(p.part == CatchPart::kProtected && h.part == CatchPart::kHandler &&
      p.target == join && h.target == join);
}
template<class T,class...U>T Take(std::variant<U...> value,const char* stage) {
  if(auto* p=std::get_if<T>(&value))return std::move(*p);
  std::cout<<"stage="<<stage<<" alternative="<<value.index();
  std::visit([](const auto& f){
    if constexpr(std::is_enum_v<std::decay_t<decltype(f)>>)std::cout<<" enum="<<unsigned(f);
    if constexpr(requires{f.kind;})std::cout<<" kind="<<unsigned(f.kind);
    if constexpr(requires{f.pc;}) {if constexpr(requires{f.pc.value;})std::cout<<" pc="<<f.pc.value;else if(f.pc)std::cout<<" pc="<<f.pc->value;}
  },value);std::cout<<'\n';throw Refused{};
}
void Case(const char* path,unsigned padding,unsigned entity) {
  try {
    auto file=Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path),"file");
    auto hash=Take<corpus::FileFingerprint>(file->Fingerprint(),"fingerprint");
    auto header=Take<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size),"header");
    auto index=Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header),"metadata");

    const auto method=std::find_if(index.methods.begin(),index.methods.end(),[&](const auto& m){return m.offset.value==entity;});
    test::Check(method!=index.methods.end() && method->code);
    const auto call=Take<abc::CallType>(abc::ReadCallType(*file,header,index,method->annotations),"calltype");
    const auto frame=Take<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,method->code->arguments,abc::DecodeCallFlags(call.value)),"frame");
    auto body=Take<abc::MethodBody>(abc::DecodeMethodBody(*file,header.profile,*method->code),"body");
    std::vector<abc::CodeOffset> origins;std::vector<AwaitSite> awaits;
    if(padding) {
      const auto nop=test::Body({0xd5}).instructions.front();
      for(auto& i:body.instructions){i.offset.value+=padding;if(i.branch_target)i.branch_target->value+=padding;}
      for(auto& t:body.tries)t.offset.value+=padding;
      for(auto& h:body.handlers)h.offset.value+=padding;
      body.instructions.insert(body.instructions.begin(),padding,nop);
      for(unsigned i=0;i<padding;++i)body.instructions[i].offset={i};
    }
    auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,header.profile,frame.registers,awaits,&frame),"flow");
    for(std::size_t i=0;i<origins.size();++i)flow.instructions[i].origin=origins[i];

    auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers),"ssa");
    std::vector<EntryValueFact> entry;
    for(std::uint32_t v=0;v<ssa.Values().size();++v)if(std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
      if(const auto* reg=std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);reg && reg->value>=method->code->registers)
        entry.push_back({{v},ValueKinds::Language()});
    auto env=Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow),"environments");
    // These are the SAME conditional premises as PhasedBody, not filled-in
    // Language facts: the ordinary source owner must still close captures and
    // transitive closure writes. This probe never publishes source/ownership.
    auto locals=Take<ExceptionLocals>(ProveExceptionLocals(flow,env, {},ClosureWrites::kLanguage),"locals");
    auto captures=Take<ExceptionCaptures>(PlanExceptionCaptures(flow,env),"captures");
    auto modules=Take<ExceptionModules>(ProveExceptionModules(flow,ssa),"modules");
    std::vector<ExceptionLoadFact> loads=locals.loads;
    loads.insert(loads.end(),captures.loads.begin(),captures.loads.end());
    loads.insert(loads.end(),modules.loads.begin(),modules.loads.end());
    auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entry,PendingExceptionValues::kLanguage,loads, {},CallResultValues::kLanguage,FrameReceiver::kUnknown,kSourceArithmetic),"values");
    auto checked=VerifyExceptionInputs(flow,ssa,env,values,nullptr,ExceptionInputDomain::kHoleTransport);
    if(const auto* f=std::get_if<ExceptionInputFailure>(&checked);f && f->kind==ExceptionInputError::kInternalValue) {
      values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entry,PendingExceptionValues::kLanguage,loads, {},CallResultValues::kLanguage,FrameReceiver::kUnknown,kSourceArithmetic,ExceptionThrowRefinement::kGuardedNonHole),"refined-values");
      checked=VerifyExceptionInputs(flow,ssa,env,values,nullptr,ExceptionInputDomain::kHoleTransport);
    }
    if(const auto* f=std::get_if<ExceptionInputFailure>(&checked)) {
      std::cout<<"input-failure kind="<<unsigned(f->kind)<<" working-pc="<<f->pc.value;
      if(f->node)std::cout<<" node="<<f->node->value;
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
    auto keys=Take<IteratorKeys>(ResolveIteratorKeys({*file,header,index},method->offset,graph),"keys");
    auto scan=Take<IteratorProtocolScan>(ScanIteratorProtocols(graph,input,plan,keys),"scan");
    auto summary=Take<CloseCompletionSummary>(AnalyzeCloseCompletion(body,header.profile,graph,input,plan,keys,scan,SourceContract::kLanguageSourceV4),"summary");
    const auto seal=[&](CloseCompletionSummary value,SourceContract contract=SourceContract::kLanguageSourceV4) {
      return VerifyProtocolRegionOwnership(body,header.profile,graph,input,plan,keys,scan,std::move(value),contract);
    };
    test::Check(std::holds_alternative<CloseCompletionFailure>(seal(summary,SourceContract::kLanguageSourceV3)));
    auto bad=summary;bad.entries[0].pending.payload=CompletionEntryPayload{999};
    test::Check(std::holds_alternative<CloseCompletionFailure>(seal(std::move(bad))));
    bad=summary;bad.regions[0].boundary->ports.pop_back();
    test::Check(std::holds_alternative<CloseCompletionFailure>(seal(std::move(bad))));
    bad=summary;bad.regions[0].boundary->regions.push_back({999});
    test::Check(std::holds_alternative<CloseCompletionFailure>(seal(std::move(bad))));
    bad = summary;
    auto& region = bad.regions.front();
    const auto protocol = region.protocol;
    const auto read = region.read;
    auto& boundary = *region.boundary;
    boundary.region_coverage = CloseProofState::kMissing;
    boundary.missing = CloseCompletionFailure{.kind = CloseCompletionError::kOwnership,
        .ownership_gap = CloseOwnershipGap::kUserTry, .region = TryId{0}};
    const auto refusal = Take<CloseCompletionFailure>(seal(std::move(bad)), "boundary refusal");
    test::Check(refusal.kind == CloseCompletionError::kOwnership && refusal.protocol == protocol &&
        refusal.read == read && refusal.ownership_gap == CloseOwnershipGap::kUserTry && refusal.region == TryId{0});
    const auto enclosing=std::find_if(summary.regions.begin(),summary.regions.end(),[](const auto& r){return r.boundary && !r.boundary->enclosures.empty();});
    if(enclosing!=summary.regions.end()) {
      bad=summary;bad.regions[enclosing-summary.regions.begin()].boundary->enclosures.clear();
      test::Check(std::holds_alternative<CloseCompletionFailure>(seal(std::move(bad))));
      bad=summary;bad.regions[enclosing-summary.regions.begin()].boundary->enclosures[0]={999};
      test::Check(std::holds_alternative<CloseCompletionFailure>(seal(std::move(bad))));
    }
    auto owner=Take<VerifiedProtocolRegionOwnership>(seal(std::move(summary)),"seal");
    auto built_control=BuildExceptionControl(body,graph,input,plan,&owner);
    auto control=Take<ExceptionControl>(std::move(built_control),"control");
    const auto verify=[&](const ExceptionControl& c) {
      return VerifyExceptionControl(body,graph,input,plan,c,&owner);
    };
    Take<std::uint64_t>(verify(control),"verify");
    test::Check(std::holds_alternative<ExceptionControlError>(VerifyExceptionControl(body,graph,input,plan,control)));
    const auto ordinary=BuildExceptionControl(body,graph,input,plan);
    // The ordinary projection may retain the physical exception control.
    // Projecting native close ports requires the verified protocol owner.
    if (const auto* projected = std::get_if<ExceptionControl>(&ordinary)) {
      test::Check(projected->protocol_ports.empty());
      test::Check(std::ranges::none_of(projected->region_roles,
          [](auto role) { return role == ExceptionRegionRole::kProtocolOwned; }));
    }
    const auto refuse=[&](ExceptionControl value){test::Check(std::holds_alternative<ExceptionControlError>(verify(value)));};
    test::Check(!control.protocol_ports.empty());
    auto wrong=control;wrong.protocol_ports[0].pending.payload=CompletionEntryPayload{999};refuse(std::move(wrong));
    wrong=control;wrong.protocol_ports[0].pending.target=ExceptionNodeId{0};refuse(std::move(wrong));
    wrong=control;wrong.protocol_ports.pop_back();refuse(std::move(wrong));
    wrong=control;
    const auto exceptional=std::find_if(wrong.protocol_ports.begin(),wrong.protocol_ports.end(),[](const auto& p){
      return p.outcome.kind==CloseOutcomeKind::kGetterThrow || p.outcome.kind==CloseOutcomeKind::kCallThrow;
    });
    test::Check(exceptional!=wrong.protocol_ports.end());wrong.protocol_ports.erase(exceptional);refuse(std::move(wrong));
    wrong=control;wrong.region_roles[0]=ExceptionRegionRole::kInactive;refuse(std::move(wrong));
    wrong=control;wrong.inactive_phases.push_back({0});refuse(std::move(wrong));
    wrong=control;
    auto unit=std::find_if(wrong.units.begin(),wrong.units.end(),[](const auto& u){return std::holds_alternative<ProtocolCloseUnit>(u);});
    test::Check(unit!=wrong.units.end());std::get<ProtocolCloseUnit>(*unit).entry.successor^=1;refuse(std::move(wrong));
    wrong=control;
    auto arc=std::find_if(wrong.arcs.begin(),wrong.arcs.end(),[](const auto& a){return a.edge.has_value();});
    test::Check(arc!=wrong.arcs.end() && graph.edges.size()>1);
    arc->edge=EdgeId{arc->edge->value ? 0u : 1u};
    refuse(std::move(wrong));
    const auto ordinary_region=std::find_if(control.regions.begin(),control.regions.end(),[](const auto& r){return r.has_value();});
    if(ordinary_region!=control.regions.end()) {
      wrong=control;wrong.regions[ordinary_region-control.regions.begin()]->handler=ordinary_region->value().body;refuse(std::move(wrong));
      wrong=control;wrong.regions[ordinary_region-control.regions.begin()]->entry_phase.value^=1;refuse(std::move(wrong));
      wrong=control;wrong.regions[ordinary_region-control.regions.begin()].reset();refuse(std::move(wrong));
    }

    auto topology = ProjectProtocolControl(graph, plan, input, owner);
    test::Check(topology.edges.size() == topology.mapping.arcs.size());
    std::size_t consumed = 0;
    for (std::uint32_t node = 0; node < topology.blocks.size(); ++node) {
      const auto& block = topology.blocks[node];
      test::Check(block.first_arc.value == consumed);
      for (std::uint8_t successor = 0; successor < block.arc_count; ++successor, ++consumed) {
        const auto& arc = topology.edges[consumed];
        test::Check(arc.source == ControlNodeId{node} && arc.successor == successor &&
            arc.target.value < topology.blocks.size());
        const auto origin = topology.mapping.arcs[consumed].edge;
        if (!origin) continue;
        const auto* phase = std::get_if<PhaseControlUnit>(&topology.mapping.units[node]);
        test::Check(phase && origin->value < graph.edges.size() &&
            phase->block == graph.edges[origin->value].source &&
            arc.kind == graph.edges[origin->value].kind);
      }
    }
    test::Check(consumed == topology.edges.size());
    // Ordinary try composition keeps these original phase IDs, even when
    // it inserts lexical ports. Exhaustion must still cut the same loop arc.
    std::vector<std::optional<ControlNodeId>> phases(input.flow.nodes.size());
    for (std::uint32_t n = 0; n < topology.mapping.units.size(); ++n) {
      if (const auto* phase = std::get_if<PhaseControlUnit>(&topology.mapping.units[n]))
        phases[graph.phases[phase->block.value].input.value] = ControlNodeId{n};
    }
    std::size_t cuts = 0;
    for (const auto& loop : owner.Summary().iterations) {
      if (!loop.loop_header) continue;
      const auto header = phases[loop.loop_header->value];
      const auto source = phases[loop.exhausted.source.value];
      test::Check(header && source);
      const auto& block = topology.blocks[source->value];
      bool exhausted = false;
      for (std::uint32_t e = block.first_arc.value; e < block.first_arc.value + block.arc_count; ++e) {
        const auto origin = topology.mapping.arcs[e].edge;
        if (!origin || graph.edges[origin->value].successor != loop.exhausted.successor) continue;
        const auto kind = topology.edges[e].kind;
        test::Check(std::ranges::any_of(topology.loop_exit_constraints, [&](const auto& cut) {
          return cut.header == header && cut.source == source && cut.kind == kind;
        }));
        exhausted = true;
      }
      test::Check(exhausted);
      ++cuts;
    }
    test::Check(cuts == topology.loop_exit_constraints.size());
  }catch(const Refused&){test::Check(false);}
}
int main(int argc,char**argv) {
  test::Check(argc==2 || argc==3);
  CompactedAccessScope();
  SharedExitAtCapacity();
  NestedExitPropagation();
  const auto entity=argc==3?static_cast<unsigned>(std::stoul(argv[2])):451u;
  for(unsigned padding:{0,200,201,400,800})Case(argv[1],padding,entity);
}
