// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/await_region.h"
#include "abcd/analysis/coroutine.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <vector>

using namespace abcd;
using namespace abcd::analysis;
namespace {
constexpr std::uint64_t kFrame = 8;
constexpr std::size_t kBytes = 1 << 20;
std::uint8_t Op(abc::Opcode value) { return static_cast<std::uint8_t>(value); }
// The await protocol with its THROW constant read by `load`, followed by
// `continuation`. v0 is the generator, v1/v2 the result/mode, v5 a constant.
std::vector<std::uint8_t> Protocol(std::vector<std::uint8_t> prelude,
                                   std::vector<std::uint8_t> load,
                                   std::vector<std::uint8_t> continuation, bool resolve = true) {
  constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  auto bytes = prelude;
  bytes.insert(bytes.end(), {
      Op(abc::Opcode::kLDA_V8), 3, Op(abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8), 0,
      Op(abc::Opcode::kSUSPENDGENERATOR_V8), 0, Op(abc::Opcode::kLDA_V8), 0,
      Op(abc::Opcode::kRESUMEGENERATOR), Op(abc::Opcode::kSTA_V8), 1,
      Op(abc::Opcode::kLDA_V8), 0, Op(abc::Opcode::kGETRESUMEMODE), Op(abc::Opcode::kSTA_V8), 2});
  bytes.insert(bytes.end(), load.begin(), load.end());
  bytes.insert(bytes.end(), {
      Op(abc::Opcode::kEQ_IMM8_V8), 0, 2, Op(abc::Opcode::kJEQZ_IMM8), 6,
      Op(abc::Opcode::kLDA_V8), 1,
      static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  bytes.insert(bytes.end(), continuation.begin(), continuation.end());
  if (resolve)
    bytes.insert(bytes.end(), {Op(abc::Opcode::kASYNCFUNCTIONRESOLVE_V8), 0, Op(abc::Opcode::kRETURN)});
  return bytes;
}
std::vector<std::uint8_t> Literal(std::uint8_t value) {
  return {Op(abc::Opcode::kLDAI_IMM32), value, 0, 0, 0};
}
std::vector<std::uint8_t> Store(std::vector<std::uint8_t> bytes, std::uint8_t slot) {
  bytes.insert(bytes.end(), {Op(abc::Opcode::kSTA_V8), slot});
  return bytes;
}
bool Accepted(const std::vector<std::uint8_t>& bytes) {
  return std::holds_alternative<std::vector<AwaitRegion>>(
      FindAwaitRegions(test::Body(bytes), abc::ProfileId::kDynamic1206, kFrame));
}
bool Shape(const std::vector<std::uint8_t>& bytes) {
  const auto found = FindAwaitRegions(test::Body(bytes), abc::ProfileId::kDynamic1206, kFrame);
  const auto* failure = std::get_if<AwaitRegionFailure>(&found);
  return failure && failure->kind == AwaitRegionError::kUnsupportedShape;
}
void CatchThrowMode(std::uint8_t mode, std::uint8_t slot, bool later_throw) {
  using Opcode = abc::Opcode;
  auto prefix = Store(Literal(mode), slot);
  const auto begin = static_cast<std::uint32_t>(prefix.size());
  prefix.insert(prefix.end(), {Op(Opcode::kLDA_V8), 6, Op(Opcode::kCALLARG0_IMM8), 0});
  const auto overwrite = Store(Literal(0), slot);
  prefix.insert(prefix.end(), overwrite.begin(), overwrite.end());
  prefix.insert(prefix.end(), {Op(Opcode::kMOV_V8_V8), 4, slot});
  if (later_throw)
    prefix.insert(prefix.end(), {Op(Opcode::kLDA_V8), 6, Op(Opcode::kCALLARG0_IMM8), 1});
  const auto jump = prefix.size();
  prefix.insert(prefix.end(), {Op(Opcode::kJMP_IMM8), 0});
  const auto handler_pc = static_cast<std::uint32_t>(prefix.size());
  auto code = Protocol(prefix, {Op(Opcode::kLDA_V8), slot}, {Op(Opcode::kLDA_V8), 1});
  const auto handler_length = static_cast<std::uint32_t>(code.size()) - handler_pc;
  code[jump + 1] = static_cast<std::uint8_t>(code.size() - jump);
  code.push_back(Op(Opcode::kRETURNUNDEFINED));
  auto body = test::Body(code);
  body.tries.push_back({.offset = {begin}, .length = handler_pc - begin, .handler_count = 1});
  body.handlers.push_back({.offset = {handler_pc}, .length = handler_length});
  const auto found = FindAwaitRegions(body, abc::ProfileId::kDynamic1206, kFrame);
  if (later_throw) {
    const auto* failure = std::get_if<AwaitRegionFailure>(&found);
    test::Check(failure && failure->kind == AwaitRegionError::kUnsupportedShape);
    return;
  }
  const auto* regions = std::get_if<std::vector<AwaitRegion>>(&found);
  test::Check(regions && regions->size() == 1);
  test::Check(regions->front().await.value > handler_pc);
}
void ResumeContinuations(std::uint8_t throw_mode) {
  using Opcode = abc::Opcode;
  const std::vector<std::uint8_t> prelude{
      Op(Opcode::kNOP), Op(Opcode::kLDA_V8), 6};
  const auto retarget = [&](std::vector<std::uint8_t> code, std::uint32_t target) {
    const auto body = test::Body(code);
    const auto branch = std::ranges::find_if(body.instructions, [](const auto& site) {
      return site.decoded.opcode == Opcode::kJEQZ_IMM8;
    });
    test::Check(branch != body.instructions.end());
    code[branch->offset.value + 1] =
        static_cast<std::uint8_t>(std::int64_t{target} - branch->offset.value);
    return test::Body(code);
  };
  const std::vector<std::uint8_t> next{
      Op(Opcode::kNOP), Op(Opcode::kLDA_V8), 1};
  const auto backward = retarget(Protocol(prelude, Literal(throw_mode), next), 0);
  test::Check(FindAwaitBranchLayout(backward, abc::ProfileId::kDynamic1206,
                                  kFrame).edits.size() == 1);
  const auto interior = retarget(Protocol(prelude, Literal(throw_mode), next),
                                 prelude.size() + 4);
  test::Check(FindAwaitBranchLayout(interior, abc::ProfileId::kDynamic1206,
                                  kFrame).edits.empty());
  const std::vector<std::uint8_t> read_acc{
      Op(Opcode::kNOP), Op(Opcode::kSTA_V8), 6};
  // An adjacent jump is the normalized carrier for either external branch
  // direction. Prove the actual target, including a transparent prefix.
  const auto relay = [&](const std::vector<std::uint8_t>& before) {
    auto code = Protocol(before, Literal(throw_mode),
        {Op(Opcode::kJMP_IMM8), 0, Op(Opcode::kLDUNDEFINED)});
    const auto body = test::Body(code);
    const auto jump = std::ranges::find_if(body.instructions, [](const auto& site) {
      return site.decoded.opcode == Opcode::kJMP_IMM8;
    });
    test::Check(jump != body.instructions.end());
    code[jump->offset.value + 1] = static_cast<std::uint8_t>(-std::int64_t{jump->offset.value});
    return code;
  };
  test::Check(Accepted(relay(prelude)));
  test::Check(Shape(relay(read_acc)));
  test::Check(Shape(Protocol({}, Literal(throw_mode), read_acc)));
  for (const unsigned count : {200U, 201U, 400U, 800U}) {
    std::vector<std::uint8_t> chain;
    for (unsigned i = 0; i < count; ++i)
      chain.insert(chain.end(), {Op(Opcode::kJMP_IMM8), 2});
    chain.insert(chain.end(), next.begin(), next.end());
    test::Check(Accepted(Protocol({}, Literal(throw_mode), chain)));
    chain[chain.size() - 2] = Op(Opcode::kSTA_V8);
    test::Check(Shape(Protocol({}, Literal(throw_mode), chain)));
  }
}
}  // namespace

int main() {
  const auto one = static_cast<std::uint8_t>(CoroutineResumeMode::kThrow);
  const std::vector<std::uint8_t> reload{Op(abc::Opcode::kLDA_V8), 1};
  const std::vector<std::uint8_t> from_v5{Op(abc::Opcode::kLDA_V8), 5};
  // The pinned literal form and a register proved to hold the same integer.
  test::Check(Accepted(Protocol({}, Literal(one), reload)));
  test::Check(Accepted(Protocol(Store(Literal(one), 5), from_v5, reload)));
  // Another constant or an unknown value is not the THROW mode.
  test::Check(Shape(Protocol(Store(Literal(2), 5), from_v5, reload)));
  test::Check(Shape(Protocol({}, from_v5, reload)));
  // One path overwrites v5 before the await: every path must hold the integer.
  auto split = Store(Literal(one), 5);
  split.insert(split.end(), {Op(abc::Opcode::kLDTRUE), Op(abc::Opcode::kJEQZ_IMM8), 9});
  const auto overwrite = Store(Literal(0), 5);
  const auto step = Protocol({}, from_v5, reload, false);
  for (const auto count : {200U, 201U, 400U, 800U}) {
    auto chain = Store(Literal(one), 5);
    for (unsigned index = 1; index < count; ++index)
      chain.insert(chain.end(), step.begin(), step.end());
    const auto good = Protocol(chain, from_v5, reload);
    const auto regions = FindAwaitRegions(test::Body(good), abc::ProfileId::kDynamic1206, kFrame);
    const auto* accepted = std::get_if<std::vector<AwaitRegion>>(&regions);
    test::Check(accepted && accepted->size() == count);
    chain.insert(chain.end(), overwrite.begin(), overwrite.end());
    test::Check(Shape(Protocol(chain, from_v5, reload)));
  }
  split.insert(split.end(), overwrite.begin(), overwrite.end());
  test::Check(Shape(Protocol(split, from_v5, reload)));
  // The continuation may overwrite the accumulator, never read the comparison.
  test::Check(Accepted(Protocol({}, Literal(one), Literal(0))));
  test::Check(Shape(Protocol({}, Literal(one), {Op(abc::Opcode::kSTA_V8), 3})));
  for (auto slot : {std::uint8_t{5}, std::uint8_t{7}}) {
    CatchThrowMode(one, slot, false);
    CatchThrowMode(one, slot, true);
  }
  ResumeContinuations(one);
  return 0;
}
