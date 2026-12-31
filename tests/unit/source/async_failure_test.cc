// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/family_route_failure.h"
#include "../../../src/source/async_failure_json.h"
#include "../../../tools/record_failure_json.h"
#include "../../../src/source/async_handlers.h"
#include "../../../src/source/generator_async_yield.h"
#include "../../../src/source/generator_completion.h"
#include "../../../src/source/register_copy_facts.h"
#include "../../../src/source/generator_delegate_flow.h"
#include "../../../src/analysis/capture_flow.h"
#include "../../../src/analysis/resume_transfer.h"
#include "../../../src/analysis/yield_catch_graph.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/exception_ssa.h"
#include <iostream>
using namespace abcd;
using namespace abcd::source;
using namespace abcd::analysis;
namespace {
abc::MethodBody WithPrelude(std::vector<std::uint8_t> bytes) {
  const auto op=[](abc::Opcode v){return static_cast<std::uint8_t>(v);};
  const auto n = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(),{op(abc::Opcode::kASYNCFUNCTIONENTER),op(abc::Opcode::kSTA_V8),0,
    op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kASYNCFUNCTIONRESOLVE_V8),0,
    op(abc::Opcode::kRETURN),op(abc::Opcode::kSTA_V8),1,
    op(abc::Opcode::kASYNCFUNCTIONREJECT_V8),0,op(abc::Opcode::kRETURN)});
  auto body=test::Body(bytes);abc::TryRegion region;region.offset={n+3};region.length=4;region.handler_count=1;
  abc::CatchHandler handler;handler.offset={n+7};handler.length=5;
  body.tries={region};body.handlers={handler};return body;
}
abc::MethodBody Body(unsigned n=0) {
  return WithPrelude(std::vector<std::uint8_t>(n, static_cast<std::uint8_t>(abc::Opcode::kNOP)));
}
const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,1,{}));
AsyncCompletion Run(const abc::MethodBody& body) {
  return ProveAsyncCompletion(body,frame,nullptr,nullptr,abc::ProfileId::kDynamic1206,ResourceFailureScope::kExcluded);
}

void SeparateResumeTransfer() {
  using O = abc::Opcode;
  const auto op = [](O code) { return static_cast<std::uint8_t>(code); };
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  // Independent continuations use the resumed mode as a value. Neither
  // continuation proves an adjacent throw or a private promise wrapper.
  for (std::uint8_t state : {0, 4}) {
    const std::vector<std::uint8_t> transfer{
        op(O::kASYNCFUNCTIONAWAITUNCAUGHT_V8), state, op(O::kSUSPENDGENERATOR_V8), state,
        op(O::kLDA_V8), state, op(O::kRESUMEGENERATOR), op(O::kSTA_V8), 1,
        op(O::kLDA_V8), state, op(O::kGETRESUMEMODE), op(O::kSTA_V8), 2};
    auto bytes = transfer;
    bytes.push_back(op(O::kNOP));
    bytes.insert(bytes.end(), transfer.begin(), transfer.end());
    bytes.insert(bytes.end(), {op(O::kLDA_V8), 2, op(O::kRETURN)});
    const auto original = test::Body(bytes);
    const auto& code = original.instructions;
    const auto find = [&](const abc::MethodBody& input) { return FindResumeTransfers(input, profile, 5); };
    const auto actual = std::get<std::vector<ResumeTransfer>>(find(original));
    test::Check(actual.size() == 2);
    for (std::size_t i = 0; i < actual.size(); ++i) {
      const auto* at = code.data() + i * 9;
      test::Check(actual[i] == ResumeTransfer{at[0].offset, at[1].offset, at[3].offset, at[4].offset,
          at[6].offset, at[7].offset, at[8].offset, {state}, {1}, {2}});
    }
    test::Check(std::holds_alternative<AwaitRegionFailure>(FindAwaitRegions(original, profile, 5)));
    test::Check(std::holds_alternative<AwaitRegionFailure>(FindExplicitResumes(original, profile, 5)));
    const auto reject = [&](const abc::MethodBody& input, AwaitRegionError error) {
      test::Check(std::get<AwaitRegionFailure>(find(input)).kind == error);
    };
    for (const auto i : {0, 1, 2, 5, 9, 10, 11, 14}) {
      auto bad = original;
      bad.instructions[i].decoded.operands[0].raw_bits = state == 0 ? 4 : 0;
      reject(bad, AwaitRegionError::kUnsupportedShape);
    }
    for (const auto i : {4, 7}) {
      auto bad = original;
      bad.instructions[i].decoded.operands[0].raw_bits = state;
      reject(bad, AwaitRegionError::kUnsupportedShape);
    }
    auto truncated = original;
    truncated.instructions.resize(8);
    reject(truncated, AwaitRegionError::kUnsupportedShape);
    auto flow = original;
    flow.tries.push_back({code[0].offset, code[8].offset.value, 0, 1});
    flow.handlers.push_back({{}, code[8].offset, 1});
    test::Check(std::get<std::vector<ResumeTransfer>>(find(flow)) == actual);
    for (unsigned i = 1; i <= 7; ++i) {
      auto bad = flow;
      bad.tries[0].length = code[i].offset.value;
      reject(bad, AwaitRegionError::kExceptionBoundary);
      bad = flow;
      bad.handlers[0].offset = code[i + 9].offset;
      reject(bad, AwaitRegionError::kExceptionBoundary);
      auto entry = bytes;
      entry.insert(entry.begin(), {op(O::kJMP_IMM8), static_cast<std::uint8_t>(code[i].offset.value + 2)});
      auto jumped = test::Body(entry);
      jumped.instructions[0].branch_target = jumped.instructions[i + 1].offset;
      reject(jumped, AwaitRegionError::kInteriorEntry);
    }
  }
}
void ExplicitResumeDispatch() {
  using O = abc::Opcode;
  const auto op = [](O opcode) { return static_cast<std::uint8_t>(opcode); };
  const auto high = [](O opcode) { return static_cast<std::uint8_t>(static_cast<std::uint16_t>(opcode) >> 8); };
  constexpr auto guard = O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
  const auto local = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 1, {}));
  const auto body = [&](std::vector<std::uint8_t> compare) {
    std::vector<std::uint8_t> bytes{op(O::kASYNCFUNCTIONENTER), op(O::kSTA_V8), 0, op(O::kLDA_V8), 4,
        op(O::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, op(O::kSUSPENDGENERATOR_V8), 0, op(O::kLDA_V8), 0,
        op(O::kRESUMEGENERATOR), op(O::kSTA_V8), 2, op(O::kLDA_V8), 0, op(O::kGETRESUMEMODE), op(O::kSTA_V8), 3};
    bytes.insert(bytes.end(), compare.begin(), compare.end());
    bytes.insert(bytes.end(), {op(O::kEQ_IMM8_V8), 0, 3, op(O::kJEQZ_IMM8), 6, op(O::kLDA_V8), 2,
        op(O::kTHROW_PREF_NONE), high(O::kTHROW_PREF_NONE), op(O::kLDA_V8), 2,
        op(O::kASYNCFUNCTIONRESOLVE_V8), 0, op(O::kRETURN)});
    const auto handler = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(O::kSTA_V8), 1, op(O::kLDA_V8), 1, op(O::kASYNCFUNCTIONREJECT_V8), 0, op(O::kRETURN)});
    auto raw = test::Body(bytes);
    raw.tries.push_back({{3}, handler - 3, 0, 1});
    raw.handlers.push_back({{}, {handler}, 7});
    return raw;
  };
  const auto guarded = body({op(O::kLDEXTERNALMODULEVAR_IMM8), 0, op(guard), high(guard), 0, 0,
      op(O::kCALLARG0_IMM8), 0});
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  std::vector<abc::CodeOffset> origins;
  std::vector<AwaitSite> sites;
  bool projected = false;
  const auto run = [&](const abc::MethodBody& input, bool enable = true) {
    return ProveAsyncCompletion(input, local, &origins, &sites, profile, ResourceFailureScope::kExcluded,
        AsyncEntry::kFunction, nullptr, enable ? &projected : nullptr);
  };
  for (const auto& raw : {guarded, body({op(O::kLDA_V8), 4})}) {
    test::Check(std::get<AsyncCompletionFailure>(run(raw, false)).async.check == AsyncCompletionCheck::kAwaitRegion);
    const auto normalized = std::get<abc::MethodBody>(run(raw));
    test::Check(projected && sites.size() == 1 && normalized.tries.size() == 1 && normalized.handlers.size() == 1);
    const auto& code = normalized.instructions;
    const auto& origin = sites.front().origin;
    test::Check(origin.result.value == 2 && origin.resume_mode.value == 3 && !origin.instructions);
    test::Check(code[1].offset == sites.front().pc && code[2].branch_target == code[6].offset);
    test::Check(normalized.handlers.front().offset == code[3].offset && code[5].branch_target == code[8].offset);
    for (auto i : {3, 6}) test::Check(code[i].decoded.opcode == O::kSTA_V8 && code[i].decoded.operands[0].raw_bits == 2);
    test::Check(code[4].decoded.opcode == O::kLDAI_IMM32 && code[4].decoded.operands[0].raw_bits ==
        static_cast<unsigned>(CoroutineResumeMode::kThrow));
    test::Check(code[7].offset == sites.front().mode_pc && code[7].decoded.opcode == O::kGETRESUMEMODE &&
        code[8].decoded.opcode == O::kSTA_V8 && code[8].decoded.operands[0].raw_bits == 3);
    const auto dispatch = std::get<ExceptionDispatch>(BuildExceptionDispatch(normalized, profile));
    test::Check(dispatch.Find(code[1].offset) && !dispatch.Find(code[0].offset));
    // Every original dispatch occurrence survives outside the catch, including
    // the binding read, Hole guard, external call, loose equality and rethrow.
    for (std::size_t i = 9; i < code.size() - 1; ++i) {
      const auto& original = raw.instructions[i + 2];
      test::Check(!dispatch.Find(code[i].offset) && origins[i] == original.offset &&
          code[i].decoded.opcode == original.decoded.opcode);
      for (unsigned n = 0; n < original.decoded.operand_count; ++n)
        test::Check(code[i].decoded.operands[n].raw_bits == original.decoded.operands[n].raw_bits);
    }
  }
  test::Check(std::holds_alternative<abc::MethodBody>(run(body({op(O::kLDAI_IMM32), 1, 0, 0, 0}))) && !projected);
  const auto refuse = [&](const abc::MethodBody& raw) {
    test::Check(std::holds_alternative<AsyncCompletionFailure>(run(raw)) && !projected);
  };
  refuse(body({op(O::kLDAI_IMM32), 2, 0, 0, 0}));
  refuse(body({op(O::kLDA_V8), 0}));
  refuse(body({op(O::kLDEXTERNALMODULEVAR_IMM8), 0, op(O::kCALLARG0_IMM8), 0}));
  auto invalid = guarded;
  invalid.instructions[10].decoded.operands[0].raw_bits = 2;
  refuse(invalid);
  invalid = guarded;
  invalid.instructions[15].branch_target = invalid.instructions[7].offset;
  refuse(invalid);
}
void RejectionBoundary() {
  auto body = Body();
  const auto begin = body.tries.back().offset;
  const auto handler = body.handlers.back().offset;
  const auto coverage = [&](CompletionCatchCoverage extent) {
    return HasAsyncCompletionCatch(body, begin, handler, abc::ProfileId::kDynamic1206, frame, extent);
  };
  // Only RETURN lies beyond the declared rejection extent.
  body.handlers.back().length = body.instructions.back().offset.value - handler.value;
  test::Check(coverage(CompletionCatchCoverage::kNonthrowingSuffix));
  test::Check(!coverage(CompletionCatchCoverage::kFull));
  const auto normalized = std::get<abc::MethodBody>(Run(body));
  test::Check(normalized.instructions.size() == 2 && normalized.handlers.empty());
  for (const auto length : {1U, 2U, 3U, 6U}) {
    body.handlers.back().length = length;
    const auto failure = std::get<AsyncCompletionFailure>(Run(body));
    test::Check(failure.async.check == AsyncCompletionCheck::kCompletionCatch);
  }
  body.handlers.back().length = 4;
  body.instructions.back().decoded.opcode = abc::Opcode::kRETURNUNDEFINED;
  test::Check(!coverage(CompletionCatchCoverage::kNonthrowingSuffix));
  body.instructions.back().decoded.opcode = abc::Opcode::kRETURN;
  body.instructions[body.instructions.size() - 2].decoded.opcode = abc::Opcode::kASYNCFUNCTIONRESOLVE_V8;
  test::Check(!coverage(CompletionCatchCoverage::kNonthrowingSuffix));
}

void DirectRejection() {
  using Op = abc::Opcode;
  const auto op = [](Op value) { return static_cast<std::uint8_t>(value); };
  const auto build = [&](std::uint8_t promise, bool replace, bool wrong_return) {
    std::vector<std::uint8_t> bytes{op(Op::kASYNCFUNCTIONENTER), op(Op::kSTA_V8), 0,
        op(Op::kLDUNDEFINED), op(Op::kASYNCFUNCTIONRESOLVE_V8), 0, op(Op::kRETURN)};
    if (replace) bytes.push_back(op(Op::kLDTRUE));
    bytes.insert(bytes.end(), {op(Op::kASYNCFUNCTIONREJECT_V8), promise,
        op(wrong_return ? Op::kRETURNUNDEFINED : Op::kRETURN)});
    auto body = test::Body(bytes);
    body.tries = Body().tries;
    body.handlers = Body().handlers;
    body.handlers.back().length = replace ? 4 : 3;
    return body;
  };
  auto direct = build(0, false, false);
  for (unsigned length : {3U, 0U}) {
    direct.handlers.back().length = length;
    const auto result = std::get<abc::MethodBody>(Run(direct));
    test::Check(result.instructions.size() == 2 && result.tries.empty() && result.handlers.empty());
    test::Check(result.instructions[0].decoded.opcode == Op::kLDUNDEFINED &&
                result.instructions[1].decoded.opcode == Op::kRETURN);
  }
  using Check = AsyncCompletionCheck;
  const auto refused = [](const auto& body) { return std::get<AsyncCompletionFailure>(Run(body)).async.check; };
  test::Check(refused(build(1, false, false)) == Check::kPromiseIdentity);
  test::Check(refused(build(0, true, false)) == Check::kCatchStore);
  test::Check(refused(build(0, false, true)) == Check::kRejectReturn);
  direct.handlers.back().offset = {6};
  test::Check(refused(direct) == Check::kInput);
}

