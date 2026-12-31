// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_file.h"
#include "../../../src/source/rest_ownership.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/module_aliases.h"
#include "../../../src/analysis/phased_value_import.h"
#include "abcd/analysis/exception_captures.h"
#include "abcd/analysis/exception_modules.h"
#include "analysis/ssa_fixture.h"
#include <string_view>
namespace {
using namespace abcd; using namespace abcd::source; using namespace abcd::analysis;
void PrivateRestSignature() {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,4,{true,true,true,true}));
  RouteInputIdentity identity{};
  identity.profile = abc::ProfileId::kDynamic1206;
  PrivateNamePreparation owner{};
  owner.class_site = {12};
  owner.installation = {34};
  owner.creation = {1, {2}};
  PrivateMethodSignature method{{1}, 0, {1}, abc::ClassPlacement::kPrototype,
      abc::ClassMethodKind::kOrdinary, abc::FunctionKind::kNone, 0, frame};
  const auto resolve = [&] { return ClassTreeContext::PrivateTemplate(identity, {10}, {20}, owner, method); };
  const FunctionContext context(resolve().value());
  test::Check(context.Frame().parameters == 1 && context.Length() == 0);
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  const std::vector<std::uint8_t> bytes{op(abc::Opcode::kCOPYRESTARGS_IMM8), 0, op(abc::Opcode::kRETURN)};
  const auto body = test::Body(bytes);
  const auto input = std::get<FunctionInput>(FunctionInput::Build(
      identity, {}, {}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto verify = [&](const FunctionContext& candidate) {
    return ProveRestOwnership(values.graph, body, candidate.Frame(), candidate.Length());
  };
  test::Check(std::holds_alternative<RestOwnership>(verify(context)));
  method.length = 1;
  const FunctionContext changed(resolve().value());
  test::Check(context.Occurrence() != changed.Occurrence());
  test::Check(std::holds_alternative<RestOwnershipError>(verify(changed)));
  method.length = 2;
  test::Check(!resolve());
}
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
  const auto proof = ProveRestOwnership(values.graph, body, frame, 1,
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
      values.graph, body, frame, 1, cost, &*values.environments)));
  const auto verified = std::get<RestOwnership>(VerifyRestOwnership(
      values.graph, body, frame, 1, cost, &*values.environments));
  for (const auto mutation : {0, 1, 2}) {
    auto forged = cost;
    if (mutation == 0)
      forged.declarations[0].role = RestDeclarationRole::kCellStore;
    if (mutation == 1) forged.declarations.pop_back();
    if (mutation == 2)
      forged.declarations.push_back(forged.declarations.back());
    test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                    values.graph, body, frame, 1, forged,
                    &*values.environments)) == RestOwnershipError::kOrder);
  }
  auto forged = values.graph;
  const auto store =
      std::find_if(forged.ops.begin(), forged.ops.end(), [](const auto& op) {
        return std::holds_alternative<ValueLexicalStore>(op.operation);
      });
  std::get<ValueLexicalStore>(store->operation).address.depth.value = 1;
  test::Check(std::get<RestOwnershipError>(VerifyRestOwnership(
                  forged, body, frame, 1, cost, &*values.environments)) ==
              RestOwnershipError::kOrder);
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
  const auto prove = [&]() {
    return ProveRestOwnership(values.graph, body, frame, 1, nullptr, &*values.environments);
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
    return VerifyRestOwnership(values.graph, body, frame, 1, proof, &*values.environments);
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
  const auto bounded = prove();
  test::Check(std::get<RestOwnership>(bounded).declarations == cost.declarations);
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
    return ProveRestOwnership(values.graph, body, frame, 1, nullptr,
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
        values.graph, body, frame, 1, result, nullptr, nullptr, {Strictness::kStrict})));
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
      BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers, {}, &frame));

  const auto ssa = std::get<ExceptionSsa>(
      ExceptionSsa::Build(flow, frame.registers));
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures = std::get<ExceptionCaptures>(PlanExceptionCaptures(flow, environments));

  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}, PendingExceptionValues::kLanguage,
      captures.loads, {}, CallResultValues::kLanguage));
  const auto inputs = std::get<ExceptionInputProof>(
      VerifyExceptionInputs(flow, ssa, environments, values));
  const auto graph = std::get<ValueProgram>(
      ImportPhasedValues(PhasedValueInput{flow, ssa, environments, values, inputs, frame}));
  const auto cells = std::get<ValueEnvironments>(BuildPhasedValueEnvironments(graph));
  const auto guarded = std::get<GuardedReads>(ProveGuardedReads(graph));
  test::Check(guarded.reads.size() == 1 && guarded.reads.front().handler.has_value() == caught);
  const auto prove = [&](const GuardedReads* reads) {
    return ProveRestOwnership(graph, body, frame, 0, nullptr, &cells, reads);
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
      graph, body, frame, 0, result, &cells, &guarded)));
  auto stale = guarded;
  ++stale.revision.value;
  test::Check(std::get<RestOwnershipError>(prove(&stale)) == RestOwnershipError::kOrder);
}

