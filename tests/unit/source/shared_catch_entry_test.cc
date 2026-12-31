// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/shared_catch_entry.h"

#include "abcd/analysis/exception_regions.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using test::Check;

abc::MethodBody Shared() {
  using O = abc::Opcode;
  constexpr auto op = [](O value) { return static_cast<std::uint8_t>(value); };
  // A successful global lookup can branch to LDA v0. An exception enters
  // the following STA directly with its payload in the accumulator.
  auto body = test::Body({
      op(O::kLDTRUE), op(O::kSTA_V8), 0, op(O::kJMP_IMM8), 7,
      op(O::kLDA_V8), 0, op(O::kSTA_V8), 1, op(O::kRETURN),
      op(O::kTRYLDGLOBALBYNAME_IMM8_ID16), 0, 0, 0, op(O::kJNEZ_IMM8), 247, op(O::kRETURN)});
  body.tries.push_back({{10}, 4, 0, 1});
  body.handlers.push_back({{}, {7}, 0});
  return body;
}

auto Layout(const abc::MethodBody& body) {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 1, {}));
  const auto built = BuildExceptionFlow(body, abc::ProfileId::kDynamic1206, frame.registers, {}, &frame);
  return BuildExceptionRegions(body, std::get<ExceptionFlow>(built));
}

void CheckSplit() {
  auto body = Shared();
  Check(std::get<CatchRegionFailure>(Layout(body)).kind == CatchRegionError::kHandlerShape);
  const auto size = body.instructions.size();
  Check(source::SplitSharedCatchEntries(body));
  Check(body.instructions.size() == size + 1);
  const auto& jump = body.instructions.back();
  Check(jump.decoded.opcode == abc::Opcode::kJMP_IMM32 && jump.decoded.branch_delta == -10 &&
        jump.offset.value == 17 && jump.branch_target == abc::CodeOffset{7});
  Check(body.handlers[0].offset == jump.offset && body.handlers[0].length == 5);
  Check(body.instructions[7].branch_target == abc::CodeOffset{5});
  const auto regions = std::get<ExceptionRegions>(Layout(body));
  Check(!regions.scopes[4] && regions.scopes.back() &&
        regions.scopes.back()->part == CatchPart::kHandler);
  Check(!source::SplitSharedCatchEntries(body));
}

void CheckIgnoredException() {
  using O = abc::Opcode;
  constexpr auto op = [](O value) { return static_cast<std::uint8_t>(value); };
  for (auto overwrite : {O::kLDTRUE, O::kLDUNDEFINED, O::kLDFALSE}) {
    auto body = test::Body({
        op(O::kLDTRUE), op(O::kSTA_V8), 0, op(O::kJMP_IMM8), 6,
        op(O::kLDA_V8), 0, op(overwrite), op(O::kRETURN),
        op(O::kTRYLDGLOBALBYNAME_IMM8_ID16), 0, 0, 0, op(O::kJNEZ_IMM8), 248, op(O::kRETURN)});
    body.tries.push_back({{9}, 4, 0, 1});
    body.handlers.push_back({{}, {7}, 0});
    Check(source::SplitSharedCatchEntries(body));
    Check(body.instructions[4].decoded.opcode == overwrite &&
          body.instructions.back().branch_target == abc::CodeOffset{7});
    Check(std::holds_alternative<ExceptionRegions>(Layout(body)));
  }
}
void Reject(auto change) {
  auto body = Shared();
  change(body);
  const auto size = body.instructions.size();
  const auto handlers = body.handlers;
  Check(!source::SplitSharedCatchEntries(body));
  Check(body.instructions.size() == size && body.handlers.size() == handlers.size());
  for (std::size_t i = 0; i < handlers.size(); ++i)
    Check(body.handlers[i].offset == handlers[i].offset && body.handlers[i].length == handlers[i].length);
}
}  // namespace

int main() {
  CheckSplit();
  CheckIgnoredException();
  Reject([](auto& b) { b.instructions[4].decoded = b.instructions[5].decoded; });
  Reject([](auto& b) { b.handlers[0].type = abcd::abc::CatchTypeIndex{0}; });
  Reject([](auto& b) { b.handlers[0].length = 2; });
  Reject([](auto& b) { b.handlers[0].offset = {16}; });
  Reject([](auto& b) { b.tries[0].length = 3; });
  Reject([](auto& b) { b.tries[0].length = UINT32_MAX; });
  Reject([](auto& b) { b.tries[0].handler_count = 2; });
  Reject([](auto& b) { b.instructions[7].branch_target = abcd::abc::CodeOffset{7}; });
  Reject([](auto& b) { b.instructions.back().decoded.opcode = abcd::abc::Opcode::kNOP; });
  Reject([](auto& b) {
    b.tries.push_back({{10}, 6, 1, 1});
    b.handlers.push_back({{}, {7}, 0});
  });
}