void DelegateCoverage() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto profile = abc::ProfileId::kDynamic1206;
  for (auto count : {1U, 200U, 201U, 400U}) {
    std::vector<std::uint8_t> bytes{byte(Op::kLDTRUE), byte(Op::kJNEZ_IMM16), 0, 0};
    const auto delta = count + 3; // signed branch offset from the opcode
    bytes[2] = static_cast<std::uint8_t>(delta);
    bytes[3] = static_cast<std::uint8_t>(delta >> 8);
    bytes.insert(bytes.end(), count, byte(Op::kNOP));
    bytes.push_back(byte(Op::kRETURNUNDEFINED));
    const auto body = test::Body(bytes);
    const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, 1));
    std::vector<std::uint8_t> covered(body.instructions.size());
    covered.front() = covered[1] = covered.back() = 1;
    const std::array taken{DelegateDecision{1, ExceptionArcKind::kTaken}};
    test::Check(DelegateCoverageClosed(flow, 0, covered, taken));
    test::Check(!DelegateCoverageClosed(flow, 0, covered, {}));
    const std::array other{DelegateDecision{1, ExceptionArcKind::kFallthrough}};
    test::Check(!DelegateCoverageClosed(flow, 0, covered, other));
    covered.back() = 0;
    test::Check(!DelegateCoverageClosed(flow, 0, covered, taken));
  }
  auto body = test::Body({byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURNUNDEFINED), byte(Op::kRETURN)});
  abc::TryRegion region; region.length = 2; region.handler_count = 1;
  abc::CatchHandler caught; caught.offset = {3}; caught.length = 1;
  body.tries = {region}; body.handlers = {caught};
  const auto graph = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, 1));
  const std::array<std::uint8_t, 3> covered{1, 1, 0};
  test::Check(!DelegateCoverageClosed(graph, 0, covered, {}));
}

void ShortThrowCompletions() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  for (const bool reload : {false, true}) {
    for (const bool leading_nop : {false, true}) {
      std::vector<std::uint8_t> code;
      if (leading_nop) code.push_back(byte(Op::kNOP));
      code.insert(code.end(), {byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0});
      const auto begin = static_cast<std::uint32_t>(code.size());
      code.insert(code.end(), {byte(Op::kLDUNDEFINED), static_cast<std::uint8_t>(kThrow),
                               static_cast<std::uint8_t>(kThrow >> 8)});
      const auto handler = static_cast<std::uint32_t>(code.size());
      code.insert(code.end(), {byte(Op::kSTA_V8), 1});
      if (reload) code.insert(code.end(), {byte(Op::kLDA_V8), 1});
      code.insert(code.end(), {byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
      auto body = test::Body(code);
      body.tries = {{{begin}, handler - begin, 0, 1}};
      body.handlers = {{{}, {handler}, static_cast<std::uint32_t>(code.size()) - handler}};

      std::vector<abc::CodeOffset> origins;
      const auto result = ProveAsyncCompletion(body, frame, &origins, nullptr,
          abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
      const auto* normalized = std::get_if<abc::MethodBody>(&result);
      test::Check(normalized && normalized->tries.empty() && normalized->handlers.empty());
      std::vector<abc::CodeOffset> expected;
      if (leading_nop) expected.push_back({0});
      expected.insert(expected.end(), {{begin}, {begin + 1}});
      test::Check(origins == expected && normalized->instructions.size() == expected.size());
      test::Check(normalized->instructions.back().decoded.opcode == Op::kTHROW_PREF_NONE);

      // A throw of the erased promise, or an unproved native catch, cannot
      // stand for a throw of the original language value.
      auto wrong = body;
      wrong.handlers.front().length = 1;
      const auto catch_failure = std::get<AsyncCompletionFailure>(Run(wrong));
      test::Check(catch_failure.async.check == AsyncCompletionCheck::kCompletionCatch &&
          catch_failure.async.location.pc == abc::CodeOffset{handler});
      code[begin] = byte(Op::kNOP);
      wrong = test::Body(code);
      wrong.tries = body.tries;
      wrong.handlers = body.handlers;
      const auto value_failure = std::get<AsyncCompletionFailure>(Run(wrong));
      test::Check(value_failure.async.check == AsyncCompletionCheck::kAccumulatorRead &&
          value_failure.async.location.pc == abc::CodeOffset{begin + 1});
    }
  }
}

enum class LoopTailCoverage { kFull, kJumpOutside, kThrowingOutside };
void LoopTailCompletions() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  for (const auto tail : {Op::kJMP_IMM8, Op::kJMP_IMM16, Op::kJEQZ_IMM8}) {
    const bool wide = tail == Op::kJMP_IMM16;
    for (const bool targets_handler : {false, true}) for (const auto coverage :
        {LoopTailCoverage::kFull, LoopTailCoverage::kJumpOutside, LoopTailCoverage::kThrowingOutside}) {
      std::vector<std::uint8_t> code{byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0};
      const auto loop = static_cast<std::uint32_t>(code.size());
      code.push_back(byte(Op::kLDTRUE));
      const auto condition = static_cast<std::uint32_t>(code.size());
      code.insert(code.end(), {byte(Op::kJEQZ_IMM8), 0, byte(Op::kLDUNDEFINED),
          byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN)});
      const auto tail_entry = static_cast<std::uint32_t>(code.size());
      code[condition + 1] = static_cast<std::uint8_t>(tail_entry - condition);
      if (coverage == LoopTailCoverage::kThrowingOutside)
        code.insert(code.end(), {byte(Op::kLDA_V8), 2, byte(Op::kINC_IMM8), 0});
      const auto edge = static_cast<std::uint32_t>(code.size());
      const std::uint32_t tail_size = wide ? 3 : 2;
      const auto distance = targets_handler ? tail_size : loop - edge;
      code.insert(code.end(), {byte(tail), static_cast<std::uint8_t>(distance)});
      if (wide) code.push_back(static_cast<std::uint8_t>(distance >> 8));
      const auto handler = static_cast<std::uint32_t>(code.size());
      code.insert(code.end(), {byte(Op::kSTA_V8), 1, byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
      auto body = test::Body(code);
      const auto covered = coverage == LoopTailCoverage::kFull ? handler : tail_entry;
      body.tries = {{{loop}, covered - loop, 0, 1}};
      body.handlers = {{{}, {handler}, static_cast<std::uint32_t>(code.size()) - handler}};
      std::vector<abc::CodeOffset> origins;
      const auto result = ProveAsyncCompletion(body, frame, &origins, nullptr,
          abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
      if (tail == Op::kJEQZ_IMM8 || targets_handler || coverage == LoopTailCoverage::kThrowingOutside) {
        const auto* failure = std::get_if<AsyncCompletionFailure>(&result);
        const auto check = tail == Op::kJEQZ_IMM8 ? AsyncCompletionCheck::kResolve :
            coverage == LoopTailCoverage::kThrowingOutside ? AsyncCompletionCheck::kCompletionCatch :
            AsyncCompletionCheck::kBranchBounds;
        test::Check(failure && failure->async.check == check);
        continue;
      }
      const auto* normalized = std::get_if<abc::MethodBody>(&result);
      test::Check(normalized && normalized->tries.empty() && normalized->handlers.empty());
      test::Check(origins.front() == abc::CodeOffset{loop} && origins.back() == abc::CodeOffset{edge});
      test::Check(normalized->instructions.back().branch_target == normalized->instructions.front().offset);
      test::Check(std::ranges::count_if(normalized->instructions,
          [&](const auto& instruction) { return instruction.decoded.opcode == Op::kRETURN; }) == 1);
    }
  }
}

void EmptyTryBoundaries() {
  const auto original = [&](abc::CodeOffset begin) {
    auto body = Body();
    body.tries.insert(body.tries.begin(), {{begin, 0, 0, 1}, {{3}, 4, 1, 1}});
    body.tries.back().first_handler = 2;
    body.handlers.insert(body.handlers.begin(), {{{}, {6}, 0}, {{}, {6}, 0}});
    return body;
  };
  const std::array<abc::CodeOffset, 2> origins{{{3}, {6}}};
  for (const auto offset : {abc::CodeOffset{3}, abc::CodeOffset{4}}) {
    auto normalized = std::get<abc::MethodBody>(Run(Body()));
    auto body = original(offset);
    test::Check(!RebaseAsyncHandlers(body, origins, normalized));
    test::Check(normalized.tries.size() == 2 && normalized.handlers.size() == 2);
    const auto& empty = normalized.tries.front();
    test::Check(empty.offset == normalized.instructions[offset.value - 3].offset && empty.length == 0);
    const auto dispatch = std::get<ExceptionDispatch>(BuildExceptionDispatch(normalized, abc::ProfileId::kDynamic1206));
    for (const auto& instruction : normalized.instructions) {
      const auto handler = dispatch.Find(instruction.offset);
      test::Check(handler && handler->region == TryId{1} && handler->handler == HandlerId{1});
    }
  }
  auto normalized = std::get<abc::MethodBody>(Run(Body()));
  auto body = original({4});
  body.tries.front().length = 2;  // Real protection aliases the following RETURN after rebasing.
  AsyncCompletionEvidence evidence;
  test::Check(RebaseAsyncHandlers(body, origins, normalized, &evidence) ==
      FunctionEmitError::kKind);
  test::Check(evidence.check == AsyncCompletionCheck::kTryBoundary && evidence.location.pc == abc::CodeOffset{4});
}

enum class ResolveTailEntry { kIndependentSettlement, kCopy, kReturn };
void ResolveSpillCopies() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto check = [&](std::size_t count, bool early, ResolveTailEntry entry, bool overwrites_result) {
    std::vector<std::uint8_t> code{byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0,
        byte(Op::kLDTRUE), byte(Op::kSTA_V8), 1};
    const auto branch = code.size();
    if (early) code.insert(code.end(), {byte(Op::kJEQZ_IMM16), 0, 0});
    code.insert(code.end(), {byte(Op::kLDUNDEFINED), byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0});
    const auto first_copy = code.size();
    for (std::size_t i = 0; i < count; ++i)
      code.insert(code.end(), {byte(Op::kMOV_V8_V8), 2, 1});
    if (overwrites_result) code.insert(code.end(), {byte(Op::kLDA_V8), 2});
    const auto returned = code.size();
    code.push_back(byte(Op::kRETURN));
    const auto fallthrough = code.size();
    if (early) {
      const auto target = entry == ResolveTailEntry::kCopy ? first_copy :
          entry == ResolveTailEntry::kReturn ? returned : fallthrough;
      const auto delta = target - branch;
      code[branch + 1] = static_cast<std::uint8_t>(delta);
      code[branch + 2] = static_cast<std::uint8_t>(delta >> 8);
      code.insert(code.end(), {byte(Op::kLDUNDEFINED), byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN)});
    }
    const auto handler = static_cast<std::uint32_t>(code.size());
    code.insert(code.end(), {byte(Op::kSTA_V8), 1, byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
    auto body = test::Body(code);
    body.tries = {{{3}, handler - 3, 0, 1}};
    body.handlers = {{{}, {handler}, static_cast<std::uint32_t>(code.size()) - handler}};

    std::vector<abc::CodeOffset> origins;
    const auto result = ProveAsyncCompletion(body, frame, &origins, nullptr,
        abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
    if (entry != ResolveTailEntry::kIndependentSettlement || overwrites_result) {
      const auto* failure = std::get_if<AsyncCompletionFailure>(&result);
      test::Check(failure && failure->async.check == AsyncCompletionCheck::kResolveSuccessor);
      return;
    }
    test::Check(std::holds_alternative<abc::MethodBody>(result));
    test::Check(std::ranges::none_of(origins, [&](auto pc) {
      return pc.value >= first_copy && pc.value < returned;
    }));
    test::Check(std::ranges::binary_search(origins, abc::CodeOffset{static_cast<std::uint32_t>(returned)}));
  };
  for (const auto count : {1U, 200U, 201U, 402U}) {
    check(count, true, ResolveTailEntry::kIndependentSettlement, false);
    check(count, false, ResolveTailEntry::kIndependentSettlement, false);
  }
  check(2, true, ResolveTailEntry::kCopy, false);
  check(2, true, ResolveTailEntry::kReturn, false);
  check(2, true, ResolveTailEntry::kIndependentSettlement, true);
}
void AwaitSpillCopies() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(8, 1, {}));
  const auto proof = [&](std::vector<std::uint8_t> prefix, bool accepted, std::uint8_t rejection_source = 0,
                         bool legacy = false) {
    std::vector<std::uint8_t> code{byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0};
    code.insert(code.end(), prefix.begin(), prefix.end());
    const auto await_pc = abc::CodeOffset{static_cast<std::uint32_t>(code.size())};
    const auto spill_pc = abc::CodeOffset{await_pc.value + 2};
    constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
    code.insert(code.end(), {
        byte(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0,
        byte(Op::kMOV_V8_V8), 5, 4,
        byte(Op::kSUSPENDGENERATOR_V8), 0,
        byte(Op::kMOV_V8_V8), 5, 4,
        byte(Op::kLDA_V8), 0, byte(Op::kRESUMEGENERATOR), byte(Op::kSTA_V8), 1,
        byte(Op::kLDA_V8), 0, byte(Op::kGETRESUMEMODE), byte(Op::kSTA_V8), 2,
        byte(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
        byte(Op::kEQ_IMM8_V8), 0, 2, byte(Op::kJEQZ_IMM8), 6,
        byte(Op::kLDA_V8), 1, static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8),
        byte(Op::kLDA_V8), 1, byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN)});
    if (legacy) {
      // v9 compares resume mode then negates the Boolean before JNEZ.
      const auto branch = code.end() - 11;
      *branch = byte(Op::kJNEZ_IMM8);
      code.insert(branch, byte(Op::kISFALSE));
    }
    if (rejection_source) {
      // Normal completion is adjacent to a jump to an out-of-line reject
      // block. Only a proven equal copy may disappear before the throw.
      code.resize(code.size() - 10);
      code.insert(code.end(), {4, byte(Op::kJMP_IMM8), 7,
          byte(Op::kLDA_V8), 1, byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN),
          byte(Op::kMOV_V8_V8), 5, rejection_source, byte(Op::kLDA_V8), 1,
          static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
    }
    const auto handler = static_cast<std::uint32_t>(code.size());
    code.insert(code.end(), {byte(Op::kSTA_V8), 2, byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
    auto body = test::Body(code);
    body.tries = Body().tries;
    body.tries[0].length = handler - body.tries[0].offset.value;
    body.handlers = Body().handlers;
    body.handlers[0].offset = {handler};
    std::vector<abc::CodeOffset> origins;
    std::vector<AwaitSite> awaits;
    const auto result = ProveAsyncCompletion(body, layout, &origins,
        &awaits, legacy ? abc::ProfileId::kDynamic9 : abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
    if (accepted) {
      test::Check(std::holds_alternative<abc::MethodBody>(result));
      test::Check(awaits.size() == 1 && awaits.front().origin.await == await_pc);
      test::Check(std::find(origins.begin(), origins.end(), spill_pc) == origins.end());
    } else {
      const auto* failure = std::get_if<AsyncCompletionFailure>(&result);
      test::Check(failure && failure->async.check == AsyncCompletionCheck::kAwaitRegion &&
          failure->async.location.pc == await_pc);
    }
  };
  proof({byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kLDA_V8), 4}, true, 0, true);
  proof({byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kLDA_V8), 4}, false, 6, true);
  // Accumulator loads leave the register identity intact.
  proof({byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kLDA_V8), 4}, true);
  proof({byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kLDA_V8), 4}, true, 4);
  proof({byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kLDA_V8), 4}, false, 6);
  // Incoming branch arms need only agree on equality of the slots.
  const auto branch = [&](std::uint8_t right_source) {
    return std::vector<std::uint8_t>{byte(Op::kLDA_V8), 6, byte(Op::kJEQZ_IMM8), 7,
      byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kJMP_IMM8), 5,
      byte(Op::kMOV_V8_V8), 5, right_source, byte(Op::kLDA_V8), 4};
  };
  proof(branch(4), true);
  proof(branch(6), false);
  // A second prelude copy overwrites a former member of an equality class.
  proof({byte(Op::kLDUNDEFINED), byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kMOV_V8_V8), 4, 6}, false);
  for (const auto count : {200U, 201U, 400U, 800U}) {
    std::vector<std::uint8_t> copies;
    for (unsigned i = 0; i < count; ++i)
      copies.insert(copies.end(), {byte(Op::kMOV_V8_V8), 5, 4});
    copies.insert(copies.end(), {byte(Op::kLDA_V8), 4});
    proof(std::move(copies), true);
  }
}

