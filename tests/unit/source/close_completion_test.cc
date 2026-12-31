// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/close_completion.h"
#include "../../../src/source/close_flow_index.h"
#include "../../../src/source/close_frame_routes.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/value_operand_correspondence.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>
#include <source_location>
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
enum class Mutation { kNone,kInitiallyClosed,kReset,kReceiver,kInvertedDone,kRegisters,kSplitDone,kCycleExit,
  kFrameCarry,kChangingCarry };
void CheckCloseReturnRoots() {
  // The merge at 3 feeds a second merge at 4. The handler returns to 4
  // and can select a different value there, but cannot re-enter 3.
  ExceptionFlow flow;
  flow.nodes.resize(6);
  const auto edge = [&](unsigned source, unsigned target, ExceptionArcKind kind) {
    auto& node = flow.nodes[source];
    node.successors[node.successor_count++] = {{target}, kind};
  };
  edge(0, 1, ExceptionArcKind::kTaken);
  edge(0, 2, ExceptionArcKind::kFallthrough);
  edge(1, 3, ExceptionArcKind::kNormal);
  edge(2, 3, ExceptionArcKind::kNormal);
  edge(3, 4, ExceptionArcKind::kNormal);
  edge(4, 5, ExceptionArcKind::kException);
  edge(5, 4, ExceptionArcKind::kNormal);
  CloseReturnRoots roots(flow);
  Check(roots.Stable({{}, MethodEntry{}}));
  Check(roots.Stable({{}, PhiValue{{3}}}));
  Check(!roots.Stable({{}, PhiValue{{4}}}));
  Check(!roots.Stable({{}, InstructionValue{{1}}}));
  Check(!roots.Stable({{}, PhiValue{{6}}}));
}
void CheckReturnAfterLoop() {
  // Node 1 writes the result in each iteration. Node 3 closes on the
  // terminal path. Node 4 represents an unrelated later merge.
  ExceptionFlow flow;
  flow.nodes.resize(5);
  auto edge = [&](unsigned source, unsigned target, ExceptionArcKind kind) {
    auto& node = flow.nodes[source];
    node.successors[node.successor_count++] = {{target}, kind};
  };
  edge(0, 1, ExceptionArcKind::kNormal);
  edge(1, 2, ExceptionArcKind::kNormal);
  edge(2, 1, ExceptionArcKind::kTaken);
  edge(2, 3, ExceptionArcKind::kFallthrough);
  edge(3, 4, ExceptionArcKind::kNormal);
  flow.nodes[1].phase = ExceptionPhase::kCommit;
  const auto dom = std::get<DominatorTree>(BuildExceptionDominators(flow));
  const RegisterValue values[]{{{}, InstructionValue{{1}}}, {{}, PhiValue{{4}}}, {{}, PhiValue{{1}}}};
  const ValueIdentities distinct{{{0}, {0}, {2}}};
  CloseReturnRoots roots(flow, values, distinct);
  Check(roots.StableAt({0}, {3}, dom));
  Check(!roots.StableAt({0}, {2}, dom)); // Can execute the write again.
  Check(!roots.StableAt({0}, {0}, dom)); // Not yet available.
  // The same static producer can now be carried across the backedge.
  const ValueIdentities carried{{{0}, {0}, {0}}};
  Check(!CloseReturnRoots(flow, values, carried).StableAt({0}, {3}, dom));
}
void CheckCloseFailureDispatch(bool split) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes;
  if (split) bytes = {byte(Op::kJMP_IMM8), 2};
  const auto call = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED),
                            byte(Op::kRETURNUNDEFINED)});
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = {call};
  region.length = 2;
  region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = {call + 3};
  handler.length = 1;
  body.handlers.push_back(handler);
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 5));
  const auto source = Node(flow, call, ExceptionPhase::kBefore);
  const auto& node = flow.nodes[source.value];
  for (std::uint8_t edge = 0; edge < node.successor_count; ++edge) {
    const bool exceptional = node.successors[edge].kind == ExceptionArcKind::kException;
    CloseOutcomeLeaving outcome{0, CompletionEdge{source, edge}, {PendingCompletionKind::kThrow},
                                {CloseOutcomeKind::kCallThrow}};
    if (!exceptional) outcome.pending.kind = PendingCompletionKind::kReturn;
    Check(CloseFailureHandler(flow, PendingCompletionKind::kReturn, outcome) ==
          (exceptional ? std::optional{TryId{0}} : std::nullopt));
    Check(!CloseFailureHandler(flow, PendingCompletionKind::kThrow, outcome));
    outcome.pending.kind = PendingCompletionKind::kReturn;
    Check(!CloseFailureHandler(flow, PendingCompletionKind::kReturn, outcome));
  }
}
void CheckCloseFrameIngress(std::size_t padding) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
  bytes.insert(bytes.end(), padding, byte(Op::kNOP));
  // Both taken edges and the fallthrough reach the same pop before the
  // close. Ingress coverage also includes a third, disconnected return.
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 3, byte(Op::kJEQZ_IMM8), 7,
      byte(Op::kLDA_V8), 4, byte(Op::kJEQZ_IMM8), 3, byte(Op::kNOP),
      byte(Op::kPOPLEXENV), byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 1, 0,
      byte(Op::kRETURNUNDEFINED), byte(Op::kRETURNUNDEFINED)});
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 5));
  const auto pop = Node(flow, padding + 11, ExceptionPhase::kCommit);
  const auto read = Node(flow, padding + 12, ExceptionPhase::kBefore);
  const auto disconnected = Node(flow, padding + 17, ExceptionPhase::kBefore);
  CloseCompletionRegion region;
  region.members.push_back({read, CloseMemberRole::kReturnRead});
  region.outcomes.emplace();
  region.boundary.emplace();
  region.boundary->entry_coverage = CloseProofState::kVerified;
  region.boundary->port_coverage = CloseProofState::kVerified;
  const CloseFrameRegionPair pairs[]{{region, region}};
  const CloseFrameIngressPair ingress[]{{{0}, {0}}, {{0}, {0}}};
  const auto match = [](ExceptionNodeId a, ExceptionNodeId b) -> std::optional<EnvironmentFrameBranchOrder> {
    if (a != b) return {};
    return EnvironmentFrameBranchOrder::kSame;
  };
  const auto exit = [](ExceptionNodeId a, ExceptionNodeId b) { return a == b; };
  const auto verified = ProveCloseFrameRoutes(flow, flow, {pairs, {}, ingress}, match, exit);
  const auto& proof = std::get<EnvironmentFrameRouteProof>(verified);
  Check(std::ranges::count_if(proof.anchors, [](const auto& cut) {
    return cut.position == EnvironmentFrameRoutePosition::kEntry;
  }) == 2);
  Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(flow, flow, proof.anchors)));
  auto changed = flow;
  auto& removed_pop = changed.instructions[changed.nodes[pop.value].instruction.value];
  removed_pop.operation = NoOperation{};
  removed_pop.effects = {};
  Check(std::holds_alternative<EnvironmentFrameRouteProof>(ProveCloseFrameRoutes(flow, changed, {pairs}, match, exit)));
  Check(std::get<EnvironmentFrameError>(ProveCloseFrameRoutes(flow, changed, {pairs, {}, ingress}, match, exit)) ==
      EnvironmentFrameError::kCorrespondence);
  const CloseFrameIngressPair outside[]{{disconnected, disconnected}};
  Check(std::get<EnvironmentFrameError>(ProveCloseFrameRoutes(flow, flow, {pairs, {}, outside}, match, exit)) ==
      EnvironmentFrameError::kCorrespondence);
}
void CheckCloseFramePorts(const ExceptionFlow& flow, const CloseCompletionSummary& summary,
                         const ValueProgram& values) {
  auto reordered = summary.regions;
  std::vector<CloseFrameRegionPair> pairs;
  for (std::size_t i = 0; i < reordered.size(); ++i) {
    auto& boundary = *reordered[i].boundary;
    std::ranges::reverse(boundary.ports);
    pairs.push_back({summary.regions[i], reordered[i]});
  }
  const auto match = [](ExceptionNodeId a, ExceptionNodeId b) -> std::optional<EnvironmentFrameBranchOrder> {
    if (a != b) return {};
    return EnvironmentFrameBranchOrder::kSame;
  };
  const auto same_exit = [](ExceptionNodeId a, ExceptionNodeId b) { return a == b; };
  const auto check = [&]() {
    return ProveCloseFrameRoutes(flow, flow, {pairs}, match, same_exit);
  };
  const auto checked = check();
  const auto& proof = std::get<EnvironmentFrameRouteProof>(checked);
  Check(std::ranges::count_if(proof.anchors, [](const auto& cut) {
    return cut.position == EnvironmentFrameRoutePosition::kEntry;
  }) == static_cast<std::ptrdiff_t>(pairs.size()));
  Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(flow, flow, proof.anchors)));
  std::vector<std::vector<CloseFrameActivationPair>> arrivals(pairs.size());
  auto guarded_pairs = pairs;
  for (std::size_t i = 0; i < guarded_pairs.size(); ++i) {
    for (const auto& arrival : summary.entries)
      if (arrival.read == guarded_pairs[i].original.read) arrivals[i].push_back({arrival, arrival});
    Check(!arrivals[i].empty());
    guarded_pairs[i].activations = arrivals[i];
  }
  const auto including_guards = ProveCloseFrameRoutes(flow, flow, {guarded_pairs}, match, same_exit);
  const auto& guarded = std::get<EnvironmentFrameRouteProof>(including_guards);
  Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(flow, flow, guarded.anchors)));
  const auto branch = std::ranges::find_if(guarded.anchors, [&](const auto& anchor) {
    const auto& phase = values.phases[anchor.original.value];
    return phase.phase == ExceptionPhase::kCommit && phase.operation &&
        std::holds_alternative<ValueBranch>(values.ops[phase.operation->value].operation);
  });
  Check(branch != guarded.anchors.end());
  const auto& branch_op = values.ops[values.phases[branch->original.value].operation->value];
  Check(branch_op.use_count == 1);
  const auto& condition = values.uses[branch_op.first_use.value].operand;
  const auto identities = std::get<ValueIdentities>(AnalyzeValueIdentities(values));
  const ValueOperandLayout layout{values, identities.canonical};
  std::vector<ValueSourcePair> inputs;
  if (const auto* value = std::get_if<ValueId>(&condition)) inputs.push_back({*value, *value});
  const auto route = std::span(&*branch, 1);
  Check(std::holds_alternative<std::uint64_t>(VerifyFrameRouteOperands(layout, layout, route, inputs)));
  auto changed = values;
  // The route and opcode are identical. Only the value consumed by the
  // branch differs, so the check must inspect the use at the Commit cut.
  Check(!ReplaceLiteralUse(changed, branch_op.first_use, IntegerLiteral{27}));
  const auto bad_condition = VerifyFrameRouteOperands(layout, {changed, identities.canonical}, route, inputs);
  Check(std::get<ValueOperandCorrespondenceFailure>(bad_condition).kind == ValueOperandCorrespondenceError::kValue);
  for (const auto& arrival : summary.entries) {
    const auto& node = flow.nodes[arrival.source.source.value];
    const auto target = node.successors[arrival.source.successor].target;
    Check(std::ranges::any_of(guarded.anchors, [&](const auto& cut) {
      return cut.position == EnvironmentFrameRoutePosition::kEntry && cut.original == target;
    }));
  }
  const auto caught = std::ranges::find_if(proof.anchors, [&](const auto& cut) {
    return cut.position == EnvironmentFrameRoutePosition::kExit &&
        flow.nodes[cut.original.value].phase == ExceptionPhase::kCatch;
  });
  if (caught != proof.anchors.end()) {
    const auto& node = flow.nodes[caught->original.value];
    Check(node.successor_count == 1);
    const auto next = node.successors[0].target;
    const CloseFrameContinuationPair continuation{caught->original, caught->lowered, next, next};
    const std::array routes{continuation, continuation};
    const auto extended = ProveCloseFrameRoutes(flow, flow, {pairs, routes}, match, same_exit);
    const auto& augmented = std::get<EnvironmentFrameRouteProof>(extended);
    Check(std::ranges::any_of(augmented.anchors, [&](const auto& cut) {
      return cut.original == caught->original && cut.position == EnvironmentFrameRoutePosition::kEntry;
    }));
    Check(std::holds_alternative<std::uint64_t>(VerifyEnvironmentFrameRoutes(flow, flow, augmented.anchors)));
    auto unknown_port = continuation;
    unknown_port.original_start = ExceptionNodeId{0};
    Check(std::get<EnvironmentFrameError>(ProveCloseFrameRoutes(flow, flow,
        {pairs, std::span(&unknown_port, 1)}, match, same_exit)) == EnvironmentFrameError::kInput);
  }
  reordered.front().boundary->port_coverage = CloseProofState::kMissing;
  Check(std::get<EnvironmentFrameError>(check()) == EnvironmentFrameError::kInput);
  reordered.front().boundary->port_coverage = CloseProofState::kVerified;
  for (auto& close : reordered) {
    auto port = std::ranges::find_if(close.boundary->ports,
        [](const auto& record) { return std::holds_alternative<CompletionEdge>(record.exit); });
    if (port == close.boundary->ports.end()) continue;
    port->pending.kind = port->pending.kind == PendingCompletionKind::kThrow
        ? PendingCompletionKind::kReturn : PendingCompletionKind::kThrow;
    Check(std::get<EnvironmentFrameError>(check()) == EnvironmentFrameError::kCorrespondence);
    break;
  }
}
// Independent sites from ark_disasm for iterator_protocol.
struct Sites {
  unsigned initial, done, reset, call;
  std::uint8_t closed, other;
};
constexpr Sites original_return{34,56,103,121,7,10},original_throw{34,56,94,112,7,10};
// Reset v5 before the copy to v7 feeds the exceptional close.
constexpr Sites optimized_return{35,55,88,113,5,3},optimized_throw{21,41,64,80,2,1};

