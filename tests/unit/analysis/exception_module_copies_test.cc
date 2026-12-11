// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// es2abc may copy a guarded module load to registers before its Hole guard
// (`ldexternalmodulevar; sta vN; throw.undefinedifholewithname`). The pair is
// certified when the copies cannot be observed on the guard's throw: the
// caller discards the frame, or no local handler reads the copied register.
#include "abcd/analysis/exception_modules.h"
#include "abcd/analysis/exception_inputs.h"
#include "analysis/ssa_fixture.h"

#include <iostream>

using namespace abcd;
using namespace abcd::analysis;
namespace {
constexpr auto kLoad = static_cast<std::uint8_t>(abc::Opcode::kLDEXTERNALMODULEVAR_IMM8);
constexpr auto kSta = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
constexpr auto kLda = static_cast<std::uint8_t>(abc::Opcode::kLDA_V8);
constexpr auto kReturn = static_cast<std::uint8_t>(abc::Opcode::kRETURN);
constexpr auto kGuard = static_cast<std::uint16_t>(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);

// try { v0 = load; guard; return v0 } catch { return HANDLER }
ExceptionModules Prove(bool caught, std::uint8_t handler_register, std::uint32_t transfers = 0) {
  std::vector<std::uint8_t> bytes{kLoad, 7, kSta, 0};
  for (std::uint32_t i = 0; i < transfers; ++i)
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8), 0, 0});
  bytes.insert(bytes.end(), {
      static_cast<std::uint8_t>(kGuard & 0xff), static_cast<std::uint8_t>(kGuard >> 8), 3, 0,
      kLda, 0, kReturn});
  const auto end = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {kLda, handler_register, kReturn});
  auto body = test::Body(bytes);
  if (caught) {
    abc::TryRegion region; region.length = end; region.handler_count = 1;
    body.tries.push_back(region);
    abc::CatchHandler handler; handler.offset = {end}; handler.length = 3;
    body.handlers.push_back(handler);
  }
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 0, {}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
  IdfQuota quota{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, quota));
  test::Check(ssa.Work().units == quota.Consumed());
  if (transfers) {
    IdfQuota replay{ssa.Work().units};
    test::Check(std::holds_alternative<ExceptionSsa>(
        ExceptionSsa::Build(flow, frame.registers, replay, {ssa.Work().peak_bytes})));
  }
  const auto proved = ProveExceptionModules(flow, ssa);
  test::Check(std::holds_alternative<ExceptionModules>(proved));
  return std::get<ExceptionModules>(proved);
}