void ModulePrefix(bool transport, bool lazy, bool caught) {
  const auto frame = std::get<abc::FrameLayout>(
      abc::BuildFrameLayout(2, 4, {true, true, true, true}));
  std::vector<std::uint8_t> code;
  const auto write = [&](abc::Opcode opcode,
                         std::initializer_list<std::uint8_t> operands = {}) {
    const auto value = static_cast<std::uint16_t>(opcode);
    code.push_back(static_cast<std::uint8_t>(value));
    if (value > UINT8_MAX) code.push_back(static_cast<std::uint8_t>(value >> 8));
    code.insert(code.end(), operands);
  };
  write(lazy ? abc::Opcode::kCALLRUNTIME_LDLAZYMODULEVAR_PREF_IMM8
             : abc::Opcode::kLDEXTERNALMODULEVAR_IMM8, {0});
  if (transport) {
    write(abc::Opcode::kSTA_V8, {1});
    write(abc::Opcode::kMOV_V8_V8, {0, 1});
  }
  write(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
  const auto end = static_cast<std::uint32_t>(code.size());
  write(abc::Opcode::kCOPYRESTARGS_IMM8, {0});
  write(abc::Opcode::kRETURN);
  const auto handler_pc = static_cast<std::uint32_t>(code.size());
  if (caught) write(abc::Opcode::kRETURNUNDEFINED);
  constexpr auto profile = abc::ProfileId::kDynamic2400;
  abc::MethodBody body;
  for (std::uint32_t pc = 0; pc < code.size();) {
    const auto instruction = abc::DecodeInstruction(std::span(code).subspan(pc), profile);
    test::Check(std::holds_alternative<abc::DecodedInstruction>(instruction));
    const auto& decoded = std::get<abc::DecodedInstruction>(instruction);
    body.instructions.push_back({{pc}, decoded, {}});
    pc += decoded.size;
  }
  if (caught) {
    abc::TryRegion region;
    region.length = end;
    region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler;
    handler.offset = {handler_pc};
    handler.length = 1;
    body.handlers.push_back(handler);
  }
  const auto flow = std::get<ExceptionFlow>(
      BuildExceptionFlow(body, profile, frame.registers, {}, &frame));
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto module_proof = std::get<ExceptionModules>(ProveExceptionModules(flow, ssa));
  test::Check(module_proof.reads.size() == 1);
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, {}, PendingExceptionValues::kLanguage, module_proof.loads));
  const auto checked = VerifyExceptionInputs(flow, ssa, environments, values);
  test::Check(std::holds_alternative<ExceptionInputProof>(checked));
  const PhasedValueInput input{flow, ssa, environments, values,
                              std::get<ExceptionInputProof>(checked), frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto verified = BuildPhasedModuleGuards(input, graph);
  test::Check(std::holds_alternative<ModuleGuards>(verified));
  const auto& guards = std::get<ModuleGuards>(verified);
  test::Check(guards.pairs.size() == 1 && guards.pairs.front().guard.has_value());
  const auto& pair = guards.pairs.front();
  ModuleAliases modules{.revision = graph.revision, .cfg_revision = graph.cfg_revision};
  modules.evaluations.push_back(
      {pair, std::get<ValueModuleRead>(graph.ops[pair.read.value].operation), {}});
  const auto prove = [&](const ModuleAliases* evidence) {
    return ProveRestOwnership(graph, body, frame, 0, nullptr, nullptr, nullptr,
                             {Strictness::kStrict, nullptr, evidence});
  };
  test::Check(std::get<RestOwnershipError>(prove(nullptr)) == RestOwnershipError::kOrder);
  const auto proof = prove(&modules);
  if (lazy || caught) {
    test::Check(std::holds_alternative<RestOwnershipError>(proof));
    test::Check(std::get<RestOwnershipError>(proof) == RestOwnershipError::kOrder);
    return;
  }
  test::Check(std::holds_alternative<RestOwnership>(proof));
  const auto& result = std::get<RestOwnership>(proof);
  test::Check(result.declarations == std::vector<RestDeclarationEvent>{
      {pair.read, RestDeclarationRole::kModuleRead}, {*pair.guard, RestDeclarationRole::kModuleGuard}});
  test::Check(std::holds_alternative<RestOwnership>(VerifyRestOwnership(
      graph, body, frame, 0, result, nullptr, nullptr,
      {Strictness::kStrict, nullptr, &modules})));
  auto stale = modules;
  ++stale.cfg_revision.value;
  test::Check(std::get<RestOwnershipError>(prove(&stale)) == RestOwnershipError::kOrder);
  auto approximate = modules;
  approximate.evaluations.front().pair.guard.reset();
  approximate.evaluations.front().pair.approximate = true;
  test::Check(std::get<RestOwnershipError>(prove(&approximate)) == RestOwnershipError::kOrder);
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 1) PrivateRestSignature();
  if (argc == 2 && std::string_view(argv[1]) == "--prefix-read") {
    PrefixReads();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--guarded-prefix") {
    GuardedPrefix(false, false);
    GuardedPrefix(false, true);
    GuardedPrefix(true, true);
    ModulePrefix(false, false, false);
    ModulePrefix(true, false, false);
    ModulePrefix(false, true, false);
    ModulePrefix(false, false, true);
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
