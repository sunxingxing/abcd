// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/close_entries.h"
#include "../../../src/source/close_completion.h"
#include "../../../src/source/close_guard_edges.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>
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

  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, kFrame));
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
  CloseGuardEdges proof(std::pmr::get_default_resource());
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
  }
}
enum class Mutation { kNone,kInitiallyClosed,kReset,kReceiver,kInvertedDone,kRegisters,kSplitDone,kCycleExit,kCopyDone,kInitializeDone,kCopyState,kObserveCopiedState,kBackedgeGuard,kSpillReturn,kExposeState };
enum class ConstantClose { kNone, kExecutes, kExecutesInverted, kBypasses, kAllExecute, kAllExecuteInverted };
// Test-only oracle from ark_disasm. O1 redirects missing-return breaks
// straight to the exit and coalesces some of the close-state copies.
struct OrdinarySites {
  unsigned guard, branch, state, copy, return_guard, return_branch, return_copy, return_load;
  unsigned read, return_read, catch_read, after, entry, value, returned, broken, header, propagate;
  std::array<unsigned,6> exceptions;
};
constexpr OrdinarySites original{87,92,95,103,178,183,194,246,
  105,196,271,312,85,61,248,155,37,307,{139,146,150,230,237,241}};
constexpr OrdinarySites optimized_sites{77,82,86,88,163,168,181,241,
  98,183,255,282,75,60,243,82,38,280,{141,148,150,221,232,234}};