void BackwardAwaitContinuation() {
  using Op = abc::Opcode;
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(6, 2, {}));
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  for (const auto distance : {122U, 123U, 127U, 128U}) {
    std::vector<std::uint8_t> code{byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0};
    const auto pc = [&] { return static_cast<std::uint32_t>(code.size()); };
    const auto header = pc();
    code.insert(code.end(), {byte(Op::kLDA_V8), 6});
    const auto exit = pc();
    code.insert(code.end(), {byte(Op::kJEQZ_IMM32), 0, 0, 0, 0});
    const std::vector<std::uint8_t> await{
      byte(Op::kLDA_V8), 7,
      byte(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, byte(Op::kSUSPENDGENERATOR_V8), 0,
      byte(Op::kLDA_V8), 0, byte(Op::kRESUMEGENERATOR), byte(Op::kSTA_V8), 1,
      byte(Op::kLDA_V8), 0, byte(Op::kGETRESUMEMODE), byte(Op::kSTA_V8), 2,
      byte(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
      byte(Op::kEQ_IMM8_V8), 0, 2};
    code.resize(header + distance - await.size(), byte(Op::kNOP));
    code.insert(code.end(), await.begin(), await.end());
    const auto branch = pc();
    code.insert(code.end(), {byte(Op::kJEQZ_IMM8), static_cast<std::uint8_t>(header - branch),
        byte(Op::kLDA_V8), 1, static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
    const auto exit_delta = pc() - exit;
    for (unsigned i = 0; i < sizeof(exit_delta); ++i)
      code[exit + 1 + i] = static_cast<std::uint8_t>(exit_delta >> (8 * i));
    code.insert(code.end(), {byte(Op::kLDUNDEFINED), byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN)});
    const auto handler = pc();
    code.insert(code.end(), {byte(Op::kSTA_V8), 2, byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
    auto body = test::Body(code);
    body.tries.emplace_back(abc::TryRegion{{header}, handler - header, 0, 1});
    body.handlers.emplace_back(abc::CatchHandler{{}, {handler}, pc() - handler});
    std::vector<AwaitSite> awaits;
    std::vector<abc::CodeOffset> origins;
    const auto normalized = ProveAsyncCompletion(body, layout,
        &origins, &awaits, profile, ResourceFailureScope::kExcluded);
    test::Check(std::holds_alternative<abc::MethodBody>(normalized) && awaits.size() == 1);
    const auto& sites = std::get<abc::MethodBody>(normalized).instructions;
    const auto relay = std::ranges::lower_bound(origins, awaits.front().origin.continuation);
    test::Check(relay != origins.end() && *relay == awaits.front().origin.continuation);
    const auto& bridge = sites[relay - origins.begin()];
    test::Check(bridge.branch_target.has_value());
    const auto target = std::ranges::lower_bound(sites, *bridge.branch_target, {}, &abc::BodyInstruction::offset);
    test::Check(target != sites.end() && target->offset == bridge.branch_target &&
                origins[target - sites.begin()] == abc::CodeOffset{header});
    test::Check(bridge.decoded.opcode == (distance == 122 ? Op::kJMP_IMM8 : Op::kJMP_IMM32));
  }
}

enum class RejectionRoute {
  kPrivate, kBackward, kSharedWithNormal, kLocalCatch, kWrongValue, kLoop,
  kDifferentCatch, kLiveAccumulator,
};
enum class AwaitDispatch { kEqualFalse, kEqualTrue, kNotEqualFalse, kNotEqualTrue };
void DetachedAwaitRejections(std::size_t count, std::size_t forwarders, RejectionRoute route,
                             AwaitDispatch dispatch = AwaitDispatch::kEqualFalse) {
  using Op = abc::Opcode;
  const auto op = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto kProfile = abc::ProfileId::kDynamic1206;
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(6, 1, {}));
  std::vector<std::uint8_t> code{op(Op::kASYNCFUNCTIONENTER), op(Op::kSTA_V8), 0,
                                op(Op::kLDUNDEFINED)};
  const auto pc = [&] { return static_cast<std::uint32_t>(code.size()); };
  const auto jump = [&](Op opcode) {
    const auto from = pc();
    code.insert(code.end(), {op(opcode), 0, 0, 0, 0});
    return from;
  };
  const auto patch = [&](std::uint32_t from, std::uint32_t to) {
    const auto delta = to - from;  // Encoded two's complement displacement.
    for (unsigned byte = 0; byte < sizeof(delta); ++byte)
      code[from + 1 + byte] = static_cast<std::uint8_t>(delta >> (8 * byte));
  };
  std::vector<abc::CodeOffset> sites;
  std::vector<abc::CodeOffset> normal_destinations;
  std::vector<std::uint32_t> branches;
  std::optional<std::uint32_t> normal_jump;
  const bool negated = dispatch == AwaitDispatch::kNotEqualFalse || dispatch == AwaitDispatch::kNotEqualTrue;
  const bool on_true = dispatch == AwaitDispatch::kEqualTrue || dispatch == AwaitDispatch::kNotEqualTrue;
  const bool reject_taken = negated != on_true;
  for (std::size_t i = 0; i < count; ++i) {
    sites.push_back({pc()});
    code.insert(code.end(), {
        op(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, op(Op::kSUSPENDGENERATOR_V8), 0,
        op(Op::kLDA_V8), 0, op(Op::kRESUMEGENERATOR), op(Op::kSTA_V8), 1,
        op(Op::kLDA_V8), 0, op(Op::kGETRESUMEMODE), op(Op::kSTA_V8), 2,
        op(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
        op(negated ? Op::kNOTEQ_IMM8_V8 : Op::kEQ_IMM8_V8), 0, 2});
    const auto condition = jump(on_true ? Op::kJNEZ_IMM32 : Op::kJEQZ_IMM32);
    branches.push_back(reject_taken ? condition : jump(Op::kJMP_IMM32));
    normal_destinations.push_back({pc()});
    if (!reject_taken) patch(condition, pc());
    if (route == RejectionRoute::kLiveAccumulator)
      code.insert(code.end(), {op(Op::kSTA_V8), 4});
    code.insert(code.end(), {op(Op::kLDA_V8),
        static_cast<std::uint8_t>(route == RejectionRoute::kLiveAccumulator ? 4 : 1)});
  }
  if (route == RejectionRoute::kSharedWithNormal) normal_jump = jump(Op::kJMP_IMM32);
  code.insert(code.end(), {op(Op::kASYNCFUNCTIONRESOLVE_V8), 0, op(Op::kRETURN)});
  const auto inner_handler = pc();
  if (route == RejectionRoute::kDifferentCatch)
    code.insert(code.end(), {op(Op::kLDUNDEFINED), op(Op::kASYNCFUNCTIONRESOLVE_V8), 0,
                             op(Op::kRETURN)});
  const auto forwarding = pc();
  std::vector<std::uint32_t> hops;
  for (std::size_t i = 0; i < forwarders; ++i) hops.push_back(jump(Op::kJMP_IMM32));
  const auto load = pc();
  code.insert(code.end(), {op(Op::kLDA_V8),
                          static_cast<std::uint8_t>(route == RejectionRoute::kWrongValue ? 3 : 1)});
  const auto thrown = pc();
  code.insert(code.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  const auto local_handler = pc();
  if (route == RejectionRoute::kLocalCatch)
    code.insert(code.end(), {op(Op::kSTA_V8), 5, op(Op::kLDA_V8), 5,
                             op(Op::kASYNCFUNCTIONRESOLVE_V8), 0, op(Op::kRETURN)});
  const auto handler = pc();
  code.insert(code.end(), {op(Op::kSTA_V8), 2, op(Op::kASYNCFUNCTIONREJECT_V8), 0, op(Op::kRETURN)});
  const auto entry = route == RejectionRoute::kBackward ? hops.back() : forwarding;
  for (const auto from : branches) patch(from, entry);
  for (std::size_t i = 0; i < hops.size(); ++i) {
    auto next = route == RejectionRoute::kLoop ? forwarding : load;
    if (route == RejectionRoute::kBackward) {
      if (i) next = hops[i - 1];
    } else if (i + 1 < hops.size()) {
      next = hops[i + 1];
    }
    patch(hops[i], next);
  }
  if (normal_jump) patch(*normal_jump, forwarding);
  auto body = test::Body(code);
  auto completion = Body();
  body.tries = completion.tries;
  body.handlers = completion.handlers;
  body.tries.front().length = handler - body.tries.front().offset.value;
  body.handlers.front().offset = {handler};
  if (route == RejectionRoute::kDifferentCatch) {
    // Moving the original rejection would bypass a handler that swallows it.
    body.tries.front().first_handler = 1;
    body.tries.insert(body.tries.begin(), {{load}, handler - load, 0, 1});
    body.handlers.insert(body.handlers.begin(),
                         abc::CatchHandler{{}, {inner_handler}, forwarding - inner_handler});
  }
  if (route == RejectionRoute::kLocalCatch) {
    body.tries.front().first_handler = 1;
    body.tries.insert(body.tries.begin(),
                      {sites.front(), local_handler - sites.front().value, 0, 1});
    body.handlers.insert(body.handlers.begin(),
                         abc::CatchHandler{{}, {local_handler}, handler - local_handler});
  }
  const auto edits = FindAwaitBranchLayout(body, kProfile, layout.registers);
  const bool wrong_path = route == RejectionRoute::kWrongValue ||
      route == RejectionRoute::kLoop || route == RejectionRoute::kDifferentCatch;
  test::Check(edits.edits.size() == (wrong_path ? 0 : count));
  std::vector<AwaitSite> awaits;
  std::vector<abc::CodeOffset> origins;
  const auto normalized = ProveAsyncCompletion(body, layout,
      &origins, &awaits, kProfile, ResourceFailureScope::kExcluded);
  if (wrong_path) {
    const auto* failure = std::get_if<AsyncCompletionFailure>(&normalized);
    test::Check(failure && failure->async.check == AsyncCompletionCheck::kAwaitRegion &&
                failure->async.location.pc == sites.front());
    return;
  }
  test::Check(std::holds_alternative<abc::MethodBody>(normalized));
  const auto& result = std::get<abc::MethodBody>(normalized);
  test::Check(awaits.size() == count && std::ranges::is_sorted(origins));
  const auto& instructions = result.instructions;
  if (route == RejectionRoute::kLocalCatch) {
    const auto dispatched = BuildExceptionDispatch(result, kProfile);
    const auto* selected = std::get_if<ExceptionDispatch>(&dispatched);
    test::Check(selected && result.handlers.size() == 1);
    const auto target = selected->Find(awaits.front().pc);
    test::Check(target && target->handler_pc == result.handlers.front().offset);
    const auto entry = std::ranges::lower_bound(
        instructions, target->handler_pc, {}, &abc::BodyInstruction::offset);
    test::Check(entry != instructions.end() && entry->offset == target->handler_pc);
    test::Check(origins[entry - instructions.begin()] == abc::CodeOffset{local_handler});
  }
  for (std::size_t i = 0; i < count; ++i) {
    test::Check(awaits[i].origin.await == sites[i]);
    test::Check(awaits[i].origin.reject == abc::CodeOffset{thrown});
    const auto continuation = awaits[i].origin.continuation;
    const auto relay = std::ranges::lower_bound(origins, continuation);
    test::Check(relay != origins.end() && *relay == continuation);
    auto normal = static_cast<std::size_t>(relay - origins.begin());
    if (route == RejectionRoute::kLiveAccumulator) {
      test::Check(edits.edits[i].fulfilled_comparison == negated);
      test::Check(instructions[normal++].decoded.opcode == (negated ? Op::kLDTRUE : Op::kLDFALSE));
      if (!instructions[normal].branch_target) {
        test::Check(instructions[normal].decoded.opcode == Op::kSTA_V8 &&
                    origins[normal] == normal_destinations[i]);
        continue;
      }
    }
    const auto target = instructions[normal].branch_target;
    test::Check(target.has_value());
    const auto destination = std::ranges::lower_bound(
        instructions, *target, {}, &abc::BodyInstruction::offset);
    test::Check(destination != instructions.end() && destination->offset == target &&
                origins[destination - instructions.begin()] == normal_destinations[i]);
  }
  const bool shared = route == RejectionRoute::kSharedWithNormal;
  test::Check(std::ranges::binary_search(origins, abc::CodeOffset{thrown}) == shared);
  for (const auto hop : hops)
    test::Check(std::ranges::binary_search(origins, abc::CodeOffset{hop}) == shared);
}

enum class AsyncCopyPath { kJoin, kLoop, kMixedValue, kThrowBeforeCopy };
void AsyncCopyPaths(AsyncCopyPath path) {
  using Op = abc::Opcode;
  const auto op = [](Op code) { return static_cast<std::uint8_t>(code); };
  std::vector<std::uint8_t> code{op(Op::kASYNCFUNCTIONENTER), op(Op::kSTA_V8), 0};
  const auto protected_begin = static_cast<std::uint32_t>(code.size());
  const auto call = [&] {
    code.insert(code.end(), {op(Op::kLDA_V8), 5, op(Op::kCALLARG0_IMM8), 0});
  };
  const auto copy = [&] {
    code.insert(code.end(), {op(Op::kLDA_V8), 0, op(Op::kSTA_V8), 1});
  };
  if (path == AsyncCopyPath::kThrowBeforeCopy) call();
  const auto loop = code.size();
  code.insert(code.end(), {op(Op::kLDA_V8), 4, op(Op::kJEQZ_IMM8), 0});
  const auto left = code.size() - 2;
  copy();
  code.insert(code.end(), {op(Op::kJMP_IMM8), 0});
  const auto jump = code.size() - 2;
  code[left + 1] = static_cast<std::uint8_t>(code.size() - left);
  if (path == AsyncCopyPath::kMixedValue)
    code.insert(code.end(), {op(Op::kLDNULL), op(Op::kSTA_V8), 1});
  else
    copy();
  code[jump + 1] = static_cast<std::uint8_t>(code.size() - jump);
  if (path == AsyncCopyPath::kLoop) {
    code.insert(code.end(), {op(Op::kLDA_V8), 4, op(Op::kJEQZ_IMM8), 0});
    code.back() = static_cast<std::uint8_t>(loop - (code.size() - 2));
  }
  call();
  code.insert(code.end(), {op(Op::kASYNCFUNCTIONRESOLVE_V8), 1, op(Op::kRETURN)});
  const auto handler = static_cast<std::uint32_t>(code.size());
  code.insert(code.end(), {op(Op::kSTA_V8), 3, op(Op::kLDA_V8), 3,
                           op(Op::kASYNCFUNCTIONREJECT_V8), 1, op(Op::kRETURN)});
  auto body = test::Body(code);
  body.tries.emplace_back(abc::TryRegion{{protected_begin}, handler - protected_begin, 0, 1});
  body.handlers.emplace_back(abc::CatchHandler{{}, {handler},
      static_cast<std::uint32_t>(code.size() - handler)});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(6, 1, {}));
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto proof = ProveAsyncStateCopies(body, profile, frame, 0, {0});
  const bool accepted = path == AsyncCopyPath::kJoin || path == AsyncCopyPath::kLoop;
  test::Check(proof.has_value() == accepted);
  const auto normalized = ProveAsyncCompletion(body, frame,
      nullptr, nullptr, profile, ResourceFailureScope::kExcluded);
  test::Check(std::holds_alternative<abc::MethodBody>(normalized) == accepted);
  if (proof) {
    test::Check(proof->state == abc::RegisterId{0});
    for (std::size_t i = 0; i < body.instructions.size(); ++i) {
      const auto& site = body.instructions[i].decoded;
      if (site.opcode == Op::kASYNCFUNCTIONREJECT_V8 || site.opcode == Op::kASYNCFUNCTIONRESOLVE_V8)
        test::Check(proof->operands[i] == 1);
      if (site.opcode == Op::kSTA_V8 && site.operands[0].raw_bits == 1)
        test::Check(proof->removed[i] == 1);
    }
  }
}

void AsyncDeadRangePivot(bool readsAlias) {
  using Op = abc::Opcode;
  const auto op = [](Op code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kOriginal = 0, kAlias = 1, kOtherAlias = 2, kCaught = 3;
  const std::uint8_t window = readsAlias ? 2 : 1;
  const std::vector<std::uint8_t> code{
      op(Op::kASYNCFUNCTIONENTER), op(Op::kSTA_V8), kOriginal,
      op(Op::kMOV_V8_V8), kAlias, kOriginal, op(Op::kMOV_V8_V8), kOtherAlias, kOriginal,
      op(Op::kJMP_IMM8), 7,
      op(Op::kLDUNDEFINED), op(Op::kCALLRANGE_IMM8_IMM8_V8), 0, window, kOriginal,
      op(Op::kLDUNDEFINED), op(Op::kASYNCFUNCTIONRESOLVE_V8), kOriginal, op(Op::kRETURN),
      op(Op::kSTA_V8), kCaught, op(Op::kLDA_V8), kCaught,
      op(Op::kASYNCFUNCTIONREJECT_V8), kOriginal, op(Op::kRETURN)};
  auto body = test::Body(code);
  const auto begin = body.instructions[2].offset;
  const auto handler = body.instructions[10].offset;
  body.tries.emplace_back(abc::TryRegion{begin, handler.value - begin.value, 0, 1});
  body.handlers.emplace_back(abc::CatchHandler{{}, handler,
      static_cast<std::uint32_t>(code.size()) - handler.value});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 0, {}));
  const auto proof = ProveAsyncStateCopies(body, abc::ProfileId::kDynamic1206, frame, 0, {kOriginal});
  test::Check(proof && proof->state == abc::RegisterId{readsAlias ? kOtherAlias : kAlias});
  test::Check(proof->unreachable[6] && !proof->removed[6]);
}

enum class PendingCopy { kRegister, kAccumulator, kOtherOnException };
void PendingValueTransport(PendingCopy variant, unsigned count) {
  using Op = abc::Opcode;
  const auto op = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr std::uint8_t kPending = 0, kSpill = 1, kResult = 2, kCallback = 3;
  std::vector<std::uint8_t> code{op(Op::kLDA_V8), kCallback, op(Op::kSTA_V8), kPending};
  const auto pc = [&] { return abc::CodeOffset{static_cast<std::uint32_t>(code.size())}; };
  const auto first = pc();
  for (unsigned i = 0; i < count; ++i)
    code.insert(code.end(), {op(Op::kMOV_V8_V8), kSpill, kPending});
  const auto reuse = pc();
  code.insert(code.end(), {op(Op::kLDTRUE), op(Op::kSTA_V8), kPending, op(Op::kLDA_V8), kCallback});
  const auto call = pc();
  code.insert(code.end(), {op(Op::kCALLARG0_IMM8), 0});
  const auto call_end = pc();
  code.insert(code.end(), {op(Op::kMOV_V8_V8), kResult, kSpill});
  const auto jump = pc();
  code.insert(code.end(), {op(Op::kJMP_IMM8), 0});
  const auto caught = pc();
  if (variant == PendingCopy::kRegister) {
    code.insert(code.end(), {op(Op::kMOV_V8_V8), kResult, kSpill});
  } else {
    code.insert(code.end(), {op(Op::kLDA_V8), variant == PendingCopy::kAccumulator ? kSpill : kPending,
                            op(Op::kSTA_V8), kResult});
  }
  const auto consumer = pc();
  code[jump.value + 1] = static_cast<std::uint8_t>(consumer.value - jump.value);
  code.insert(code.end(), {op(Op::kLDA_V8), kResult, op(Op::kRETURN)});
  auto body = test::Body(code);
  body.tries = {{call, call_end.value - call.value, 0, 1}};
  body.handlers = {{{}, caught, consumer.value - caught.value}};
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 1, {}));
  const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, layout.registers, {}));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, layout.registers));
  const auto index = [&](abc::CodeOffset offset) {
    return static_cast<std::size_t>(std::ranges::lower_bound(body.instructions, offset, {},
        &abc::BodyInstruction::offset) - body.instructions.begin());
  };
  const RegisterValueTransport route{1, index(first), index(consumer), index(consumer), {kResult}};
  const auto proof = ProveRegisterValueTransport(body, layout, flow, ssa, std::span{&route, 1});
  const CompletionEdge edge{{static_cast<std::uint32_t>(2 * (index(first) - 1) + 1)}, 0};
  const std::array carriers{ScalarSlot{abc::RegisterId{kPending}}};
  const RegisterTransportRead read{{static_cast<std::uint32_t>(2 * index(consumer))}, abc::RegisterId{kResult}};
  // Cutting just after the call exposes both the success and catch edges.
  // Extending the same query through the catch leaves only the final return.
  std::vector<CompletionExit> exits;
  const auto cut = ProveRegisterValueTransport(body, layout, flow, ssa, edge, carriers,
      index(first), index(call_end), {}, &exits);
  test::Check(cut.empty() && exits.size() == 2);
  for (const auto& exit : exits) {
    const auto arc = std::get<CompletionEdge>(exit);
    const auto& source = flow.nodes[arc.source.value];
    const auto& successor = source.successors[arc.successor];
    test::Check(source.instruction.value == index(call));
    const auto destination = successor.kind == ExceptionArcKind::kException ? caught : call_end;
    test::Check(flow.nodes[successor.target.value].instruction.value == index(destination));
  }
  const auto isolated = ProveRegisterValueTransport(body, layout, flow, ssa, edge, carriers,
      index(first), body.instructions.size(), std::span{&read, 1}, &exits);
  test::Check(exits.size() == 1);
  const auto& terminal = flow.nodes[std::get<CompletionCallerExit>(exits.front()).source.value];
  test::Check(terminal.phase == ExceptionPhase::kCommit &&
      terminal.instruction.value + 1 == body.instructions.size());
  test::Check(isolated.front().has_value() == (variant != PendingCopy::kOtherOnException));
  if (variant == PendingCopy::kOtherOnException) {
    test::Check(std::get<RegisterTransportFailure>(proof).pc == consumer);
    return;
  }
  const auto& copies = std::get<std::vector<std::uint8_t>>(proof);
  test::Check(std::count(copies.begin(), copies.end(), 1) ==
      count + (variant == PendingCopy::kAccumulator ? 3 : 2));
  test::Check(copies[index(caught)] && !copies[index(reuse) + 1] && !copies[index(call)]);
}