void GuardedClassSlot() {
  enum class Passage { kDirect, kSpill, kBypass, kCatch, kCatchDirect, kCatchUnused, kCatchCopy,
                       kCatchCopyUnused, kUnprovedSlot };
  for (const auto passage : {Passage::kDirect, Passage::kSpill, Passage::kBypass,
                            Passage::kCatch, Passage::kCatchDirect, Passage::kCatchUnused, Passage::kCatchCopy,
                            Passage::kCatchCopyUnused, Passage::kUnprovedSlot}) {
    const bool copied = passage == Passage::kCatchCopy || passage == Passage::kCatchCopyUnused;
    const bool direct = passage == Passage::kDirect || passage == Passage::kCatchDirect;
    const bool unused = passage == Passage::kCatchUnused || passage == Passage::kCatchCopyUnused ||
                        passage == Passage::kCatchDirect;
    const bool caught = passage == Passage::kCatch || copied || unused;
    constexpr auto load = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4);
    constexpr auto property = static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    constexpr auto jump = static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8);
    std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(load), static_cast<std::uint8_t>(load >> 8), 0};
    if (!direct) bytes.insert(bytes.end(), {kSta, 0});
    if (copied) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8), 1, 0});
    if (passage == Passage::kBypass) bytes.insert(bytes.end(), {jump, 6});
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kGuard),
                              static_cast<std::uint8_t>(kGuard >> 8), 3, 0});
    if (!direct) bytes.insert(bytes.end(), {kLda, 0});
    bytes.insert(bytes.end(), {property, 0, 4, 0, kReturn});
    const auto end = static_cast<std::uint32_t>(bytes.size());
    if (caught) {
      if (!unused) bytes.insert(bytes.end(), {kLda, static_cast<std::uint8_t>(copied)});
      bytes.push_back(kReturn);
    }
    auto body = test::Body(bytes);
    if (caught) {
      abc::TryRegion region; region.length = end; region.handler_count = 1;
      body.tries.push_back(region);
      abc::CatchHandler handler; handler.offset = {end}; handler.length = unused ? 1 : 3;
      body.handlers.push_back(handler);
    }
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 0, {}));
    const auto flow = std::get<ExceptionFlow>(
        BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
    IdfQuota quota{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, quota));
    const bool proven = passage == Passage::kDirect || passage == Passage::kSpill || unused;
    const SendableSlotInputs inputs{passage == Passage::kUnprovedSlot ? 0 : 1, {}};
    const auto facts = std::get<ExceptionModules>(
        ProveExceptionModules(flow, ssa, {}, {}, ModuleReadPolicy::kExact, inputs));
    test::Check(facts.guarded_sendable_slots.size() == static_cast<std::size_t>(proven));
    if (proven) {
      test::Check(facts.guarded_sendable_slots.front().load == InstructionId{0});
      test::Check(facts.guarded_sendable_slots.front().guard ==
          InstructionId{direct ? 1U : copied ? 3U : 2U});
      test::Check(facts.guarded_sendable_slots.front().handler.has_value() == caught);
      test::Check(facts.loads.front().proof == (caught ? ExceptionLoadProof::kCatchGuardedSendableSlot
                                                     : ExceptionLoadProof::kCallerGuardedSendableSlot));
    } else if (passage != Passage::kUnprovedSlot) {
      test::Check(facts.loads.front().proof == ExceptionLoadProof::kSendableClassSlot);
    }
    IdfQuota value_work{kDefaultSemanticWork};
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
        flow, ssa, {}, value_work, {}, PendingExceptionValues::kLanguage, facts.loads));
    const auto environment = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    const auto checked = VerifyExceptionInputs(flow, ssa, environment, values, kDefaultSemanticWork,
        nullptr, ExceptionInputDomain::kHoleTransport);
    test::Check(std::holds_alternative<ExceptionInputProof>(checked) == proven);
  }
}
void InitializedSendableSlot() {
  constexpr auto load = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM8_IMM8);
  constexpr LexicalSlot kInitialized{7};
  constexpr std::uint8_t kOtherSlot = 4;
  for (const auto depth : {std::uint8_t{0}, std::uint8_t{1}}) {
    for (const auto slot : {kOtherSlot, static_cast<std::uint8_t>(kInitialized.value)}) {
      for (const bool copied : {false, true}) {
        std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(load), static_cast<std::uint8_t>(load >> 8), depth, slot};
        if (copied) bytes.insert(bytes.end(), {kSta, 0, kLda, 0});
        bytes.push_back(kReturn);
        const auto flow = std::get<ExceptionFlow>(
            BuildExceptionFlow(test::Body(bytes), abc::ProfileId::kDynamic1301, 1));
        IdfQuota quota{kDefaultSemanticWork};
        const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 1, quota));
        const auto environment = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
        const std::array slots{kInitialized};
        const std::array duplicate{kInitialized, kInitialized};
        test::Check(std::get<ExceptionModuleError>(ProveExceptionModules(
            flow, ssa, {}, {}, ModuleReadPolicy::kExact, {{}, {}, duplicate})) == ExceptionModuleError::kInvalidPremise);
        for (const bool premise : {false, true}) {
          const SendableSlotInputs inputs{{}, {}, premise ? std::span<const LexicalSlot>{slots} : std::span<const LexicalSlot>{}};
          const bool proved = premise && depth == 0 && slot == kInitialized.value;
          const auto facts = std::get<ExceptionModules>(
              ProveExceptionModules(flow, ssa, {}, {}, ModuleReadPolicy::kExact, inputs));
          test::Check(facts.loads.size() == static_cast<std::size_t>(proved));
          if (proved) test::Check(facts.loads.front().proof == ExceptionLoadProof::kInitializedSendableSlot);
          IdfQuota value_work{kDefaultSemanticWork};
          const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
              flow, ssa, {}, value_work, {}, PendingExceptionValues::kLanguage, facts.loads));
          test::Check(std::holds_alternative<ExceptionInputProof>(VerifyExceptionInputs(
              flow, ssa, environment, values)) == proved);
        }
      }
    }
  }
}
}  // namespace

int main() {
  // Caller exit: the frame and its copied Hole are discarded.
  const auto caller = Prove(false, 1);
  test::Check(caller.reads.size() == 1 && caller.reads[0].proof == ModuleReadProof::kCallerGuarded &&
      caller.reads[0].guard && caller.reads[0].guard->value == 2);
  // Local catch that never reads v0: the copy is dead on the throw arc.
  const auto dead = Prove(true, 1);
  test::Check(dead.reads.size() == 1 && dead.reads[0].proof == ModuleReadProof::kCatchGuarded &&
      dead.reads[0].guard && dead.reads[0].guard->value == 2);
  // Local catch reading v0 would observe Hole; source assignment never ran.
  test::Check(Prove(true, 0).reads.empty());
  for (const auto length : {200U, 201U, 400U, 800U}) {
    test::Check(Prove(true, 1, length).reads.size() == 1);
    test::Check(Prove(true, 0, length).reads.empty());
  }
  GuardedClassSlot();
  InitializedSendableSlot();
  std::cout << "exception module copies ok\n";
}