void Method(bool optimized,const IteratorKeyInput& file,const abc::MethodInfo& method,unsigned padding=0,Mutation mutation=Mutation::kNone,bool nested=false,unsigned register_shift=0,unsigned copies=0,ConstantClose constant_close=ConstantClose::kNone) {
  auto body=std::get<abc::MethodBody>(abc::DecodeMethodBody(file.file,file.header.profile,*method.code));
  const auto& sites=optimized?optimized_sites:original;
  const bool ordinary=method.offset.value==423;
  const unsigned done=optimized?(ordinary?55:41):56;
  const unsigned advance=optimized?(ordinary?40:26):39;
  const unsigned state_pc=ordinary?sites.state:(optimized?65:86);
  const unsigned copy_pc=ordinary?sites.copy:(optimized?67:94);
  const std::uint8_t closed=optimized?(ordinary?5:2):7;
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
        Check(branch->offset.value == end && (branch->decoded.opcode == abc::Opcode::kJNEZ_IMM8 || branch->decoded.opcode == abc::Opcode::kJNEZ_IMM16));
        branch->decoded.opcode = branch->decoded.opcode==abc::Opcode::kJNEZ_IMM16 ? abc::Opcode::kJEQZ_IMM16 : abc::Opcode::kJEQZ_IMM8;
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
    specialize(sites.guard, sites.branch);
    // Both normal closes start while open. Only the throw continuation
    // still reads flag storage, and its predecessors follow a close write.
    if (all_normal_closes) specialize(sites.return_guard, sites.return_branch);
  }
  const bool copy_state=mutation==Mutation::kCopyState || mutation==Mutation::kObserveCopiedState;
  if(mutation==Mutation::kSplitDone || mutation==Mutation::kCycleExit || mutation==Mutation::kCopyDone ||
      mutation==Mutation::kInitializeDone) {
    const auto end=body.instructions.back().offset.value+body.instructions.back().decoded.size;
    const auto at=std::find_if(body.instructions.begin(),body.instructions.end(),[&](const auto& i){return i.offset.value==done;});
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
    const std::uint8_t temp = 0, flag = optimized?4:7, payload = optimized?5:13;
    for (auto& i : body.instructions) {
      if (i.offset.value == sites.return_guard || (i.offset.value == sites.return_load && mutation == Mutation::kExposeState)) {
        Check(i.decoded.opcode == Op::kLDA_V8);
        i.decoded.operands[0].raw_bits = i.offset.value == sites.return_guard ? temp : flag;
      }
    }
    insert(sites.return_copy, test::Body({op(Op::kMOV_V8_V8), temp, payload}).instructions);
    insert(sites.return_guard, test::Body({op(Op::kLDTRUE), op(Op::kSTA_V8), payload,
                            op(Op::kMOV_V8_V8), temp, flag}).instructions);
  }
  if(mutation==Mutation::kReset || copy_state) {
    // O1 elides the dead true store on the unconditional throw path.
    // Reintroduce it only for variants exercising a copied state update.
    if(optimized && !ordinary && copy_state)
      insert(64,test::Body({0x02,0x61,closed}).instructions);
    const unsigned at=optimized && !ordinary && !copy_state?64:copy_pc;
    auto inserted=mutation==Mutation::kReset?test::Body({0x03,0x61,closed}).instructions:
        std::vector<abc::BodyInstruction>{};
    if(copy_state) {
      const auto store=std::find_if(body.instructions.begin(),body.instructions.end(),[&](const auto& i){return i.offset.value==state_pc;});
      Check(store!=body.instructions.end() && store->decoded.opcode==abc::Opcode::kSTA_V8);
      Check(store->decoded.operands[0].raw_bits==closed && copies);
      // Split the true update across otherwise dead locals. Any later read,
      // including the exception handler, still sees the same flag.
      const std::uint8_t scratch=optimized && !ordinary?method.code->registers:0;
      if(scratch) {
        // O1 keeps the receiver live in v0. Reserve two distinct locals
        // immediately below the argument bank for the copy chain.
        for(auto& instruction:body.instructions)
          for(auto& operand:instruction.decoded.operands)
            if(operand.kind==abc::OperandKind::kRegister && operand.raw_bits>=scratch)
              operand.raw_bits+=2;
      }
      store->decoded.operands[0].raw_bits=scratch;
      if(mutation==Mutation::kObserveCopiedState) {
        // An observable use of the literal prevents it from becoming
        // private iterator state, even though the copy itself is valid.
        inserted=test::Body({0x60,scratch,0x40,0x00,0x06,0x00}).instructions;
      }
      std::uint8_t source=scratch;
      for(unsigned i=0;i<copies;++i) {
        const auto target=static_cast<std::uint8_t>(i+1==copies?closed:scratch+(source==scratch));
        inserted.push_back(test::Body({0x45,target,source}).instructions.front());
        source=target;
      }
    }
    insert(at, std::move(inserted));
  }
  if(mutation!=Mutation::kNone)for(auto& i:body.instructions) {
    if(mutation==Mutation::kBackedgeGuard && i.offset.value==sites.branch) {
      // The header dominates the read even on paths that never traverse this
      // backedge. The guard is identifiable; the changed continuation must
      // still fail the separate pending-break proof.
      i.branch_target=abc::CodeOffset{sites.header};
      i.decoded.branch_delta=std::int64_t(i.branch_target->value)-i.offset.value;
      i.decoded.operands[0].raw_bits=static_cast<std::uint8_t>(*i.decoded.branch_delta);
    }
    if(mutation==Mutation::kRegisters)for(auto& operand:i.decoded.operands)
      if(operand.kind==abc::OperandKind::kRegister) {
        const auto other=optimized?1u:15u;
        if(operand.raw_bits==closed)operand.raw_bits=other;else if(operand.raw_bits==other)operand.raw_bits=closed;
      }
    if(mutation==Mutation::kInitiallyClosed && i.offset.value==(optimized?(ordinary?35:21):34))i.decoded=test::Body({0x02}).instructions[0].decoded;
    if(mutation==Mutation::kReceiver && i.offset.value==(optimized?(ordinary?113:80):(ordinary?121:112)))i.decoded.operands[1].raw_bits=optimized?(ordinary?3:1):10;
    if(mutation==Mutation::kInvertedDone && i.offset.value==done) {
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
  const auto locals=method.code->registers+register_shift+(optimized && !ordinary && copy_state?2:0);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals,method.code->arguments,{}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,file.header.profile,frame.registers, {},&frame));

  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  std::vector<EntryValueFact> entries;
  for(std::uint32_t v=0;v<ssa.Values().size();++v)
    if(std::holds_alternative<MethodEntry>(ssa.Values()[v].origin))
      if(const auto* reg=std::get_if<abc::RegisterId>(&ssa.Values()[v].slot);reg && reg->value>=locals)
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
    Check(close.predicate == Node(flow, sites.branch + padding, ExceptionPhase::kCommit));
    Check(!close.state_slot);
    Check(close.state_write == Node(flow, sites.state + padding, ExceptionPhase::kCommit));
    Check(close.entries.size() == 1 && close.entries.front().entry.pending.kind == PendingCompletionKind::kBreak);
    Check(std::holds_alternative<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,entries)));
    const auto result = AnalyzeCloseCompletion(body, file.header.profile, graph, input, regions,
        keys, scan, SourceContract::kLanguageSourceV4);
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
        Check(std::get<CloseEntryFailure>(result).node==Node(flow,advance+padding,ExceptionPhase::kBefore));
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
    Check(close.state_write == Node(flow, (optimized?177:192) + padding, ExceptionPhase::kCommit));
    Check(close.entries.size() == 1);
    const auto& pending = close.entries.front().entry.pending;
    Check(pending.kind == PendingCompletionKind::kReturn);
    Check(pending.payload == CompletionPayload{*ssa.Write(Node(flow, sites.return_guard + padding, ExceptionPhase::kCommit))});
    const auto summary = AnalyzeCloseCompletion(body, file.header.profile, graph, input, regions,
        keys, scan, SourceContract::kLanguageSourceV4);
    const auto& completion = std::get<CloseCompletionSummary>(summary);
    Check(completion.entries.at(1).obligations[static_cast<unsigned>(CloseObligation::kPriority)].state ==
          CloseProofState::kVerified);
    auto forged = derived;
    forged.closes[1].state_write = Node(flow, sites.return_copy + 6 + padding, ExceptionPhase::kCommit);
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,forged)));
    return;
  }
  if(mutation==Mutation::kCopyState) {
    const auto expected=method.offset.value==423?PendingCompletionKind::kBreak:PendingCompletionKind::kThrow;
    const auto at=copy_pc;
    const auto tail=Node(flow,at+3*(copies-1)+padding,ExceptionPhase::kCommit);
    const auto literal=Node(flow,state_pc+padding,ExceptionPhase::kCommit);
    // With the split O1 flag, the literal defines the closed state and
    // the following transfers only forward it to the handler.
    const auto store=optimized && ordinary?literal:tail;
    const auto close=std::find_if(derived.closes.begin(),derived.closes.end(),[&](const auto& c){return c.state_write==store;});
    Check(close!=derived.closes.end() && close->entries.size()==1);
    Check(close->entries[0].entry.pending.kind==expected);
    auto forged=derived;
    forged.closes[std::distance(derived.closes.begin(),close)].state_write=store==literal?tail:literal;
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
    for(const auto replay:{CompletionReplay::kAwaits,CompletionReplay::kAllProtocols}) {
      unsigned bypasses=0;
      const auto proved=AnalyzeCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,SourceContract::kLanguageSourceV4,{},replay);
      Check(std::holds_alternative<CloseCompletionSummary>(proved));
      const auto& summary=std::get<CloseCompletionSummary>(proved);
      for(const auto& entry:summary.entries) {
        const auto& result=entry.obligations[static_cast<unsigned>(CloseObligation::kPriority)];
        if(result.state==CloseProofState::kMissing) {
          // Only standalone replay lacks activation evidence for the optimized
          // outer guard. Protocol replay must still preserve the pending return.
          Check(optimized && replay==CompletionReplay::kAwaits);
          Check(result.missing && result.missing->priority==ClosePriorityReason::kGuardBypass);
          Check(entry.pending.kind==PendingCompletionKind::kReturn);
          ++bypasses;
        } else Check(result.state==CloseProofState::kVerified);
        // Entry/priority evidence grants no nested storage or topology ownership.
        Check(entry.obligations[static_cast<unsigned>(CloseObligation::kNested)].state==CloseProofState::kMissing);
      }
      Check(bypasses==(optimized && replay==CompletionReplay::kAwaits?1u:0u));
      Check(std::holds_alternative<std::uint64_t>(VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,summary,SourceContract::kLanguageSourceV4)));
      auto forged=summary;forged.regions.erase(forged.regions.begin());
      Check(std::holds_alternative<CloseCompletionFailure>(VerifyCloseCompletion(body,file.header.profile,graph,input,regions,keys,scan,forged,SourceContract::kLanguageSourceV4)));
    }

    auto wrong=derived;
    const auto at=std::find_if(wrong.closes.begin(),wrong.closes.end(),[](const auto& c){return c.continuation.has_value();});
    at->continuation=ExceptionNodeId{0};
    Check(std::holds_alternative<CloseEntryFailure>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,wrong)));

  } else if(method.offset.value==423) {
    const auto& breaking=find(sites.read);const auto& returning=find(sites.return_read);
    Check(breaking.entries.size()==1 && returning.entries.size()==1);
    Check(breaking.entries[0].entry.pending.kind==PendingCompletionKind::kBreak);
    Check(breaking.entries[0].entry.pending.target==CompletionTarget{Node(flow,sites.after+padding,ExceptionPhase::kBefore)});
    Check(breaking.entries[0].entry.edge.source==Node(flow,sites.entry+padding,ExceptionPhase::kCommit));
    Check(returning.entries[0].entry.pending.kind==PendingCompletionKind::kReturn);
    Check(std::holds_alternative<CompletionCaller>(returning.entries[0].entry.pending.target));
    Check(returning.entries[0].entry.pending.payload==CompletionPayload{*ssa.Write(Node(flow,sites.value+padding,ExceptionPhase::kCommit))});
    Check(returning.entries[0].origin==Node(flow,sites.returned+padding,ExceptionPhase::kBefore));
    Check(breaking.entries[0].origin==Node(flow,sites.broken+padding,ExceptionPhase::kCommit));
    Check(breaking.relation.leaving.size()==(optimized?8:7) && returning.relation.leaving.size()==7);
    Check(breaking.iteration.loop_header==Node(flow,sites.header+padding,ExceptionPhase::kBefore));
    const auto& rethrowing=find(sites.catch_read);
    Check(rethrowing.entries.size()==6 && rethrowing.relation.leaving.size()==6);
    const auto& sources=sites.exceptions;
    for(std::size_t e=0;e<sources.size();++e) {
      Check(rethrowing.entries[e].entry.edge.source==Node(flow,sources[e]+padding,ExceptionPhase::kBefore));
      const auto& leaving=rethrowing.relation.leaving[e];
      Check(leaving.entry==e && leaving.pending==rethrowing.entries[e].entry.pending);
      Check(leaving.exit==CompletionExit{CompletionCallerExit{Node(flow,sites.propagate+padding,ExceptionPhase::kBefore)}});
    }
  } else {
    const auto& throwing=find(optimized?66:96);Check(throwing.entries.size()==1);
    const auto& e=throwing.entries[0];
    Check(e.entry.pending.kind==PendingCompletionKind::kThrow);
    Check(e.entry.edge.source==Node(flow,(optimized?53:72)+padding,ExceptionPhase::kBefore));
    Check(e.catcher==Node(flow,(optimized?55:76)+padding,ExceptionPhase::kCatch));
    Check(e.entry.pending.payload==CompletionPayload{ssa.Reads(Node(flow,(optimized?53:72)+padding,ExceptionPhase::kBefore))[0].value});
    Check(!throwing.iteration.loop_header);
    Check(throwing.iteration.advance==Node(flow,advance+padding,ExceptionPhase::kBefore));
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
  Check(std::holds_alternative<CloseEntries>(DeriveCloseEntries(body,file.header.profile,graph,input,regions,keys,scan)));
  const auto verified_work=std::get<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived));
  const auto paired = DeriveCheckedCloseEntries(body, file.header.profile, graph, input, regions,
      keys, scan, CompletionReplay::kAwaits);
  const auto& checked = std::get<CloseEntries>(paired);
  Check(std::holds_alternative<std::uint64_t>(
      VerifyCloseEntries(body, file.header.profile, graph, input, regions, keys, scan, checked)));

  Check(std::holds_alternative<std::uint64_t>(VerifyCloseEntries(body,file.header.profile,graph,input,regions,keys,scan,derived)));
  std::cout<<"method="<<method.offset.value<<" padding="<<padding<<" closes="<<derived.closes.size()
    <<" conservative-sentinel-values\n";
}
}
int main(int argc,char** argv) {
  for (const auto variant : {GuardTransport::kDirect, GuardTransport::kRedefined,
           GuardTransport::kCatch, GuardTransport::kReentry}) GuardedCloseInputs(variant);
  for (const unsigned copies : {1, 2, 200, 201, 400, 800}) GuardedCloseInputs(GuardTransport::kCopies, copies);
  const bool optimized=argc>2 && std::string_view(argv[argc-1])=="--o1";
  const auto arguments=argc-static_cast<int>(optimized);
  Check(arguments==2 || arguments==3);
  const auto file=std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  const auto hash=std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header=std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size),hash.size));
  const auto index=std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
  if(arguments==3) {
    const auto entity=std::stoul(argv[2]);
    const auto method=std::find_if(index.methods.begin(),index.methods.end(),[&](const auto& m){return m.offset.value==entity;});
    Check(method!=index.methods.end());
    for(unsigned n:{0,200,201,400,800})Method(optimized,{*file,header,index},*method,n,Mutation::kNone,true,0,0,ConstantClose::kNone);
    Method(optimized,{*file,header,index},*method,0,Mutation::kNone,true,1,0,ConstantClose::kNone);
    return 0;
  }
  unsigned tested=0;
  for(const auto& method:index.methods) if(method.offset.value==423 || method.offset.value==451) {
    ++tested;
    Method(optimized,{*file,header,index},method);
    Method(optimized,{*file,header,index},method,0,Mutation::kRegisters);
    Method(optimized,{*file,header,index},method,0,Mutation::kSplitDone);
    for(unsigned n:{1,2,200,201,400,800})Method(optimized,{*file,header,index},method,0,Mutation::kCopyState,false,1,n);
    Method(optimized,{*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2);
    for(auto mutation:{Mutation::kInitiallyClosed,Mutation::kReset,Mutation::kReceiver,Mutation::kInvertedDone,Mutation::kCycleExit})Method(optimized,{*file,header,index},method,0,mutation);
    if(method.offset.value==423) {
      Method(optimized,{*file,header,index},method,0,Mutation::kSpillReturn);
      Method(optimized,{*file,header,index},method,201,Mutation::kSpillReturn,false,1);
      Method(optimized,{*file,header,index},method,0,Mutation::kExposeState);
      Method(optimized,{*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kExecutes);
      for (unsigned n : {200, 201, 400, 800})
        Method(optimized,{*file,header,index},method,n,Mutation::kNone,false,1,0,ConstantClose::kExecutes);
      Method(optimized,{*file,header,index},method,0,Mutation::kNone,false,1,0,ConstantClose::kExecutesInverted);
      Method(optimized,{*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kBypasses);
      Method(optimized,{*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2,ConstantClose::kExecutes);
      Method(optimized,{*file,header,index},method,0,Mutation::kNone,false,0,0,ConstantClose::kAllExecute);
      Method(optimized,{*file,header,index},method,201,Mutation::kCopyState,false,1,2,ConstantClose::kAllExecuteInverted);
      Method(optimized,{*file,header,index},method,0,Mutation::kObserveCopiedState,false,1,2,ConstantClose::kAllExecute);
      Method(optimized,{*file,header,index},method,0,Mutation::kReset,false,0,0,ConstantClose::kAllExecute);
      for(unsigned n:{0,200,201}) Method(optimized,{*file,header,index},method,n,Mutation::kInitializeDone,false,1);
      for(unsigned n:{1,200,201,400,800})
        Method(optimized,{*file,header,index},method,0,Mutation::kCopyDone,false,1,n);
      for(unsigned n:{0,200,201}) Method(optimized,{*file,header,index},method,n,Mutation::kBackedgeGuard,false,1);
    }
    if(method.offset.value==451) for(unsigned n:{200,201,400,800}) Method(optimized,{*file,header,index},method,n);
  }
  Check(tested==2);
}