void PendingValueAtConditionalEntry() {
  using Op = abc::Opcode;
  const auto op = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr std::uint8_t kPending = 0, kResult = 1, kFlag = 2;
  std::vector<std::uint8_t> code{op(Op::kLDA_V8), kFlag, op(Op::kJEQZ_IMM8), 0,
      op(Op::kLDTRUE), op(Op::kSTA_V8), kPending};
  const auto jump = code.size();
  code.insert(code.end(), {op(Op::kJMP_IMM8), 0});
  const auto alternative = code.size();
  code[3] = static_cast<std::uint8_t>(alternative - 2);
  code.insert(code.end(), {op(Op::kLDFALSE), op(Op::kSTA_V8), kPending});
  const auto join = code.size();
  code[jump + 1] = static_cast<std::uint8_t>(join - jump);
  code.insert(code.end(), {op(Op::kMOV_V8_V8), kResult, kPending});
  const auto consumer = code.size();
  code.insert(code.end(), {op(Op::kLDA_V8), kResult, op(Op::kRETURN)});
  const auto body = test::Body(code);
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 1, {}));
  const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, abc::ProfileId::kDynamic1206, layout.registers, {}));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, layout.registers));
  const auto index = [&](std::size_t pc) {
    return std::ranges::lower_bound(body.instructions, abc::CodeOffset{static_cast<std::uint32_t>(pc)},
        {}, &abc::BodyInstruction::offset) - body.instructions.begin();
  };
  const auto at = index(join);
  const RegisterTransportRead read{{static_cast<std::uint32_t>(2 * index(consumer))}, abc::RegisterId{kResult}};
  const CompletionEdge incoming{{static_cast<std::uint32_t>(2 * index(jump) + 1)}, 0};
  const std::array carriers{ScalarSlot{abc::RegisterId{kPending}}};
  const auto selected = ProveRegisterValueTransport(body, layout, flow, ssa, incoming, carriers,
      at, body.instructions.size(), std::span{&read, 1});
  test::Check(selected.front().has_value());
  const RegisterValueTransport unconditioned{static_cast<std::size_t>(index(jump) - 1),
      static_cast<std::size_t>(at), static_cast<std::size_t>(index(consumer)),
      static_cast<std::size_t>(index(consumer)), {kResult}};
  const auto merged = ProveRegisterValueTransport(body, layout, flow, ssa, std::span{&unconditioned, 1});
  test::Check(std::holds_alternative<RegisterTransportFailure>(merged));
}

