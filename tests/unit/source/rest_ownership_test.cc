// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/rest_ownership.h"
#include "../../../src/source/function_values.h"
#include "../../../src/analysis/phased_value_import.h"
#include "abcd/analysis/exception_captures.h"
#include "analysis/ssa_fixture.h"
#include <string_view>
namespace {
using namespace abcd; using namespace abcd::source; using namespace abcd::analysis;
void Run(std::size_t gap, bool physical = false, bool observable = false) {
  const auto op = [](abc::Opcode value) {return static_cast<std::uint8_t>(value);};
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 4, {true,true,true,true}));
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kMOV_V8_V8), 3, 7,
      op(abc::Opcode::kMOV_V8_V8), 1, 5};
  bytes.insert(bytes.end(), gap, op(abc::Opcode::kNOP));
  if (observable) bytes.push_back(op(abc::Opcode::kDEBUGGER));
  bytes.insert(bytes.end(), {op(abc::Opcode::kCOPYRESTARGS_IMM8), 0, op(abc::Opcode::kSTA_V8), 0,
      op(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(physical ? 7 : 0), op(abc::Opcode::kRETURN)});
  const auto body = test::Body(bytes);
  RouteInputIdentity identity{}; identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(identity, {}, {}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto proof = ProveRestOwnership(values.graph, body, frame, 0);
  if (physical || observable) test::Check(std::holds_alternative<RestOwnershipError>(proof));
  else {
    test::Check(std::holds_alternative<RestOwnership>(proof)); const auto& cost = std::get<RestOwnership>(proof);
    test::Check(std::holds_alternative<RestOwnership>(ProveRestOwnership(values.graph, body, frame, 0, {cost.allocated_bytes, cost.work})));
    test::Check(std::get<RestOwnershipError>(ProveRestOwnership(values.graph, body, frame, 0, {cost.allocated_bytes, cost.work - 1})) == RestOwnershipError::kWorkLimit);
    test::Check(std::get<RestOwnershipError>(ProveRestOwnership(values.graph, body, frame, 0, {0, cost.work})) == RestOwnershipError::kResourceLimit);
  }
}
void ProjectedPrefix(bool writes_argument) {
  const auto op = [](abc::Opcode value) {return static_cast<std::uint8_t>(value);};
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(2, 4, {true, true, true, true}));
  const std::vector<std::uint8_t> retained{
      op(abc::Opcode::kCOPYRESTARGS_IMM8), 0, op(abc::Opcode::kRETURN)};
  auto decoded = std::vector<std::uint8_t>{op(abc::Opcode::kMOV_V8_V8),
      static_cast<std::uint8_t>(writes_argument ? frame.first_parameter.value : 0), 1};
  decoded.insert(decoded.end(), retained.begin(), retained.end());
  const auto original = test::Body(decoded);
  const auto working = test::Body(retained);
  RouteInputIdentity identity{}; identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {}, {}, working, frame, InputCaptureMode::kClosed));
  auto values = std::get<FunctionValues>(BuildFunctionValues(input, working, frame));
  for (auto& origin : values.graph.origins)
    origin.original = original.instructions[origin.site.value + 1].offset;
  const auto proof = ProveRestOwnership(values.graph, original, frame, 0);
  if (writes_argument)
    test::Check(std::get<RestOwnershipError>(proof) == RestOwnershipError::kArgumentUse);
  else
    test::Check(std::holds_alternative<RestOwnership>(proof));
}
enum class Change { kNone, kInvoke, kEscape, kArgument, kIncomingRead, kExit };
void Declarations(std::size_t count, Change change = Change::kNone, bool split = false) {
  const auto op = [](abc::Opcode value) {
    return static_cast<std::uint8_t>(value);
  };
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(2, 5, {true, true, true, true}));
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kNEWLEXENV_IMM8), 1};
  const std::uint8_t saved = split ? 1 : 0;
  for (std::size_t i = 0; i < count; ++i) {
    bytes.insert(bytes.end(),
                 {op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0,
                  op(abc::Opcode::kSTA_V8), saved, op(abc::Opcode::kLDA_V8), saved,
                  op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
    if (split) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  }
  switch (change) {
    case Change::kNone:
      break;
    case Change::kInvoke:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 0,
                                 op(abc::Opcode::kCALLARG0_IMM8), 0});
      break;
    case Change::kEscape:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 0,
                                 op(abc::Opcode::kSTLEXVAR_IMM8_IMM8), 1, 0});
      break;
    case Change::kArgument:
      bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8), 6, 0});
      break;
    case Change::kIncomingRead:
      bytes.insert(bytes.end(), {op(abc::Opcode::kLDLEXVAR_IMM8_IMM8), 1, 0});
      break;
    case Change::kExit:
      bytes.insert(bytes.end(),
                   {op(abc::Opcode::kLDA_V8), 5, op(abc::Opcode::kJEQZ_IMM8), 5,
                    op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kRETURN)});
      break;
  }
  bytes.insert(bytes.end(), {op(abc::Opcode::kCOPYRESTARGS_IMM8), 1,
                             op(abc::Opcode::kRETURN)});
  const auto body = test::Body(bytes);
  RouteInputIdentity identity;
  identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {}, {}, body, frame, InputCaptureMode::kConditional));
  const auto values =
      std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto proof = ProveRestOwnership(values.graph, body, frame, 1, {},
                                        nullptr, &*values.environments);
  if (change != Change::kNone) {
    test::Check(std::get<RestOwnershipError>(proof) ==
                (change == Change::kArgument ? RestOwnershipError::kArgumentUse
                                             : RestOwnershipError::kOrder));
    return;
  }
  test::Check(std::holds_alternative<RestOwnership>(proof));
  const auto cost = std::get<RestOwnership>(proof);
  std::cout << "declarations=" << count << " bytes=" << cost.allocated_bytes
            << " work=" << cost.work << '\n';
  test::Check(cost.declarations.size() == 1 + 2 * count);
  test::Check(std::holds_alternative<RestOwnership>(VerifyRestOwnership(
      values.graph, body, frame, 1, cost, {}, &*values.environments)));
  test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                  values.graph, body, frame, 1, cost,
                  {cost.allocated_bytes, cost.work}, &*values.environments)) ==
              RestOwnershipError::kWorkLimit);
  const auto verified = std::get<RestOwnership>(VerifyRestOwnership(
      values.graph, body, frame, 1, cost, {}, &*values.environments));
  test::Check(verified.work == cost.work + cost.declarations.size());
  test::Check(std::holds_alternative<RestOwnership>(VerifyRestOwnership(
      values.graph, body, frame, 1, cost,
      {verified.allocated_bytes, verified.work}, &*values.environments)));
  test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                  values.graph, body, frame, 1, cost,
                  {verified.allocated_bytes, verified.work - 1},
                  &*values.environments)) == RestOwnershipError::kWorkLimit);
  for (const auto mutation : {0, 1, 2}) {
    auto forged = cost;
    if (mutation == 0)
      forged.declarations[0].role = RestDeclarationRole::kCellStore;
    if (mutation == 1) forged.declarations.pop_back();
    if (mutation == 2)
      forged.declarations.push_back(forged.declarations.back());
    test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                    values.graph, body, frame, 1, forged, {},
                    &*values.environments)) == RestOwnershipError::kOrder);
  }
  auto forged = values.graph;
  const auto store =
      std::find_if(forged.ops.begin(), forged.ops.end(), [](const auto& op) {
        return std::holds_alternative<ValueLexicalStore>(op.operation);
      });
  std::get<ValueLexicalStore>(store->operation).address.depth.value = 1;
  test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                  forged, body, frame, 1, cost, {}, &*values.environments)) ==
              RestOwnershipError::kOrder);
  test::Check(std::holds_alternative<RestOwnership>(ProveRestOwnership(
      values.graph, body, frame, 1, {cost.allocated_bytes, cost.work}, nullptr,
      &*values.environments)));
  test::Check(
      std::get<RestOwnershipError>(ProveRestOwnership(
          values.graph, body, frame, 1, {cost.allocated_bytes - 1, cost.work},
          nullptr, &*values.environments)) ==
      RestOwnershipError::kResourceLimit);
  test::Check(
      std::get<RestOwnershipError>(ProveRestOwnership(
          values.graph, body, frame, 1, {cost.allocated_bytes, cost.work - 1},
          nullptr, &*values.environments)) == RestOwnershipError::kWorkLimit);
}
enum class OverwriteChange {
  kNone, kOtherPrefixRead, kRestPrefixRead, kRead, kEscape, kWrongCell, kWrongValue, kMissing, kBypass
};
void Overwrites(std::size_t count, bool split = false,
                OverwriteChange change = OverwriteChange::kNone) {
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(2, 5, {true, true, true, true}));
  const std::uint8_t saved = split ? 1 : 0;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kNEWLEXENV_IMM8), 2};
  for (std::size_t i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 6,
        op(abc::Opcode::kSTA_V8), saved, op(abc::Opcode::kLDA_V8), saved,
        op(abc::Opcode::kSTLEXVAR_IMM8_IMM8), 0, 0});
    if (split) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  }
  if (change == OverwriteChange::kOtherPrefixRead || change == OverwriteChange::kRestPrefixRead) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 5,
                               op(abc::Opcode::kSTLEXVAR_IMM8_IMM8), 0, 1,
                               op(abc::Opcode::kLDLEXVAR_IMM8_IMM8), 0,
                               static_cast<std::uint8_t>(change == OverwriteChange::kOtherPrefixRead ? 1 : 0),
                               op(abc::Opcode::kSTA_V8), static_cast<std::uint8_t>(1 - saved)});
  }
  bytes.insert(bytes.end(), {op(abc::Opcode::kCOPYRESTARGS_IMM8), 1,
                             op(abc::Opcode::kSTA_V8), saved});
  if (change == OverwriteChange::kRead)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDLEXVAR_IMM8_IMM8), 0, 0});
  if (change == OverwriteChange::kEscape)
    bytes.insert(bytes.end(), {op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0,
                               op(abc::Opcode::kSTLEXVAR_IMM8_IMM8), 1, 0});
  if (split) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8),
      static_cast<std::uint8_t>(change == OverwriteChange::kWrongValue ? 5 : saved)});
  if (change == OverwriteChange::kBypass)
    bytes.insert(bytes.end(), {op(abc::Opcode::kJEQZ_IMM8), 5});
  if (change != OverwriteChange::kMissing)
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTLEXVAR_IMM8_IMM8), 0,
      static_cast<std::uint8_t>(change == OverwriteChange::kWrongCell ? 1 : 0)});
  if (change == OverwriteChange::kRestPrefixRead)
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(1 - saved)});
  else
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDLEXVAR_IMM8_IMM8), 0, 0});
  bytes.push_back(op(abc::Opcode::kRETURN));
  const auto body = test::Body(bytes);
  RouteInputIdentity identity{}; identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {}, {}, body, frame, InputCaptureMode::kConditional));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto prove = [&](SemanticBudget budget = {}) {
    return ProveRestOwnership(values.graph, body, frame, 1, budget, nullptr, &*values.environments);
  };
  const auto result = prove();
  if (change == OverwriteChange::kRestPrefixRead) {
    test::Check(std::get<RestOwnershipError>(result) == RestOwnershipError::kArgumentUse);
    return;
  }
  if (change != OverwriteChange::kNone &&
      change != OverwriteChange::kOtherPrefixRead) {
    test::Check(std::holds_alternative<RestOwnershipError>(result));
    return;
  }
  test::Check(std::holds_alternative<RestOwnership>(result));
  const auto& cost = std::get<RestOwnership>(result);
  const auto verify = [&](const RestOwnership& proof) {
    return VerifyRestOwnership(values.graph, body, frame, 1, proof, {}, &*values.environments);
  };
  test::Check(std::holds_alternative<RestOwnership>(verify(cost)));
  if (change == OverwriteChange::kOtherPrefixRead) {
    auto forged = cost;
    auto read = std::find_if(forged.declarations.begin(), forged.declarations.end(),
                            [](const auto& event) { return event.role == RestDeclarationRole::kCellLoad; });
    test::Check(read != forged.declarations.end());
    forged.declarations.erase(read);
    test::Check(std::get<RestOwnershipError>(verify(forged)) == RestOwnershipError::kOrder);
    return;
  }
  std::cout << "overwrites=" << count << " split=" << split << " bytes="
            << cost.allocated_bytes << " work=" << cost.work << '\n';
  // A nested availability proof can need more scratch than it retains.
  // Find the admission boundary independently of reported retained bytes.
  std::size_t insufficient = 0, sufficient = SemanticBudget{}.bytes;
  while (insufficient + 1 < sufficient) {
    const auto bytes = insufficient + (sufficient - insufficient) / 2;
    const auto bounded = prove({bytes, cost.work});
    if (std::holds_alternative<RestOwnership>(bounded)) {
      sufficient = bytes;
    } else {
      test::Check(std::get<RestOwnershipError>(bounded) == RestOwnershipError::kResourceLimit);
      insufficient = bytes;
    }
  }
  const auto bounded = prove({sufficient, cost.work});
  test::Check(std::get<RestOwnership>(bounded).declarations == cost.declarations);
  test::Check(std::get<RestOwnershipError>(prove({insufficient, cost.work})) == RestOwnershipError::kResourceLimit);
  test::Check(std::get<RestOwnershipError>(prove({sufficient, cost.work - 1})) == RestOwnershipError::kWorkLimit);
}
void IsolatedPrefix(bool writes_argument) {
  const auto wire = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(2, 5, {true, true, true, true}));
  std::vector<std::uint8_t> bytes{
      wire(abc::Opcode::kLDA_V8), static_cast<std::uint8_t>(frame.first_parameter.value),
      wire(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0};
  if (writes_argument) bytes.insert(bytes.end(), {wire(abc::Opcode::kSTA_V8),
      static_cast<std::uint8_t>(frame.first_parameter.value + 1)});
  bytes.insert(bytes.end(), {wire(abc::Opcode::kCOPYRESTARGS_IMM8), 1,
      wire(abc::Opcode::kRETURN)});
  const auto body = test::Body(bytes);
  RouteInputIdentity identity;
  identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {}, {}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto prove = [&](Strictness strictness) {
    return ProveRestOwnership(values.graph, body, frame, 1, {}, nullptr,
        nullptr, nullptr, {strictness});
  };
  const auto unproved = prove(Strictness::kSloppy);
  test::Check(std::holds_alternative<RestOwnershipError>(unproved));
  test::Check(std::get<RestOwnershipError>(unproved) == RestOwnershipError::kOrder);
  const auto proof = prove(Strictness::kStrict);
  if (writes_argument) {
    test::Check(std::holds_alternative<RestOwnershipError>(proof));
    test::Check(std::get<RestOwnershipError>(proof) == RestOwnershipError::kArgumentUse);
  } else {
    test::Check(std::holds_alternative<RestOwnership>(proof));
    const auto& result = std::get<RestOwnership>(proof);
    test::Check(result.declarations.size() == 1 &&
        result.declarations.front().role == RestDeclarationRole::kIsolatedEvaluation);
    test::Check(std::holds_alternative<RestOwnership>(VerifyRestOwnership(
        values.graph, body, frame, 1, result, {}, nullptr, nullptr, {Strictness::kStrict})));
  }
}
void PrefixReads() {
  for (const bool split : {false, true}) {
    Overwrites(1, split, OverwriteChange::kOtherPrefixRead);
    Overwrites(1, split, OverwriteChange::kRestPrefixRead);
  }
  Declarations(1, Change::kIncomingRead);
  IsolatedPrefix(false);
  IsolatedPrefix(true);
}
void GuardedPrefix(bool caught, bool transport) {
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(1, 4, {true, true, true, true}));
  std::vector<std::uint8_t> code;
  const auto write = [&](abc::Opcode opcode,
                         std::initializer_list<std::uint8_t> operands = {}) {
    const auto value = static_cast<std::uint16_t>(opcode);
    code.push_back(static_cast<std::uint8_t>(value));
    if (value > UINT8_MAX) code.push_back(static_cast<std::uint8_t>(value >> 8));
    code.insert(code.end(), operands);
  };
  write(abc::Opcode::kLDLEXVAR_IMM4_IMM4, {0});
  if (transport) {
    write(abc::Opcode::kSTA_V8, {0});
    write(abc::Opcode::kJMP_IMM8, {2});
    write(abc::Opcode::kLDA_V8, {0});
  }
  write(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
  const auto after_guard = static_cast<std::uint32_t>(code.size());
  write(abc::Opcode::kCOPYRESTARGS_IMM8, {0});
  write(abc::Opcode::kRETURN);
  const auto handler_pc = static_cast<std::uint32_t>(code.size());
  if (caught) write(abc::Opcode::kRETURNUNDEFINED);
  auto body = test::Body(code);
  if (caught) {
    abc::TryRegion region;
    region.length = after_guard;
    region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler;
    handler.offset = {handler_pc};
    handler.length = 1;
    body.handlers.push_back(handler);
  }
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers, {}, {}, &frame));
  IdfQuota ssa_work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(
      ExceptionSsa::Build(flow, frame.registers, ssa_work));
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures = std::get<ExceptionCaptures>(PlanExceptionCaptures(flow, environments));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}, value_work, {}, PendingExceptionValues::kLanguage,
      captures.loads, {}, CallResultValues::kLanguage));
  const auto inputs = std::get<ExceptionInputProof>(
      VerifyExceptionInputs(flow, ssa, environments, values));
  const auto graph = std::get<ValueProgram>(
      ImportPhasedValues(PhasedValueInput{flow, ssa, environments, values, inputs, frame}));
  const auto cells = std::get<ValueEnvironments>(BuildPhasedValueEnvironments(graph));
  const auto guarded = std::get<GuardedReads>(ProveGuardedReads(graph));
  test::Check(guarded.reads.size() == 1 && guarded.reads.front().handler.has_value() == caught);
  const auto prove = [&](const GuardedReads* reads) {
    return ProveRestOwnership(graph, body, frame, 0, {}, nullptr, &cells, reads);
  };
  test::Check(std::get<RestOwnershipError>(prove(nullptr)) == RestOwnershipError::kOrder);
  const auto proof = prove(&guarded);
  if (caught) {
    test::Check(std::get<RestOwnershipError>(proof) == RestOwnershipError::kOrder);
    return;
  }
  const auto& result = std::get<RestOwnership>(proof);
  const auto& pair = guarded.reads.front();
  test::Check(result.declarations == std::vector<RestDeclarationEvent>{
      {pair.read, RestDeclarationRole::kGuardedCellLoad}, {pair.guard, RestDeclarationRole::kCellGuard}});
  test::Check(std::holds_alternative<RestOwnership>(VerifyRestOwnership(
      graph, body, frame, 0, result, {}, &cells, &guarded)));
  auto stale = guarded;
  ++stale.revision.value;
  test::Check(std::get<RestOwnershipError>(prove(&stale)) == RestOwnershipError::kOrder);
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--prefix-read") {
    PrefixReads();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--guarded-prefix") {
    GuardedPrefix(false, false);
    GuardedPrefix(false, true);
    GuardedPrefix(true, true);
    return 0;
  }
  ProjectedPrefix(false);
  ProjectedPrefix(true);
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    Overwrites(count);
    Overwrites(count, true);
  }
  for (auto change : {OverwriteChange::kRead, OverwriteChange::kEscape,
      OverwriteChange::kWrongCell, OverwriteChange::kWrongValue,
      OverwriteChange::kMissing, OverwriteChange::kBypass}) Overwrites(1, false, change);
  PrefixReads();
  for (auto gap : {0U, 1U, 200U, 201U, 400U, 800U}) Run(gap);
  Run(1, true);
  Run(1, false, true);
  for (auto count : {1U, 200U, 201U, 400U, 800U}) Declarations(count);
  Declarations(201, Change::kNone, true);
  for (auto change : {Change::kInvoke, Change::kEscape, Change::kArgument, Change::kExit})
    Declarations(1, change);
}
