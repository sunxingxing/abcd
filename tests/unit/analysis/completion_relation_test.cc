// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/completion_relation.h"
#include "abcd/analysis/exception_value_flow.h"
#include "../../../src/analysis/capture_flow.h"
#include "../../../src/analysis/completion_relation_inputs.h"
#include "../../../src/analysis/completion_values.h"
#include "../../../src/analysis/numeric_completion.h"
#include "../../support/analysis/ssa_fixture.h"
#include <algorithm>
#include <iostream>

using namespace abcd;
using namespace abcd::analysis;
using test::Check;
namespace {
constexpr auto kProfile = abc::ProfileId::kDynamic1206;
constexpr std::uint64_t kFrame = 32;
struct Fixture {
  abc::MethodBody body;
  ExceptionFlow flow;
  ExceptionSsa ssa;
  explicit Fixture(abc::MethodBody b, bool capture = false) : body(std::move(b)),
      flow(std::get<ExceptionFlow>(capture ? BuildCaptureFlow(body,kProfile,kFrame,{}) :
          BuildExceptionFlow(body,kProfile,kFrame))), ssa(Build(flow)) {}
  Fixture(abc::MethodBody b, ExceptionFlow f)
      : body(std::move(b)), flow(std::move(f)), ssa(Build(flow)) {}
  static ExceptionSsa Build(const ExceptionFlow& flow) {

    return std::get<ExceptionSsa>(ExceptionSsa::Build(flow,kFrame));
  }
  ExceptionNodeId Node(unsigned pc, ExceptionPhase phase) const {
    for (std::uint32_t n=0;n<flow.nodes.size();++n)
      if (flow.nodes[n].phase==phase && flow.instructions[flow.nodes[n].instruction.value].pc.value==pc) return {n};
    Check(false); return {};
  }
  CompletionEdge Edge(unsigned pc, unsigned next) const {
    auto from=Node(pc,ExceptionPhase::kCommit), to=Node(next,ExceptionPhase::kBefore);
    for (std::uint8_t s=0;s<flow.nodes[from.value].successor_count;++s)
      if (flow.nodes[from.value].successors[s].target==to) return {from,s};
    Check(false); return {};
  }
  SsaValueId Read(unsigned pc, unsigned ordinal=0) const { return ssa.Reads(Node(pc,ExceptionPhase::kBefore))[ordinal].value; }
};
void PrivateEffectReplay() {
  using abc::Opcode;
  struct Property {
    Opcode opcode;
    PrivateFieldAction action;
  };
  for (const auto [opcode, action] : {
      Property{Opcode::kLDPRIVATEPROPERTY_IMM8_IMM16_IMM16, PrivateFieldAction::kRead},
      Property{Opcode::kSTPRIVATEPROPERTY_IMM8_IMM16_IMM16_V8, PrivateFieldAction::kWrite},
      Property{Opcode::kTESTIN_IMM8_IMM16_IMM16, PrivateFieldAction::kHas}}) {
    const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
    std::vector<std::uint8_t> bytes{op(Opcode::kLDA_V8), 0};
    const auto access = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(opcode), 0, 0, 0, 1, 0});
    if (action == PrivateFieldAction::kWrite) bytes.push_back(0);
    const auto tail = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kNOP), op(Opcode::kRETURNUNDEFINED)});
    const auto caught = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kTHROW_PREF_NONE), 0});
    auto body = test::Body(bytes);
    body.tries.push_back({{access}, tail - access, 0, 1});
    body.handlers.push_back({{}, {caught}, 2});
    const std::array fields{PrivateFieldSite{{access}, {{0}, {1}}, {{}, {}, 0}, action}};
    auto flow = BuildExceptionFlow(body, kProfile, kFrame, {}, nullptr, {}, {},
        PrivateNameUse::kRejectUnproved, nullptr, fields);
    Check(std::holds_alternative<ExceptionFlow>(flow));
    const Fixture f(std::move(body), std::get<ExceptionFlow>(std::move(flow)));
    const auto before = f.Node(access, ExceptionPhase::kBefore);
    const auto& exception = f.flow.nodes[before.value].exception;
    Check(exception && exception->target && exception->target->handler_pc == abc::CodeOffset{caught});
    const CompletionExit returned = CompletionCallerExit{f.Node(tail + 1, ExceptionPhase::kCommit)};
    const CompletionExit rethrown = CompletionCallerExit{f.Node(caught, ExceptionPhase::kBefore)};
    const std::array exits{returned, rethrown};
    const std::array after{CompletionEntry{f.Edge(access, tail), {PendingCompletionKind::kNormal,
        {}, f.Node(tail, ExceptionPhase::kBefore)}}};
    for (const auto replay : {CompletionReplay::kAwaits, CompletionReplay::kAllProtocols}) {
      const auto result = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          after, exits, replay);
      if (const auto* error = std::get_if<CompletionRelationFailure>(&result))
        std::cerr << "private completion replay " << unsigned(error->kind) << '\n';
      Check(std::holds_alternative<CompletionRelation>(result));
      const auto& relation = std::get<CompletionRelation>(result);
      Check(relation.leaving.size() == 1 && relation.leaving.front().exit == returned);
      Check(std::holds_alternative<CompletionRelationCost>(VerifyCompletionRelation(f.body,
          kProfile, kFrame, f.flow, f.ssa, after, exits, relation, replay)));

      // The selected catch must still receive the private operation's throw.
      const std::array through{CompletionEntry{f.Edge(0, access), after.front().pending}};
      const auto crossing = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          through, exits, replay);
      const auto& routes = std::get<CompletionRelation>(crossing).leaving;
      Check(routes.size() == 2 && std::ranges::any_of(routes, [&](const auto& route) {
        return route.exit == rethrown && route.pending.kind == PendingCompletionKind::kThrow &&
            route.pending.payload == CompletionPayload{CompletionExceptionValue{before}};
      }));
      const std::array only_return{returned};
      const auto refusal = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          through, only_return, replay);
      Check(std::get<CompletionRelationFailure>(refusal).kind == CompletionRelationError::kExit);
    }
  }
}
void NormalizedPatternReplay() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr abc::RegisterId record{3};
  constexpr auto slot = static_cast<std::uint8_t>(record.value);
  for (const auto anchor : {Op::kLDA_V8, Op::kSTA_V8}) {
    std::vector<std::uint8_t> bytes{byte(Op::kLDA_V8), 0};
    const auto acquire = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kGETITERATOR_IMM8), 0});
    const auto store = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kSTA_V8), slot});
    const auto step = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(anchor), slot});
    const auto close = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), slot});
    const auto returned = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(byte(Op::kRETURNUNDEFINED));
    const auto caught = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {byte(Op::kTHROW_PREF_NONE), 0});
    auto body = test::Body(bytes);
    body.tries.push_back({{step}, returned - step, 0, 1});
    body.handlers.push_back({{}, {caught}, 2});
    const std::array patterns{PatternSite{{acquire}, PatternAction::kAcquire, record, Op::kGETITERATOR_IMM8},
        PatternSite{{step}, PatternAction::kStep, record, anchor},
        PatternSite{{close}, PatternAction::kClose, record, Op::kLDA_V8}};
    auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, kProfile, kFrame, {}, nullptr, {}, patterns));
    const Fixture f(std::move(body), std::move(flow));
    const CompletionExit normal = CompletionCallerExit{f.Node(returned, ExceptionPhase::kCommit)};
    const CompletionExit abrupt = CompletionCallerExit{f.Node(caught, ExceptionPhase::kBefore)};
    const std::array entries{CompletionEntry{f.Edge(store, step), {PendingCompletionKind::kNormal, {}, CompletionCaller{}}}};
    const std::array exits{normal, abrupt};
    for (const auto replay : {CompletionReplay::kAwaits, CompletionReplay::kAllProtocols}) {
      const auto proved = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa, entries, exits, replay);
      const auto* relation = std::get_if<CompletionRelation>(&proved);
      Check(relation && relation->leaving.size() == 3);
      for (const auto pc : {step, close}) {
        const auto origin = f.Node(pc, ExceptionPhase::kBefore);
        Check(std::ranges::any_of(relation->leaving, [&](const auto& leaving) {
          return leaving.exit == abrupt && leaving.pending.kind == PendingCompletionKind::kThrow &&
              leaving.pending.payload == CompletionPayload{CompletionExceptionValue{origin}};
        }));
      }
      Check(std::holds_alternative<CompletionRelationCost>(VerifyCompletionRelation(f.body, kProfile, kFrame,
          f.flow, f.ssa, entries, exits, *relation, replay)));
      const std::array only_normal{normal};
      const auto incomplete = AnalyzeCompletionRelation(f.body, kProfile, kFrame,
          f.flow, f.ssa, entries, only_normal, replay);
      Check(std::get<CompletionRelationFailure>(incomplete).kind == CompletionRelationError::kExit);
    }
  }
}
void NormalizedYieldReplay() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr abc::CodeOffset anchor{1}, mode{4}, returned{5}, caught{6};
  auto body = test::Body({byte(Op::kNOP), byte(Op::kCREATEITERRESULTOBJ_V8_V8), 1, 2,
      byte(Op::kGETRESUMEMODE), byte(Op::kRETURNUNDEFINED), byte(Op::kTHROW_PREF_NONE), 0});
  body.tries.push_back({anchor, returned.value - anchor.value, 0, 1});
  body.handlers.push_back({{}, caught, 2});
  const YieldRegion origin{.create = anchor, .mode = mode, .continuation = returned, .value = {1}};
  const std::array yields{YieldSite{anchor, mode, origin}};
  auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, kProfile, kFrame, {}, nullptr, yields));
  const Fixture f(std::move(body), std::move(flow));
  const CompletionExit normal = CompletionCallerExit{f.Node(returned.value, ExceptionPhase::kCommit)};
  const CompletionExit abrupt = CompletionCallerExit{f.Node(caught.value, ExceptionPhase::kBefore)};
  const std::array entries{CompletionEntry{f.Edge(0, anchor.value), {PendingCompletionKind::kNormal, {}, CompletionCaller{}}}};
  const std::array exits{normal, abrupt};
  for (const auto replay : {CompletionReplay::kAwaits, CompletionReplay::kAllProtocols}) {
    const auto proof = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa, entries, exits, replay);
    const auto* relation = std::get_if<CompletionRelation>(&proof);
    Check(relation && relation->leaving.size() == 2);
    Check(std::ranges::any_of(relation->leaving, [&](const auto& leaving) {
      return leaving.exit == abrupt && leaving.pending.kind == PendingCompletionKind::kThrow &&
          leaving.pending.payload == CompletionPayload{CompletionExceptionValue{f.Node(anchor.value, ExceptionPhase::kBefore)}};
    }));
    Check(std::holds_alternative<CompletionRelationCost>(VerifyCompletionRelation(f.body, kProfile, kFrame,
        f.flow, f.ssa, entries, exits, *relation, replay)));
  }
  const auto unnormalized = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa, entries, exits,
      CompletionReplay::kCapture);
  Check(std::get<CompletionRelationFailure>(unnormalized).kind == CompletionRelationError::kInput);
}
void CapturedClosePrefix() {
  using abc::Opcode;
  const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
  struct Case { unsigned copies; bool register_callee = false; };
  for (const auto [copies, register_callee] : {Case{0}, Case{1}, Case{200}, Case{201}, Case{402}, Case{1, true}}) {
    const auto receiver = static_cast<std::uint8_t>(register_callee ? 4 : 0);
    std::vector<std::uint8_t> bytes{op(Opcode::kNOP), op(Opcode::kLDA_V8), receiver};
    const auto read = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    for (unsigned i = 0; i < copies; ++i)
      bytes.insert(bytes.end(), {op(Opcode::kSTA_V8), 3, op(Opcode::kLDA_V8), 3});
    if (register_callee) bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 2});
    const auto call = static_cast<std::uint32_t>(bytes.size());
    if (register_callee) {
      constexpr auto range = Opcode::kDEPRECATED_CALLTHISRANGE_PREF_IMM16_V8;
      const auto subopcode = static_cast<std::uint8_t>(static_cast<std::uint16_t>(range) >> 8);
      bytes.insert(bytes.end(), {op(range), subopcode, 1, 0, 3});
    } else bytes.insert(bytes.end(), {op(Opcode::kCALLTHIS0_IMM8_V8), 0, receiver});
    const auto wait = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 1,
        op(Opcode::kSUSPENDGENERATOR_V8), 1, op(Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8), 1, 0, 2,
        op(Opcode::kRETURNUNDEFINED)});
    const auto catch_pc = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kTHROW_PREF_NONE), 0});
    auto body = test::Body(bytes);
    body.tries = {abc::TryRegion{{read}, wait - read, 0, 1}};
    body.handlers = {abc::CatchHandler{{}, {catch_pc}, 2}};
    const Fixture f(std::move(body), true);
    const std::array entries{CompletionEntry{f.Edge(0, 1),
        {PendingCompletionKind::kReturn, f.Read(1), CompletionCaller{}}}};
    const CompletionExit suspended = f.Edge(call, wait);
    const CompletionExit rethrown = CompletionCallerExit{f.Node(catch_pc, ExceptionPhase::kBefore)};
    const std::array cuts{suspended, rethrown};
    const CloseOutcomeQuery query{f.Node(read, ExceptionPhase::kBefore), f.Node(call, ExceptionPhase::kBefore)};
    constexpr auto replay = CompletionReplay::kCapture;
    const auto old = AnalyzeCloseOutcomeRelation(f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, cuts);
    Check(std::get<CompletionRelationFailure>(old).kind == CompletionRelationError::kInput);
    const CompletionRelationInputs inputs(f.body, kProfile, kFrame, f.flow, f.ssa,
        replay, query.exceptions);
    const auto result = AnalyzeCloseOutcomeRelation(f.body, kProfile, kFrame, f.flow, f.ssa, query,
        entries, cuts, replay, &inputs);
    const auto& relation = std::get<CloseOutcomeRelation>(result);
    Check(relation.leaving.size() == 3);
    for (const auto& row : relation.leaving) {
      if (row.exit == suspended) {
        Check(row.pending == entries[0].pending);
        Check(row.outcome.gap == CloseOutcomeGap::kNotObserved);
        continue;
      }
      Check(row.exit == rethrown && row.pending.kind == PendingCompletionKind::kThrow);
      const auto origin = row.outcome.kind == CloseOutcomeKind::kGetterThrow ? query.read : query.call;
      Check(row.outcome.kind == CloseOutcomeKind::kGetterThrow ||
            row.outcome.kind == CloseOutcomeKind::kCallThrow);
      Check(row.pending.payload == CompletionPayload{CompletionExceptionValue{origin}});
    }
    Check(std::holds_alternative<CompletionRelationCost>(VerifyCloseOutcomeRelation(
        f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, cuts, relation, replay, &inputs)));
    // Removing the cut does not silently traverse a raw suspension.
    const std::array overrun{rethrown};
    const auto refused = AnalyzeCloseOutcomeRelation(f.body, kProfile, kFrame, f.flow, f.ssa, query,
        entries, overrun, replay, &inputs);
    const auto& failure = std::get<CompletionRelationFailure>(refused);
    Check(failure.kind == CompletionRelationError::kUnknownEffect &&
          failure.node == f.Node(wait, ExceptionPhase::kBefore));
    if (copies == 1 && !register_callee) {
      auto changed = f.body;
      const auto invoke = std::ranges::find(changed.instructions, abc::CodeOffset{call},
          &abc::BodyInstruction::offset);
      Check(invoke != changed.instructions.end() && invoke != changed.instructions.begin());
      auto& load = std::prev(invoke)->decoded;
      Check(load.opcode == Opcode::kLDA_V8);
      load.operands[0].raw_bits = 2;
      const Fixture wrong(std::move(changed), true);
      auto wrong_entries = entries;
      wrong_entries[0].pending.payload = wrong.Read(1);
      const auto counterexample = std::get<CloseOutcomeRelation>(AnalyzeCloseOutcomeRelation(
          wrong.body, kProfile, kFrame, wrong.flow, wrong.ssa, query, wrong_entries, cuts, replay));
      Check(std::ranges::count_if(counterexample.leaving, [&](const auto& row) {
        return row.outcome.gap == CloseOutcomeGap::kUnprovedResult &&
            row.outcome.event == query.call;
      }) == 2);
    }
  }
}
void CapturedCloseAwait() {
  using abc::Opcode;
  const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
  const auto pref = [](Opcode code) { return static_cast<std::uint8_t>(static_cast<std::uint16_t>(code) >> 8); };
  constexpr auto throw_value = Opcode::kTHROW_PREF_NONE;
  constexpr auto check = Opcode::kTHROW_IFNOTOBJECT_PREF_V8;
  enum class Variant { kReturn, kThrow, kDifferentAwaitInput, kDifferentCheckInput, kLocalHole, kPinnedRuntime };
  for (const auto variant : {Variant::kReturn, Variant::kThrow,
                            Variant::kDifferentAwaitInput, Variant::kDifferentCheckInput,
                            Variant::kLocalHole, Variant::kPinnedRuntime}) {
    const bool preserve_throw = variant == Variant::kThrow;
    const auto await_input = static_cast<std::uint8_t>(variant == Variant::kDifferentAwaitInput ? 7 : 6);
    const auto check_input = static_cast<std::uint8_t>(variant == Variant::kDifferentCheckInput ? 7 : 1);
    std::vector<std::uint8_t> bytes{op(Opcode::kNOP)};
    const auto begin = static_cast<std::uint32_t>(bytes.size());
    if (variant == Variant::kLocalHole) bytes.insert(bytes.end(), {
        op(Opcode::kLDA_V8), 7, op(Opcode::kJEQZ_IMM8), 5, op(Opcode::kLDHOLE),
        op(throw_value), pref(throw_value)});
    const auto load_receiver = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 5});
    const auto read = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    const auto call = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kCALLTHIS0_IMM8_V8), 0, 5,
        op(Opcode::kSTA_V8), 6, op(Opcode::kLDA_V8), await_input,
        op(Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, op(Opcode::kSUSPENDGENERATOR_V8), 0,
        op(Opcode::kLDA_V8), 0, op(Opcode::kRESUMEGENERATOR), op(Opcode::kSTA_V8), 1,
        op(Opcode::kLDA_V8), 0, op(Opcode::kGETRESUMEMODE), op(Opcode::kSTA_V8), 2,
        op(Opcode::kLDAI_IMM32), 1, 0, 0, 0, op(Opcode::kEQ_IMM8_V8), 0, 2,
        op(Opcode::kJEQZ_IMM8), 6, op(Opcode::kLDA_V8), 1, op(throw_value), pref(throw_value),
        op(Opcode::kLDA_V8), 1, op(check), pref(check), check_input});
    const auto end = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 5});
    const auto continuation = static_cast<std::uint32_t>(bytes.size());
    if (preserve_throw) bytes.insert(bytes.end(), {op(throw_value), pref(throw_value)});
    else bytes.push_back(op(Opcode::kRETURN));
    const auto caught = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kSTA_V8), 4, op(Opcode::kLDHOLE)});
    const auto comparison = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kNOTEQ_IMM8_V8), 0, 4, op(Opcode::kJEQZ_IMM8), 6, op(Opcode::kLDA_V8),
        static_cast<std::uint8_t>(preserve_throw ? 5 : 4)});
    const auto rethrow = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(throw_value), pref(throw_value)});
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 5});
    const auto sentinel = static_cast<std::uint32_t>(bytes.size());
    if (preserve_throw) bytes.insert(bytes.end(), {op(throw_value), pref(throw_value)});
    else bytes.push_back(op(Opcode::kRETURN));
    auto body = test::Body(bytes);
    body.tries = {abc::TryRegion{{begin}, end - begin, 0, 1}};
    body.handlers = {abc::CatchHandler{{}, {caught}, static_cast<std::uint32_t>(bytes.size()) - caught}};
    const Fixture f(std::move(body), true);
    const auto verified_regions = FindAwaitRegions(f.body, kProfile, kFrame);
    Check(std::holds_alternative<std::vector<AwaitRegion>>(verified_regions));
    const auto& regions = std::get<std::vector<AwaitRegion>>(verified_regions);
    Check(regions.size() == 1);
    const auto& region = regions.front();
    const auto await = f.Node(region.await.value, ExceptionPhase::kBefore);
    const auto rejected = f.Node(region.reject.value, ExceptionPhase::kBefore);
    const std::array entries{CompletionEntry{f.Edge(0, 1),
        {preserve_throw ? PendingCompletionKind::kThrow : PendingCompletionKind::kReturn,
            f.Read(load_receiver), CompletionCaller{}}}};
    const auto completion = preserve_throw ? ExceptionPhase::kBefore : ExceptionPhase::kCommit;
    const std::array exits{CompletionExit{CompletionCallerExit{f.Node(rethrow, ExceptionPhase::kBefore)}},
        CompletionExit{CompletionCallerExit{f.Node(continuation, completion)}},
        CompletionExit{CompletionCallerExit{f.Node(sentinel, completion)}},
        CompletionExit{CompletionCallerExit{f.Node(comparison, ExceptionPhase::kBefore)}}};
    const CloseOutcomeQuery query{f.Node(read, ExceptionPhase::kBefore), f.Node(call, ExceptionPhase::kBefore),
        variant == Variant::kPinnedRuntime ? ExternalExceptionPolicy::kPinnedRuntime :
            ExternalExceptionPolicy::kNoHoleV1, {}, await, &region};
    constexpr auto replay = CompletionReplay::kCapture;
    const CompletionRelationInputs inputs(f.body, kProfile, kFrame, f.flow, f.ssa,
        replay, query.exceptions);
    auto run = [&](CloseOutcomeQuery requested) {
      return AnalyzeCloseOutcomeRelation(f.body, kProfile, kFrame, f.flow, f.ssa, requested,
          entries, exits, replay, &inputs);
    };
    auto no_region = query;
    no_region.captured_await = nullptr;
    const auto unqualified = run(no_region);
    Check(std::holds_alternative<CompletionRelationFailure>(unqualified));
    Check(std::get<CompletionRelationFailure>(unqualified).kind == CompletionRelationError::kInput);
    const auto result = run(query);
    if (variant == Variant::kDifferentAwaitInput) {
      Check(std::holds_alternative<CompletionRelationFailure>(result));
      Check(std::get<CompletionRelationFailure>(result).kind == CompletionRelationError::kUnknownEffect);
      continue;
    }
    if (const auto* failure = std::get_if<CompletionRelationFailure>(&result)) {
      std::cerr << "Captured close variant " << unsigned(variant) << " failed with " << unsigned(failure->kind);
      if (failure->node) std::cerr << " at " << f.flow.instructions[f.flow.nodes[failure->node->value].instruction.value].pc.value;
      std::cerr << '\n';
      Check(false);
    }
    const auto& relation = std::get<CloseOutcomeRelation>(result);
    Check(std::holds_alternative<CompletionRelationCost>(VerifyCloseOutcomeRelation(
        f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, exits, relation, replay, &inputs)));
    if (variant == Variant::kPinnedRuntime || variant == Variant::kLocalHole) {
      Check(std::ranges::any_of(relation.leaving, [](const auto& row) {
        return row.outcome.gap == CloseOutcomeGap::kSentinelPath;
      }));
      Check(std::ranges::any_of(relation.catch_payloads, [](const auto& fact) {
        return fact.domain == CatchPayloadDomain::kHolePossible;
      }));
      if (variant == Variant::kLocalHole) Check(std::ranges::any_of(relation.leaving, [&](const auto& row) {
        return row.outcome.kind == CloseOutcomeKind::kAwaitReject && row.outcome.event == rejected &&
            row.outcome.gap == CloseOutcomeGap::kNone;
      }));
      continue;
    }
    if (variant == Variant::kDifferentCheckInput) {
      Check(std::ranges::none_of(relation.leaving, [](const auto& row) {
        return row.outcome.kind == CloseOutcomeKind::kSuccessObject || row.outcome.kind == CloseOutcomeKind::kPrimitiveResult;
      }));
      continue;
    }
    Check(relation.leaving.size() == 7);
    Check(std::ranges::count_if(relation.leaving, [&](const auto& row) {
      return row.outcome.kind == CloseOutcomeKind::kAwaitReject && row.outcome.event == rejected &&
          row.outcome.exception == CompletionPayload{CompletionExceptionValue{rejected}};
    }) == 1);
    for (const auto& row : relation.leaving) {
      Check(row.outcome.gap == CloseOutcomeGap::kNone);
      if (preserve_throw || row.outcome.kind == CloseOutcomeKind::kSuccessObject) {
        Check(row.pending == entries[0].pending);
      } else {
        Check(row.pending.kind == PendingCompletionKind::kThrow && row.pending.payload == row.outcome.exception);
      }
    }
  }
}
void CapturedReturnForwarding() {
  using abc::Opcode;
  const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
  const auto pref = [](Opcode code) { return static_cast<std::uint8_t>(static_cast<std::uint16_t>(code) >> 8); };
  constexpr auto throw_value = Opcode::kTHROW_PREF_NONE, check = Opcode::kTHROW_IFNOTOBJECT_PREF_V8;
  enum class Variant { kForward, kClosedFalse, kUnprovedClosed, kReplaceException, kCycle };
  struct Case { Variant variant; unsigned copies; bool late_await = false, forward_close = false; };
  for (const auto [variant, copies, late_await, forward_close] : {Case{Variant::kForward, 0}, Case{Variant::kForward, 0, true},
      Case{Variant::kForward, 200},
      Case{Variant::kForward, 201}, Case{Variant::kForward, 402}, Case{Variant::kClosedFalse, 0},
      Case{Variant::kUnprovedClosed, 0}, Case{Variant::kReplaceException, 0}, Case{Variant::kCycle, 0},
      Case{Variant::kForward, 201, true, true}, Case{Variant::kReplaceException, 0, true, true}}) {
    const auto closed = variant != Variant::kClosedFalse;
    std::vector<std::uint8_t> bytes{op(Opcode::kNOP)};
    if (forward_close) bytes.insert(bytes.end(), {op(Opcode::kLDTRUE), op(Opcode::kSTA_V8), 6});
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 5});
    const auto read = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
    const auto call = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kCALLTHIS0_IMM8_V8), 0, 5, op(Opcode::kSTA_V8), 4});
    const auto object_check = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(check), pref(check), 4,
        op(Opcode::kLDTRUE), op(Opcode::kSTA_V8), 3});
    std::optional<unsigned> comparison;
    if (variant == Variant::kUnprovedClosed) {
      bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), 2});
    } else {
      // A known comparison establishes the flag during close replay. The
      // generic entry fallback cannot import this discarded environment.
      bytes.push_back(op(closed ? Opcode::kLDTRUE : Opcode::kLDFALSE));
      comparison = static_cast<unsigned>(bytes.size());
      bytes.insert(bytes.end(), {op(Opcode::kEQ_IMM8_V8), 0, 3});
    }
    bytes.insert(bytes.end(), {op(Opcode::kSTA_V8), 6});
    const auto before_tail = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), static_cast<std::uint8_t>(late_await ? 5 : 0)});
    const auto tail = static_cast<std::uint32_t>(bytes.size());
    if (late_await) bytes.insert(bytes.end(), {
        op(Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, op(Opcode::kSUSPENDGENERATOR_V8), 0,
        op(Opcode::kLDA_V8), 0, op(Opcode::kRESUMEGENERATOR), op(Opcode::kSTA_V8), 1,
        op(Opcode::kLDA_V8), 0, op(Opcode::kGETRESUMEMODE), op(Opcode::kSTA_V8), 2,
        op(Opcode::kLDAI_IMM32), 1, 0, 0, 0, op(Opcode::kEQ_IMM8_V8), 0, 2,
        op(Opcode::kJEQZ_IMM8), 6, op(Opcode::kLDA_V8), 1, op(throw_value), pref(throw_value),
        op(Opcode::kLDA_V8), 0});
    bytes.insert(bytes.end(), {op(Opcode::kSETGENERATORSTATE_IMM8), 4});
    const auto settle = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8), 0,
        static_cast<std::uint8_t>(late_await ? 1 : 4), 3});
    const auto returned = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(op(Opcode::kRETURN));
    const auto caught = static_cast<std::uint32_t>(bytes.size());
    const auto skip = static_cast<std::uint8_t>(variant == Variant::kCycle ? 0 : 6);
    bytes.insert(bytes.end(), {op(Opcode::kSTA_V8), 4, op(Opcode::kLDA_V8), 6,
        op(Opcode::kJNEZ_IMM8), skip, op(Opcode::kLDA_V8), 5});
    const auto repeat = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(Opcode::kCALLARG0_IMM8), 0});
    for (unsigned i = 0; i < copies; ++i)
      bytes.insert(bytes.end(), {op(Opcode::kMOV_V8_V8), 7, 4, op(Opcode::kMOV_V8_V8), 4, 7});
    const auto payload = static_cast<std::uint8_t>(variant == Variant::kReplaceException ? 5 : 4);
    bytes.insert(bytes.end(), {op(Opcode::kLDA_V8), payload});
    const auto rethrow = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(throw_value), pref(throw_value)});
    const auto wrapper = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(op(Opcode::kRETURNUNDEFINED));
    auto body = test::Body(bytes);
    const auto protected_start = forward_close ? read : tail;
    body.tries = {abc::TryRegion{{protected_start}, caught - protected_start, 0, 1},
                  abc::TryRegion{{caught}, wrapper - caught, 1, 1}};
    body.handlers = {abc::CatchHandler{{}, {caught}, wrapper - caught},
                     abc::CatchHandler{{}, {wrapper}, 1}};
    Fixture f(std::move(body), true);
    const auto exception_edge = [&](unsigned pc) {
      const auto before = f.Node(pc, ExceptionPhase::kBefore);
      const auto arcs = std::span(f.flow.nodes[before.value].successors).first(f.flow.nodes[before.value].successor_count);
      const auto edge = std::ranges::find(arcs, ExceptionArcKind::kException, &ExceptionArc::kind);
      Check(edge != arcs.end());
      return CompletionEdge{before, static_cast<std::uint8_t>(edge - arcs.begin())};
    };
    const auto raised = exception_edge(settle);
    const auto forwarded = exception_edge(rethrow);
    const std::array preserving{f.Edge(before_tail, tail)};
    std::vector<abc::CodeOffset> members;
    for (const auto& site : f.body.instructions)
      if (site.offset.value >= tail && site.offset.value <= returned) members.push_back(site.offset);
    std::vector<CompletionExit> rejections{raised};
    std::vector<CloseForwardedRejection> expected{{0, preserving[0], raised, forwarded,
        CompletionExceptionValue{raised.source}}};
    const auto found = FindAwaitRegions(f.body, kProfile, kFrame);
    const auto& awaits = std::get<std::vector<AwaitRegion>>(found);
    Check(awaits.size() == std::size_t(late_await));
    if (late_await) {
      const auto& await = awaits.front();
      const auto resume_value = f.ssa.Write(f.Node(await.resume.value, ExceptionPhase::kCommit));
      Check(resume_value.has_value());
      for (const auto pc : {await.await, await.suspend, await.reject}) {
        const auto edge = exception_edge(pc.value);
        rejections.push_back(edge);
        expected.push_back({0, preserving[0], edge, forwarded,
            pc == await.reject ? CompletionPayload{*resume_value} : CompletionPayload{CompletionExceptionValue{edge.source}}});
      }
    }
    std::vector<CompletionEdge> close_failures;
    std::vector<CompletionExit> exits{preserving[0]};
    for (const auto pc : {read, call, object_check}) {
      if (forward_close) {
        const auto edge = exception_edge(pc);
        close_failures.push_back(edge);
        exits.push_back(edge);
        expected.push_back({0, edge, edge, forwarded, CompletionExceptionValue{edge.source}});
      } else {
        exits.push_back(CompletionCallerExit{f.Node(pc, ExceptionPhase::kBefore)});
      }
    }
    if (comparison) {
      if (forward_close) exits.push_back(exception_edge(*comparison));
      else exits.push_back(CompletionCallerExit{f.Node(*comparison, ExceptionPhase::kBefore)});
    }
    std::ranges::sort(rejections);
    std::ranges::sort(expected);
    const CapturedReturnTail certified{preserving, members, rejections,
        awaits.empty() ? nullptr : &awaits.front(), {returned}, {wrapper}, close_failures};
    const PendingCompletion pending{PendingCompletionKind::kReturn, f.Read(read - 2), CompletionCaller{}};
    const std::array entries{CompletionEntry{f.Edge(0, 1), pending}};
    const CloseOutcomeQuery query{f.Node(read, ExceptionPhase::kBefore), f.Node(call, ExceptionPhase::kBefore),
        ExternalExceptionPolicy::kPinnedRuntime, {}, {}, nullptr, &certified};
    constexpr auto replay = CompletionReplay::kCapture;
    const CompletionRelationInputs inputs(f.body, kProfile, kFrame, f.flow, f.ssa,
        replay, query.exceptions);
    const auto result = AnalyzeCloseOutcomeRelation(f.body, kProfile, kFrame, f.flow, f.ssa, query,
        entries, exits, replay, &inputs);
    if (variant != Variant::kForward) {
      const auto& refused = std::get<CompletionRelationFailure>(result);
      if (variant == Variant::kCycle) Check(refused.kind == CompletionRelationError::kExit);
      else Check(refused.kind == (variant == Variant::kReplaceException ? CompletionRelationError::kPayload :
              CompletionRelationError::kUnknownEffect));
      continue;
    }
    const auto& proved = std::get<CloseOutcomeRelation>(result);
    Check(proved.forwarded == expected);
    Check(std::ranges::binary_search(proved.return_members, f.Node(settle, ExceptionPhase::kBefore)));
    Check(std::ranges::binary_search(proved.return_members, f.Node(caught, ExceptionPhase::kCatch)));
    Check(!std::ranges::binary_search(proved.return_members, f.Node(repeat, ExceptionPhase::kBefore)));
    Check(!std::ranges::binary_search(proved.return_members, f.Node(wrapper, ExceptionPhase::kCatch)));
    Check(std::holds_alternative<CompletionRelationCost>(VerifyCloseOutcomeRelation(
        f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, exits, proved, replay, &inputs)));
    auto changed = proved;
    changed.forwarded.clear();
    Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(
        f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, exits, changed, replay, &inputs)));
    changed = proved;
    changed.return_members.pop_back();
    Check(std::holds_alternative<CompletionRelationFailure>(VerifyCloseOutcomeRelation(
        f.body, kProfile, kFrame, f.flow, f.ssa, query, entries, exits, changed, replay, &inputs)));
    if (copies == 0) {
      const std::array detached{CompletionEntry{raised, {PendingCompletionKind::kThrow,
          CompletionExceptionValue{raised.source}, CompletionCaller{}}}};
      const std::array exits{CompletionExit{forwarded}, CompletionExit{exception_edge(repeat)}};
      const auto detached_result = std::get<CompletionRelation>(AnalyzeCompletionRelation(f.body, kProfile,
          kFrame, f.flow, f.ssa, detached, exits, replay, &inputs));
      Check(std::ranges::any_of(detached_result.leaving, [&](const auto& row) {
        return row.exit == exits.back() && row.pending.payload != detached[0].pending.payload;
      }));
    }
  }
}
CompletionRelation Run(const Fixture& f, std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits) {
  auto result=AnalyzeCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits);
  if (auto* e=std::get_if<CompletionRelationFailure>(&result)) {
    std::cerr<<"relation "<<unsigned(e->kind)<<" node "<<(e->node?e->node->value:UINT32_MAX)<<'\n';Check(false);
  }
  auto relation=std::get<CompletionRelation>(std::move(result));
  Check(std::holds_alternative<CompletionRelationCost>(VerifyCompletionRelation(
      f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits,relation)));
  return relation;
}
void Correlation() {
  // The paths assign the same two cells. SSA phis must select BOTH values
  // using the actual predecessor, not form kind/payload/target Cartesian sets.
  Fixture f(test::Body({0x60,0,0x4f,12,0x60,1,0x61,3,0x02,0x61,4,0x4d,10,
                        0x00,0x60,2,0x61,3,0x03,0x61,4,
                        0x60,4,0x4f,5,0x60,3,0x64,0x60,3,0xfe,0}));
  const auto a=f.Read(4), b=f.Read(14);
  const std::array entries{
    CompletionEntry{f.Edge(2,4),{PendingCompletionKind::kReturn,a,CompletionCaller{}}},
    CompletionEntry{f.Edge(2,14),{PendingCompletionKind::kThrow,b,CompletionCaller{}}}};
  const std::array exits{CompletionExit{CompletionCallerExit{f.Node(27,ExceptionPhase::kCommit)}},
                         CompletionExit{CompletionCallerExit{f.Node(30,ExceptionPhase::kBefore)}}};
  const auto r=Run(f,entries,exits);
  Check(r.arrivals.size()==2 && r.leaving.size()==2);
  Check(r.leaving[0].pending.kind==PendingCompletionKind::kReturn && r.leaving[0].pending.payload==CompletionPayload{a});
  Check(r.leaving[1].pending.kind==PendingCompletionKind::kThrow && r.leaving[1].pending.payload==CompletionPayload{b});
  // A phi at the entry destination is not available on the source edge.
  for(std::uint32_t v=0;v<f.ssa.Values().size();++v)
    if(const auto* phi=std::get_if<PhiValue>(&f.ssa.Values()[v].origin)) {
      auto inputs=entries;inputs[0].binding=SsaValueId{v};
      const auto invalid=AnalyzeCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,inputs,exits);
      Check(std::get<CompletionRelationFailure>(invalid).kind==CompletionRelationError::kPayload);
      break;
    }
  auto bad=r;bad.leaving[0].pending.payload=b;
  Check(std::holds_alternative<CompletionRelationFailure>(VerifyCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits,bad)));
  bad=r;bad.leaving[0].pending.target=f.Node(21,ExceptionPhase::kBefore);
  Check(std::holds_alternative<CompletionRelationFailure>(VerifyCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits,bad)));
  bad=r;bad.arrivals.pop_back();
  Check(std::holds_alternative<CompletionRelationFailure>(VerifyCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits,bad)));
}