void PendingValueAfterRepeatedEntry() {
  using Op = abc::Opcode;
  const auto op = [](Op code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kPending = 0, kFlag = 1;
  std::vector<std::uint8_t> code{op(Op::kLDTRUE), op(Op::kSTA_V8), kPending};
  const auto entry = code.size();
  code.insert(code.end(), {op(Op::kJMP_IMM8), 0});
  const auto replace = code.size();
  code.insert(code.end(), {op(Op::kLDFALSE), op(Op::kSTA_V8), kPending, op(Op::kJMP_IMM8), 0});
  code.back() = static_cast<std::uint8_t>(entry - (code.size() - 2));
  const auto join = code.size();
  code[entry + 1] = static_cast<std::uint8_t>(join - entry);
  code.insert(code.end(), {op(Op::kLDA_V8), kFlag, op(Op::kJEQZ_IMM8), 0});
  code.back() = static_cast<std::uint8_t>(replace - (code.size() - 2));
  const auto use = code.size();
  code.insert(code.end(), {op(Op::kLDA_V8), kPending, op(Op::kRETURN)});
  const auto body = test::Body(code);
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 1, {}));
  const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, abc::ProfileId::kDynamic1206, layout.registers, {}));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, layout.registers));
  const auto index = [&](std::size_t pc) {
    return std::ranges::lower_bound(body.instructions, abc::CodeOffset{static_cast<std::uint32_t>(pc)},
        {}, &abc::BodyInstruction::offset) - body.instructions.begin();
  };
  const CompletionEdge incoming{{static_cast<std::uint32_t>(2 * index(entry) + 1)}, 0};
  const RegisterTransportRead read{{static_cast<std::uint32_t>(2 * index(use))}, abc::RegisterId{kPending}};
  const std::array carriers{ScalarSlot{abc::RegisterId{kPending}}};
  const auto result = ProveRegisterValueTransport(body, layout, flow, ssa, incoming, carriers,
      index(entry), body.instructions.size(), std::span{&read, 1});
  test::Check(!result.front());
}
void UnreachableAsyncCopies(std::size_t count, bool throwing, bool settlement = false) {
  using Op = abc::Opcode;
  const auto byte = [](Op code) { return static_cast<std::uint8_t>(code); };
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(8, 1, {}));
  std::vector<std::uint8_t> code{byte(Op::kASYNCFUNCTIONENTER), byte(Op::kSTA_V8), 0};
  const auto pc = [&] { return static_cast<std::uint32_t>(code.size()); };
  const auto begin = pc();
  code.insert(code.end(), {byte(Op::kLDA_V8), 5});
  if (throwing) code.insert(code.end(), {byte(Op::kCALLARG0_IMM8), 0});
  const auto leave = pc();
  code.insert(code.end(), {byte(Op::kJMP_IMM16), 0, 0});
  const auto local_catch = pc();
  code.insert(code.end(), {byte(Op::kSTA_V8), 3});
  const auto copy_pc = pc();
  for (std::size_t i = 0; i < count; ++i)
    code.insert(code.end(), {byte(Op::kMOV_V8_V8), 4, 0});
  const auto observe = pc();
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  if (settlement)
    code.insert(code.end(), {byte(Op::kLDUNDEFINED), byte(Op::kASYNCFUNCTIONRESOLVE_V8), 3, byte(Op::kRETURN)});
  else code.insert(code.end(), {byte(Op::kLDA_V8), 4,
      static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  const auto exit = pc();
  code[leave + 1] = static_cast<std::uint8_t>(exit - leave);
  code[leave + 2] = static_cast<std::uint8_t>((exit - leave) >> 8);
  code.insert(code.end(), {byte(Op::kLDUNDEFINED), byte(Op::kASYNCFUNCTIONRESOLVE_V8), 0, byte(Op::kRETURN)});
  const auto outer_catch = pc();
  code.insert(code.end(), {byte(Op::kSTA_V8), 3, byte(Op::kASYNCFUNCTIONREJECT_V8), 0, byte(Op::kRETURN)});
  auto body = test::Body(code);
  body.tries = {{{begin}, leave - begin, 0, 1}, {{begin}, outer_catch - begin, 1, 1}};
  body.handlers = {{{}, {local_catch}, exit - local_catch}, {{}, {outer_catch}, pc() - outer_catch}};
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  std::vector<abc::CodeOffset> origins;
  const auto result = ProveAsyncCompletion(body, frame,
      &origins, nullptr, profile, ResourceFailureScope::kExcluded);
  if (settlement) {
    if (throwing) {
      test::Check(std::holds_alternative<AsyncCompletionFailure>(result));
    } else {
      const auto& projected = std::get<abc::MethodBody>(result);
      test::Check(projected.handlers.empty() && projected.tries.empty());
      test::Check(!std::ranges::binary_search(origins, abc::CodeOffset{observe}));
      test::Check(std::ranges::binary_search(origins, abc::CodeOffset{exit}));
    }
    return;
  }
  if (throwing) {
    // The catch would throw the VM's promise as a user value. Its reachable
    // observation stays rejected even when the register copy can be rebased.
    const auto* error = std::get_if<AsyncCompletionFailure>(&result);
    test::Check(error && error->async.check == AsyncCompletionCheck::kPromiseUse &&
        error->async.location.pc == abc::CodeOffset{observe});
  } else {
    test::Check(std::holds_alternative<abc::MethodBody>(result));
    const auto removed = std::ranges::lower_bound(origins, abc::CodeOffset{copy_pc});
    test::Check(removed != origins.end() && *removed == abc::CodeOffset{observe});
    test::Check(std::ranges::binary_search(origins, abc::CodeOffset{local_catch}));
  }
}
void AwaitInDormantCatch(bool backward, bool throwing, bool transport) {
  using Op = abc::Opcode;
  const auto op = [](Op value) { return static_cast<std::uint8_t>(value); };
  std::vector<std::uint8_t> code{op(Op::kASYNCFUNCTIONENTER), op(Op::kSTA_V8), 0};
  const auto pc = [&] { return static_cast<std::uint32_t>(code.size()); };
  const auto jump = [&] {
    const auto at = pc();
    code.insert(code.end(), {op(Op::kJMP_IMM16), 0, 0});
    return at;
  };
  const auto patch = [&](std::uint32_t at, std::uint32_t target) {
    const auto delta = static_cast<std::uint16_t>(target - at);
    code[at + 1] = static_cast<std::uint8_t>(delta);
    code[at + 2] = static_cast<std::uint8_t>(delta >> 8);
  };
  const auto first = pc();
  if (transport) code.insert(code.end(), {op(Op::kMOV_V8_V8), 5, 0});
  const auto to_try = backward ? std::optional{jump()} : std::nullopt;
  const auto bridge = backward ? std::optional{jump()} : std::nullopt;
  const auto begin = pc();
  if (to_try) patch(*to_try, begin);
  code.insert(code.end(), {op(Op::kLDA_V8), 6});
  if (throwing) code.insert(code.end(), {op(Op::kCALLARG0_IMM8), 0});
  const auto leave = jump();
  const auto caught = pc();
  code.insert(code.end(), {op(Op::kSTA_V8), 3, op(Op::kLDA_V8), 3});
  const auto waiting = pc();
  // On a live edge this move changes the receiver used after resume. It
  // cannot be erased as a redundant spill just to match the await layout.
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  const auto raise = [&] {
    code.insert(code.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  };
  code.insert(code.end(), {op(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, op(Op::kMOV_V8_V8), 4, 3,
      op(Op::kSUSPENDGENERATOR_V8), 0, op(Op::kLDA_V8), 0, op(Op::kRESUMEGENERATOR),
      op(Op::kSTA_V8), 1, op(Op::kLDA_V8), 0, op(Op::kGETRESUMEMODE), op(Op::kSTA_V8), 2,
      op(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
      op(Op::kEQ_IMM8_V8), 0, 2, op(Op::kJEQZ_IMM8), 6, op(Op::kLDA_V8), 1});
  raise();
  code.insert(code.end(), {op(Op::kLDA_V8), 4, op(Op::kCALLARG0_IMM8), 0});
  const auto handler_exit = jump();
  const auto nested_catch = pc();
  code.insert(code.end(), {op(Op::kSTA_V8), 3, op(Op::kLDA_V8), 3});
  raise();
  const auto joined = pc();
  patch(leave, bridge.value_or(joined));
  if (bridge) patch(*bridge, joined);
  patch(handler_exit, joined);
  code.insert(code.end(), {op(Op::kLDTRUE), op(Op::kASYNCFUNCTIONRESOLVE_V8), 0, op(Op::kRETURN)});
  const auto outer = pc();
  code.insert(code.end(), {op(Op::kSTA_V8), 3, op(Op::kASYNCFUNCTIONREJECT_V8), 0, op(Op::kRETURN)});
  auto body = test::Body(code);
  body.tries = {{{waiting}, handler_exit - waiting, 0, 1}, {{begin}, leave - begin, 1, 1},
      {{first}, outer - first, 2, 1}};
  body.handlers = {{{}, {nested_catch}, joined - nested_catch}, {{}, {caught}, nested_catch - caught},
      {{}, {outer}, pc() - outer}};
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(7, 1, {}));
  std::vector<abc::CodeOffset> origins;
  std::vector<AwaitSite> awaits;
  const auto result = ProveAsyncCompletion(body, frame,
      &origins, &awaits, abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
  if (throwing) {
    const auto* error = std::get_if<AsyncCompletionFailure>(&result);
    test::Check(error && error->async.check == AsyncCompletionCheck::kAwaitRegion &&
        error->async.location.pc == abc::CodeOffset{waiting});
    return;
  }
  const auto& projected = std::get<abc::MethodBody>(result);
  test::Check(projected.tries.empty() && projected.handlers.empty() && awaits.empty());
  test::Check(std::ranges::none_of(origins, [&](auto pc) { return pc.value >= caught && pc.value < joined; }));
  test::Check(std::ranges::binary_search(origins, abc::CodeOffset{joined}));
}
void RegisterCopiesAtCatch() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  // A user call may throw a different value than its incoming accumulator.
  // The handler inherits v4/v5 from Before, but receives a new accumulator.
  for (const std::uint8_t destination : {4, 6}) {
    auto body = test::Body({byte(Op::kMOV_V8_V8), 5, 4,
        byte(Op::kMOV_V8_V8), destination, 6,
        byte(Op::kLDA_V8), 5, byte(Op::kCALLARG0_IMM8), 0, byte(Op::kRETURN),
        byte(Op::kMOV_V8_V8), 5, 4, byte(Op::kSTA_V8), 5, byte(Op::kRETURNUNDEFINED)});
    const auto handler = body.instructions[5].offset;
    abc::TryRegion region;
    region.offset = body.instructions[3].offset;
    region.length = body.instructions[4].offset.value - region.offset.value;
    region.handler_count = 1;
    abc::CatchHandler catch_block;
    catch_block.offset = handler;
    catch_block.length = body.instructions.back().offset.value + body.instructions.back().decoded.size - handler.value;
    body.tries = {region}; body.handlers = {catch_block};
    const std::array<std::uint8_t, 8> selected{0, 0, 0, 0, 0, 1, 1, 0};
    const auto facts = ProveRedundantRegisterCopies(body, abc::ProfileId::kDynamic1206,
        8, selected);
    test::Check(facts.size() == selected.size());
    test::Check(facts[5] == (destination == 6) && !facts[6]);
    NormalFlow normal;
    const auto capture = BuildCaptureFlow(body, abc::ProfileId::kDynamic1206, 8,
        nullptr, nullptr, PrivateNameUse::kRejectUnproved, &normal);
    const auto& phases = std::get<ExceptionFlow>(capture);
    test::Check(ProveRedundantRegisterCopies(normal, phases, 8, selected) == facts);
  }
}

void AwaitModeAcrossRawGeneratorEffects() {
  using enum abc::Opcode;
  const auto byte = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  constexpr auto kThrow = static_cast<std::uint16_t>(kTHROW_PREF_NONE);
  const auto mode = static_cast<std::uint8_t>(CoroutineResumeMode::kThrow);
  const auto state = static_cast<std::uint8_t>(GeneratorState::kExecuting);
  for (const bool valid : {true, false}) {
    const auto body = test::Body({
        byte(kLDAI_IMM32), static_cast<std::uint8_t>(valid ? mode : 0), 0, 0, 0,
        byte(kSTA_V8), 5, byte(kCREATEASYNCGENERATOROBJ_V8), 6,
        byte(kSTA_V8), 0, byte(kLDA_V8), 0, byte(kSETGENERATORSTATE_IMM8), state,
        byte(kLDUNDEFINED), byte(kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0,
        byte(kSUSPENDGENERATOR_V8), 0, byte(kLDA_V8), 0,
        byte(kRESUMEGENERATOR), byte(kSTA_V8), 1,
        byte(kLDA_V8), 0, byte(kGETRESUMEMODE), byte(kSTA_V8), 2,
        byte(kLDA_V8), 5, byte(kEQ_IMM8_V8), 0, 2, byte(kJEQZ_IMM8), 6,
        byte(kLDA_V8), 1, static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8),
        byte(kLDA_V8), 1, byte(kRETURN)});
    const auto result = FindAwaitRegions(body, abc::ProfileId::kDynamic1206, 7);
    if (valid) {
      const auto& awaits = std::get<std::vector<AwaitRegion>>(result);
      test::Check(awaits.size() == 1 && awaits.front().await == body.instructions[7].offset);
    } else {
      const auto& failure = std::get<AwaitRegionFailure>(result);
      test::Check(failure.kind == AwaitRegionError::kUnsupportedShape &&
          failure.pc == body.instructions[7].offset);
    }
  }
}
void BareAsyncGeneratorReturnTransport() {
  using enum abc::Opcode;
  enum class Variant {
    kCopies, kSplit, kRelocated, kWrongState, kWrongPayload, kWrongDone, kWrongResult, kObservable, kSkipUpdate
  };
  struct Case { Variant variant; unsigned copies; };
  constexpr std::uint8_t kState = 0, kPayload = 1, kPayloadCopy = 2, kDone = 3, kDoneCopy = 4,
      kResult = 5, kResultCopy = 6, kException = 7, kFunction = 8, kInput = 9;
  const auto op = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  const auto completed = static_cast<std::uint8_t>(GeneratorState::kCompleted);
  const auto layout = std::get<abc::FrameLayout>(abc::BuildFrameLayout(kFunction, 2, {.function_slot = true}));
  for (const auto [variant, copies] : {Case{Variant::kCopies, 1}, Case{Variant::kSplit, 1}, Case{Variant::kRelocated, 1},
      Case{Variant::kCopies, 200}, Case{Variant::kCopies, 201}, Case{Variant::kCopies, 402},
      Case{Variant::kWrongState, 1}, Case{Variant::kWrongPayload, 1}, Case{Variant::kWrongDone, 1},
      Case{Variant::kWrongResult, 1},
      Case{Variant::kObservable, 1}, Case{Variant::kSkipUpdate, 1}}) {
    std::vector<std::uint8_t> bytes{op(kCREATEASYNCGENERATOROBJ_V8), kFunction, op(kSTA_V8), kState};
    const auto protected_begin = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(kLDUNDEFINED), op(kSUSPENDGENERATOR_V8), kState,
        op(kLDA_V8), kState, op(kRESUMEGENERATOR), op(kLDA_V8), kState, op(kGETRESUMEMODE),
        op(kLDA_V8), kInput, op(kJEQZ_IMM16), 0, 0});
    const auto guard = bytes.size() - 3;
    const auto entry = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(variant == Variant::kWrongPayload ? kLDTRUE : kLDUNDEFINED), op(kSTA_V8), kPayload});
    for (unsigned i = 0; i < copies; ++i)
      bytes.insert(bytes.end(), {op(kMOV_V8_V8), kPayloadCopy, kPayload, op(kMOV_V8_V8), kPayload, kPayloadCopy});
    if (variant == Variant::kSplit)
      bytes.insert(bytes.end(), {op(kLDA_V8), kInput, op(kJEQZ_IMM8), 5,
          op(kMOV_V8_V8), kPayloadCopy, kPayload});
    if (variant == Variant::kRelocated)
      bytes.insert(bytes.end(), {op(kJMP_IMM8), 7, op(kMOV_V8_V8), kPayloadCopy, kPayload,
          op(kJMP_IMM8), 4, op(kJMP_IMM8), static_cast<std::uint8_t>(-5)});
    bytes.insert(bytes.end(), {op(variant == Variant::kWrongDone ? kLDFALSE : kLDTRUE),
        op(kSTA_V8), kDone, op(kMOV_V8_V8), kDoneCopy, kDone});
    if (variant == Variant::kSkipUpdate)
      bytes.insert(bytes.end(), {op(kLDA_V8), kInput, op(kJEQZ_IMM8), 6});
    bytes.insert(bytes.end(), {op(kLDA_V8), kState, op(kSETGENERATORSTATE_IMM8), completed});
    if (variant == Variant::kObservable) bytes.push_back(op(kDEBUGGER));
    bytes.insert(bytes.end(), {op(kASYNCGENERATORRESOLVE_V8_V8_V8),
        variant == Variant::kWrongState ? kPayloadCopy : kState, kPayloadCopy, kDoneCopy,
        op(kSTA_V8), kResult, op(kMOV_V8_V8), kResultCopy, kResult,
        op(kLDA_V8), variant == Variant::kWrongResult ? kDoneCopy : kResultCopy, op(kRETURN)});
    const auto fallthrough = bytes.size() - guard;
    bytes[guard + 1] = static_cast<std::uint8_t>(fallthrough);
    bytes[guard + 2] = static_cast<std::uint8_t>(fallthrough >> 8);
    bytes.insert(bytes.end(), {op(kLDUNDEFINED), op(kSTA_V8), kPayload, op(kLDTRUE), op(kSTA_V8), kDone,
        op(kLDA_V8), kState, op(kSETGENERATORSTATE_IMM8), completed,
        op(kASYNCGENERATORRESOLVE_V8_V8_V8), kState, kPayload, kDone, op(kRETURN)});
    const auto handler = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(kSTA_V8), kException, op(kLDA_V8), kState,
        op(kSETGENERATORSTATE_IMM8), completed, op(kLDA_V8), kException,
        op(kASYNCGENERATORREJECT_V8), kState, op(kRETURN)});
    auto body = test::Body(bytes);
    body.tries = {{{protected_begin}, handler - protected_begin, 0, 1}};
    body.handlers = {{{}, {handler}, static_cast<std::uint32_t>(bytes.size()) - handler}};
    const auto result = NormalizeGenerator(body, layout, abc::ProfileId::kDynamic1206,
        ResourceFailureScope::kExcluded, nullptr, GeneratorExecution::kAsynchronous);
    if (variant == Variant::kCopies || variant == Variant::kSplit || variant == Variant::kRelocated) {
      const auto* normalized = std::get_if<GeneratorBody>(&result);
      if (const auto* failure = std::get_if<GeneratorCompletionFailure>(&result))
        std::cerr << "terminal transport variant " << static_cast<unsigned>(variant)
                  << " copies " << copies << " check " << static_cast<unsigned>(failure->cause)
                  << " pc " << failure->pc.value_or(abc::CodeOffset{}).value << '\n';
      test::Check(normalized != nullptr);
      const auto at = std::ranges::find(normalized->source_pcs, abc::CodeOffset{entry});
      test::Check(at != normalized->source_pcs.end());
      test::Check(normalized->body.instructions[at - normalized->source_pcs.begin()].decoded.opcode == kRETURNUNDEFINED);
    } else {
      test::Check(std::holds_alternative<GeneratorCompletionFailure>(result));
    }
  }
}
void AsyncYieldCopiesAfterThrow() {
  using enum abc::Opcode;
  const auto op = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  const auto profile = abc::ProfileId::kDynamic1206;
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(8, 0, {}));
  const auto throwing = static_cast<std::uint8_t>(CoroutineResumeMode::kThrow);
  const auto returning = static_cast<std::uint8_t>(CoroutineResumeMode::kReturn);
  const auto completed = static_cast<std::uint8_t>(GeneratorState::kCompleted);
  const auto prefixed_throw = static_cast<std::uint16_t>(kTHROW_PREF_NONE);
  for (const bool skip_copies : {false, true}) {
    std::vector<std::uint8_t> bytes{op(kLDA_V8), 7, op(kJEQZ_IMM16), 0, 0, op(kLDUNDEFINED)};
    const auto first_await = bytes.size();
    const auto wait = [&](std::uint8_t result, std::uint8_t mode) {
      bytes.insert(bytes.end(), {op(kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0,
          op(kSUSPENDGENERATOR_V8), 0, op(kLDA_V8), 0, op(kRESUMEGENERATOR), op(kSTA_V8), result,
          op(kLDA_V8), 0, op(kGETRESUMEMODE), op(kSTA_V8), mode,
          op(kLDAI_IMM32), throwing, 0, 0, 0, op(kEQ_IMM8_V8), 0, mode,
          op(kJEQZ_IMM8), 6, op(kLDA_V8), result, static_cast<std::uint8_t>(prefixed_throw),
          static_cast<std::uint8_t>(prefixed_throw >> 8), op(kLDA_V8), result});
    };
    wait(5, 4);
    bytes.insert(bytes.end(), {op(kSTA_V8), 1, op(kLDA_V8), 0,
        op(kSETGENERATORSTATE_IMM8), static_cast<std::uint8_t>(GeneratorState::kSuspendedYield),
        op(kLDFALSE), op(kSTA_V8), 4, op(kASYNCGENERATORRESOLVE_V8_V8_V8), 0, 1, 4,
        op(kLDA_V8), 0, op(kRESUMEGENERATOR), op(kSTA_V8), 3, op(kLDA_V8), 0,
        op(kGETRESUMEMODE), op(kSTA_V8), 2, op(kLDAI_IMM32), returning, 0, 0, 0,
        op(kEQ_IMM8_V8), 0, 2, op(kJEQZ_IMM8), 0});
    const auto not_return = bytes.size() - 2;
    bytes.insert(bytes.end(), {op(kLDA_V8), 3});
    wait(3, 2);
    bytes.insert(bytes.end(), {op(kSTA_V8), 4, op(kLDTRUE), op(kSTA_V8), 5, op(kLDA_V8), 0,
        op(kSETGENERATORSTATE_IMM8), completed, op(kASYNCGENERATORRESOLVE_V8_V8_V8), 0, 4, 5, op(kRETURN)});
    bytes[not_return + 1] = static_cast<std::uint8_t>(bytes.size() - not_return);
    bytes.insert(bytes.end(), {op(kLDAI_IMM32), throwing, 0, 0, 0, op(kEQ_IMM8_V8), 0, 2, op(kJEQZ_IMM8), 0});
    const auto not_throw = bytes.size() - 2;
    bytes.insert(bytes.end(), {op(kLDA_V8), 3,
        static_cast<std::uint8_t>(prefixed_throw), static_cast<std::uint8_t>(prefixed_throw >> 8)});
    const auto copy = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(kMOV_V8_V8), 6, 6});
    const auto continuation = skip_copies ? bytes.size() : copy;
    bytes.insert(bytes.end(), {op(kLDA_V8), 6, op(kRETURN)});
    constexpr std::size_t external_branch = 2;
    const auto external_delta = copy - external_branch;
    bytes[external_branch + 1] = static_cast<std::uint8_t>(external_delta);
    bytes[external_branch + 2] = static_cast<std::uint8_t>(external_delta >> 8);
    bytes[not_throw + 1] = static_cast<std::uint8_t>(continuation - not_throw);
    const auto body = test::Body(bytes);
    const auto regions = FindAwaitRegions(body, profile, frame.registers);
    const auto* awaits = std::get_if<std::vector<AwaitRegion>>(&regions);
    test::Check(awaits && awaits->size() == 2);
    const auto begin = std::ranges::lower_bound(body.instructions, abc::CodeOffset{static_cast<std::uint32_t>(first_await)},
        {}, &abc::BodyInstruction::offset) - body.instructions.begin();
    const std::array redundant{abc::CodeOffset{copy}};
    const auto read = ReadAsyncGeneratorYield(body, begin, {0}, frame, (*awaits)[0], (*awaits)[1], redundant);
    const auto* yielded = std::get_if<AsyncGeneratorYield>(&read);
    test::Check(yielded && body.instructions[yielded->end].offset == abc::CodeOffset{copy});
    test::Check(yielded->origin.continuation.value == continuation && yielded->next_transfer.has_value() == skip_copies);
  }
}
void AsyncYieldCatchPaths() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  constexpr auto registers = 8u;
  const abc::RegisterId recycled{3}, mode{4};
  const abc::CodeOffset suspension{1}, next{3}, caught{4}, sibling{15};
  const abc::CodeOffset implicit_exit{18}, completion{19};
  YieldRegion origin{};
  origin.create = suspension;
  origin.reject = suspension;
  origin.continuation = next;
  origin.result = recycled;
  origin.resume_mode = mode;
  origin.execution = YieldExecution::kAsynchronous;
  origin.awaited_rejections = YieldAwaitRejections{suspension, suspension};
  origin.private_registers = AsyncYieldRegisters{recycled, mode, recycled, mode, recycled,
      mode, recycled, mode, recycled, mode};
  const std::array certificates{YieldSite{suspension, {}, origin}};
  for (const bool observes_old : {false, true}) {
    auto body = test::Body({byte(Op::kLDUNDEFINED), static_cast<std::uint8_t>(kThrow),
        static_cast<std::uint8_t>(kThrow >> 8), byte(Op::kRETURNUNDEFINED),
        byte(Op::kSTA_V8), 6, byte(Op::kLDTRUE), byte(Op::kJEQZ_IMM8), 8,
        byte(Op::kLDUNDEFINED), byte(Op::kSTA_V8), 3, byte(Op::kLDA_V8), 3, byte(Op::kRETURN),
        byte(Op::kLDA_V8), static_cast<std::uint8_t>(observes_old ? recycled.value : 5u),
        byte(Op::kRETURN), byte(Op::kRETURNUNDEFINED), byte(Op::kRETURNUNDEFINED)});
    body.tries = {{{1}, 2, 0, 1}};
    body.handlers = {{{}, caught, implicit_exit.value - caught.value}};
    test::Check(body.instructions[5].branch_target == sibling);
    const auto fast = std::get<AwaitCatchFailure>(ProveYieldCatchInputs(body, certificates, profile,
        registers, completion, implicit_exit));
    test::Check(fast.observation && fast.observation->handler == caught &&
        fast.observation->slot == recycled && fast.observation->prefix == CatchInputPrefix::kUnprovedPaths);
    ExceptionDispatch dispatch;
    const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, registers, nullptr, &dispatch));
    std::vector<std::uint8_t> retained(body.instructions.size(), 1), interior(body.instructions.size());
    OriginalYieldCatchGraph graph{flow, dispatch, retained, interior};
    const auto prove = [&] {
      return ProveYieldCatchInputsWithOriginalGraph(body, certificates, profile, registers, completion,
          graph, implicit_exit);
    };
    const auto result = prove();
    if (observes_old) {
      test::Check(std::get<AwaitCatchFailure>(result).observation == fast.observation);
    } else {
      test::Check(std::holds_alternative<AwaitCatchProof>(result));
      // Erasing a store cannot kill the old slot. Erasing its sole
      // subsequent read too leaves the handler independent of that slot.
      std::vector<std::uint8_t> transport(body.instructions.size());
      graph.return_transport = transport;
      transport[7] = kPendingCopy;
      test::Check(std::get<AwaitCatchFailure>(prove()).observation == fast.observation);
      transport[8] = kPendingCopy;
      test::Check(std::holds_alternative<AwaitCatchProof>(prove()));
      graph.return_transport = {};
      // A protocol or omitted store does not execute on every native path.
      const auto store = std::ranges::lower_bound(body.instructions, abc::CodeOffset{10}, {},
          &abc::BodyInstruction::offset) - body.instructions.begin();
      retained[store] = 0;
      test::Check(std::get<AwaitCatchFailure>(prove()).observation == fast.observation);
    }
  }
}

