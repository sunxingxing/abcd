// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/close_entries.h"
#include "../../../src/source/close_completion.h"
#include "../../../src/source/close_guard_edges.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>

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
enum class GuardTransport { kDirect, kCopies, kRedefined, kCatch, kReentry };
void GuardedCloseInputs(GuardTransport variant, unsigned copies = 1) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  std::vector<std::uint8_t> bytes;
  const auto here = [&] { return static_cast<unsigned>(bytes.size()); };
  const auto emit = [&](Op op, std::initializer_list<std::uint8_t> operands = {}) {
    const auto pc = here();
    bytes.push_back(byte(op));
    bytes.insert(bytes.end(), operands);
    return pc;
  };
  const auto target = [&](unsigned from, unsigned to) {
    const auto offset = std::uint32_t(to - from);
    for (unsigned i = 0; i < 4; ++i)
      bytes[from + 1 + i] = static_cast<std::uint8_t>(offset >> (i * 8));
  };
  emit(Op::kLDA_V8, {2});
  const auto choice = emit(Op::kJEQZ_IMM32, {0, 0, 0, 0});
  emit(Op::kLDTRUE);
  emit(Op::kSTA_V8, {0});
  const auto merge = emit(Op::kJMP_IMM32, {0, 0, 0, 0});
  target(choice, here());
  emit(Op::kLDFALSE);
  emit(Op::kSTA_V8, {0});
  const auto guard = emit(Op::kLDA_V8, {0});
  target(merge, guard);
  const auto bypass = emit(Op::kJNEZ_IMM32, {0, 0, 0, 0});
  if (variant == GuardTransport::kCopies) emit(Op::kMOV_V8_V8, {1, 0});
  const auto other = emit(Op::kJMP_IMM32, {0, 0, 0, 0});
  std::vector<unsigned> copy_sites;
  std::optional<unsigned> transport, catch_site, throws;
  if (variant != GuardTransport::kDirect) {
    target(bypass, here());
    if (variant == GuardTransport::kCopies) {
      std::uint8_t source = 0;
      for (unsigned i = 0; i < copies; ++i) {
        const std::uint8_t dest = i + 1 == copies ? 1 : (source == 3 ? 4 : 3);
        copy_sites.push_back(emit(Op::kMOV_V8_V8, {dest, source}));
        source = dest;
      }
    }
    if (variant == GuardTransport::kRedefined || variant == GuardTransport::kReentry) {
      emit(Op::kLDFALSE);
      emit(Op::kSTA_V8, {0});
    }
    if (variant == GuardTransport::kCatch) {
      emit(Op::kLDA_V8, {2});
      throws = emit(Op::kCALLARG0_IMM8, {0});
    }
    transport = emit(Op::kJMP_IMM32, {0, 0, 0, 0});
    target(*transport, variant == GuardTransport::kReentry ? guard : here());
  } else target(bypass, here());
  const auto result = emit(Op::kLDA_V8, {variant == GuardTransport::kCopies ? std::uint8_t{1} : std::uint8_t{0}});
  target(other, result);
  emit(Op::kRETURN);
  if (throws) {
    catch_site = emit(Op::kLDA_V8, {0});
    emit(Op::kRETURN);
  }
  auto body = test::Body(bytes);
  if (throws) {
    abc::TryRegion region;
    region.offset = {*throws};
    region.length = *transport - *throws;
    region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler;
    handler.offset = {*catch_site};
    handler.length = here() - *catch_site;
    body.handlers.push_back(handler);
  }
  constexpr auto kFrame = 5;
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1206, kFrame));
  IdfQuota work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, kFrame, work));
  const auto read = [&](unsigned pc) {
    const auto uses = ssa.Reads(Node(flow, pc, ExceptionPhase::kBefore));
    Check(uses.size() == 1);
    return uses.front().value;
  };
  const auto tested = read(guard);
  const auto phi = std::get<PhiValue>(ssa.Values()[tested.value].origin);
  const auto edge = [&](unsigned pc, ExceptionPhase phase, ExceptionArcKind kind) {
    const auto node = Node(flow, pc, phase);
    const auto& source = flow.nodes[node.value];
    for (std::uint8_t i = 0; i < source.successor_count; ++i)
      if (source.successors[i].kind == kind) return CompletionEdge{node, i};
    Check(false);
    return CompletionEdge{};
  };
  std::vector<std::uint32_t> predecessors(flow.nodes.size() + 1);
  for (const auto& node : flow.nodes)
    for (std::uint8_t i = 0; i < node.successor_count; ++i)
      ++predecessors[node.successors[i].target.value + 1];
  for (std::size_t i = 1; i < predecessors.size(); ++i) predecessors[i] += predecessors[i - 1];
  std::vector<std::optional<SsaValueId>> inputs(ssa.Values().size());
  for (const auto pc : copy_sites) inputs[ssa.Write(Node(flow, pc, ExceptionPhase::kCommit))->value] = read(pc);
  const auto yes = edge(bypass, ExceptionPhase::kCommit, ExceptionArcKind::kTaken);
  const auto no = edge(bypass, ExceptionPhase::kCommit, ExceptionArcKind::kFallthrough);
  std::size_t steps = 0;
  CloseGuardEdges proof([&] { ++steps; }, std::pmr::get_default_resource());
  Check(proof.Record(flow, predecessors, yes, tested, ExceptionNodeId{phi.block.value},
      [&](auto node) { return ssa.Write(node); }, [&](auto value) { return inputs[value.value]; }));
  Check(proof.ProvesTrue(tested, yes) && !proof.ProvesTrue(tested, no));
  Check(!proof.ProvesTrue(tested, edge(other, ExceptionPhase::kCommit, ExceptionArcKind::kTaken)));
  if (variant == GuardTransport::kDirect) {
    Check(tested == read(result));
  } else if (variant == GuardTransport::kCatch) {
    const auto caught = edge(*throws, ExceptionPhase::kBefore, ExceptionArcKind::kException);
    Check(tested == read(*catch_site));
    Check(!proof.ProvesTrue(tested, caught));
  } else {
    const auto joined = variant == GuardTransport::kReentry ? tested : read(result);
    const auto from_guard = edge(*transport, ExceptionPhase::kCommit, ExceptionArcKind::kTaken);
    const auto arm = std::ranges::find_if(ssa.Inputs(joined), [&](const auto& input) {
      const auto* site = std::get_if<SsaEdge>(&input.edge);
      return site && site->source.value == from_guard.source.value && site->successor == from_guard.successor;
    });
    Check(arm != ssa.Inputs(joined).end());
    const bool copies_value = variant == GuardTransport::kCopies;
    Check(arm->value != tested && !proof.ProvesTrue(arm->value, yes));
    Check(proof.ProvesTrue(arm->value, from_guard) == copies_value);
    for (const auto& input : ssa.Inputs(joined)) {
      if (&input == &*arm) continue;
      const auto& original = std::get<SsaEdge>(input.edge);
      Check(!proof.ProvesTrue(input.value, {{original.source.value}, original.successor}));
    }
    if (copies_value) Check(steps < 200 * copies + 100);
  }
}
enum class Mutation { kNone,kInitiallyClosed,kReset,kReceiver,kInvertedDone,kRegisters,kSplitDone,kCycleExit,kCopyDone,kInitializeDone,kCopyState,kObserveCopiedState,kBackedgeGuard,kSpillReturn,kExposeState };
enum class ConstantClose { kNone, kExecutes, kExecutesInverted, kBypasses, kAllExecute, kAllExecuteInverted };
void Method(const IteratorKeyInput& file,const abc::MethodInfo& method,unsigned padding=0,Mutation mutation=Mutation::kNone,bool nested=false,unsigned register_shift=0,unsigned copies=0,ConstantClose constant_close=ConstantClose::kNone) {
  auto body=std::get<abc::MethodBody>(abc::DecodeMethodBody(file.file,file.header.profile,*method.code));
  const bool all_normal_closes = constant_close == ConstantClose::kAllExecute ||
      constant_close == ConstantClose::kAllExecuteInverted;
  if (constant_close != ConstantClose::kNone) {
    const bool invert = constant_close == ConstantClose::kExecutesInverted ||
        constant_close == ConstantClose::kAllExecuteInverted;
    const auto specialize = [&](std::uint32_t start, std::uint32_t end) {
      const auto at = std::ranges::find_if(body.instructions, [&](const auto& i) { return i.offset.value == start; });
      Check(at != body.instructions.end() && at->decoded.opcode == abc::Opcode::kLDA_V8);
      const auto opcode = invert || constant_close == ConstantClose::kBypasses ? abc::Opcode::kLDTRUE : abc::Opcode::kLDFALSE;
      auto replacement = test::Body({static_cast<std::uint8_t>(opcode), static_cast<std::uint8_t>(abc::Opcode::kNOP)}).instructions;
      replacement[0].offset = {start};
      replacement[1].offset = {start + 1};
      if (invert) {
        auto branch = at + 2;
        Check(branch->offset.value == end && branch->decoded.opcode == abc::Opcode::kJNEZ_IMM8);
        branch->decoded.opcode = abc::Opcode::kJEQZ_IMM8;
        // Feed the literal directly into the opposite typed branch predicate.
        for (unsigned pc = start + 2; pc < end; ++pc) {
          auto nop = replacement[1];
          nop.offset = {pc};
          replacement.push_back(nop);
        }
        body.instructions.insert(body.instructions.erase(at, branch), replacement.begin(), replacement.end());
      } else {
        body.instructions.insert(body.instructions.erase(at), replacement.begin(), replacement.end());
      }
    };
    specialize(87, 92);
    // Both normal closes start while open. Only the throw continuation
    // still reads flag storage, and its predecessors follow a close write.
    if (all_normal_closes) specialize(178, 183);
  }
  const bool copy_state=mutation==Mutation::kCopyState || mutation==Mutation::kObserveCopiedState;
  if(mutation==Mutation::kSplitDone || mutation==Mutation::kCycleExit || mutation==Mutation::kCopyDone ||
      mutation==Mutation::kInitializeDone) {
    const auto end=body.instructions.back().offset.value+body.instructions.back().decoded.size;
    const auto at=std::find_if(body.instructions.begin(),body.instructions.end(),[](const auto& i){return i.offset.value==56;});
    const auto target=*at->branch_target;
    at->branch_target=abc::CodeOffset{end};at->decoded.branch_delta=std::int64_t(end)-at->offset.value;
    at->decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*at->decoded.branch_delta);
    auto pc=end;
    if (mutation == Mutation::kInitializeDone) {
      // The done arm defines a scalar before reaching the same join as an
      // explicit break. Its value and copies belong only to the done arm.
      const auto opcode = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
      for (auto instruction : test::Body({opcode(abc::Opcode::kLDTRUE), opcode(abc::Opcode::kSTA_V8), 0}).instructions) {
        instruction.offset={pc};
        pc+=instruction.decoded.size;
        body.instructions.push_back(instruction);
      }
    }
    if(mutation==Mutation::kCopyDone) {
      // The done edge alone executes these copies. Its actual continuation
      // still joins the break path, regardless of allocation or block size.
      const auto reg=static_cast<std::uint8_t>(method.code->registers);
      auto move=test::Body({0x45,reg,reg}).instructions.front();
      for(unsigned i=0;i<copies;++i) {
        move.offset={pc};
        pc+=move.decoded.size;
        body.instructions.push_back(move);
      }
    }
    auto jump=test::Body({0x98,0,0,0,0}).instructions.front();jump.offset={pc};
    jump.branch_target=mutation==Mutation::kCycleExit?abc::CodeOffset{pc}:target;
    jump.decoded.branch_delta=std::int64_t(jump.branch_target->value)-pc;
    jump.decoded.operands[0].raw_bits=static_cast<std::uint32_t>(*jump.decoded.branch_delta);
    body.instructions.push_back(jump);
  }
  const auto insert = [&](unsigned at, std::vector<abc::BodyInstruction> inserted) {
    auto next=at;
    for(auto& i:inserted){i.offset.value=next;next+=i.decoded.size;}
    const auto shift=[&](std::uint32_t pc){return pc>=at?pc+next-at:pc;};
    for(auto& i:body.instructions) {
      i.offset.value=shift(i.offset.value);
      if(i.branch_target){i.branch_target->value=shift(i.branch_target->value);i.decoded.branch_delta=std::int64_t(i.branch_target->value)-i.offset.value;}
    }
    for(auto& t:body.tries){const auto end=shift(t.offset.value+t.length);t.offset.value=shift(t.offset.value);t.length=end-t.offset.value;}
    for(auto& h:body.handlers){const auto end=shift(h.offset.value+h.length);h.offset.value=shift(h.offset.value);h.length=end-h.offset.value;}
    const auto pos=std::lower_bound(body.instructions.begin(),body.instructions.end(),at,[](const auto& i,unsigned pc){return i.offset.value<pc;});
    body.instructions.insert(pos,inserted.begin(),inserted.end());
  };
  const bool spill = mutation == Mutation::kSpillReturn || mutation == Mutation::kExposeState;
  if (spill) {
    // In ordinary(), compute a true return value before the close. Test
    // the flag through a temporary, then reuse that slot for a return copy.
    using Op = abc::Opcode;
    const auto op = [](Op code) { return static_cast<std::uint8_t>(code); };
    constexpr std::uint8_t temp = 0, flag = 7, payload = 13;
    for (auto& i : body.instructions) {
      if (i.offset.value == 178 || (i.offset.value == 246 && mutation == Mutation::kExposeState)) {
        Check(i.decoded.opcode == Op::kLDA_V8);
        i.decoded.operands[0].raw_bits = i.offset.value == 178 ? temp : flag;
      }
    }
    insert(194, test::Body({op(Op::kMOV_V8_V8), temp, payload}).instructions);
    insert(178, test::Body({op(Op::kLDTRUE), op(Op::kSTA_V8), payload,
                            op(Op::kMOV_V8_V8), temp, flag}).instructions);
  }
  if(mutation==Mutation::kReset || copy_state) {
    const unsigned at=method.offset.value==423?103:94;
    auto inserted=mutation==Mutation::kReset?test::Body({0x03,0x61,0x07}).instructions:
        std::vector<abc::BodyInstruction>{};
    if(copy_state) {
      const auto state_pc=method.offset.value==423?95u:86u;
      const auto store=std::find_if(body.instructions.begin(),body.instructions.end(),[&](const auto& i){return i.offset.value==state_pc;});
      Check(store!=body.instructions.end() && store->decoded.opcode==abc::Opcode::kSTA_V8);
      Check(store->decoded.operands[0].raw_bits==7 && copies);
      // Split the true update across otherwise dead locals. Any later read,
      // including the exception handler, still sees the same state in r7.
      store->decoded.operands[0].raw_bits=0;
      if(mutation==Mutation::kObserveCopiedState) {
        // An observable use of the literal prevents it from becoming
        // private iterator state, even though the copy itself is valid.
        inserted=test::Body({0x60,0x00,0x40,0x00,0x06,0x00}).instructions;
      }
      std::uint8_t source=0;
      for(unsigned i=0;i<copies;++i) {
        const auto target=static_cast<std::uint8_t>(i+1==copies?7:1-source);
        inserted.push_back(test::Body({0x45,target,source}).instructions.front());
        source=target;
      }
    }
    insert(at, std::move(inserted));
  }
  if(mutation!=Mutation::kNone)for(auto& i:body.instructions) {
    if(mutation==Mutation::kBackedgeGuard && i.offset.value==92) {
      // The header dominates the read even on paths that never traverse this
      // backedge. The guard is identifiable; the changed continuation must
      // still fail the separate pending-break proof.
      i.branch_target=abc::CodeOffset{37};
      i.decoded.branch_delta=std::int64_t(i.branch_target->value)-i.offset.value;
      i.decoded.operands[0].raw_bits=static_cast<std::uint8_t>(*i.decoded.branch_delta);
    }
    if(mutation==Mutation::kRegisters)for(auto& operand:i.decoded.operands)
      if(operand.kind==abc::OperandKind::kRegister) {
        if(operand.raw_bits==7)operand.raw_bits=15;else if(operand.raw_bits==15)operand.raw_bits=7;
      }
    if(mutation==Mutation::kInitiallyClosed && i.offset.value==34)i.decoded=test::Body({0x02}).instructions[0].decoded;
    if(mutation==Mutation::kReceiver && i.offset.value==(method.offset.value==423?121:112))i.decoded.operands[1].raw_bits=10;
    if(mutation==Mutation::kInvertedDone && i.offset.value==56) {
      i.decoded.opcode=i.decoded.opcode==abc::Opcode::kJNEZ_IMM16?abc::Opcode::kJEQZ_IMM16:abc::Opcode::kJEQZ_IMM8;
    }
  }
  if(register_shift)for(auto& instruction:body.instructions)
    for(auto& operand:instruction.decoded.operands)
      if(operand.kind==abc::OperandKind::kRegister)operand.raw_bits+=register_shift;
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
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers+register_shift,method.code->arguments,{}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,file.header.profile,frame.registers,{}, {},&frame));
  IdfQuota work{kDefaultSemanticWork};
  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers,work));
  std::vector<EntryValueFact> entries;
  for(std::uint32_t v=0;v<ssa.Values().size();++v)
    if(std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
      if(const auto* reg=std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);reg && reg->value>=method.code->registers+register_shift)
        entries.push_back({{v},ValueKinds::Language()});
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,work,{},
      PendingExceptionValues::kLanguage,{}, {},CallResultValues::kLanguage,FrameReceiver::kInitialized));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values,
      kDefaultSemanticWork,nullptr,ExceptionInputDomain::kHoleTransport));
  const PhasedValueInput input{flow,ssa,env,values,proof,frame};
  const auto graph=std::get<ValueProgram>(ImportPhasedValues(input));
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto keys=std::get<IteratorKeys>(ResolveIteratorKeys(file,method.offset,graph));
  const auto scan=std::get<IteratorProtocolScan>(ScanIteratorProtocols(graph,input,regions,keys));
  auto result=DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan);
  if (constant_close != ConstantClose::kNone) {
    const bool rejects = constant_close == ConstantClose::kBypasses || mutation == Mutation::kObserveCopiedState ||
        mutation == Mutation::kReset;
    if (const auto* failure = std::get_if<CloseEntryFailure>(&result)) {
      Check(rejects && failure->kind == CloseEntryError::kGuard);
      return;
    }
    Check(!rejects);
    const auto& entries = std::get<CloseEntries>(result);
    Check(entries.closes.size() == 3);
    const auto& close = entries.closes.front();
    Check(close.predicate == Node(flow, 92 + padding, ExceptionPhase::kCommit));
    Check(!close.state_slot);
    Check(close.state_write == Node(flow, 95 + padding, ExceptionPhase::kCommit));
    Check(close.entries.size() == 1 && close.entries.front().entry.pending.kind == PendingCompletionKind::kBreak);
    Check(std::holds_alternative<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,entries)));
    const auto result = AnalyzeCloseCompletion(body, file.header.profile, graph, input, regions,
        keys, scan, {}, SourceContract::kLanguageSourceV4);
    const auto& completion = std::get<CloseCompletionSummary>(result);
    const auto& outcomes = completion.regions.front().outcomes;
    Check(outcomes && !outcomes->leaving.empty());
    Check(std::ranges::none_of(outcomes->leaving,
        [](const auto& leaving) { return leaving.outcome.BypassesGuard(); }));
    Check(completion.entries.front().obligations[static_cast<unsigned>(CloseObligation::kPriority)].state ==
        CloseProofState::kVerified);
    if (all_normal_closes) {
      const auto& returning = entries.closes[1];
      const auto& handler = entries.closes.back();
      Check(!returning.state_slot && returning.entries.size() == 1 &&
          returning.entries.front().entry.pending.kind == PendingCompletionKind::kReturn);
      Check(handler.state_slot.has_value());
      const auto& return_outcomes = completion.regions[1].outcomes;
      Check(return_outcomes && !return_outcomes->leaving.empty());
      Check(std::ranges::none_of(return_outcomes->leaving,
          [](const auto& leaving) { return leaving.outcome.BypassesGuard(); }));
      const auto& forwarding = completion.regions.back().outcomes;
      Check(forwarding && !forwarding->leaving.empty());
      Check(std::ranges::all_of(forwarding->leaving,
          [](const auto& leaving) { return leaving.outcome.BypassesGuard(); }));
    }
    auto forged = entries;
    forged.closes.front().guard_bypass.successor ^= 1;
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,forged)));
    return;
  }
  if(mutation!=Mutation::kNone && mutation!=Mutation::kRegisters && mutation!=Mutation::kSplitDone &&
      mutation!=Mutation::kCopyDone && mutation!=Mutation::kInitializeDone && mutation!=Mutation::kCopyState &&
      mutation!=Mutation::kSpillReturn) {
    Check(std::holds_alternative<CloseEntryFailure>(result));
    const auto kind=std::get<CloseEntryFailure>(result).kind;
    switch(mutation) {
      case Mutation::kInitiallyClosed:case Mutation::kReset:case Mutation::kObserveCopiedState:case Mutation::kExposeState:
        Check(kind==CloseEntryError::kGuard);break;
      case Mutation::kReceiver:Check(kind==CloseEntryError::kAcquisition);break;
      case Mutation::kInvertedDone:Check(kind==CloseEntryError::kExternalEntry);break;
      case Mutation::kCycleExit:Check(kind==CloseEntryError::kContinuation);break;
      case Mutation::kBackedgeGuard:
        Check(kind==CloseEntryError::kContinuation);
        Check(std::get<CloseEntryFailure>(result).node==Node(flow,39+padding,ExceptionPhase::kBefore));
        break;
      case Mutation::kNone:case Mutation::kRegisters:case Mutation::kSplitDone:case Mutation::kCopyDone:
      case Mutation::kInitializeDone:case Mutation::kCopyState:case Mutation::kSpillReturn:Check(false);break;
    }
    return;
  }
  if(const auto* f=std::get_if<CloseEntryFailure>(&result)) {
    std::cerr<<"method="<<method.offset.value<<" error="<<unsigned(f->kind)<<" read="
      <<(f->read?f->read->value:UINT32_MAX)<<" node="<<(f->node?f->node->value:UINT32_MAX)
      <<" pc="<<(f->node?flow.instructions[flow.nodes[f->node->value].instruction.value].pc.value:UINT32_MAX)<<'\n';Check(false);
  }
  const auto& derived=std::get<CloseEntries>(result);
  Check(nested?derived.closes.size()>=4:derived.closes.size()==(method.offset.value==423?3:1));
  Check(std::holds_alternative<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived)));
  if (mutation == Mutation::kSpillReturn) {
    const auto& close = derived.closes.at(1);
    Check(close.state_write == Node(flow, 192 + padding, ExceptionPhase::kCommit));
    Check(close.entries.size() == 1);
    const auto& pending = close.entries.front().entry.pending;
    Check(pending.kind == PendingCompletionKind::kReturn);
    Check(pending.payload == CompletionPayload{*ssa.Write(Node(flow, 178 + padding, ExceptionPhase::kCommit))});
    const auto summary = AnalyzeCloseCompletion(body, file.header.profile, graph, input, regions,
        keys, scan, {}, SourceContract::kLanguageSourceV4);
    const auto& completion = std::get<CloseCompletionSummary>(summary);
    Check(completion.entries.at(1).obligations[static_cast<unsigned>(CloseObligation::kPriority)].state ==
          CloseProofState::kVerified);
    auto forged = derived;
    forged.closes[1].state_write = Node(flow, 200 + padding, ExceptionPhase::kCommit);
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,forged)));
    return;
  }
  if(mutation==Mutation::kCopyState) {
    const auto expected=method.offset.value==423?PendingCompletionKind::kBreak:PendingCompletionKind::kThrow;
    const auto at=method.offset.value==423?103u:94u;
    const auto store=Node(flow,at+3*(copies-1)+padding,ExceptionPhase::kCommit);
    const auto close=std::find_if(derived.closes.begin(),derived.closes.end(),[&](const auto& c){return c.state_write==store;});
    Check(close!=derived.closes.end() && close->entries.size()==1);
    Check(close->entries[0].entry.pending.kind==expected);
    auto forged=derived;
    const auto literal=Node(flow,(method.offset.value==423?95u:86u)+padding,ExceptionPhase::kCommit);
    forged.closes[std::distance(derived.closes.begin(),close)].state_write=literal;
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,forged)));
    return;
  }
  for(const auto& close:derived.closes) {
    Check(close.precision==CloseEntryPrecision::kConservativeSentinelValues);
    if(!padding && mutation==Mutation::kNone) {
      const auto read_pc=flow.instructions[flow.nodes[graph.phases[graph.ops[close.read.value].block.value].input.value].instruction.value].pc.value;
      std::cout<<"  read="<<read_pc<<" entries="<<close.entries.size()<<" may-exits="<<close.relation.leaving.size()<<'\n';
      for(const auto& e:close.entries) {
        const auto source=flow.instructions[flow.nodes[e.entry.edge.source.value].instruction.value].pc.value;
        const auto target=flow.nodes[e.entry.edge.source.value].successors[e.entry.edge.successor].target;
        std::cout<<"    edge="<<source<<"->"<<flow.instructions[flow.nodes[target.value].instruction.value].pc.value
          <<" kind="<<unsigned(e.entry.pending.kind)<<" origin="
          <<flow.instructions[flow.nodes[e.origin.value].instruction.value].pc.value<<'\n';
      }
    }
  }
  const auto find=[&](unsigned pc)->const DerivedClose& {
    const auto id=Node(flow,pc+padding,ExceptionPhase::kBefore);
    const auto it=std::find_if(derived.closes.begin(),derived.closes.end(),[&](const auto& c){
      return graph.phases[graph.ops[c.read.value].block.value].input==id;});
    Check(it!=derived.closes.end());return *it;
  };
  if(nested) {
    unsigned chained=0;
    for(const auto& close:derived.closes)if(close.continuation) {
      ++chained;
      Check(close.entries.front().entry.pending.kind==PendingCompletionKind::kReturn);
      bool port=false;
      for(const auto& leaving:close.relation.leaving)if(const auto* edge=std::get_if<CompletionEdge>(&leaving.exit)) {
        if(flow.nodes[edge->source.value].successors[edge->successor].target==*close.continuation) {
          Check(leaving.pending==close.entries[leaving.entry].entry.pending);port=true;
        }
      }
      Check(port);
      // The next close's real entry has the SAME correlated return, not a
      // separately collected payload/target set or a fabricated PC boundary.
      bool matched=false;
      for(const auto& outer:derived.closes)if(outer.protocol!=close.protocol)
        for(const auto& entry:outer.entries)
          if(flow.nodes[entry.entry.edge.source.value].successors[entry.entry.edge.successor].target==*close.continuation) {
            Check(entry.entry.pending==close.entries.front().entry.pending);matched=true;
          }
      Check(matched);
    }
    Check(chained>0);
    const auto proved=AnalyzeCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,{},SourceContract::kLanguageSourceV4);
    Check(std::holds_alternative<CloseCompletionSummary>(proved));
    const auto& summary=std::get<CloseCompletionSummary>(proved);
    for(const auto& entry:summary.entries) {
      Check(entry.obligations[static_cast<unsigned>(CloseObligation::kPriority)].state==CloseProofState::kVerified);
      // Entry/priority evidence grants no nested storage or topology ownership.
      Check(entry.obligations[static_cast<unsigned>(CloseObligation::kNested)].state==CloseProofState::kMissing);
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,summary,{},SourceContract::kLanguageSourceV4)));
    auto forged=summary;forged.regions.erase(forged.regions.begin());
    Check(std::holds_alternative<CloseCompletionFailure>(VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,forged,{},SourceContract::kLanguageSourceV4)));

    auto wrong=derived;
    const auto at=std::find_if(wrong.closes.begin(),wrong.closes.end(),[](const auto& c){return c.continuation.has_value();});
    at->continuation=ExceptionNodeId{0};
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,wrong)));

  } else if(method.offset.value==423) {
    const auto& breaking=find(105);const auto& returning=find(196);
    Check(breaking.entries.size()==1 && returning.entries.size()==1);
    Check(breaking.entries[0].entry.pending.kind==PendingCompletionKind::kBreak);
    Check(breaking.entries[0].entry.pending.target==CompletionTarget{Node(flow,312+padding,ExceptionPhase::kBefore)});
    Check(breaking.entries[0].entry.edge.source==Node(flow,85+padding,ExceptionPhase::kCommit));
    Check(returning.entries[0].entry.pending.kind==PendingCompletionKind::kReturn);
    Check(std::holds_alternative<CompletionCaller>(returning.entries[0].entry.pending.target));
    Check(returning.entries[0].entry.pending.payload==CompletionPayload{*ssa.Write(Node(flow,61+padding,ExceptionPhase::kCommit))});
    Check(returning.entries[0].origin==Node(flow,248+padding,ExceptionPhase::kBefore));
    Check(breaking.entries[0].origin==Node(flow,155+padding,ExceptionPhase::kCommit));
    Check(breaking.relation.leaving.size()==7 && returning.relation.leaving.size()==7);
    Check(breaking.iteration.loop_header==Node(flow,37+padding,ExceptionPhase::kBefore));
    const auto& rethrowing=find(271);
    Check(rethrowing.entries.size()==6 && rethrowing.relation.leaving.size()==6);
    const std::array sources{139u,146u,150u,230u,237u,241u};
    for(std::size_t e=0;e<sources.size();++e) {
      Check(rethrowing.entries[e].entry.edge.source==Node(flow,sources[e]+padding,ExceptionPhase::kBefore));
      const auto& leaving=rethrowing.relation.leaving[e];
      Check(leaving.entry==e && leaving.pending==rethrowing.entries[e].entry.pending);
      Check(leaving.exit==CompletionExit{CompletionCallerExit{Node(flow,307+padding,ExceptionPhase::kBefore)}});
    }
  } else {
    const auto& throwing=find(96);Check(throwing.entries.size()==1);
    const auto& e=throwing.entries[0];
    Check(e.entry.pending.kind==PendingCompletionKind::kThrow);
    Check(e.entry.edge.source==Node(flow,72+padding,ExceptionPhase::kBefore));
    Check(e.catcher==Node(flow,76+padding,ExceptionPhase::kCatch));
    Check(e.entry.pending.payload==CompletionPayload{ssa.Reads(Node(flow,72+padding,ExceptionPhase::kBefore))[0].value});
    Check(!throwing.iteration.loop_header);
    Check(throwing.iteration.advance==Node(flow,39+padding,ExceptionPhase::kBefore));
    Check(throwing.relation.leaving.size()==2);
  }
  auto bad=derived;
  const auto reject=[&](const CloseEntries& value) {
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,value)));
  };
  bad.closes[0].entries[0].entry.edge={Node(flow,padding,ExceptionPhase::kBefore),0};reject(bad);
  bad=derived;bad.closes[0].iteration.exit=ExceptionNodeId{0};reject(bad);
  bad=derived;bad.closes[0].entries[0].entry.pending.target=ExceptionNodeId{0};reject(bad);
  bad=derived;bad.closes[0].entries[0].entry.pending.payload=CompletionEntryPayload{99};reject(bad);
  bad=derived;bad.closes[0].entries.clear();reject(bad);
  bad=derived;bad.closes[0].iteration.advance={0};reject(bad);
  bad=derived;bad.closes[0].iteration.value=ExceptionNodeId{0};reject(bad);
  bad=derived;bad.closes[0].relation.leaving.clear();reject(bad);
  Check(std::get<CloseEntryFailure>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{0})).kind==CloseEntryError::kResourceLimit);
  Check(std::get<CloseEntryFailure>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{64*1024*1024,0})).kind==CloseEntryError::kWorkLimit);
  std::size_t low=0,high=derived.peak_bytes;
  while(low<high) {
    const auto mid=low+(high-low)/2;
    if(std::holds_alternative<CloseEntries>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{mid})))high=mid;
    else low=mid+1;
  }
  Check(std::holds_alternative<CloseEntries>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{low})));
  Check(low && std::get<CloseEntryFailure>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{low-1})).kind==CloseEntryError::kResourceLimit);
  Check(std::holds_alternative<CloseEntries>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{64*1024*1024,derived.work})));
  Check(std::get<CloseEntryFailure>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,{64*1024*1024,derived.work-1})).kind==CloseEntryError::kWorkLimit);
  const auto verified_work=std::get<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived));
  const auto paired = DeriveCheckedCloseEntries(body, file.header.profile, graph, input, regions,
      keys, scan, {}, CompletionReplay::kAwaits);
  const auto& checked = std::get<CloseEntries>(paired);
  Check(std::holds_alternative<std::uint64_t>(
      VerifyCloseEntries(body, file.header.profile, graph, input, regions, keys, scan, checked)));
  Check(checked.work < derived.work + verified_work);

  Check(std::holds_alternative<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived,{64*1024*1024,verified_work})));
  Check(std::get<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived,{64*1024*1024,verified_work-1})).kind==CloseEntryError::kWorkLimit);
  std::cout<<"method="<<method.offset.value<<" padding="<<padding<<" closes="<<derived.closes.size()
    <<" exact-bytes="<<low<<" work="<<derived.work<<" conservative-sentinel-values\n";
}
}
int main(int argc,char** argv) {
  for (const auto variant : {GuardTransport::kDirect, GuardTransport::kRedefined,
           GuardTransport::kCatch, GuardTransport::kReentry}) GuardedCloseInputs(variant);
  for (const unsigned copies : {1, 2, 200, 201, 400, 800}) GuardedCloseInputs(GuardTransport::kCopies, copies);
  Check(argc==2 || argc==3);
  const auto file=std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  const auto hash=std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header=std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size));
  const auto index=std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
  if(argc==3) {
    const auto entity=std::stoul(argv[2]);
    const auto method=std::find_if(index.methods.begin(),index.methods.end(),[&](const auto& m){return m.offset.value==entity;});
    Check(method!=index.methods.end());
    for(unsigned n:{0,200,201,400,800})Method({*file,header,index},*method,n,Mutation::kNone,true);
    Method({*file,header,index},*method,0,Mutation::kNone,true,1);
    return 0;
  }
  unsigned tested=0;
  for(const auto& method:index.methods) if(method.offset.value==423 || method.offset.value==451) {
    ++tested;
    Method({*file,header,index},method);
    Method({*file,header,index},method,0,Mutation::kRegisters);
    Method({*file,header,index},method,0,Mutation::kSplitDone);
    for(unsigned n:{1,2,200,201,400,800})Method({*file,header,index},method,0,Mutation::kCopyState,false,1,n);
    Method({*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2);
    for(auto mutation:{Mutation::kInitiallyClosed,Mutation::kReset,Mutation::kReceiver,Mutation::kInvertedDone,Mutation::kCycleExit})Method({*file,header,index},method,0,mutation);
    if(method.offset.value==423) {
      Method({*file,header,index},method,0,Mutation::kSpillReturn);
      Method({*file,header,index},method,201,Mutation::kSpillReturn,false,1);
      Method({*file,header,index},method,0,Mutation::kExposeState);
      Method({*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kExecutes);
      for (unsigned n : {200, 201, 400, 800})
        Method({*file,header,index},method,n,Mutation::kNone,false,1,0,ConstantClose::kExecutes);
      Method({*file,header,index},method,0,Mutation::kNone,false,1,0,ConstantClose::kExecutesInverted);
      Method({*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kBypasses);
      Method({*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2,ConstantClose::kExecutes);
      Method({*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kAllExecute);
      Method({*file,header,index},method,201,Mutation::kCopyState,false,1,2,ConstantClose::kAllExecuteInverted);
      Method({*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2,ConstantClose::kAllExecute);
      Method({*file,header,index},method,0,Mutation::kReset,false,0,0,ConstantClose::kAllExecute);
      for(unsigned n:{0,200,201}) Method({*file,header,index},method,n,Mutation::kInitializeDone,false,1);
      for(unsigned n:{1,200,201,400,800})
        Method({*file,header,index},method,0,Mutation::kCopyDone,false,1,n);
      for(unsigned n:{0,200,201}) Method({*file,header,index},method,n,Mutation::kBackedgeGuard,false,1);
    }
    if(method.offset.value==451) for(unsigned n:{200,201,400,800}) Method({*file,header,index},method,n);
  }
  Check(tested==2);
}