std::vector<CompletionExit> Callers(const Fixture& f) {
  std::vector<CompletionExit> exits;
  for(std::uint32_t n=0;n<f.flow.nodes.size();++n) {
    const auto& node=f.flow.nodes[n];const auto& op=f.flow.instructions[node.instruction.value].operation;
    if((node.phase==ExceptionPhase::kBefore && node.exception && !node.exception->target) ||
       (node.phase==ExceptionPhase::kCommit && std::holds_alternative<ReturnOperation>(op)))
      exits.push_back(CompletionCallerExit{{n}});
  }
  return exits;
}
void RefinedCompletions() {
  const auto opcode = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  const auto extension = [](abc::Opcode value) {
    return static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) >> 8);
  };
  for (auto form : {ExceptionRefinement::kInertNumeric, ExceptionRefinement::kNamedTdz,
                    ExceptionRefinement::kNone}) {
    const bool named = form == ExceptionRefinement::kNamedTdz;
    const bool number = form == ExceptionRefinement::kInertNumeric;
    std::vector<std::uint8_t> bytes{opcode(abc::Opcode::kNOP)};
    if (named) bytes.push_back(opcode(abc::Opcode::kLDHOLE));
    else if (number) bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDAI_IMM32), 3, 0, 0, 0});
    else bytes.insert(bytes.end(), {opcode(abc::Opcode::kLDA_V8), 0});
    const auto site = static_cast<std::uint32_t>(bytes.size());
    if (named) {
      constexpr auto guard = abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
      bytes.insert(bytes.end(), {opcode(guard), extension(guard), 0, 0});
    } else bytes.insert(bytes.end(), {opcode(abc::Opcode::kTONUMERIC_IMM8), 0});
    const auto normal = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(opcode(abc::Opcode::kRETURNUNDEFINED));
    const auto handler = static_cast<std::uint32_t>(bytes.size());
    constexpr auto rethrow = abc::Opcode::kTHROW_PREF_NONE;
    bytes.insert(bytes.end(), {opcode(rethrow), extension(rethrow)});
    auto body = test::Body(bytes);
    body.tries = {abc::TryRegion{{site}, normal - site, 0, 1}};
    body.handlers = {abc::CatchHandler{{}, {handler}, static_cast<std::uint32_t>(bytes.size()) - handler}};
    Fixture fixture(std::move(body));
    const std::array entries{CompletionEntry{fixture.Edge(0, 1), {}}};
    const auto exits = Callers(fixture);
    const auto conservative = Run(fixture, entries, exits);
    Check(conservative.leaving.size() == 2);
    if (!number && !named) continue;

    const auto before_id = fixture.Node(site, ExceptionPhase::kBefore);
    auto& before = fixture.flow.nodes[before_id.value];
    auto& instruction = fixture.flow.instructions[before.instruction.value];

    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(fixture.flow, fixture.ssa, {}));
    const auto reads = fixture.ssa.Reads(before_id);
    Check(reads.size() == 1 && before.successor_count == 2);
    if (named) {
      Check(values.Facts()[reads.front().value.value] == ValueKinds::Hole());
      const auto name = std::get<HoleNameSlot>(std::get<HoleGuard>(instruction.operation).name).slot;
      instruction.operation = ThrowOperation{SpecialValue::kUndefined, ThrowKind::kNamedTdz, name};
      instruction.effects.normal_registers = {};
      instruction.effects.normal = LanguageEffect::kNone;
      instruction.effects.exceptional = before.exception->completion = ExceptionalCompletion::kAlwaysThrow;
      before.successors[0] = before.successors[1];
    } else {
      Check(HasInertNumberInput(instruction, reads, values.Facts(), {before_id.value}));
      before.exception.reset();
      instruction.effects.normal = instruction.effects.before_throw = LanguageEffect::kNone;
      instruction.effects.exceptional = ExceptionalCompletion::kImpossible;
      std::get<ScalarAssignment>(instruction.operation).completion = CompletionEffect::kNormal;
    }
    before.successor_count = 1;
    fixture.ssa = Fixture::Build(fixture.flow);
    const auto unmarked = AnalyzeCompletionRelation(fixture.body, kProfile, kFrame, fixture.flow, fixture.ssa,
        entries, exits);
    Check(std::get<CompletionRelationFailure>(unmarked).kind == CompletionRelationError::kInput);
    instruction.effects.exception_refinement = form;
    fixture.flow.has_exception_refinements = true;
    const auto relation = Run(fixture, entries, exits);
    Check(relation.leaving.size() == 1);
    const auto phase = named ? ExceptionPhase::kBefore : ExceptionPhase::kCommit;
    Check(relation.leaving[0].exit == CompletionExit{CompletionCallerExit{fixture.Node(named ? handler : normal, phase)}});
    const CompletionRelationInputs shared(fixture.body, kProfile, kFrame, fixture.flow, fixture.ssa,
        CompletionReplay::kAwaits, std::nullopt);
    const auto reused = std::get<CompletionRelation>(AnalyzeCompletionRelation(fixture.body, kProfile, kFrame,
        fixture.flow, fixture.ssa, entries, exits, CompletionReplay::kAwaits, &shared));
    Check(reused.leaving == relation.leaving);
  }
}
abc::MethodBody CloseBody(bool keep_original) {
  // Pending value v0 saved in v3; a close call can fail into an actual Catch.
  auto body=keep_original ? test::Body({0xd5,0x60,0,0x61,3,0x29,0,0x60,3,0xfe,0,
                                  0x61,4,0x60,3,0xfe,0}) :
                       test::Body({0xd5,0x60,0,0x61,3,0x29,0,0x60,3,0x64,
                                  0x61,4,0x60,4,0xfe,0});
  abc::TryRegion region;region.offset={5};region.length=2;region.handler_count=1;
  abc::CatchHandler handler;handler.offset={keep_original?11u:10u};handler.length=6;
  body.tries={region};body.handlers={handler};return body;
}
void ClosePriority() {
  for(const bool original_throw:{false,true}) {
    Fixture f(CloseBody(original_throw));const auto value=f.Read(1);
    const std::array entries{CompletionEntry{f.Edge(0,1),
      {original_throw?PendingCompletionKind::kThrow:PendingCompletionKind::kReturn,value,CompletionCaller{}}}};
    const auto exits=Callers(f);const auto r=Run(f,entries,exits);
    Check(r.leaving.size()==2);
    for(const auto& out:r.leaving) {
      if(original_throw) Check(out.pending.kind==PendingCompletionKind::kThrow && out.pending.payload==CompletionPayload{value});
      else if(out.pending.kind==PendingCompletionKind::kThrow)
        Check(out.pending.payload==CompletionPayload{CompletionExceptionValue{f.Node(5,ExceptionPhase::kBefore)}});
      else Check(out.pending.kind==PendingCompletionKind::kReturn && out.pending.payload==CompletionPayload{value});
    }
  }
}
void MaterializedUndefined() {
  for (const auto literal : {abc::Opcode::kLDUNDEFINED, abc::Opcode::kLDNULL}) {
    // The call can throw before the return value is materialized. Transport
    // the value through a register and a distinct block to the return.
    Fixture f(test::Body({0xd5,0x29,0,static_cast<std::uint8_t>(literal),
                          0x61,3,0x4d,2,0x60,3,0x64}));
    const std::array entries{CompletionEntry{f.Edge(0,1),
        {PendingCompletionKind::kReturn,{},CompletionCaller{}}}};
    const auto exits=Callers(f);const auto relation=Run(f,entries,exits);
    Check(relation.leaving.size()==2);
    for (const auto& exit : relation.leaving) {
      if (exit.pending.kind==PendingCompletionKind::kThrow) {
        Check(exit.pending.payload==CompletionPayload{CompletionExceptionValue{f.Node(1,ExceptionPhase::kBefore)}});
      } else {
        Check(exit.pending.kind==PendingCompletionKind::kReturn);
        Check((exit.pending.payload==entries[0].pending.payload)==(literal==abc::Opcode::kLDUNDEFINED));
      }
    }
  }
}
void TerminalScopeExit() {
  const auto op = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  enum class Tail { kRethrow, kNoPop, kSecondPop, kReplacement, kCall, kCycle };
  for (auto form : {Tail::kRethrow, Tail::kNoPop, Tail::kSecondPop,
                    Tail::kReplacement, Tail::kCall, Tail::kCycle}) {
    std::vector<std::uint8_t> bytes{op(abc::Opcode::kCALLARG0_IMM8), 0,
        op(abc::Opcode::kRETURNUNDEFINED), op(abc::Opcode::kSTA_V8), 3};
    if (form != Tail::kNoPop) bytes.push_back(op(abc::Opcode::kPOPLEXENV));
    if (form == Tail::kSecondPop) bytes.push_back(op(abc::Opcode::kPOPLEXENV));
    if (form == Tail::kCall) bytes.insert(bytes.end(), {op(abc::Opcode::kCALLARG0_IMM8), 0});
    if (form == Tail::kCycle) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 0});
    if (form == Tail::kReplacement) bytes.push_back(op(abc::Opcode::kLDFALSE));
    else bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 3});
    bytes.insert(bytes.end(), {op(abc::Opcode::kTHROW_PREF_NONE), 0});
    auto body = test::Body(bytes);
    abc::TryRegion region;
    region.offset = {0}; region.length = 2; region.handler_count = 1;
    abc::CatchHandler handler;
    handler.offset = {3}; handler.length = bytes.size() - 3;
    body.tries = {region}; body.handlers = {handler};
    const Fixture f(std::move(body));
    CompletionRelationInputs inputs(f.body, kProfile, kFrame, f.flow, f.ssa,
        CompletionReplay::kAwaits, ExternalExceptionPolicy::kNoHoleV1);
    const auto source = f.Node(0, ExceptionPhase::kBefore);
    const auto& node = f.flow.nodes[source.value];
    const auto arcs = std::span(node.successors).first(node.successor_count);
    const auto arc = std::ranges::find_if(arcs,
        [](const auto& edge) { return edge.kind == ExceptionArcKind::kException; });
    Check(arc != arcs.end());
    const std::array entries{CompletionEntry{{source,
        static_cast<std::uint8_t>(arc - arcs.begin())}, {}}};
    const auto checked = ProveTerminalScopeExit(f.body, kProfile, kFrame, f.flow, f.ssa, entries, CompletionReplay::kAwaits, inputs);
    Check(std::holds_alternative<CompletionRelationCost>(checked) == (form == Tail::kRethrow));
  }
}
void Nested() {
  auto body=test::Body({0xd5,0x60,0,0x61,3,0x29,0,0x60,3,0x64,
                       0x61,4,0x60,1,0x29,0,0x60,4,0xfe,0,
                       0x61,5,0x60,4,0xfe,0});
  abc::TryRegion inner;inner.offset={5};inner.length=2;inner.handler_count=1;
  abc::TryRegion outer;outer.offset={14};outer.length=2;outer.handler_count=1;outer.first_handler=1;
  abc::CatchHandler h1;h1.offset={10};h1.length=10;
  abc::CatchHandler h2;h2.offset={20};h2.length=6;
  body.tries={inner,outer};body.handlers={h1,h2};Fixture f(std::move(body));
  const auto original=f.Read(1);
  const std::array entries{CompletionEntry{f.Edge(0,1),{PendingCompletionKind::kReturn,original,CompletionCaller{}}}};
  const auto exits=Callers(f);const auto r=Run(f,entries,exits);
  Check(r.leaving.size()==3);
  const CompletionPayload inner_error=CompletionExceptionValue{f.Node(5,ExceptionPhase::kBefore)};
  for(const auto& out:r.leaving)
    if(out.pending.kind==PendingCompletionKind::kThrow) Check(out.pending.payload==inner_error);
  const CompletionEdge into_handler{f.Node(5,ExceptionPhase::kBefore),1};
  auto inner_exits=exits;inner_exits.push_back(into_handler);
  const auto first=Run(f,entries,inner_exits);
  const auto found=std::find_if(first.leaving.begin(),first.leaving.end(),[&](const auto& e){return e.exit==CompletionExit{into_handler};});
  Check(found!=first.leaving.end() && found->pending.kind==PendingCompletionKind::kThrow);
  Check(found->pending.target==CompletionTarget{f.Node(10,ExceptionPhase::kCatch)});
  // The next close is seeded with CURRENT Throw(innerError), never Return(V).
  const std::array outer_entries{CompletionEntry{into_handler,found->pending}};
  const auto second=Run(f,outer_entries,exits);
  Check(second.leaving.size()==2);
  for(const auto& out:second.leaving) Check(out.pending.kind==PendingCompletionKind::kThrow && out.pending.payload==inner_error);
}
void Targets() {
  Fixture f(test::Body({0xd5,0xd5,0xd5,0x65}));
  const std::array entries{
    CompletionEntry{f.Edge(0,1),{PendingCompletionKind::kBreak,{},f.Node(2,ExceptionPhase::kBefore)}},
    CompletionEntry{f.Edge(0,1),{PendingCompletionKind::kContinue,{},f.Node(0,ExceptionPhase::kBefore)}}};
  const std::array exits{CompletionExit{f.Edge(1,2)}};
  const auto r=Run(f,entries,exits);Check(r.leaving.size()==2);
  Check(r.leaving[0].pending==entries[0].pending && r.leaving[1].pending==entries[1].pending);
  auto bad=r;bad.leaving[0].pending.target=entries[1].pending.target;
  Check(std::holds_alternative<CompletionRelationFailure>(VerifyCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,exits,bad)));
}
void Variants() {
  auto body=CloseBody(false);
  for(auto& instruction:body.instructions)
    for(unsigned i=0;i<instruction.decoded.operand_count;++i)
      if(instruction.decoded.operands[i].kind==abc::OperandKind::kRegister) instruction.decoded.operands[i].raw_bits+=8;
  Fixture renamed(std::move(body));
  const auto check=[](const Fixture& f,unsigned call) {
    const auto source=f.Read(1);const auto exits=Callers(f);
    const std::array entries{CompletionEntry{f.Edge(0,1),
      {PendingCompletionKind::kReturn,CompletionEntryPayload{7},CompletionCaller{}},source}};
    const auto r=Run(f,entries,exits);Check(r.leaving.size()==2);
    for(const auto& out:r.leaving) {
      if(out.pending.kind==PendingCompletionKind::kReturn) Check(out.pending.payload==CompletionPayload{CompletionEntryPayload{7}});
      else Check(out.pending.payload==CompletionPayload{CompletionExceptionValue{f.Node(call,ExceptionPhase::kBefore)}});
    }
    auto missing=exits;missing.pop_back();
    Check(std::get<CompletionRelationFailure>(AnalyzeCompletionRelation(
        f.body,kProfile,kFrame,f.flow,f.ssa,entries,missing)).kind==CompletionRelationError::kExit);
  };
  check(renamed,5);
  // The same data flow through a register copy and an explicit block split.
  auto split=test::Body({0xd5,0x60,0,0x61,3,0x45,6,3,0x4d,2,0x29,0,0x60,6,0x64,
                        0x61,4,0x60,4,0xfe,0});
  abc::TryRegion region;region.offset={10};region.length=2;region.handler_count=1;
  abc::CatchHandler handler;handler.offset={15};handler.length=6;
  split.tries={region};split.handlers={handler};check(Fixture(std::move(split)),10);
}
void Cycles() {
  Fixture closed(test::Body({0xd5,0x4d,0}));
  const std::array entries{CompletionEntry{closed.Edge(0,1),{PendingCompletionKind::kNormal,{},CompletionCaller{}}}};
  const auto cycle=Run(closed,entries,{});
  Check(cycle.states==2 && cycle.leaving.empty());  // NOT a termination certificate.
  Fixture swap(test::Body({0xd5,0x45,3,0,0x45,4,1,0x60,2,0x4f,13,
                          0x45,5,3,0x45,3,4,0x45,4,5,0x4d,0xf3,0x60,3,0x64}));
  const auto a=swap.Read(1),b=swap.Read(4);
  const std::array contexts{CompletionEntry{swap.Edge(0,1),{PendingCompletionKind::kReturn,a,CompletionCaller{}}}};
  const auto exits=Callers(swap);const auto relation=Run(swap,contexts,exits);
  Check(relation.leaving.size()==2);
  Check(std::any_of(relation.leaving.begin(),relation.leaving.end(),[&](const auto& e){return e.pending.payload==CompletionPayload{a};}));
  Check(std::any_of(relation.leaving.begin(),relation.leaving.end(),[&](const auto& e){return e.pending.payload==CompletionPayload{b};}));
  const auto exhausted=AnalyzeCompletionRelation(swap.body,kProfile,kFrame,swap.flow,swap.ssa,contexts,exits);
}
void SharedCloseSuffix() {
  // All protected calls enter one handler. Each has its own opaque exception,
  // even though both normal and throwing close branches share the same code.
  for (const unsigned count : {200u, 201u, 400u, 800u}) {
    for (const bool keep_original : {false, true}) {
      std::vector<std::uint8_t> bytes;
      for (unsigned i = 0; i < count; ++i)
        bytes.insert(bytes.end(), {0x29, 0});
      const auto protected_end = static_cast<std::uint32_t>(bytes.size());
      bytes.push_back(0x65);
      const auto handler = static_cast<std::uint32_t>(bytes.size());
      bytes.insert(bytes.end(), {0x61, 3, 0x60, 1});
      const auto close = static_cast<std::uint32_t>(bytes.size());
      bytes.insert(bytes.end(), {0x29, 0, 0x60, 3, 0xfe, 0});
      const auto close_handler = static_cast<std::uint32_t>(bytes.size());
      const std::uint8_t rethrow_register = keep_original ? 3 : 4;
      bytes.insert(bytes.end(), {0x61, 4, 0x60, rethrow_register, 0xfe, 0});
      auto body = test::Body(bytes);
      abc::TryRegion protected_body;
      protected_body.length = protected_end;
      protected_body.handler_count = 1;
      abc::TryRegion close_body;
      close_body.offset = {close};
      close_body.length = 2;
      close_body.first_handler = 1;
      close_body.handler_count = 1;
      abc::CatchHandler pending;
      pending.offset = {handler};
      pending.length = close_handler - handler;
      abc::CatchHandler failed_close;
      failed_close.offset = {close_handler};
      failed_close.length = 6;
      body.tries = {protected_body, close_body};
      body.handlers = {pending, failed_close};
      const Fixture f(std::move(body));

      std::vector<CompletionEntry> entries;
      entries.reserve(count);
      for (unsigned pc = 0; pc < protected_end; pc += 2) {
        const auto source = f.Node(pc, ExceptionPhase::kBefore);
        const auto& in = f.flow.nodes[source.value];
        std::optional<CompletionEdge> caught;
        for (std::uint8_t e = 0; e < in.successor_count; ++e) {
          if (in.successors[e].kind == ExceptionArcKind::kException)
            caught = CompletionEdge{source, e};
        }
        Check(caught.has_value());
        entries.push_back({*caught, {PendingCompletionKind::kThrow,
            CompletionExceptionValue{source}, CompletionCaller{}}});
      }
      const auto exits = Callers(f);
      const auto result = Run(f, entries, exits);
      Check(result.arrivals.size() == entries.size());
      Check(result.leaving.size() == 2 * entries.size());
      const CompletionPayload close_failure =
          CompletionExceptionValue{f.Node(close, ExceptionPhase::kBefore)};
      const auto failure_exit =
          CompletionExit{CompletionCallerExit{f.Node(close_handler + 4, ExceptionPhase::kBefore)}};
      for (const auto& row : result.leaving) {
        Check(row.pending.kind == PendingCompletionKind::kThrow);
        Check(row.pending.payload == (!keep_original && row.exit == failure_exit ?
            close_failure : entries[row.entry].pending.payload));
      }
      auto swapped = result;
      swapped.leaving.front().pending.payload = entries.back().pending.payload;
      const auto bad = VerifyCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          entries, exits, swapped);
      Check(std::get<CompletionRelationFailure>(bad).kind == CompletionRelationError::kCorrespondence);
      const auto limited = AnalyzeCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          entries, exits);
      const auto limited_verify = VerifyCompletionRelation(f.body, kProfile, kFrame, f.flow, f.ssa,
          entries, exits, result);
      std::cout << "shared-close entries=" << count << " keep-original=" << keep_original
                << " states=" << result.states << " bytes=" << result.peak_bytes
                << " work=" << result.work << '\n';
    }
  }
}
void Scale() {
  for(const unsigned n:{200u,201u,400u,800u}) {
    std::vector<std::uint8_t> bytes(n,0xd5);bytes.push_back(0x65);Fixture f(test::Body(bytes));
    std::vector<CompletionEntry> entries;
    std::vector<CompletionExit> cuts;
    for(unsigned i=0;i<n;++i) {
      entries.push_back({f.Edge(i,i+1),{PendingCompletionKind::kNormal,{},CompletionCaller{}}});
      cuts.push_back(CompletionEdge{f.Node(i+1,ExceptionPhase::kBefore),0});
    }
    const auto r=Run(f,entries,cuts);Check(r.leaving.size()==n);
    const auto analyze=[&](){return AnalyzeCompletionRelation(f.body,kProfile,kFrame,f.flow,f.ssa,entries,cuts);};
    Check(std::holds_alternative<CompletionRelation>(analyze()));
    const auto verified=std::get<CompletionRelationCost>(VerifyCompletionRelation(
        f.body,kProfile,kFrame,f.flow,f.ssa,entries,cuts,r));
    const auto callers=Callers(f);
    const std::span one(entries.data(),1);
    Check(Run(f,one,callers).leaving.size()==1);
    std::vector<std::uint8_t> copies{0xd5};
    for(unsigned i=0;i<n;++i) copies.insert(copies.end(),{0x45,3,0,0xd5});
    copies.insert(copies.end(),{0x60,3,0x64});Fixture d(test::Body(copies));
    const auto value=d.Read(1);
    const std::array deep_entries{CompletionEntry{d.Edge(0,1),{PendingCompletionKind::kReturn,value,CompletionCaller{}}}};
    const auto deep_cuts=Callers(d);const auto deep=Run(d,deep_entries,deep_cuts);
    Check(deep.leaving.size()==1 && deep.leaving[0].pending.payload==CompletionPayload{value});
    const auto deep_query=[&](){return AnalyzeCompletionRelation(
        d.body,kProfile,kFrame,d.flow,d.ssa,deep_entries,deep_cuts);};
    Check(std::holds_alternative<CompletionRelation>(deep_query()));
  }
}
}
static void PersistentEnvironments() {
  RawEventArena raw;
  PhaseArena scratch;
  constexpr std::uint32_t count = 2049;
  analysis::detail::CompletionValues values(raw, scratch, count);
  const auto value = [](std::uint32_t i) {
    analysis::detail::CompletionValue v{};
    v.payload = SsaValueId{i};
    return v;
  };
  for (auto size : {count, 1u, 2u, count}) {
    std::uint32_t forward = 0, reverse = 0;
    for (std::uint32_t i = 0; i < size; ++i) {
      const auto previous = forward;
      forward = values.Set(previous, {i}, value(i));
      Check(!values.Get(previous, {i}));
      Check(values.Set(forward, {i}, value(i)) == forward);
    }
    for (auto i = size; i != 0; --i) {
      Check(values.Get(forward, {i - 1}) == value(i - 1));
      reverse = values.Set(reverse, {i - 1}, value(i - 1));
    }
    Check(reverse == forward);
    const auto changed = values.Set(forward, {0}, value(size));
    Check(changed != forward && values.Get(forward, {0}) == value(0));
    Check(values.Set(changed, {0}, value(0)) == forward);
    values.Clear();
  }
}
int main(){PersistentEnvironments();PrivateEffectReplay();NormalizedYieldReplay();NormalizedPatternReplay();CapturedClosePrefix();CapturedCloseAwait();CapturedReturnForwarding();Correlation();RefinedCompletions();ClosePriority();MaterializedUndefined();TerminalScopeExit();Nested();Targets();Variants();Cycles();SharedCloseSuffix();Scale();}