void AwaitCatchCleanupCommit() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  constexpr unsigned registers = 8;
  for (const std::uint8_t slot : {3, 4}) {
    for (const bool bypass : {false, true}) {
      std::vector<std::uint8_t> code{byte(Op::kLDUNDEFINED),
          byte(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, byte(Op::kSUSPENDGENERATOR_V8), 0,
          byte(Op::kLDA_V8), 0, byte(Op::kRESUMEGENERATOR), byte(Op::kSTA_V8), 3,
          byte(Op::kLDA_V8), 0, byte(Op::kGETRESUMEMODE), byte(Op::kSTA_V8), 4,
          byte(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
          byte(Op::kEQ_IMM8_V8), 0, 4, byte(Op::kJEQZ_IMM8), 6, byte(Op::kLDA_V8), 3,
          static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8),
          byte(Op::kNOP), byte(Op::kRETURNUNDEFINED)};
      const abc::CodeOffset caught{static_cast<std::uint32_t>(code.size())};
      // A handler branch may bypass a retained write inside a sealed cleanup.
      code.insert(code.end(), {byte(Op::kSTA_V8), 6, byte(Op::kLDTRUE),
          byte(Op::kJEQZ_IMM8), static_cast<std::uint8_t>(bypass ? 5 : 8),
          byte(Op::kLDUNDEFINED), byte(Op::kSTA_V8), slot, byte(Op::kLDA_V8), slot,
          byte(Op::kRETURN), byte(Op::kRETURNUNDEFINED)});
      const abc::CodeOffset settlement{static_cast<std::uint32_t>(code.size())};
      const abc::CodeOffset completion{settlement.value + 1};
      code.insert(code.end(), {byte(Op::kRETURNUNDEFINED), byte(Op::kRETURNUNDEFINED)});
      auto body = test::Body(code);
      body.tries = {{{1}, caught.value - 1, 0, 1}};
      body.handlers = {{{}, caught, settlement.value - caught.value}};
      const auto awaits = std::get<std::vector<AwaitRegion>>(FindAwaitRegions(body, profile, registers));
      test::Check(awaits.size() == 1);
      ExceptionDispatch dispatch;
      const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, registers, nullptr, &dispatch));
      const auto store = std::ranges::lower_bound(body.instructions, abc::CodeOffset{caught.value + 6}, {},
          &abc::BodyInstruction::offset) - body.instructions.begin();
      std::vector<std::uint8_t> retained(body.instructions.size(), 1), interior(body.instructions.size()),
          covered(body.instructions.size());
      interior[store] = 1;
      const auto prove = [&] {
        return ProveAwaitCatchInputsWithOriginalGraph(body, awaits, profile, registers, completion,
            {flow, dispatch, retained, interior, {}, covered}, settlement);
      };
      test::Check(std::holds_alternative<AwaitCatchFailure>(prove()));
      covered[store] = 1;
      test::Check(std::holds_alternative<AwaitCatchProof>(prove()) == !bypass);
    }
  }
}