void Method(bool optimized,const IteratorKeyInput& file,const abc::MethodInfo& method,unsigned padding=0,Mutation mutation=Mutation::kNone,SourceContract contract=kSourceContract) {
  auto body=std::get<abc::MethodBody>(abc::DecodeMethodBody(file.file,file.header.profile,*method.code));
  const auto& sites=method.offset.value==423?(optimized?optimized_return:original_return):
      (optimized?optimized_throw:original_throw);
  const bool carry=mutation==Mutation::kFrameCarry || mutation==Mutation::kChangingCarry;
  if(carry) {
    // Return the carried input in the fixture's normal return-close. A
    // backedge copy creates a loop phi without changing the input identity.
    const unsigned return_load=optimized?241:246;
    const std::uint8_t input_slot=optimized?method.code->registers+3:3;
    const auto operand=mutation==Mutation::kFrameCarry?input_slot:
        static_cast<std::uint8_t>(method.code->registers+2); // receiver, a distinct entry value
    auto copy=test::Body({static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8),input_slot,operand}).instructions.front();
    // O1 folds the latch into a conditional branch. Split its taken edge
    // so the carried copy runs only on another iteration.
    unsigned latch=309;
    if(optimized) {
      auto branch=std::ranges::find_if(body.instructions,[](const auto& i){return i.offset.value==161;});
      Check(branch!=body.instructions.end() && branch->branch_target);
      latch=body.instructions.back().offset.value+body.instructions.back().decoded.size;
      auto jump=test::Body({0x98,0,0,0,0}).instructions.front();
      jump.offset={latch};
      jump.branch_target=branch->branch_target;
      Check(latch-branch->offset.value<=INT8_MAX);
      branch->branch_target=abc::CodeOffset{latch};
      branch->decoded.operands[0].raw_bits=latch-branch->offset.value;
      jump.decoded.operands[0].raw_bits=static_cast<std::uint32_t>(
          std::int64_t(jump.branch_target->value)-latch-copy.decoded.size);
      body.instructions.push_back(jump);
    }
    copy.offset={latch};
    const auto shift=[&](std::uint32_t pc){return pc>latch?pc+copy.decoded.size:pc;};
    for(auto& instruction:body.instructions) {
      if(instruction.offset.value==return_load)instruction.decoded.operands[0].raw_bits=input_slot;
      if(instruction.offset.value>=latch)instruction.offset.value+=copy.decoded.size;
      if(instruction.branch_target) {
        instruction.branch_target->value=shift(instruction.branch_target->value);
        instruction.decoded.branch_delta=std::int64_t(instruction.branch_target->value)-instruction.offset.value;
      }
    }
    for(auto& region:body.tries) {
      const auto end=shift(region.offset.value+region.length);
      region.offset.value=shift(region.offset.value);region.length=end-region.offset.value;
    }
    for(auto& handler:body.handlers) {
      const auto end=shift(handler.offset.value+handler.length);
      handler.offset.value=shift(handler.offset.value);handler.length=end-handler.offset.value;
    }
    const auto at=std::lower_bound(body.instructions.begin(),body.instructions.end(),copy.offset,
        [](const auto& instruction,auto pc){return instruction.offset<pc;});
    body.instructions.insert(at,copy);
  }
  if(mutation==Mutation::kSplitDone || mutation==Mutation::kCycleExit) {
    const auto end=body.instructions.back().offset.value+body.instructions.back().decoded.size;
    const auto at=std::find_if(body.instructions.begin(),body.instructions.end(),[&](const auto& i){return i.offset.value==sites.done;});
    const auto target=*at->branch_target;
    auto jump=test::Body({0x98,0,0,0,0}).instructions.front();jump.offset={end};
    jump.branch_target=mutation==Mutation::kCycleExit?abc::CodeOffset{end}:target;
    jump.decoded.branch_delta=std::int64_t(jump.branch_target->value)-end;
    jump.decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*jump.decoded.branch_delta);
    at->branch_target=abc::CodeOffset{end};at->decoded.branch_delta=std::int64_t(end)-at->offset.value;
    at->decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*at->decoded.branch_delta);
    body.instructions.push_back(jump);
  }
  if(mutation==Mutation::kReset) {
    const unsigned at=sites.reset;
    auto inserted=test::Body({0x03,0x61,sites.closed}).instructions;
    const auto shift=[&](std::uint32_t pc){return pc>=at?pc+3:pc;};
    for(auto& i:body.instructions) {
      i.offset.value=shift(i.offset.value);
      if(i.branch_target){i.branch_target->value=shift(i.branch_target->value);i.decoded.branch_delta=std::int64_t(i.branch_target->value)-i.offset.value;}
    }
    for(auto& t:body.tries){const auto end=shift(t.offset.value+t.length);t.offset.value=shift(t.offset.value);t.length=end-t.offset.value;}
    for(auto& h:body.handlers){const auto end=shift(h.offset.value+h.length);h.offset.value=shift(h.offset.value);h.length=end-h.offset.value;}
    for(auto& i:inserted)i.offset.value+=at;
    const auto pos=std::lower_bound(body.instructions.begin(),body.instructions.end(),at,[](const auto& i,unsigned pc){return i.offset.value<pc;});
    body.instructions.insert(pos,inserted.begin(),inserted.end());
  }
  if(mutation!=Mutation::kNone)for(auto& i:body.instructions) {
    if(mutation==Mutation::kRegisters)for(auto& operand:i.decoded.operands)
      if(operand.kind==abc::OperandKind::kRegister) {
        const auto other=optimized?sites.other:15u;
        if(operand.raw_bits==sites.closed)operand.raw_bits=other;else if(operand.raw_bits==other)operand.raw_bits=sites.closed;
      }
    if(mutation==Mutation::kInitiallyClosed && i.offset.value==sites.initial)i.decoded=test::Body({0x02}).instructions[0].decoded;
    if(mutation==Mutation::kReceiver && i.offset.value==sites.call)i.decoded.operands[1].raw_bits=sites.other;
    if(mutation==Mutation::kInvertedDone && i.offset.value==sites.done) {
      i.decoded.opcode=i.decoded.opcode==abc::Opcode::kJNEZ_IMM16?abc::Opcode::kJEQZ_IMM16:abc::Opcode::kJEQZ_IMM8;
    }
  }
  if(padding) {
    const auto nop=test::Body({0xd5}).instructions.front();
    for(auto& instruction:body.instructions) {
      instruction.offset.value+=padding;
      if(instruction.branch_target) instruction.branch_target->value+=padding;
    }
    for(auto& region:body.tries) region.offset.value+=padding;
    for(auto& handler:body.handlers) handler.offset.value+=padding;
    body.instructions.insert(body.instructions.begin(),padding,nop);
    for(unsigned i=0;i<padding;++i) body.instructions[i].offset={i};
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
  const auto analyze=[&]() {
    return AnalyzeCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,contract);
  };
  const auto verify=[&](const CloseCompletionSummary& summary) {
    return VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,summary,contract);
  };
  auto result=analyze();
  if(mutation!=Mutation::kNone && mutation!=Mutation::kRegisters && mutation!=Mutation::kSplitDone && !carry) {
    Check(std::holds_alternative<CloseCompletionFailure>(result));return;
  }
  if(const auto* f=std::get_if<CloseCompletionFailure>(&result)) {
    std::cerr<<"failure="<<unsigned(f->kind)<<" method="<<method.offset.value<<'\n';Check(false);
  }
  const auto& summary=std::get<CloseCompletionSummary>(result);
  if (mutation == Mutation::kNone && contract == kSourceContract) CheckCloseFramePorts(flow, summary, graph);
  if(carry) {
    const auto entry=std::find_if(summary.entries.begin(),summary.entries.end(),
        [](const auto& e){return e.pending.kind==PendingCompletionKind::kReturn;});
    Check(entry!=summary.entries.end());
    const auto id=std::get<SsaValueId>(entry->pending.payload);
    Check(std::holds_alternative<MethodEntry>(ssa.Values()[id.value].origin)==(mutation==Mutation::kFrameCarry));
    Check(entry->obligations[static_cast<unsigned>(CloseObligation::kPriority)].state==CloseProofState::kVerified);
    Check(std::holds_alternative<std::uint64_t>(verify(summary)));
    return;
  }
  if(ExternalExceptionNoHole(contract)==ExternalExceptionPolicy::kNoHoleV1)for(const auto& r:summary.regions) {
    Check(r.outcomes && !r.outcomes->events.empty());
    for(const auto& m:r.members)Check(m.role!=CloseMemberRole::kUnproved);
  }
  Check(summary.regions.size()==(method.offset.value==423?3:1));
  const auto verified=verify(summary);
  if(const auto* f=std::get_if<CloseCompletionFailure>(&verified)) {
    std::cerr<<"verify failure="<<unsigned(f->kind)<<" method="<<method.offset.value<<'\n';Check(false);
  }
  for(const auto& e:summary.entries) {
    Check(e.obligations[static_cast<unsigned>(CloseObligation::kGuard)].state==CloseProofState::kVerified);
    Check(e.obligations[static_cast<unsigned>(CloseObligation::kReference)].state==CloseProofState::kVerified);
    const auto priority=e.obligations[static_cast<unsigned>(CloseObligation::kPriority)].state;
    if(e.pending.kind==PendingCompletionKind::kThrow)Check(priority==CloseProofState::kVerified);
    else if(ExternalExceptionNoHole(contract)==ExternalExceptionPolicy::kNoHoleV1) {
      if(priority!=CloseProofState::kVerified) {
        const auto& f=*e.obligations[static_cast<unsigned>(CloseObligation::kPriority)].missing;
        std::cerr<<"V4 missing pc="<<(f.node?flow.instructions[flow.nodes[f.node->value].instruction.value].pc.value:UINT32_MAX)<<'\n';
      }
      Check(priority==CloseProofState::kVerified);
    } else {
      Check(priority==CloseProofState::kMissing); // Conservative paths are NOT a pass.
      const auto& missing=e.obligations[static_cast<unsigned>(CloseObligation::kPriority)].missing;
      Check(missing && missing->priority && missing->node && missing->outcome_gap);
      if(!padding && mutation==Mutation::kNone)std::cout<<"priority-gap="<<unsigned(*missing->priority)
        <<" outcome-gap="<<unsigned(*missing->outcome_gap)<<" pc="
        <<flow.instructions[flow.nodes[missing->node->value].instruction.value].pc.value<<'\n';
    }
    if(method.offset.value==451 || ExternalExceptionNoHole(contract)==ExternalExceptionPolicy::kNoHoleV1)
      Check(e.obligations[static_cast<unsigned>(CloseObligation::kOwnership)].state==CloseProofState::kVerified);
    else Check(e.obligations[static_cast<unsigned>(CloseObligation::kOwnership)].state==CloseProofState::kMissing);
    if(const auto& missing=e.obligations[static_cast<unsigned>(CloseObligation::kOwnership)].missing)Check(missing->kind!=CloseCompletionError::kExternalEntry);
    if(!padding && mutation==Mutation::kNone)std::cout<<"entry-pc="<<flow.instructions[flow.nodes[e.source.source.value].instruction.value].pc.value
      <<" contract="<<SourceContractName(contract)<<" kind="<<unsigned(e.pending.kind)<<" priority="<<unsigned(priority)<<" ownership="<<unsigned(e.obligations[static_cast<unsigned>(CloseObligation::kOwnership)].state)<<'\n';
  }
  const auto reject=[&](const CloseCompletionSummary& bad,
      std::source_location site=std::source_location::current()) {
    const auto checked=verify(bad);
    if(!std::holds_alternative<CloseCompletionFailure>(checked))
      std::cerr<<"accepted mutation at "<<site.line()<<'\n';
    Check(std::holds_alternative<CloseCompletionFailure>(checked));
  };
  Check(summary.iterations.size()==scan.candidates.size());
  auto stale_iteration=summary;
  stale_iteration.iterations.front().exhausted.successor^=1;
  reject(stale_iteration);
  if (!padding && mutation == Mutation::kNone && contract == kSourceContract) {
    CloseEntries forward;
    auto native = AnalyzeNativeCloseCompletion(body, file.header.profile, graph, input, regions,
        keys, scan, contract, forward);
    const auto& fresh = std::get<CloseCompletionSummary>(native);
    const auto replay = [&](const CloseCompletionSummary& candidate) {
      return VerifyCloseCompletion(body, file.header.profile, graph, input, regions, keys, scan,
          candidate, contract, nullptr, &forward);
    };
    // Cross-check each handoff against a direction that reconstructs its
    // own identities, phase locations, predecessors and dominance tree.
    Check(std::holds_alternative<std::uint64_t>(verify(fresh)));
    Check(std::holds_alternative<std::uint64_t>(replay(summary)));
    Check(std::holds_alternative<std::uint64_t>(replay(fresh)));
    Check(std::holds_alternative<CloseCompletionFailure>(replay(stale_iteration)));
    // Even matching changes to both producer artifacts cannot authorize a
    // different exit. Verification rediscovers it from the original flow.
    forward.iterations.front().exhausted.successor ^= 1;
    Check(std::holds_alternative<CloseCompletionFailure>(replay(fresh)));
    Check(std::holds_alternative<CloseCompletionFailure>(replay(stale_iteration)));
  }
  if(ExternalExceptionNoHole(contract)==ExternalExceptionPolicy::kNoHoleV1) {
    Check(std::holds_alternative<CloseCompletionFailure>(VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,summary,SourceContract::kLanguageSourceV3)));
    auto forged=summary;
    Check(!forged.regions[0].outcomes->catch_payloads.empty());
    auto& fact=forged.regions[0].outcomes->catch_payloads.front();
    fact.domain=fact.domain==CatchPayloadDomain::kNonHole?CatchPayloadDomain::kHolePossible:CatchPayloadDomain::kNonHole;
    reject(forged);
  }
  auto bad=summary;bad.method.value+=1;reject(bad);
  bad = summary;
  bad.has_nested_acquisition = !summary.has_nested_acquisition;
  reject(bad);
  bad=summary;bad.regions[0].iteration.exit=ExceptionNodeId{UINT32_MAX};reject(bad);
  bad=summary;bad.regions[0].iteration.exhausted.successor^=1;reject(bad);
  bad=summary;bad.entries[0].pending.payload=CompletionEntryPayload{99};reject(bad);
  bad=summary;bad.entries[0].pending.target=ExceptionNodeId{0};reject(bad);
  bad=summary;bad.entries.erase(bad.entries.begin());reject(bad);
  bad=summary;auto& ownership=bad.entries[0].obligations[static_cast<unsigned>(CloseObligation::kOwnership)];
  ownership.state=ownership.state==CloseProofState::kVerified?CloseProofState::kMissing:CloseProofState::kVerified;reject(bad);
  Check(summary.regions[0].boundary.has_value());
  bad=summary;bad.regions[0].boundary->entry_coverage=CloseProofState::kMissing;reject(bad);
  bad=summary;bad.regions[0].boundary->port_coverage=CloseProofState::kMissing;reject(bad);
  bad=summary;bad.regions[0].boundary->private_state=bad.regions[0].boundary->private_state==CloseProofState::kVerified?CloseProofState::kMissing:CloseProofState::kVerified;reject(bad);
  bad=summary;bad.regions[0].boundary->ports.clear();reject(bad);
  bad=summary;bad.regions[0].boundary->ports[0].pending.target=ExceptionNodeId{0};reject(bad);
  bad=summary;bad.regions[0].boundary->private_slots.push_back({abc::RegisterId{999}});reject(bad);
  bad=summary;bad.regions[0].boundary->unreachable_entries.push_back({{0},0});reject(bad);
  bad=summary;bad.regions[0].boundary->regions.push_back({999});reject(bad);
  bad=summary;bad.regions.back().boundary->protected_ranges.clear();reject(bad);
  for(std::size_t r=0;r<summary.regions.size();++r)if(summary.regions[r].boundary) {
    const auto& ranges=summary.regions[r].boundary->protected_ranges;
    for(std::size_t t=0;t<ranges.size();++t)if(ranges[t].role==ProtectedRangeRole::kLoopBody) {
      bad=summary;bad.regions[r].boundary->protected_ranges[t].role=ProtectedRangeRole::kCloseCode;reject(bad);
      bad=summary;bad.regions[r].boundary->protected_ranges[t].ordinary.push_back({0});reject(bad);
      bad=summary;bad.regions[r].boundary->protected_ranges[t].transport.push_back({0});reject(bad);
      bad=summary;bad.regions[r].boundary->protected_ranges[t].protocol.push_back({0});reject(bad);
      if(!ranges[t].protocol.empty()) {
        bad=summary;bad.regions[r].boundary->protected_ranges[t].protocol.clear();reject(bad);
      }
      bad=summary;bad.regions[r].boundary->protected_ranges[t].dispatch.push_back({{0},0});reject(bad);
      bad=summary;bad.regions[r].boundary->protected_ranges[t].exits.push_back({{0},0});reject(bad);
    }
  }
  bad=summary;bad.regions[0].members.pop_back();reject(bad);
  bad=summary;bad.regions[0].edges.pop_back();reject(bad);
  bad=summary;bad.regions[0].call=OpId{0};reject(bad);
  Check(summary.regions[0].outcomes && !summary.regions[0].outcomes->leaving.empty());
  bad=summary;bad.regions[0].outcomes->leaving[0].outcome.kind=CloseOutcomeKind::kSuccessObject;reject(bad);
  Check(!summary.regions[0].outcomes->comparisons.empty());
  bad=summary;bad.regions[0].outcomes->comparisons.clear();reject(bad);
  bad=summary;bad.regions[0].outcomes->events.clear();reject(bad);
  bad=summary;bad.regions[0].outcomes->events.front().proved=!bad.regions[0].outcomes->events.front().proved;reject(bad);
  bad=summary;bad.regions[0].outcomes->events.front().node=ExceptionNodeId{0};reject(bad);
  bad=summary;bad.regions[0].members.push_back(bad.regions[0].members.front());reject(bad);
  bad=summary;bad.regions[0].edges[0].successor=2;reject(bad);
  bad=summary;bad.entries[0].obligations[static_cast<unsigned>(CloseObligation::kPriority)]={CloseProofState::kVerified,{}};
  if(summary.entries[0].pending.kind!=PendingCompletionKind::kThrow && ExternalExceptionNoHole(contract)==ExternalExceptionPolicy::kPinnedRuntime)reject(bad);
  bad=summary;bad.entries[0].obligations[static_cast<unsigned>(CloseObligation::kGuard)]={CloseProofState::kMissing,{}};reject(bad);
  if(padding || mutation==Mutation::kNone) {
    const auto used=std::get<std::uint64_t>(verified);
    if(!padding && mutation==Mutation::kNone)for(const auto fraction:{1u,2u,3u})
      {}
    Check(std::holds_alternative<std::uint64_t>(verify(summary)));
    Check(std::holds_alternative<CloseCompletionSummary>(analyze()));
  }

}
}
int main(int argc,char** argv) {
  CheckCloseReturnRoots();
  CheckReturnAfterLoop();
  for (const bool split : {false, true}) CheckCloseFailureDispatch(split);
  for (const auto padding : {0U, 200U, 201U, 402U}) CheckCloseFrameIngress(padding);
  const bool optimized=argc==3 && std::string_view(argv[2])=="--o1";
  Check(argc==2 || optimized);
  const auto file=std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  const auto hash=std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header=std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size));
  const auto index=std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
  unsigned tested=0;
  for(const auto& method:index.methods) if(method.offset.value==423 || method.offset.value==451) {
    ++tested;
    Method(optimized,{*file,header,index},method);
    if(method.offset.value==451)Method(optimized,{*file,header,index},method,0,Mutation::kNone,SourceContract::kLanguageSourceV4);
    if(method.offset.value==423)for(auto contract:{SourceContract::kLanguageSourceV1,SourceContract::kLanguageSourceV2,SourceContract::kLanguageSourceV3,SourceContract::kLanguageSourceV4})
      Method(optimized,{*file,header,index},method,0,Mutation::kNone,contract);
    Method(optimized,{*file,header,index},method,0,Mutation::kRegisters);
    Method(optimized,{*file,header,index},method,0,Mutation::kSplitDone);
    if(method.offset.value==423) {
      Method(optimized,{*file,header,index},method,0,Mutation::kFrameCarry);
      Method(optimized,{*file,header,index},method,0,Mutation::kChangingCarry);
    }
    for(auto mutation:{Mutation::kInitiallyClosed,Mutation::kReset,Mutation::kReceiver,Mutation::kInvertedDone,Mutation::kCycleExit})Method(optimized,{*file,header,index},method,0,mutation);
    for(unsigned n:{200,201,400,800}) Method(optimized,{*file,header,index},method,n,
        Mutation::kNone,SourceContract::kLanguageSourceV4);
  }
  Check(tested==2);
}