void YieldCatchAwaitCommits() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto kThrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  constexpr unsigned registers = 8;
  const abc::CodeOffset yield{1}, next{3}, caught{4};
  YieldRegion origin{};
  origin.create = origin.reject = yield;
  origin.continuation = next;
  origin.execution = YieldExecution::kAsynchronous;
  origin.result = {1};
  origin.resume_mode = {2};
  origin.awaited_rejections = YieldAwaitRejections{yield, yield};
  const abc::RegisterId result{3}, mode{4};
  origin.private_registers = AsyncYieldRegisters{result, mode, result, mode, origin.result,
      origin.resume_mode, result, mode, result, mode};
  const std::array certificates{YieldSite{yield, {}, origin}};
  for (const std::uint8_t slot : {3, 4}) {
    for (const bool reads_after_rejection : {false, true}) {
      std::vector<std::uint8_t> code{byte(Op::kLDUNDEFINED), static_cast<std::uint8_t>(kThrow),
          static_cast<std::uint8_t>(kThrow >> 8), byte(Op::kRETURNUNDEFINED),
          byte(Op::kSTA_V8), 6, byte(Op::kLDTRUE), byte(Op::kJEQZ_IMM8), 0, byte(Op::kLDUNDEFINED)};
      const auto from = static_cast<std::uint32_t>(code.size());
      code.insert(code.end(), {
          byte(Op::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0, byte(Op::kSUSPENDGENERATOR_V8), 0,
          byte(Op::kLDA_V8), 0, byte(Op::kRESUMEGENERATOR), byte(Op::kSTA_V8), 3,
          byte(Op::kLDA_V8), 0, byte(Op::kGETRESUMEMODE), byte(Op::kSTA_V8), 4,
          byte(Op::kLDAI_IMM32), static_cast<std::uint8_t>(CoroutineResumeMode::kThrow), 0, 0, 0,
          byte(Op::kEQ_IMM8_V8), 0, 4, byte(Op::kJEQZ_IMM8), 6, byte(Op::kLDA_V8), 3,
          static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8),
          byte(Op::kNOP), byte(Op::kLDA_V8), slot, byte(Op::kRETURN)});
      // The sibling branch exits; only fulfillment reaches the slot read.
      code[8] = static_cast<std::uint8_t>(code.size() - 7);
      code.push_back(byte(Op::kRETURNUNDEFINED));
      const auto later_catch = static_cast<std::uint32_t>(code.size());
      if (reads_after_rejection)
        code.insert(code.end(), {byte(Op::kLDA_V8), slot, byte(Op::kRETURN)});
      else
        code.push_back(byte(Op::kRETURNUNDEFINED));
      const abc::CodeOffset settlement{static_cast<std::uint32_t>(code.size())};
      const abc::CodeOffset completion{settlement.value + 1};
      code.insert(code.end(), {byte(Op::kRETURNUNDEFINED), byte(Op::kRETURNUNDEFINED)});
      auto body = test::Body(code);
      body.tries = {{yield, 2, 0, 1}, {{from}, later_catch - from, 1, 1}};
      body.handlers = {{{}, caught, later_catch - caught.value},
          {{}, {later_catch}, settlement.value - later_catch}};
      const auto awaits = std::get<std::vector<AwaitRegion>>(
          FindAwaitRegions(body, profile, registers));
      test::Check(awaits.size() == 1);
      ExceptionDispatch dispatch;
      const auto flow = std::get<ExceptionFlow>(BuildCaptureFlow(body, profile, registers, nullptr, &dispatch));
      std::vector<std::uint8_t> retained(body.instructions.size(), 1), interior(body.instructions.size());
      const auto& await = awaits.front();
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {
        const auto pc = body.instructions[i].offset;
        interior[i] = pc > await.await && pc < await.continuation;
        if (interior[i]) retained[i] = pc == await.result_store || pc == await.mode_store;
      }
      const auto prove = [&](std::span<const AwaitRegion> proofs) {
        return ProveYieldCatchInputsWithOriginalGraph(body, certificates, profile, registers, completion,
            {flow, dispatch, retained, interior}, settlement, proofs);
      };
      test::Check(std::holds_alternative<AwaitCatchFailure>(prove({})));
      const auto proved = prove(awaits);
      test::Check(std::holds_alternative<AwaitCatchProof>(proved) == !reads_after_rejection);
      if (reads_after_rejection) {
        const auto& failure = std::get<AwaitCatchFailure>(proved);
        test::Check(failure.observation && failure.observation->slot.value == slot);
      }
    }
  }
}

void RoundTrip(AsyncCompletionFailure error) {
  const auto route=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{PhasedFileFailure{error}}});
  test::Check(route.async==error.async && route.pc==error.async.location.pc && route.method==error.async.location.method);
  test::Check(route.failure_class==(error.kind==FunctionEmitError::kResourceLimit?RouteFailureClass::kMemoryLimit:RouteFailureClass::kUnproved));
  test::Check(route.causes.entries[0].domain==FailureDomain<FunctionEmitError>());
  test::Check(route.causes.entries[1].domain==FailureDomain<AsyncCompletionCheck>());
  MethodRouteReceipt receipt;receipt.identity.file_size=4096;receipt.identity.file_hash.bytes[0]=1;
  receipt.identity.abc_version={12,0,6,0};receipt.identity.profile=abc::ProfileId::kDynamic1206;
  receipt.method={77};receipt.record={111};receipt.route=SourceRoute::kValueTree;
  receipt.stage=SourceStage::kValuesVerified;receipt.work_revision=0;receipt.coverage=Coverage::kUnsupported;receipt.failure=route;
  const auto serialized=SerializeRouteReceipt(receipt);
  test::Check(std::holds_alternative<std::string>(serialized));
  const auto parsed=ParseRouteReceipt(std::get<std::string>(serialized));
  test::Check(std::holds_alternative<MethodRouteReceipt>(parsed));
  test::Check(std::get<MethodRouteReceipt>(parsed).failure->async==route.async);
  nlohmann::json routed,recorded;tools::DescribeRecordFailure(RouteRefusal{route},routed);
  RecordProgramFailure entry{RecordProgramError::kFunction,route.pc};entry.async=route.async;entry.causes=route.causes;
  entry.method=route.method;entry.working_pc=route.working_pc;tools::DescribeRecordFailure(entry,recorded);
  test::Check(recorded["source_async"]==routed["source_failure"]["async"]);
  test::Check(recorded["source_causes"]==routed["source_failure"]["causes"]);
}
}
int main() {
  SeparateResumeTransfer();
  ExplicitResumeDispatch();
  AwaitCatchCleanupCommit();
  RejectionBoundary();
  DirectRejection();
  DelegateCoverage();
  YieldCatchAwaitCommits();
  ShortThrowCompletions();
  LoopTailCompletions();
  EmptyTryBoundaries();
  ResolveSpillCopies();
  AwaitSpillCopies();
  BackwardAwaitContinuation();
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) UnreachableAsyncCopies(count, false);
  UnreachableAsyncCopies(1, true);
  UnreachableAsyncCopies(1, false, true);
  UnreachableAsyncCopies(1, true, true);
  AwaitInDormantCatch(false, false, true);
  AwaitInDormantCatch(true, false, true);
  AwaitInDormantCatch(true, false, false);
  AwaitInDormantCatch(false, true, true);
  DetachedAwaitRejections(1, 0, RejectionRoute::kPrivate);
  DetachedAwaitRejections(3, 2, RejectionRoute::kBackward);
  DetachedAwaitRejections(3, 2, RejectionRoute::kSharedWithNormal);
  DetachedAwaitRejections(3, 2, RejectionRoute::kLocalCatch);
  for (const auto count : {3U, 200U, 201U, 400U, 800U})
    DetachedAwaitRejections(count, count, RejectionRoute::kPrivate);
  for (const auto route : {RejectionRoute::kWrongValue, RejectionRoute::kLoop,
                           RejectionRoute::kDifferentCatch, RejectionRoute::kLiveAccumulator})
    DetachedAwaitRejections(1, 2, route);
  for (const auto dispatch : {AwaitDispatch::kEqualTrue, AwaitDispatch::kNotEqualFalse,
                              AwaitDispatch::kNotEqualTrue}) {
    DetachedAwaitRejections(3, 2, RejectionRoute::kBackward, dispatch);
    DetachedAwaitRejections(2, 0, RejectionRoute::kSharedWithNormal, dispatch);
    DetachedAwaitRejections(1, 1, RejectionRoute::kLocalCatch, dispatch);
    for (const auto route : {RejectionRoute::kWrongValue, RejectionRoute::kDifferentCatch,
                             RejectionRoute::kLiveAccumulator})
      DetachedAwaitRejections(1, 2, route, dispatch);
  }
  for (const auto count : {200U, 201U, 402U})
    DetachedAwaitRejections(count, count, RejectionRoute::kPrivate, AwaitDispatch::kNotEqualFalse);
  RegisterCopiesAtCatch();
  AwaitModeAcrossRawGeneratorEffects();
  BareAsyncGeneratorReturnTransport();
  AsyncYieldCopiesAfterThrow();
  AsyncYieldCatchPaths();
  for (const auto path : {AsyncCopyPath::kJoin, AsyncCopyPath::kLoop, AsyncCopyPath::kMixedValue,
                         AsyncCopyPath::kThrowBeforeCopy})
    AsyncCopyPaths(path);
  AsyncDeadRangePivot(false);
  AsyncDeadRangePivot(true);
  PendingValueTransport(PendingCopy::kRegister, 1);
  PendingValueTransport(PendingCopy::kOtherOnException, 1);
  PendingValueAtConditionalEntry();
  PendingValueAfterRepeatedEntry();
  for (const auto count : {1U, 200U, 201U, 402U})
    PendingValueTransport(PendingCopy::kAccumulator, count);
  // A real refused relocation must retain its semantic leaf through the file,
  // family and CLI envelopes; resource leaves keep the file-level convention.
  const auto relocation_body = Body();
  const std::array<abc::CodeOffset, 1> incomplete_origins{{{0}}};
  const std::array<AwaitSite, 1> relocation_awaits{};
  const auto relocation = RebaseProtocols({relocation_body, relocation_body, {},
      incomplete_origins, {}, relocation_awaits, {}, abc::ProfileId::kDynamic1206});
  test::Check(std::holds_alternative<ProtocolRebaseError>(relocation));
  const auto relocation_error = std::get<ProtocolRebaseError>(relocation);
  test::Check(relocation_error == ProtocolRebaseError::kInput);
  const auto relocation_route = FamilyRouteFailure(FamilyPrepareFailure{
      FamilyFileFailure{PhasedFileFailure{relocation_error}}});
  nlohmann::json relocation_json;
  tools::DescribeRecordFailure(RouteRefusal{relocation_route}, relocation_json);
  const auto& relocation_cause = relocation_json["source_failure"]["causes"][0];
  test::Check(relocation_cause["domain"] == "abcd::source::ProtocolRebaseError");
  test::Check(relocation_cause["value"] == static_cast<unsigned>(relocation_error));
  static_assert(sizeof(AsyncCompletionEvidence) <= 256); // query storage is separately owned
  static_assert(static_cast<unsigned>(FunctionEmitError::kKind)==1);
  static_assert(static_cast<unsigned>(FunctionEmitError::kResourceLimit)==6);
  test::Check(std::holds_alternative<abc::MethodBody>(Run(Body())));
  {
    const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
    const auto module = [&](const abc::MethodBody& input) {
      return ProveAsyncCompletion(input, frame, nullptr, nullptr, abc::ProfileId::kDynamic1206,
          ResourceFailureScope::kExcluded, AsyncEntry::kModule);
    };
    const auto binding = WithPrelude({op(abc::Opcode::kGETMODULENAMESPACE_IMM8), 0,
        op(abc::Opcode::kSTA_V8), 2});
    test::Check(std::holds_alternative<abc::MethodBody>(module(binding)));
    test::Check(std::get<AsyncCompletionFailure>(Run(binding)).async.check == AsyncCompletionCheck::kPreludeEffects);
    bool approximate = false;
    const auto language_module = [&](const abc::MethodBody& input) {
      return ProveAsyncCompletion(input, frame, nullptr, nullptr, abc::ProfileId::kDynamic1206,
          ResourceFailureScope::kExcluded, AsyncEntry::kModule, &approximate);
    };
    for (const auto& publication : {
        WithPrelude({op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTMODULEVAR_IMM8), 0}),
        WithPrelude({op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTA_V8), 2,
            op(abc::Opcode::kLDA_V8), 2, op(abc::Opcode::kWIDE_STMODULEVAR_PREF_IMM16),
            static_cast<std::uint8_t>(static_cast<unsigned>(abc::Opcode::kWIDE_STMODULEVAR_PREF_IMM16) >> 8), 0, 1})}) {
      test::Check(std::get<AsyncCompletionFailure>(module(publication)).async.check ==
          AsyncCompletionCheck::kPreludeEffects);
      test::Check(std::holds_alternative<abc::MethodBody>(language_module(publication)) && approximate);
    }
    const auto external = WithPrelude({op(abc::Opcode::kLDEXTERNALMODULEVAR_IMM8), 0});
    test::Check(std::get<AsyncCompletionFailure>(language_module(external)).async.check ==
        AsyncCompletionCheck::kPreludeEffects && !approximate);
    test::Check(std::get<AsyncCompletionFailure>(module(external)).async.check == AsyncCompletionCheck::kPreludeEffects);
    const auto body = WithPrelude({op(abc::Opcode::kLDAI_IMM32), 7, 0, 0, 0,
        op(abc::Opcode::kSTA_V8), 2, op(abc::Opcode::kNEWLEXENV_IMM8), 1,
        op(abc::Opcode::kLDA_V8), 2, op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
    std::vector<abc::CodeOffset> origins;
    const auto prove = [&](const abc::MethodBody& candidate, ResourceFailureScope resources) {
      return ProveAsyncCompletion(candidate, frame, &origins, nullptr,
          abc::ProfileId::kDynamic1206, resources);
    };
    approximate = false;
    const auto recover = [&](const abc::MethodBody& candidate) {
      return ProveAsyncCompletion(candidate, frame, &origins, nullptr,
          abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded,
          AsyncEntry::kFunction, &approximate);
    };
    test::Check(std::get<AsyncCompletionFailure>(prove(external, ResourceFailureScope::kExcluded))
                    .async.check == AsyncCompletionCheck::kPreludeEffects);
    test::Check(std::holds_alternative<abc::MethodBody>(recover(external)) && approximate);
    auto covered = external;
    auto& region = covered.tries.front();
    region.length += region.offset.value;
    region.offset = {0};
    test::Check(std::get<AsyncCompletionFailure>(recover(covered)).async.check ==
                AsyncCompletionCheck::kPreludeEffects && !approximate);
    test::Check(std::holds_alternative<abc::MethodBody>(recover(external)) && approximate);
    test::Check(std::holds_alternative<abc::MethodBody>(recover(body)) && !approximate);
    const auto accepted = prove(body, ResourceFailureScope::kExcluded);
    const auto* normalized = std::get_if<abc::MethodBody>(&accepted);
    test::Check(normalized && origins.size() == normalized->instructions.size());
    for (std::size_t i = 0; i < 5; ++i) {
      test::Check(origins[i] == body.instructions[i].offset);
      test::Check(normalized->instructions[i].decoded.opcode == body.instructions[i].decoded.opcode);
    }
    const auto observable = std::get<AsyncCompletionFailure>(prove(body, ResourceFailureScope::kObservable));
    test::Check(observable.async.check == AsyncCompletionCheck::kPreludeEffects &&
        observable.async.location.pc == body.instructions[2].offset);
    auto touches_promise = body;
    touches_promise.instructions[1].decoded.operands[0].raw_bits = 0;
    const auto reserved = std::get<AsyncCompletionFailure>(prove(touches_promise, ResourceFailureScope::kExcluded));
    test::Check(reserved.async.check == AsyncCompletionCheck::kPromisePreludeUse &&
        reserved.async.location.pc == body.instructions[3].offset);
    touches_promise.instructions[3].decoded.operands[0].raw_bits = 0;
    test::Check(std::holds_alternative<abc::MethodBody>(prove(touches_promise, ResourceFailureScope::kExcluded)));
    const auto copied = WithPrelude({op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTA_V8), 0,
        op(abc::Opcode::kMOV_V8_V8), 2, 0, op(abc::Opcode::kLDA_V8), 2});
    test::Check(std::holds_alternative<abc::MethodBody>(prove(copied, ResourceFailureScope::kExcluded)));
    const auto early = WithPrelude({op(abc::Opcode::kMOV_V8_V8), 0, 0});
    test::Check(std::get<AsyncCompletionFailure>(prove(early, ResourceFailureScope::kExcluded)).async.check ==
        AsyncCompletionCheck::kPromisePreludeUse);
  }
  auto input=Body();input.tries.clear();
  test::Check(std::get<AsyncCompletionFailure>(Run(input)).async.check==AsyncCompletionCheck::kInput);
  input=Body();input.instructions[0].decoded.opcode=abc::Opcode::kASYNCFUNCTIONREJECT_V8;
  const auto zero=std::get<AsyncCompletionFailure>(Run(input));
  test::Check(zero.async.check==AsyncCompletionCheck::kPreludeEffects && zero.async.location.pc==abc::CodeOffset{0});
  test::Check(!zero.async.location.working_pc);RoundTrip(zero);
  input=Body();input.instructions[4].decoded.opcode=abc::Opcode::kNOP;
  test::Check(std::get<AsyncCompletionFailure>(Run(input)).async.check==AsyncCompletionCheck::kResolveReturn);
  // A wrong nonzero extent still refuses; es2abc's code_size 0 (start only,
  // which is all the interpreter uses) is accepted for the trailing catch.
  input=Body();input.handlers.back().length=1;
  test::Check(std::get<AsyncCompletionFailure>(Run(input)).async.check==AsyncCompletionCheck::kCompletionCatch);
  input=Body();input.handlers.back().length=0;
  test::Check(std::holds_alternative<abc::MethodBody>(Run(input)));
  // Actual lower-stage failures distinguish missing locations from real PC0.
  const auto raw_await = test::Body({static_cast<std::uint8_t>(abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0});
  const auto shape = std::get<AwaitRegionFailure>(FindAwaitRegions(raw_await, abc::ProfileId::kDynamic1206, 4));
  test::Check(shape.kind == AwaitRegionError::kUnsupportedShape && shape.pc == abc::CodeOffset{0});
  // A valid transfer with no suspension sequence must reach region validation.
  // A bad state register must follow the ordinary body failure path instead.
  for (bool legacy : {false, true}) {
    auto candidate = Body();

    constexpr auto old = static_cast<std::uint16_t>(
        abc::Opcode::kDEPRECATED_ASYNCFUNCTIONAWAITUNCAUGHT_PREF_V8_V8);
    const auto old_await = test::Body({static_cast<std::uint8_t>(old),
                                       static_cast<std::uint8_t>(old >> 8), 0, 1});
    const auto& transfer = (legacy ? old_await : raw_await).instructions.front();
    const auto extra = transfer.decoded.size;
    for (std::size_t i = 3; i < candidate.instructions.size(); ++i)
      candidate.instructions[i].offset.value += extra;
    candidate.tries.front().length += extra;
    candidate.handlers.front().offset.value += extra;
    // Preserve LDUNDEFINED as the accumulator input to the await.
    auto& site = *candidate.instructions.insert(candidate.instructions.begin() + 3, transfer);
    site.offset = {4};
    std::vector<AwaitSite> sites;
    const auto prove = [&] {
      return ProveAsyncCompletion(candidate, frame, nullptr, &sites,
          abc::ProfileId::kDynamic1206, ResourceFailureScope::kExcluded);
    };
    const auto failure = std::get<AsyncCompletionFailure>(prove());
    test::Check(failure.async.check == AsyncCompletionCheck::kAwaitRegion &&
                failure.async.location.pc == site.offset && sites.empty());
    site.decoded.operands[0].raw_bits = frame.registers;
    const auto invalid = std::get<AsyncCompletionFailure>(prove());
    const auto without_sites = std::get<AsyncCompletionFailure>(Run(candidate));
    test::Check(invalid.async.check != AsyncCompletionCheck::kAwaitRegion &&
                invalid.async.check == without_sites.async.check &&
                invalid.async.location.pc == without_sites.async.location.pc && sites.empty());
  }
  // A real normalized boundary has distinct original/working coordinates.
  auto original = Body();
  auto normalized = std::get<abc::MethodBody>(Run(original));
  const std::array<abc::CodeOffset, 2> origins{{{3}, {6}}};
  auto user_try = original.tries.back(); user_try.offset = {3}; user_try.length = 2;
  original.tries.insert(original.tries.begin(), user_try);
  AsyncCompletionEvidence boundary;
  test::Check(RebaseAsyncHandlers(original, origins, normalized, &boundary) == FunctionEmitError::kKind);
  test::Check(boundary.check == AsyncCompletionCheck::kTryBoundary && boundary.location.pc == abc::CodeOffset{3}
      && boundary.location.working_pc == abc::CodeOffset{0});
  original = Body(); normalized = std::get<abc::MethodBody>(Run(original));
  auto user_handler = original.handlers.back(); user_handler.offset = {3}; user_handler.length = 2;
  original.handlers.insert(original.handlers.begin(), user_handler);
  test::Check(RebaseAsyncHandlers(original, origins, normalized, &boundary) == FunctionEmitError::kKind);
  test::Check(boundary.check == AsyncCompletionCheck::kHandlerBoundary && boundary.location.pc == abc::CodeOffset{3}
      && boundary.location.working_pc == abc::CodeOffset{0});
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  auto branch = test::Body({op(abc::Opcode::kASYNCFUNCTIONENTER), op(abc::Opcode::kSTA_V8), 0,
      op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kJMP_IMM8), 4,
      op(abc::Opcode::kASYNCFUNCTIONRESOLVE_V8), 0, op(abc::Opcode::kRETURN),
      op(abc::Opcode::kSTA_V8), 1, op(abc::Opcode::kASYNCFUNCTIONREJECT_V8), 0, op(abc::Opcode::kRETURN)});
  branch.tries = Body().tries; branch.tries[0].length = 6;
  branch.handlers = Body().handlers; branch.handlers[0].offset = {9};
  const auto rebased = std::get<AsyncCompletionFailure>(Run(branch));
  test::Check(rebased.async.check == AsyncCompletionCheck::kBranchRebase
      && rebased.async.location.pc == abc::CodeOffset{4}
      && rebased.async.location.working_pc == abc::CodeOffset{1}
      && rebased.async.related_pc == abc::CodeOffset{8});
  RoundTrip(rebased);
  for(unsigned tag=0;tag<=static_cast<unsigned>(AsyncCompletionCheck::kHandlerBoundary);++tag){
    AsyncCompletionFailure e{static_cast<AsyncCompletionCheck>(tag)};
    RoundTrip(e);e.async.location.method=abc::EntityOffset{77};e.async.location.pc=abc::CodeOffset{0};
    e.async.location.working_pc=abc::CodeOffset{13};e.async.related_pc=abc::CodeOffset{21};
    e.async.catch_input=AwaitCatchObservation{{21},{0},CatchInputPrefix::kUnprovedPaths,false,true};
    auto flow=std::make_shared<AwaitCatchFlowDiagnostic>();flow->verified=true;
    flow->queries.push_back({{{0},{3},{21},{0},CatchFlowRole::kResult},CatchFlowOutcome::kCovered,{},{},abc::CodeOffset{0},{}});
    e.async.catch_flow=flow;
    RoundTrip(e);e.cause=AwaitCatchError::kObservedRegister;RoundTrip(e);
    e.cause=AwaitRegionError::kInteriorEntry;RoundTrip(e);
    auto j=nlohmann::json::parse(AsyncCompletionJson(e.async).dump());test::Check(ParseAsyncCompletion(j)==e.async);
    auto broken=j;broken["catch_flow"]["queries"][0]["register"]=-1;test::Check(!ParseAsyncCompletion(broken));
    broken=j;broken["catch_flow"]["close_projection_authorized"]=true;test::Check(!ParseAsyncCompletion(broken));
    broken=j;broken["catch_flow"]["queries"][0]["read_pc"]=0U;
    const auto pc0=ParseAsyncCompletion(broken);test::Check(pc0.has_value());test::Check(pc0->catch_flow && !pc0->catch_flow->queries.empty());
    test::Check(pc0->catch_flow->queries[0].read==abc::CodeOffset{0});
    flow->verified=false;flow->failure=CatchFlowFailure{CatchFlowError::kResourceLimit,{}};RoundTrip(e);
    j["check"]=UINT32_MAX;test::Check(!ParseAsyncCompletion(j));
    j=AsyncCompletionJson(e.async);j["catch_input"]["register"]=-1;test::Check(!ParseAsyncCompletion(j));
  }
  for(unsigned n:{200U,201U,400U,800U}) {
    const auto body=Body(n);
    test::Check(std::holds_alternative<abc::MethodBody>(Run(body)));
    for(unsigned i=0;i<n;++i){AsyncCompletionFailure e{AsyncCompletionCheck::kCatchInput,abc::CodeOffset{i}};RoundTrip(e);}
  }
}
