// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/accessor_key_call.h"
#include "abcd/source/capture_preservation.h"
#include "../../../src/source/class_initializers.h"
#include "../../../src/source/class_initializer_file.h"
#include "../../../src/source/class_self.h"
#include "../../../src/source/class_definitions.h"
#include "../../../src/source/effect_order.h"
#include "../../../src/source/class_key_operands.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/evaluation_members.h"
#include "../../../src/source/instance_initialization.h"
#include "../../../src/source/method_performance.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/value_edits.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_environment.h"
#include "abcd/analysis/value_simplify.h"
#include "abcd/source/source_tree.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <array>
namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class AccessorCase { kValid, kWrongHome, kEscape, kNameFlag, kClassEscape, kPrototypeEscape, kBarrier, kUsedResult, kLaterClassUse, kLaterPrototypeUse, kPair, kEnvironment, kLaterBlock, kLaterPhi, kLaterLoop, kSplitInstall, kPureDiamond, kEffectDiamond, kPureLoop, kRepeatedInstall, kConditionalInstall, kBalancedEffects, kComputedPair, kConvertedPair };
enum class StaticTail { kNone, kValid, kSplit, kBarrier, kEscape, kWrongReceiver };
enum class KeyCase { kValid, kCopies, kBranchEffects, kLoop, kReversed, kObserved, kShared, kImplicit, kBypass, kProtected };

void InitializerCreationOrigin() {
  const abc::EntityOffset creator{70};
  const abc::CodeOffset original{61}, projected{25};
  const ValueFunctionCreation method{
      CreationKind::kMethod, {3}, 0, HomeObjectInput::kAccumulator, 2};
  const FunctionCreationSite site{{91}, creator, original,
      {method.kind, method.method, {method.length}, method.home_object, method.cache_slot}, {}};
  ValueProgram graph;
  graph.ops.push_back(ValueOp{.operation = method, .origin = {0}});
  graph.origins.push_back({{0}, original, {}});
  test::Check(MatchesInitializerCreation(graph, {0}, creator, &site));
  graph.origins.front().pc = projected;
  graph.origins.front().original = original;
  test::Check(MatchesInitializerCreation(graph, {0}, creator, &site));

  auto other = site;
  other.pc = projected;
  test::Check(!MatchesInitializerCreation(graph, {0}, creator, &other));
  other = site;
  other.creation.method = {4};
  test::Check(!MatchesInitializerCreation(graph, {0}, creator, &other));
  test::Check(!MatchesInitializerCreation(graph, {0}, abc::EntityOffset{71}, &site));
}

void InstanceInitializerResultUses() {
  using Op = abc::Opcode;
  const auto byte = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr auto call = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 1, {.this_slot = true}));
  const auto constructor = [&](std::initializer_list<std::uint8_t> tail, bool derived = false) {
    std::vector<std::uint8_t> bytes;
    if (derived) bytes = {byte(Op::kSUPERCALLTHISRANGE_IMM8_IMM8_V8), 0, 0, 0, byte(Op::kSTA_V8), 2};
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM8_IMM8), 0, 3,
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), 0, 2});
    bytes.insert(bytes.end(), tail);
    return test::Body(bytes);
  };
  auto observed = constructor({byte(Op::kNOP), byte(Op::kRETURN)});
  const auto refused = ProjectInstanceInitialization(observed, frame, {3});
  test::Check(std::get_if<InstanceInitializationError>(&refused) &&
      std::get<InstanceInitializationError>(refused) == InstanceInitializationError::kAccumulator);
  test::Check(observed.instructions.front().decoded.opcode == Op::kLDLEXVAR_IMM8_IMM8);
  auto ignored = constructor({byte(Op::kNOP), byte(Op::kLDUNDEFINED), byte(Op::kRETURN)});
  test::Check(std::get<std::size_t>(ProjectInstanceInitialization(ignored, frame, {3})) == 1);
  test::Check(ignored.instructions.front().decoded.opcode == Op::kNOP);
  auto jumped = constructor({byte(Op::kJMP_IMM8), 3, byte(Op::kRETURN), byte(Op::kRETURNUNDEFINED)});
  test::Check(std::get<std::size_t>(ProjectInstanceInitialization(jumped, frame, {3})) == 1);
  auto jumped_read = constructor({byte(Op::kJMP_IMM8), 3, byte(Op::kLDUNDEFINED), byte(Op::kRETURN)});
  test::Check(std::get<InstanceInitializationError>(ProjectInstanceInitialization(jumped_read, frame, {3})) ==
      InstanceInitializationError::kAccumulator);
  auto derived = constructor({byte(Op::kNOP), byte(Op::kRETURN)}, true);
  test::Check(std::get<InstanceInitializationError>(ProjectDerivedInstanceInitialization(derived, {3})) ==
      InstanceInitializationError::kAccumulator);
  auto ignored_derived = constructor({byte(Op::kNOP), byte(Op::kLDUNDEFINED), byte(Op::kRETURN)}, true);
  test::Check(std::get<std::size_t>(ProjectDerivedInstanceInitialization(ignored_derived, {3})) == 1);

  const PrivateConstructorInitialization captured = DerivedInitializerSlot{{3}};
  constexpr auto profile = abc::ProfileId::kDynamic2400;
  const auto source_constructor = constructor({byte(Op::kLDUNDEFINED), byte(Op::kRETURN)}, true);
  auto same = source_constructor;
  test::Check(std::get<InstanceInitializationError>(ProjectPrivateInstanceInitialization(
      same, frame, captured, CallableKind::kBaseConstructor, {3}, profile)) == InstanceInitializationError::kCall);
  test::Check(std::get<InstanceInitializationError>(ProjectPrivateInstanceInitialization(
      same, frame, captured, CallableKind::kDerivedConstructor, {4}, profile)) == InstanceInitializationError::kCall);
  auto wrong_receiver = source_constructor;
  auto initializer = std::ranges::find(wrong_receiver.instructions, Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8,
      [](const auto& site) { return site.decoded.opcode; });
  test::Check(initializer != wrong_receiver.instructions.end());
  initializer->decoded.operands[1].raw_bits = 1;
  test::Check(std::get<InstanceInitializationError>(ProjectPrivateInstanceInitialization(
      wrong_receiver, frame, captured, CallableKind::kDerivedConstructor, {3}, profile)) ==
      InstanceInitializationError::kReceiver);
  test::Check(initializer->decoded.opcode == Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8);
  test::Check(std::get<std::size_t>(ProjectPrivateInstanceInitialization(
      same, frame, captured, CallableKind::kDerivedConstructor, {3}, profile)) == 1);

  for (const std::uint8_t outer_depth : {1, 2}) {
    auto outer = constructor({byte(Op::kLDLEXVAR_IMM8_IMM8), outer_depth, 3,
        byte(Op::kSTA_V8), 1, byte(Op::kLDA_V8), 1, byte(Op::kRETURN)}, true);
    test::Check(std::get<InstanceInitializationError>(ProjectDerivedInstanceInitialization(outer, {3})) ==
        InstanceInitializationError::kDuplicate);
    test::Check(std::get<std::size_t>(ProjectPrivateInstanceInitialization(
        outer, frame, captured, CallableKind::kDerivedConstructor, {3}, profile)) == 1);
    const auto load = std::ranges::find(outer.instructions, Op::kLDLEXVAR_IMM8_IMM8,
        [](const auto& site) { return site.decoded.opcode; });
    test::Check(load != outer.instructions.end() && load->decoded.operands[0].raw_bits == outer_depth &&
        load->decoded.operands[1].raw_bits == 3);
  }
  auto observed_slot = constructor({byte(Op::kLDLEXVAR_IMM8_IMM8), 0, 3, byte(Op::kRETURN)}, true);
  test::Check(std::get<InstanceInitializationError>(ProjectPrivateInstanceInitialization(
      observed_slot, frame, captured, CallableKind::kDerivedConstructor, {3}, profile)) ==
      InstanceInitializationError::kDuplicate);
  test::Check(std::ranges::count_if(observed_slot.instructions, [](const auto& site) {
    return site.decoded.opcode == Op::kLDLEXVAR_IMM8_IMM8;
  }) == 2);

  auto base_outer = constructor({byte(Op::kLDLEXVAR_IMM8_IMM8), 1, 3, byte(Op::kRETURN)});
  test::Check(std::get<std::size_t>(ProjectInstanceInitialization(base_outer, frame, {3}, profile)) == 1);
  auto base_local = constructor({byte(Op::kNEWLEXENV_IMM8), 4,
      byte(Op::kLDUNDEFINED), byte(Op::kSTLEXVAR_IMM8_IMM8), 0, 3,
      byte(Op::kLDLEXVAR_IMM8_IMM8), 0, 3, byte(Op::kPOPLEXENV), byte(Op::kRETURN)});
  test::Check(std::get<std::size_t>(ProjectInstanceInitialization(base_local, frame, {3}, profile)) == 1);
  auto base_duplicate = constructor({byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDLEXVAR_IMM8_IMM8), 1, 3, byte(Op::kPOPLEXENV), byte(Op::kRETURN)});
  test::Check(std::get<InstanceInitializationError>(ProjectInstanceInitialization(
      base_duplicate, frame, {3}, profile)) == InstanceInitializationError::kDuplicate);
}

void CapturedDerivedInitializerOwnership() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto init = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8);
  constexpr auto guard = static_cast<std::uint16_t>(Op::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 3,
      {.this_slot = true, .new_target_slot = true, .function_slot = true}));
  constexpr auto profile = abc::ProfileId::kDynamic2400;
  const auto fixture = [&](bool split, bool copy, unsigned depth, abc::RegisterId receiver, bool effect) {
    std::vector<std::uint8_t> bytes{
        byte(Op::kNEWLEXENV_IMM8), 1,
        byte(Op::kLDA_V8), static_cast<std::uint8_t>(frame.this_value->value),
        byte(Op::kSTLEXVAR_IMM8_IMM8), 0, 0,
        byte(Op::kLDUNDEFINED), byte(Op::kSTA_V8), 0,
        byte(Op::kSUPERCALLTHISRANGE_IMM8_IMM8_V8), 0, 0, 0,
        byte(Op::kSTA_V8), 1, byte(Op::kLDLEXVAR_IMM8_IMM8), 0, 0,
        static_cast<std::uint8_t>(guard), static_cast<std::uint8_t>(guard >> 8), 1,
        byte(Op::kLDA_V8), 1, byte(Op::kSTLEXVAR_IMM8_IMM8), 0, 0};
    if (split) bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), 2});
    if (effect) bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 1, byte(Op::kCALLARG0_IMM8), 0});
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM8_IMM8), static_cast<std::uint8_t>(depth), 0});
    if (copy) bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 2, byte(Op::kLDA_V8), 2});
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(init), static_cast<std::uint8_t>(init >> 8), 0,
        static_cast<std::uint8_t>(receiver.value), byte(Op::kLDA_V8), 1, byte(Op::kRETURN)});
    return test::Body(bytes);
  };
  const auto project = [&](abc::MethodBody& body) {
    return ProjectDerivedInstanceInitialization(body, frame, {0}, profile);
  };
  for (const bool split : {false, true}) for (const bool copy : {false, true}) {
    auto body = fixture(split, copy, 1, {1}, false);
    test::Check(std::get<std::size_t>(project(body)) == 1);
    test::Check(std::ranges::none_of(body.instructions, [](const auto& site) {
      return site.decoded.opcode == Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8;
    }));
    test::Check(std::ranges::count_if(body.instructions, [](const auto& site) {
      return site.decoded.opcode == Op::kSTLEXVAR_IMM8_IMM8;
    }) == 2);
  }
  auto wrong_cell = fixture(false, false, 0, {1}, false);
  test::Check(std::get<InstanceInitializationError>(project(wrong_cell)) == InstanceInitializationError::kLoad);
  auto wrong_receiver = fixture(false, true, 1, {0}, false);
  test::Check(std::get<InstanceInitializationError>(project(wrong_receiver)) == InstanceInitializationError::kReceiver);
  auto observed = fixture(false, false, 1, {1}, true);
  test::Check(std::get<InstanceInitializationError>(project(observed)) == InstanceInitializationError::kPrefix);
}

void StaticPrivateWindowOwnership() {
  const PrivateNameWindow window{{4}, 2, 0, {}};
  const std::array<CapturedPrivateAccess, 2> fields{{
      {{7}, {2}, {{0}, {4}}, PrivateReceiver::kEntryThis, {{0}, {4}}, {}},
      {{7}, {9}, {{0}, {5}}, PrivateReceiver::kEntryThis, {{0}, {5}}, {}}}};
  test::Check(DefinesStaticPrivateWindow(window, fields));
  test::Check(!DefinesStaticPrivateWindow(window, std::span{fields}.first(1)));
  test::Check(!DefinesStaticPrivateWindow({{4}, 2, 1, {}}, fields));
  test::Check(!DefinesStaticPrivateWindow({{4}, 2, 0, LexicalSlot{6}}, fields));
  const auto reject = [&](auto change) {
    auto broken = fields;
    change(broken.back());
    test::Check(!DefinesStaticPrivateWindow(window, broken));
  };
  reject([](auto& field) { field.cell.depth = {1}; });
  reject([](auto& field) { field.cell.slot = {4}; });
  reject([](auto& field) { field.receiver = PrivateReceiver::kUnproved; });
  reject([](auto& field) { field.action = PrivateFieldAction::kRead; });
  reject([](auto& field) { field.method = {8}; });
  reject([](auto& field) { field.pc = {1}; });
}

void BaseInitializerPrefixControl() {
  using Op = abc::Opcode;
  const auto byte = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr auto call = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 2, {.this_slot = true}));
  // A catch covering later user code must not become a catch around CALLINIT.
  const std::vector<std::uint8_t> prefix{byte(Op::kNOP), byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
      static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), 0, 2,
      byte(Op::kLDA_V8), 2, byte(Op::kRETURN), byte(Op::kRETURN)};
  auto later = test::Body(prefix);
  later.tries.push_back({{7}, 3, 0, 1});
  later.handlers.push_back({{}, {10}, 1});
  auto covered = later;
  covered.tries.front().offset = {3};
  covered.tries.front().length = 7;
  test::Check(std::get<std::size_t>(ProjectInstanceInitialization(later, frame, {0})) == 2);
  test::Check(later.instructions[2].decoded.opcode == Op::kNOP && later.tries.front().offset.value == 7);
  test::Check(std::get<InstanceInitializationError>(ProjectInstanceInitialization(covered, frame, {0})) ==
      InstanceInitializationError::kReentry);
  test::Check(covered.instructions[2].decoded.opcode == Op::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8);
  const auto literal = [&](bool expose, std::uint8_t receiver) {
    std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1};
    if (expose) bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 1});
    else bytes.push_back(byte(Op::kLDUNDEFINED));
    bytes.insert(bytes.end(), {byte(Op::kLDA_V8), receiver,
        byte(Op::kSTLEXVAR_IMM4_IMM4), 0, byte(Op::kLDLEXVAR_IMM4_IMM4), 0,
        byte(Op::kSTA_V8), 0, byte(Op::kLDLEXVAR_IMM8_IMM8), 1, 0,
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), 0, 0,
        byte(Op::kRETURNUNDEFINED)});
    return FindBaseInstanceInitialization(test::Body(bytes), frame, {0});
  };
  test::Check(std::get<std::size_t>(literal(false, 2)) == 7);
  test::Check(std::get<InstanceInitializationError>(literal(true, 2)) == InstanceInitializationError::kCall);
  test::Check(std::get<InstanceInitializationError>(literal(false, 3)) == InstanceInitializationError::kReceiver);
  const auto spilled = [&](std::uint8_t receiver) {
    const std::array bytes{byte(Op::kNEWLEXENV_IMM8), std::uint8_t{1}, byte(Op::kLDA_V8), receiver,
        byte(Op::kSTLEXVAR_IMM4_IMM4), std::uint8_t{0}, byte(Op::kLDLEXVAR_IMM4_IMM4), std::uint8_t{0},
        byte(Op::kSTA_V8), std::uint8_t{0}, byte(Op::kLDLEXVAR_IMM8_IMM8), std::uint8_t{1}, std::uint8_t{0},
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), std::uint8_t{0}, std::uint8_t{0},
        byte(Op::kRETURNUNDEFINED)};
    return FindBaseInstanceInitialization(test::Body(bytes), frame, {0});
  };
  const auto ordered = [&](std::uint8_t object) {
    const std::array bytes{byte(Op::kNEWLEXENV_IMM8), std::uint8_t{1}, byte(Op::kLDA_V8), std::uint8_t{2},
        byte(Op::kSTLEXVAR_IMM4_IMM4), std::uint8_t{0}, byte(Op::kLDA_V8), object,
        byte(Op::kLDOBJBYNAME_IMM8_ID16), std::uint8_t{0}, std::uint8_t{13}, std::uint8_t{0},
        byte(Op::kLDLEXVAR_IMM4_IMM4), std::uint8_t{0}, byte(Op::kSTA_V8), std::uint8_t{0},
        byte(Op::kLDLEXVAR_IMM8_IMM8), std::uint8_t{1}, std::uint8_t{0},
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), std::uint8_t{0}, std::uint8_t{0},
        byte(Op::kRETURNUNDEFINED)};
    const auto body = test::Body(bytes);
    test::Check(std::get<InstanceInitializationError>(FindBaseInstanceInitialization(body, frame, {0})) ==
        InstanceInitializationError::kPrefix);
    return FindOrderedBaseInitialization(body, frame, {0}, abc::ProfileId::kDynamic2400);
  };
  const auto closure = [&](bool invoke, std::uint8_t receiver) {
    std::vector<std::uint8_t> bytes{
        byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kLDA_V8), receiver, byte(Op::kSTLEXVAR_IMM4_IMM4), 0,
        byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0, byte(Op::kSTA_V8), 1};
    if (invoke) bytes.insert(bytes.end(), {byte(Op::kCALLARG0_IMM8), 0});
    bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kSTA_V8), 0,
        byte(Op::kLDLEXVAR_IMM8_IMM8), 1, 0,
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), 0, 0,
        byte(Op::kRETURNUNDEFINED)});
    const auto body = test::Body(bytes);
    test::Check(std::get<InstanceInitializationError>(FindBaseInstanceInitialization(body, frame, {0})) ==
        InstanceInitializationError::kPrefix);
    return FindOrderedBaseInitialization(body, frame, {0}, abc::ProfileId::kDynamic2400);
  };
  test::Check(std::get<std::size_t>(closure(false, 2)) == 8);
  test::Check(std::get<InstanceInitializationError>(closure(true, 2)) == InstanceInitializationError::kPrefix);
  test::Check(std::get<InstanceInitializationError>(closure(false, 3)) == InstanceInitializationError::kReceiver);
  test::Check(std::get<std::size_t>(ordered(3)) == 8);
  test::Check(std::get<InstanceInitializationError>(ordered(2)) == InstanceInitializationError::kPrefix);
  test::Check(std::get<std::size_t>(spilled(2)) == 6);
  test::Check(std::get<InstanceInitializationError>(spilled(3)) == InstanceInitializationError::kReceiver);
  const auto find = [&](Op fallthrough, std::uint8_t branch_delta) {
    const std::array bytes{byte(Op::kLDA_V8), std::uint8_t{3}, byte(Op::kJEQZ_IMM8), branch_delta,
        byte(fallthrough), std::uint8_t{2}, byte(Op::kLDLEXVAR_IMM8_IMM8), std::uint8_t{0}, std::uint8_t{3},
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), std::uint8_t{0}, std::uint8_t{2},
        byte(Op::kRETURNUNDEFINED)};
    return FindBaseInstanceInitialization(test::Body(bytes), frame, {3});
  };
  test::Check(std::get<std::size_t>(find(Op::kLDA_V8, 4)) == 4);
  test::Check(std::get<InstanceInitializationError>(find(Op::kSTA_V8, 4)) == InstanceInitializationError::kReceiver);
  test::Check(std::get<InstanceInitializationError>(find(Op::kLDA_V8, 7)) == InstanceInitializationError::kReentry);
  test::Check(std::get<InstanceInitializationError>(find(Op::kLDA_V8, 254)) == InstanceInitializationError::kReentry);

  for (const auto allocation : {std::vector{byte(Op::kCREATEEMPTYOBJECT)},
                                std::vector{byte(Op::kCREATEEMPTYARRAY_IMM8), std::uint8_t{0}}}) {
    auto bytes = allocation;
    bytes.insert(bytes.end(), {byte(Op::kSTA_V8), 3, byte(Op::kLDLEXVAR_IMM8_IMM8), 0, 3,
        static_cast<std::uint8_t>(call), static_cast<std::uint8_t>(call >> 8), 0, 2,
        byte(Op::kLDA_V8), 3, byte(Op::kRETURN)});
    auto body = test::Body(bytes);
    test::Check(std::get<std::size_t>(ProjectInstanceInitialization(body, frame, {3})) == 3);
    test::Check(byte(body.instructions.front().decoded.opcode) == allocation.front());
  }
}
ValueProgram ImportKeyPhases(const abc::MethodBody& body, abc::ProfileId profile, const abc::FrameLayout& frame) {
  const auto flowed = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
  test::Check(std::holds_alternative<ExceptionFlow>(flowed));
  const auto& flow = std::get<ExceptionFlow>(flowed);

  const auto indexed = ExceptionSsa::Build(flow, frame.registers);
  test::Check(std::holds_alternative<ExceptionSsa>(indexed));
  const auto& ssa = std::get<ExceptionSsa>(indexed);
  const auto scopes = AnalyzeExceptionEnvironments(flow);
  test::Check(std::holds_alternative<EnvironmentFlow>(scopes));
  const auto types = ExceptionValueFlow::Build(flow, ssa, {}, PendingExceptionValues::kLanguage);
  test::Check(std::holds_alternative<ExceptionValueFlow>(types));
  const auto& facts = std::get<ExceptionValueFlow>(types);
  // The VM-only Hole input denotes an absent heritage clause.
  const auto verified = VerifyExceptionInputs(flow, ssa, std::get<EnvironmentFlow>(scopes), facts, nullptr, ExceptionInputDomain::kHoleTransport);
  test::Check(std::holds_alternative<ExceptionInputProof>(verified));
  auto imported = ImportPhasedValues({flow, ssa, std::get<EnvironmentFlow>(scopes), facts, std::get<ExceptionInputProof>(verified), frame});
  test::Check(std::holds_alternative<ValueProgram>(imported));
  return std::get<ValueProgram>(std::move(imported));
}
enum class SendableOrderCase {
  kDirect, kCopies, kWrongValue, kPublished, kReplacedHead, kInheritedSlot, kSlotRead,
  kNoInitializer, kNoInitializerWrongValue
};
void SendableInitializerOrder(SendableOrderCase kind) {
  const bool has_initializer = kind != SendableOrderCase::kNoInitializer &&
      kind != SendableOrderCase::kNoInitializerWrongValue;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](abc::Opcode code, std::initializer_list<std::uint8_t> args = {}) {
    const auto wire = static_cast<std::uint16_t>(code);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), args);
  };
  const auto push = [&] { emit(abc::Opcode::kCALLRUNTIME_NEWSENDABLEENV_PREF_IMM8, {2}); };
  push();
  if (kind == SendableOrderCase::kInheritedSlot) push();
  emit(abc::Opcode::kLDHOLE);
  emit(abc::Opcode::kSTA_V8, {0});
  emit(abc::Opcode::kCALLRUNTIME_DEFINESENDABLECLASS_PREF_IMM16_ID16_ID16_IMM16_V8,
      {0, 0, 7, 0, 9, 0, 0, 0, 0});
  emit(abc::Opcode::kSTA_V8, {1});
  if (kind == SendableOrderCase::kPublished) emit(abc::Opcode::kSTMODULEVAR_IMM8, {0});
  if (kind == SendableOrderCase::kReplacedHead) {
    push();
    emit(abc::Opcode::kLDA_V8, {1});
  }
  if (kind == SendableOrderCase::kCopies) {
    emit(abc::Opcode::kJMP_IMM8, {2});
    emit(abc::Opcode::kLDA_V8, {1});
    emit(abc::Opcode::kSTA_V8, {2});
    emit(abc::Opcode::kLDA_V8, {2});
  }
  if (kind == SendableOrderCase::kWrongValue || kind == SendableOrderCase::kNoInitializerWrongValue)
    emit(abc::Opcode::kLDUNDEFINED);
  const auto store_pc = bytes.size();
  emit(abc::Opcode::kCALLRUNTIME_STSENDABLEVAR_PREF_IMM4_IMM4,
      {static_cast<std::uint8_t>(kind == SendableOrderCase::kInheritedSlot ? 0x11 : 0x10)});
  if (kind == SendableOrderCase::kSlotRead)
    emit(abc::Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4, {0x10});
  if (has_initializer) {
    emit(abc::Opcode::kLDA_V8, {1});
    emit(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8, {0, 11, 0, 0});
    emit(abc::Opcode::kCALLTHIS0_IMM8_V8, {0, 1});
  }
  emit(abc::Opcode::kRETURNUNDEFINED);

  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 0, {}));
  const auto graph = ImportKeyPhases(test::Body(bytes), abc::ProfileId::kDynamic1206, frame);
  const auto found = std::get<ClassInitializerCalls>(FindClassInitializerCalls(graph));
  test::Check(found.calls.size() == static_cast<std::size_t>(has_initializer));
  const auto modules = std::make_shared<const ValueEnvironments>(
      std::get<ValueEnvironments>(BuildPhasedSendableEnvironments(graph)));
  if (has_initializer)
    test::Check(std::get<ClassInitializerError>(ProjectClassMembers(graph, found.calls)) ==
        ClassInitializerError::kFlow);
  const auto projected = ProjectClassMembers(graph, found.calls, {}, nullptr, {}, modules.get());
  auto evaluated = BuildPhasedEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, found.calls,
      ClosureWrites::kUnknown, {}, {}, nullptr, nullptr, {}, {}, {}, {}, PhaseSelectionPlacement::kExpression,
      EvaluationPlan::CellCoverage::kAccesses, ReceiverUses::kMemberReference, nullptr, modules);
  const auto* refusal = std::get_if<EvaluationFailure>(&evaluated);
  if (kind == SendableOrderCase::kWrongValue || kind == SendableOrderCase::kPublished ||
      kind == SendableOrderCase::kReplacedHead || kind == SendableOrderCase::kSlotRead) {
    test::Check(std::get<ClassInitializerError>(projected) == ClassInitializerError::kFlow);
    test::Check(refusal && refusal->kind == EvaluationError::kOwnership);
    return;
  }
  test::Check(std::holds_alternative<ClassProjection>(projected));
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  auto& schedule = std::get<EvaluationPlan>(evaluated);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, schedule)));
  const auto& projection = std::get<ClassProjection>(projected);
  if (kind == SendableOrderCase::kNoInitializerWrongValue) {
    test::Check(projection.sendable_stores.empty());
    return;
  }
  const auto& owners = projection.owners;
  test::Check(projection.sendable_stores.size() == 1);
  const auto& store = projection.sendable_stores.front();
  if (has_initializer) {
    test::Check(owners[found.calls[0].method.value] == found.calls[0].creation &&
        owners[found.calls[0].call.value] == found.calls[0].creation);
    test::Check(store.creation == found.calls[0].creation && store.initializer_call == found.calls[0].call);
  } else test::Check(!store.initializer_call);
  test::Check((owners.empty() || !owners[store.store.value]) &&
      graph.origins[graph.ops[store.store.value].origin.value].pc.value == store_pc);
  test::Check(store.environment == modules->flow.allocations.front().environment && store.slot == LexicalSlot{1});
  test::Check(schedule.operations[store.store.value].kind == EvaluationKind::kRoot);
  for (const auto& allocation : modules->flow.allocations)
    test::Check(schedule.operations[allocation.instruction].kind == EvaluationKind::kRoot);
  auto& witness = schedule.class_projection.sendable_stores.front();
  const auto slot = witness.slot;
  witness.slot = LexicalSlot{0};
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, schedule)));
  witness.slot = slot;
  auto& placement = schedule.operations[store.store.value];
  placement.kind = EvaluationKind::kElidedPure;
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, schedule)));
}
std::uint64_t SendableClassStoreScale(std::uint16_t count, bool early_read = false) {
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](abc::Opcode code, std::initializer_list<std::uint8_t> args = {}) {
    const auto wire = static_cast<std::uint16_t>(code);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), args);
  };
  const auto lo = [](std::uint16_t value) { return static_cast<std::uint8_t>(value); };
  const auto hi = [](std::uint16_t value) { return static_cast<std::uint8_t>(value >> 8); };
  if (early_read) emit(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 11, 0});
  emit(abc::Opcode::kCALLRUNTIME_WIDENEWSENDABLEENV_PREF_IMM16, {lo(count), hi(count)});
  for (std::uint16_t slot = 0; slot < count; ++slot) {
    emit(abc::Opcode::kLDHOLE);
    emit(abc::Opcode::kSTA_V8, {0});
    emit(abc::Opcode::kCALLRUNTIME_DEFINESENDABLECLASS_PREF_IMM16_ID16_ID16_IMM16_V8,
        {0, 0, lo(slot), hi(slot), 9, 0, 0, 0, 0});
    emit(abc::Opcode::kCALLRUNTIME_WIDESTSENDABLEVAR_PREF_IMM16_IMM16,
        {0, 0, lo(slot), hi(slot)});
  }
  emit(abc::Opcode::kRETURNUNDEFINED);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 0, {}));
  const auto graph = ImportKeyPhases(test::Body(bytes), abc::ProfileId::kDynamic1206, frame);
  const auto topology = std::get<ValueEnvironments>(BuildPhasedSendableEnvironments(graph));
  const auto projection = std::get<ClassProjection>(ProjectClassMembers(graph, {}, {}, nullptr, {},
      &topology, ClassStorageSource::kModulePrologue));
  auto storage = std::get<NativeModuleClassStorage>(NativeModuleClassStorage::Build(graph, topology, {}));
  test::Check(storage.Allocation() == projection.sendable_allocation);
  if (count == 1) {
    const auto other_graph = graph;
    const auto other_topology = std::get<ValueEnvironments>(BuildPhasedSendableEnvironments(graph));
    test::Check(!storage.Matches(other_graph, topology) && !storage.Matches(graph, other_topology));
    test::Check(std::get<ClassInitializerError>(ProjectClassMembers(other_graph, {}, {}, nullptr, {},
        &topology, ClassStorageSource::kModulePrologue, nullptr, {}, &storage)) == ClassInitializerError::kInput);
  }
  const auto reused = std::get<ClassProjection>(ProjectClassMembers(graph, {}, {}, nullptr, {},
      &topology, ClassStorageSource::kModulePrologue, nullptr, {}, &storage));
  test::Check(reused.owners == projection.owners && reused.sendable_stores == projection.sendable_stores &&
      reused.sendable_allocation == projection.sendable_allocation);
  test::Check(projection.sendable_stores.size() == count);
  // A standalone projection cannot discharge the record's reader census.
  // Both fresh and retained storage must carry that same pending obligation.
  const auto record = std::get<ClassProjection>(ProjectClassMembers(graph, {}, {}, nullptr, {},
      &topology, ClassStorageSource::kRecord));
  auto retained = std::get<NativeModuleClassStorage>(NativeModuleClassStorage::Build(graph, topology, {}));
  const auto cached = std::get<ClassProjection>(ProjectClassMembers(graph, {}, {}, nullptr, {},
      &topology, ClassStorageSource::kRecord, nullptr, {}, &retained));
  test::Check(record.sendable_allocation == OpId{topology.flow.allocations.front().instruction});
  test::Check(record.requires_unobserved_head == early_read &&
      cached.requires_unobserved_head == record.requires_unobserved_head &&
      cached.sendable_allocation == record.sendable_allocation && cached.owners == record.owners);
  if (early_read) test::Check(!projection.sendable_allocation);
  else test::Check(projection.sendable_allocation == OpId{topology.flow.allocations.front().instruction});
  for (std::uint16_t slot = 0; slot < count; ++slot) {
    const auto& store = projection.sendable_stores[slot];
    const auto& creation = std::get<ValueClassCreation>(graph.ops[store.creation.value].operation);
    test::Check(store.slot == LexicalSlot{slot} && creation.constructor.value == slot &&
        !store.initializer_call);
    if (!early_read) test::Check(projection.owners[store.store.value] == store.creation);
  }
  return projection.owners.size();
}
void NativeSendableClassAliases() {
  enum class Alias { kAdjacent, kReordered, kObservedBetween, kOverwrite, kInitialized, kObservedAfterInitializer };
  for (const auto form : {Alias::kAdjacent, Alias::kReordered, Alias::kObservedBetween,
      Alias::kOverwrite, Alias::kInitialized, Alias::kObservedAfterInitializer}) {
    std::vector<std::uint8_t> bytes;
    const auto emit = [&](abc::Opcode code, std::initializer_list<std::uint8_t> args = {}) {
      const auto wire = static_cast<std::uint16_t>(code);
      bytes.push_back(static_cast<std::uint8_t>(wire));
      if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
      bytes.insert(bytes.end(), args);
    };
    const std::uint8_t first = form == Alias::kReordered ? 0 : 0x10;
    const std::uint8_t last = form == Alias::kOverwrite ? first : first ^ 0x10;
    emit(abc::Opcode::kCALLRUNTIME_NEWSENDABLEENV_PREF_IMM8, {2});
    emit(abc::Opcode::kLDHOLE);
    emit(abc::Opcode::kSTA_V8, {0});
    emit(abc::Opcode::kCALLRUNTIME_DEFINESENDABLECLASS_PREF_IMM16_ID16_ID16_IMM16_V8,
        {0, 0, 9, 0, 10, 0, 0, 0, 0});
    emit(abc::Opcode::kSTA_V8, {1});
    emit(abc::Opcode::kCALLRUNTIME_STSENDABLEVAR_PREF_IMM4_IMM4, {first});
    const bool has_initializer = form == Alias::kInitialized || form == Alias::kObservedAfterInitializer;
    if (has_initializer) {
      emit(abc::Opcode::kLDA_V8, {1});
      emit(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8, {0, 11, 0, 0});
      emit(abc::Opcode::kCALLTHIS0_IMM8_V8, {0, 1});
    }
    if (form == Alias::kObservedBetween || form == Alias::kObservedAfterInitializer)
      emit(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 11, 0});
    emit(abc::Opcode::kLDA_V8, {1});
    emit(abc::Opcode::kCALLRUNTIME_STSENDABLEVAR_PREF_IMM4_IMM4, {last});
    emit(abc::Opcode::kRETURNUNDEFINED);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 0, {}));
    const auto graph = ImportKeyPhases(test::Body(bytes), abc::ProfileId::kDynamic1206, frame);
    const auto topology = std::get<ValueEnvironments>(BuildPhasedSendableEnvironments(graph));
    const auto calls = std::get<ClassInitializerCalls>(FindClassInitializerCalls(graph));
    test::Check(calls.calls.size() == static_cast<std::size_t>(has_initializer));
    const auto projection = std::get<ClassProjection>(ProjectClassMembers(graph, calls.calls, {}, nullptr, {},
        &topology, ClassStorageSource::kModulePrologue, &calls));
    auto storage = std::get<NativeModuleClassStorage>(
        NativeModuleClassStorage::Build(graph, topology, calls.calls));
    const auto reused = std::get<ClassProjection>(ProjectClassMembers(graph, calls.calls, {}, nullptr, {},
        &topology, ClassStorageSource::kModulePrologue, &calls, {}, &storage));
    test::Check(reused.owners == projection.owners && reused.sendable_stores == projection.sendable_stores &&
                reused.sendable_allocation == projection.sendable_allocation);
    const bool admitted = form == Alias::kAdjacent || form == Alias::kReordered || form == Alias::kInitialized;
    test::Check(projection.sendable_stores.size() == 2);
    test::Check(projection.sendable_allocation.has_value() == admitted);
    if (!admitted) continue;
    const auto& a = projection.sendable_stores.front();
    const auto& b = projection.sendable_stores.back();
    test::Check(a.creation == b.creation && a.store != b.store && a.slot != b.slot);
    test::Check(projection.owners[a.store.value] == a.creation && projection.owners[b.store.value] == b.creation);
    if (has_initializer) test::Check(a.initializer_call == calls.calls.front().call && !b.initializer_call);
  }
}
void SendableReadSchedule() {
  const auto byte = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr auto slot_load = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4);
  constexpr auto class_load = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_LDSENDABLECLASS_PREF_IMM16);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 0, {}));
  const auto graph = ImportKeyPhases(test::Body({
      static_cast<std::uint8_t>(slot_load), static_cast<std::uint8_t>(slot_load >> 8), 0,
      static_cast<std::uint8_t>(class_load), static_cast<std::uint8_t>(class_load >> 8), 1, 0,
      byte(abc::Opcode::kRETURN)}), abc::ProfileId::kDynamic1206, frame);
  const auto evaluated = BuildPhasedEvaluationPlan(graph);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& schedule = std::get<EvaluationPlan>(evaluated);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, schedule)));
  std::size_t reads = 0;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (!std::holds_alternative<SendableLoad>(op.operation) &&
        !std::holds_alternative<SendableClassLoad>(op.operation)) continue;
    ++reads;
    const auto shape = DescribeEvaluation(op.operation);
    test::Check(shape && shape->expression && shape->source == SourceEvaluation::kDirect);
    test::Check(OrderedEvaluation(op));
    test::Check(schedule.operations[i].kind == EvaluationKind::kRoot ||
        schedule.operations[i].kind == EvaluationKind::kInline);
  }
  test::Check(reads == 2);
}
void PhasedPrototype(bool observed) {
  using O = abc::Opcode;
  const auto op = [](O value) { return static_cast<std::uint8_t>(value); };
  std::vector<std::uint8_t> bytes{
    op(O::kLDHOLE), op(O::kSTA_V8), 0,
    op(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 7, 0, 9, 0, 0, 0, 0,
    op(O::kSTA_V8), 1, op(O::kLDA_V8), 1, op(O::kLDOBJBYNAME_IMM8_ID16), 0, 13, 0,
    op(O::kSTA_V8), 2, op(O::kLDA_V8), 2};
  if (observed) bytes.insert(bytes.end(), {op(O::kSTMODULEVAR_IMM8), 0});
  bytes.push_back(op(O::kRETURNUNDEFINED));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 0, {}));
  const auto graph = ImportKeyPhases(test::Body(bytes), abc::ProfileId::kDynamic1301, frame);
  const auto reads = std::get<ClassPrototypeReads>(FindClassPrototypeReads(graph));
  test::Check(reads.reads.size() == 1);
  const auto& read = reads.reads.front();
  test::Check(graph.values[graph.ops[read.read.value].result->value].first_use.has_value());
  const auto result = std::get<ClassProjection>(ProjectClassMembers(graph, {}, {}, nullptr, reads.reads));
  test::Check(result.prototypes.size() == (observed ? 0U : 1U));
  test::Check(result.owners[read.read.value] == (observed ? std::nullopt : std::optional{read.creation}));
}
void PhasedPrototypeObservations() {
  enum class Publication { kNone, kBeforeInstallation, kAfterInstallation };
  for (const auto publication : {Publication::kNone, Publication::kBeforeInstallation,
                                 Publication::kAfterInstallation}) {
    std::vector<std::uint8_t> bytes;
    const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
    const auto load = [&](std::uint8_t reg) { op(abc::Opcode::kLDA_V8); bytes.push_back(reg); };
    const auto save = [&](std::uint8_t reg) { op(abc::Opcode::kSTA_V8); bytes.push_back(reg); };
    const auto publish = [&] {
      load(3); op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    };
    op(abc::Opcode::kLDHOLE); save(0);
    op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
    bytes.insert(bytes.end(), {0, 7, 0, 9, 0, 0, 0, 0}); save(1);
    load(1); op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    bytes.insert(bytes.end(), {0, 13, 0}); save(2);
    load(2); save(3);
    if (publication == Publication::kBeforeInstallation) publish();
    load(3); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
    bytes.insert(bytes.end(), {0, 11, 0, 0}); save(4);
    op(abc::Opcode::kLDUNDEFINED); save(5);
    op(abc::Opcode::kLDA_STR_ID16); bytes.insert(bytes.end(), {15, 0}); save(6);
    op(abc::Opcode::kLDFALSE);
    op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
    bytes.insert(bytes.end(), {2, 6, 4, 5});
    if (publication == Publication::kAfterInstallation) publish();
    op(abc::Opcode::kRETURNUNDEFINED);

    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(7, 0, {}));
    const auto graph = ImportKeyPhases(test::Body(bytes), abc::ProfileId::kDynamic1206, frame);
    const auto sites = std::get<ClassDefinitionSites>(FindClassDefinitions(graph));
    test::Check(sites.sites.size() == 1 && sites.sites.front().prototype);
    const auto& site = sites.sites.front();
    const auto projected = ProjectClassDefinitions(graph, sites.sites);
    if (publication == Publication::kBeforeInstallation) {
      test::Check(std::get<ClassDefinitionError>(projected) == ClassDefinitionError::kFlow);
      continue;
    }
    const auto& owners = std::get<ClassDefinitionProjection>(projected).owners;
    test::Check(owners[site.definition.value] == site.creation);
    const auto expected = publication == Publication::kNone ? std::optional{site.creation} : std::nullopt;
    test::Check(owners[site.prototype->value] == expected);
  }
}
void PhasedStoredInitializer(abc::ProfileId profile, unsigned copies, bool escapes) {
  using Op = abc::Opcode;
  const auto byte = [](Op opcode) { return static_cast<std::uint8_t>(opcode); };
  std::vector<std::uint8_t> bytes{
      byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDHOLE), byte(Op::kSTA_V8), 0,
      byte(Op::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8),
      0, 7, 0, 9, 0, 0, 0, 0,
      byte(Op::kSTA_V8), 1,
      byte(Op::kLDOBJBYNAME_IMM8_ID16), 0, 13, 0,
      byte(Op::kSTA_V8), 2,
      byte(Op::kLDA_V8), 2,
      byte(Op::kDEFINEMETHOD_IMM8_ID16_IMM8), 0, 11, 0, 0,
      byte(Op::kSTA_V8), 3};
  for (unsigned i = 0; i < copies; ++i)
    bytes.insert(bytes.end(), {byte(Op::kJMP_IMM8), 2,
        byte(Op::kLDA_V8), 3, byte(Op::kSTA_V8), 3});
  if (escapes) bytes.insert(bytes.end(), {byte(Op::kSTMODULEVAR_IMM8), 0});
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), 3,
      byte(Op::kSTLEXVAR_IMM4_IMM4), 0, byte(Op::kPOPLEXENV),
      byte(Op::kLDA_V8), 1, byte(Op::kRETURN)});
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 0, {}));
  const auto graph = ImportKeyPhases(test::Body(bytes), profile, frame);
  const auto facts = std::get<ClassInitializerCalls>(FindClassInitializerCalls(graph));
  test::Check(facts.calls.empty());
  if (escapes) {
    test::Check(facts.instances.empty());
    return;
  }
  test::Check(facts.instances.size() == 1);
  const auto& field = facts.instances.front();
  test::Check(field.prototype && field.prototype_home && field.slot.depth.value == 0);
  const auto projected = ProjectClassMembers(graph, {}, {}, nullptr, {}, nullptr,
      ClassStorageSource::kExplicit, &facts);
  const auto& owners = std::get<ClassProjection>(projected).owners;
  test::Check(owners[field.method.value] == field.creation);
  test::Check(owners[field.store.value] == field.creation);
  test::Check(owners[field.prototype->value] == field.creation);
}
void DerivedClassKeys(bool dynamic, bool prototype) {
  using O = abc::Opcode;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](O op, std::initializer_list<std::uint8_t> operands) {
    const auto code = static_cast<std::uint16_t>(op);
    bytes.push_back(static_cast<std::uint8_t>(code));
    if (code >> 8) bytes.push_back(static_cast<std::uint8_t>(code >> 8));
    bytes.insert(bytes.end(), operands);
  };
  // The superclass is unknown. One dynamic key among literals is enough
  // to make its validation order observable.
  for (std::uint8_t i : {0, 1}) {
    if (dynamic && i == 1) emit(O::kLDA_V8, {5});
    else emit(O::kLDA_STR_ID16, {i, 0});
    emit(O::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE, {});
    emit(O::kSTA_V8, {i});
  }
  emit(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8, {0, 7, 0, 9, 0, 0, 0, 4});
  emit(O::kSTA_V8, {2});
  if (prototype) emit(O::kLDOBJBYNAME_IMM8_ID16, {0, 13, 0});
  emit(O::kSTA_V8, {3});
  for (std::uint8_t i : {0, 1}) {
    emit(O::kLDA_V8, {3});
    emit(O::kDEFINEMETHOD_IMM8_ID16_IMM8, {0, 11, 0, 0});
    emit(O::kSTOWNBYVALUEWITHNAMESET_IMM8_V8_V8, {0, 3, i});
  }
  emit(O::kLDA_V8, {2});
  emit(O::kRETURN, {});
  const auto body = test::Body(bytes);
  const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 6));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, 4, 2));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 2, {}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  EvaluationPlan plan;
  plan.class_definitions = std::get<ClassDefinitionSites>(FindClassDefinitions(graph)).sites;
  plan.class_projection = std::get<ClassProjection>(ProjectClassMembers(graph, {}, plan.class_definitions));
  const ClassKeyOperands keys(graph, plan, ClassKeyDiagnostics::kRetain);
  test::Check(plan.class_projection.key_evaluations.size() == 2);
  for (const auto& key : plan.class_projection.key_evaluations) {
    const auto* refusal = keys.Refusal(key.conversion, FamilySourceDestination::kCommonJs);
    constexpr auto js = FamilySourceDestination::kCommonJs;
    if (dynamic && prototype) {
      test::Check(!refusal && keys.Timing(key.creation, js) == ClassKeyTiming::kSaved);
      test::Check(keys.Timing(key.creation, FamilySourceDestination::kArkTsModule) == ClassKeyTiming::kArk);
      auto legacy = plan;
      legacy.call_spread_contract = SourceContract::kLanguageSourceV9;
      const ClassKeyOperands unsupported(graph, legacy, ClassKeyDiagnostics::kRetain);
      test::Check(unsupported.Refusal(key.conversion, js));
    } else if (!prototype) {
      test::Check(refusal && refusal->heritage_order == dynamic &&
          refusal->static_installation_order == !prototype);
    } else {
      test::Check(!refusal && keys.Timing(key.creation, js) == ClassKeyTiming::kPortable);
    }
  }
}
std::uint64_t ComputedKeys(KeyCase change, unsigned classes = 1) {
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code, bool prefixed = false) {
    const auto wire = static_cast<std::uint16_t>(code);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (prefixed) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
  };
  const auto save = [&](std::uint8_t r) { op(abc::Opcode::kSTA_V8); bytes.push_back(r); };
  const auto load = [&](std::uint8_t r) { op(abc::Opcode::kLDA_V8); bytes.push_back(r); };
  op(abc::Opcode::kLDHOLE); save(0);
  for (unsigned c = 0; c < classes; ++c) {
    const auto start = bytes.size();
    op(abc::Opcode::kLDTRUE);
    op(abc::Opcode::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE, true); save(2);
    if (change == KeyCase::kCopies) {
      op(abc::Opcode::kJMP_IMM8); bytes.push_back(2);
      load(2); save(4);
    }
    if (change == KeyCase::kObserved) {
      op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    }
    if (change == KeyCase::kBranchEffects || change == KeyCase::kBypass) {
      load(5); op(abc::Opcode::kJEQZ_IMM8); bytes.push_back(3);
      op(change == KeyCase::kBypass ? abc::Opcode::kRETURNUNDEFINED : abc::Opcode::kDEBUGGER);
    }
    op(abc::Opcode::kLDNULL);
    if (change != KeyCase::kImplicit) op(abc::Opcode::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE, true);
    save(3);
    op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
    bytes.insert(bytes.end(), {0, 7, 0, 9, 0, 0, 0, 0}); save(1);
    const auto install = [&](std::uint8_t key) {
      load(1); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
      bytes.insert(bytes.end(), {0, 11, 0, 0});
      op(abc::Opcode::kSTOWNBYVALUEWITHNAMESET_IMM8_V8_V8);
      bytes.insert(bytes.end(), {0, 1, key});
    };
    install(change == KeyCase::kReversed ? 3 : change == KeyCase::kCopies ? 4 : 2);
    install(change == KeyCase::kReversed || change == KeyCase::kShared ? 2 : 3);
    if (change == KeyCase::kLoop) {
      load(5);
      const auto branch = bytes.size();
      op(abc::Opcode::kJNEZ_IMM8);
      bytes.push_back(static_cast<std::uint8_t>(-static_cast<int>(branch - start)));
    }
  }
  load(1); op(abc::Opcode::kRETURN);
  const auto throw_pc = static_cast<std::uint32_t>(bytes.size());
  if (change == KeyCase::kProtected) op(abc::Opcode::kTHROW_PREF_NONE, true);
  auto body = test::Body(bytes);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 1, {}));
  auto graph = [&] {
    if (change == KeyCase::kProtected) {
      abc::TryRegion region;
      region.length = throw_pc;
      region.handler_count = 1;
      body.tries.push_back(region);
      abc::CatchHandler handler;
      handler.offset = {throw_pc};
      handler.length = body.instructions.back().decoded.size;
      body.handlers.push_back(handler);
      return ImportKeyPhases(body, profile, frame);
    }
    const auto semantic = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, 6));
    const auto input = std::get<SemanticProof>(VerifySemanticSource(body, semantic, 5, 1));
    auto values = std::get<ValueProgram>(ImportNormalValues(body, semantic, input, frame));
    test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(values, values.revision)));
    return values;
  }();
  const auto found = FindClassDefinitions(graph);
  test::Check(std::holds_alternative<ClassDefinitionSites>(found));
  const auto& sites = std::get<ClassDefinitionSites>(found);
  test::Check(sites.sites.size() == 2 * classes);
  const auto projected = ProjectClassMembers(graph, {}, sites.sites);
  test::Check(std::holds_alternative<ClassProjection>(projected));
  const auto& projection = std::get<ClassProjection>(projected);
  const bool valid = change == KeyCase::kValid || change == KeyCase::kCopies ||
      change == KeyCase::kBranchEffects || change == KeyCase::kLoop || change == KeyCase::kProtected;
  test::Check(projection.key_evaluations.size() == (valid ? 2 * classes : 0));
  for (std::size_t i = 0; i < projection.key_evaluations.size(); ++i) {
    const auto& key = projection.key_evaluations[i];
    test::Check(key.creation == sites.sites[i].creation && key.definition == sites.sites[i].definition);
    test::Check(key.key == std::get<ComputedMemberKey>(sites.sites[i].key).use);
    const auto& conversion = graph.ops[key.conversion.value];
    test::Check(key.input == conversion.first_use && !projection.owners[key.conversion.value]);
    test::Check(std::get<ValueUnary>(conversion.operation).op == UnaryOperator::kToPropertyKey);
    if (change == KeyCase::kProtected) {
      test::Check(key.phases && key.phases->handler && key.phases->handler->dispatch.handler_pc.value == throw_pc);
      test::Check(graph.phases[key.phases->commit.value].phase == ExceptionPhase::kCommit);
    } else test::Check(!key.phases);
  }
  if (classes == 1 && (change == KeyCase::kValid || change == KeyCase::kCopies ||
      change == KeyCase::kLoop || change == KeyCase::kBranchEffects)) {
    auto evaluated = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
        ClosureWrites::kUnknown, sites.sites);
    if (change == KeyCase::kBranchEffects) {
      // The keys still have a unique consumer, but the debugger event between
      // them must stay outside the class's operand evaluation interval.
      const auto* refusal = std::get_if<EvaluationFailure>(&evaluated);
      test::Check(refusal && *refusal == EvaluationError::kOrder);
    } else {
      test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
      auto& plan = std::get<EvaluationPlan>(evaluated);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
      for (const auto& key : projection.key_evaluations) {
        const auto& placement = plan.operations[key.conversion.value];
        test::Check(placement.kind == EvaluationKind::kInline && placement.consumer == key.key);
      }
      const auto& key = projection.key_evaluations.front();
      plan.operations[key.conversion.value].consumer = key.input;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
    }
  }
  return projection.owners.size();
}
void MixedMembers(std::optional<std::uint8_t> setter_length = {}) {
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t n) { bytes.push_back(n); bytes.push_back(n >> 8); };
  const auto save = [&](std::uint8_t r) { op(abc::Opcode::kSTA_V8); bytes.push_back(r); };
  const auto load = [&](std::uint8_t r) { op(abc::Opcode::kLDA_V8); bytes.push_back(r); };
  op(abc::Opcode::kLDHOLE); save(0);
  for (const bool object : {false, true}) {
    if (object) op(abc::Opcode::kCREATEEMPTYOBJECT);
    else {
      op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
      bytes.push_back(0); word(7); word(9); word(0); bytes.push_back(0);
    }
    save(1);
    op(abc::Opcode::kLDA_STR_ID16); word(15); save(2);
    load(1); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
    bytes.push_back(0); word(11); bytes.push_back(setter_length.value_or(0));
    save(setter_length ? 4 : 3);
    op(abc::Opcode::kLDUNDEFINED); save(setter_length ? 3 : 4);
    op(abc::Opcode::kLDFALSE); op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
    bytes.insert(bytes.end(), {1, 2, 3, 4});
  }
  load(1); op(abc::Opcode::kRETURN);
  const auto body = test::Body(bytes);
  const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 5));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, 5, 0));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 0, {}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto classes = std::get<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kClass));
  const auto objects = std::get<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kObject));
  if (setter_length && *setter_length > 1) {
    test::Check(classes.sites.empty() && objects.sites.empty());
    return;
  }
  const auto member_kind = setter_length ? abc::ClassMethodKind::kSetter : abc::ClassMethodKind::kGetter;
  test::Check(classes.sites.size() == 1 && objects.sites.size() == 1);
  test::Check(classes.sites.front().Method(member_kind).has_value());
  test::Check(objects.sites.front().Method(member_kind).has_value());
  const std::array functions{FunctionBinding{*objects.sites.front().Method(member_kind), {1}}};
  const auto evaluated = BuildEvaluationPlan(graph, IncomingCells::kReject, functions, {}, {}, {},
      ClosureWrites::kUnknown, classes.sites, {}, {}, nullptr, {}, {}, nullptr, {}, objects.sites);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& plan = std::get<EvaluationPlan>(evaluated);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
  for (const auto* sites : {&classes, &objects}) {
    const auto& site = sites->sites.front();
    test::Check(plan.member_owners[site.definition.value] == site.creation);
    auto damaged = plan; damaged.member_owners[site.definition.value].reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, damaged)));
  }
}

enum class ObjectFieldFlow { kDirect, kCopies, kGuardedChoice, kUnrelatedGuard, kExtraEffect, kEarlyEscape };
std::uint64_t ObjectFieldSelections(unsigned count, ObjectFieldFlow flow) {
  constexpr std::uint8_t kHome = 0, kKey = 1, kGetter = 2, kSetter = 3, kValue = 4;
  constexpr std::uint8_t kLocals = 5, kCondition = 5, kLeft = 6, kRight = 7;
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t value) { bytes.push_back(value); bytes.push_back(value >> 8); };
  const auto save = [&](std::uint8_t reg) { op(abc::Opcode::kSTA_V8); bytes.push_back(reg); };
  const auto load = [&](std::uint8_t reg) { op(abc::Opcode::kLDA_V8); bytes.push_back(reg); };
  const auto branch = [&](abc::Opcode code) {
    const auto start = bytes.size();
    op(code); bytes.push_back(0);
    return start;
  };
  const auto land = [&](std::size_t start) {
    test::Check(bytes.size() - start <= 127);
    bytes[start + 1] = bytes.size() - start;
  };
  const auto read = [&](std::uint8_t reg) {
    load(reg);
    op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13);
    if (flow == ObjectFieldFlow::kCopies) {
      save(kValue);
      land(branch(abc::Opcode::kJMP_IMM8));
      load(kValue);
    }
  };
  const bool guarded = flow == ObjectFieldFlow::kGuardedChoice || flow == ObjectFieldFlow::kUnrelatedGuard;
  if (guarded) {
    op(abc::Opcode::kNEWLEXENV_IMM8); bytes.push_back(1);
    load(kCondition); op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); bytes.push_back(0);
  }
  op(abc::Opcode::kCREATEEMPTYOBJECT); save(kHome);
  for (unsigned i = 0; i < count; ++i) {
    if (guarded) {
      // The guard must check the actual predicate through its copies.
      op(abc::Opcode::kLDLEXVAR_IMM4_IMM4); bytes.push_back(0); save(kValue);
      load(flow == ObjectFieldFlow::kUnrelatedGuard ? kRight : kValue);
      word(static_cast<std::uint16_t>(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16));
      word(14); load(kValue);
    } else load(kCondition);
    const auto other = branch(abc::Opcode::kJEQZ_IMM8);
    if (flow == ObjectFieldFlow::kEarlyEscape) {
      load(kHome); op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    }
    if (flow == ObjectFieldFlow::kExtraEffect) op(abc::Opcode::kDEBUGGER);
    read(kLeft);
    const auto merge = branch(abc::Opcode::kJMP_IMM8);
    land(other); read(kRight); land(merge);
    op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8); bytes.push_back(0); word(16 + i); bytes.push_back(kHome);
  }
  op(abc::Opcode::kLDA_STR_ID16); word(15); save(kKey);
  load(kHome); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
  bytes.push_back(0); word(11); bytes.push_back(0); save(kGetter);
  op(abc::Opcode::kLDUNDEFINED); save(kSetter);
  op(abc::Opcode::kLDFALSE);
  op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
  bytes.insert(bytes.end(), {kHome, kKey, kGetter, kSetter});
  load(kHome); op(abc::Opcode::kRETURN);
  constexpr auto kParameters = 3U;
  const auto body = test::Body(bytes);
  const auto method = std::get<SemanticMethod>(
      BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, kLocals + kParameters));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, kLocals, kParameters));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(kLocals, kParameters, {}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto sites = std::get<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kObject));
  test::Check(sites.sites.size() == 1);
  const auto projected = ProjectObjectDefinitions(graph, sites.sites);
  if (flow == ObjectFieldFlow::kExtraEffect || flow == ObjectFieldFlow::kEarlyEscape ||
      flow == ObjectFieldFlow::kUnrelatedGuard) {
    test::Check(std::get<MemberDefinitionError>(projected) == MemberDefinitionError::kFlow);
    return 0;
  }
  const auto& members = std::get<MemberDefinitionProjection>(projected);
  test::Check(members.data_definitions.size() == count);
  for (const auto& field : members.data_definitions) {
    test::Check(field.allocation == sites.sites[0].creation);
    test::Check(!members.owners[field.definition.value]);
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation))
      test::Check(!members.owners[i]);
  return members.owners.size();
}

enum class ObjectOperandFlow { kDirect, kSplit, kInterveningEffect, kReused, kExposed };
void ObjectOperands(unsigned count, ObjectOperandFlow flow) {
  constexpr std::uint8_t kOuter = 0, kChild = 1, kKey = 2, kGetter = 3, kSetter = 4, kLocals = 5;
  constexpr std::uint16_t kGetterMethod = 11, kAccessorKey = 15, kFirstField = 16;
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t value) { bytes.push_back(value); bytes.push_back(value >> 8); };
  const auto save = [&](std::uint8_t reg) { op(abc::Opcode::kSTA_V8); bytes.push_back(reg); };
  const auto load = [&](std::uint8_t reg) { op(abc::Opcode::kLDA_V8); bytes.push_back(reg); };
  const auto accessor = [&](std::uint8_t home) {
    op(abc::Opcode::kLDA_STR_ID16); word(kAccessorKey); save(kKey);
    load(home); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
    bytes.push_back(0); word(kGetterMethod); bytes.push_back(0); save(kGetter);
    op(abc::Opcode::kLDUNDEFINED); save(kSetter);
    op(abc::Opcode::kLDFALSE); op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
    bytes.insert(bytes.end(), {home, kKey, kGetter, kSetter});
  };
  const auto attach = [&](std::uint16_t key) {
    load(kChild); op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);
    bytes.push_back(0); word(key); bytes.push_back(kOuter);
  };
  op(abc::Opcode::kCREATEEMPTYOBJECT); save(kOuter);
  for (unsigned i = 0; i < count; ++i) {
    op(abc::Opcode::kCREATEEMPTYOBJECT); save(kChild);
    if (flow == ObjectOperandFlow::kExposed) {
      load(kChild); op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    }
    accessor(kChild);
    if (flow == ObjectOperandFlow::kSplit) {
      op(abc::Opcode::kJMP_IMM8); bytes.push_back(2);
    }
    if (flow == ObjectOperandFlow::kInterveningEffect) op(abc::Opcode::kDEBUGGER);
    attach(kFirstField + i);
    if (flow == ObjectOperandFlow::kReused) attach(kFirstField + count);
  }
  accessor(kOuter);
  load(kOuter); op(abc::Opcode::kRETURN);

  const auto body = test::Body(bytes);
  constexpr auto kProfile = abc::ProfileId::kDynamic1206;
  const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, kProfile, kLocals));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, kLocals, 0));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(kLocals, 0, {}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto sites = std::get<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kObject));
  test::Check(sites.sites.size() == count + 1);
  unsigned order_checks = 0;
  const auto projected = [&] {
    MethodPerformanceSession measure({}, [](void* state, const MethodPerformanceSample& sample) noexcept {
      if (sample.phase == MethodPhase::kEffectOrder) ++*static_cast<unsigned*>(state);
    }, &order_checks);
    return ProjectObjectDefinitions(graph, sites.sites);
  }();
  test::Check(order_checks == 1);
  if (flow != ObjectOperandFlow::kDirect && flow != ObjectOperandFlow::kSplit) {
    test::Check(std::get<MemberDefinitionError>(projected) == MemberDefinitionError::kFlow);
    return;
  }
  const auto& members = std::get<MemberDefinitionProjection>(projected);
  const auto parent = sites.sites.back().creation;
  for (const auto& site : sites.sites) test::Check(members.owners[site.definition.value] == site.creation);
  test::Check(members.data_definitions.size() == count);
  for (const auto& field : members.data_definitions) {
    test::Check(field.allocation == parent);
    test::Check(!members.owners[field.definition.value]);
  }
}

void SavedAccessorKeys() {
  enum class Input { kSeparateCalls, kObserved, kWrongHome, kInterleaved, kPaired, kStatic, kModuleCall, kSharedArray, kBarrier, kNameSetting };
  using Op = abc::Opcode;
  for (const auto input : {Input::kSeparateCalls, Input::kObserved, Input::kWrongHome,
                           Input::kInterleaved, Input::kPaired, Input::kStatic, Input::kModuleCall, Input::kSharedArray, Input::kBarrier, Input::kNameSetting}) {
    std::vector<std::uint8_t> bytes;
    const auto emit = [&](Op op, std::initializer_list<std::uint8_t> operands = {}) {
      bytes.push_back(static_cast<std::uint8_t>(op));
      bytes.insert(bytes.end(), operands);
    };
    emit(Op::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 15, 0});
    emit(Op::kSTA_V8, {6});
    emit(Op::kLDOBJBYNAME_IMM8_ID16, {0, 16, 0});
    emit(Op::kSTA_V8, {7});
    emit(Op::kLDHOLE);
    emit(Op::kSTA_V8, {0});
    emit(Op::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8, {0, 7, 0, 9, 0, 0, 0, 0});
    emit(Op::kSTA_V8, {1});
    if (input != Input::kStatic) emit(Op::kLDOBJBYNAME_IMM8_ID16, {0, 13, 0});
    emit(Op::kSTA_V8, {2});
    for (unsigned n = 0; n < 2; ++n) {
      if (input == Input::kModuleCall || input == Input::kSharedArray || input == Input::kBarrier) {
        emit(Op::kLDEXTERNALMODULEVAR_IMM8, {2});
        constexpr auto check = static_cast<std::uint16_t>(Op::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
        bytes.insert(bytes.end(), {static_cast<std::uint8_t>(check), static_cast<std::uint8_t>(check >> 8), 9, 0});
        emit(Op::kSTA_V8, {7});
        emit(Op::kLDA_STR_ID16, {8, 0});
        emit(Op::kSTA_V8, {6});
        emit(Op::kCREATEARRAYWITHBUFFER_IMM8_ID16, {0, 12, 0});
        emit(Op::kSTA_V8, {3});
        if (input == Input::kSharedArray) emit(Op::kSTMODULEVAR_IMM8, {0});
        if (input == Input::kBarrier) emit(Op::kDEBUGGER);
        emit(Op::kLDA_V8, {7});
        emit(Op::kCALLARGS2_IMM8_V8_V8, {0, 6, 3});
      } else {
        emit(Op::kLDA_V8, {7});
        emit(Op::kCALLTHIS0_IMM8_V8, {0, 6});
      }
      emit(Op::kSTA_V8, {3});
      if (input == Input::kObserved) emit(Op::kSTMODULEVAR_IMM8, {0});
      if (input == Input::kInterleaved) emit(Op::kDEBUGGER);
      for (std::uint8_t side : {0, 1}) {
        if (side == n || input == Input::kPaired) {
          emit(Op::kLDA_V8, {static_cast<std::uint8_t>(input == Input::kWrongHome ? 1 : 2)});
          emit(Op::kDEFINEMETHOD_IMM8_ID16_IMM8, {0, 11, 0, side});
        } else emit(Op::kLDUNDEFINED);
        emit(Op::kSTA_V8, {static_cast<std::uint8_t>(4 + side)});
      }
      emit(input == Input::kNameSetting ? Op::kLDTRUE : Op::kLDFALSE);
      emit(Op::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8, {2, 3, 4, 5});
    }
    emit(Op::kLDA_V8, {1});
    emit(Op::kRETURN);
    const auto body = test::Body(bytes);
    const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 8));
    const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, 8, 0, CapturedValues::kReject,
        {}, ClosureWrites::kUnknown, {}, CallResultValues::kLanguage));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(8, 0, {}));
    auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
    test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
    const auto sites = std::get<ClassDefinitionSites>(FindClassDefinitions(graph));
    if (input == Input::kNameSetting) {
      test::Check(sites.sites.size() == 2);
      test::Check(!AccessorKeyCall(graph, std::get<ComputedMemberKey>(sites.sites[0].key).use));
      continue;
    }
    if (input != Input::kSeparateCalls && input != Input::kModuleCall && input != Input::kBarrier && input != Input::kInterleaved) {
      test::Check(sites.sites.empty());
      continue;
    }
    test::Check(sites.sites.size() == 2 && sites.sites[0].prototype == sites.sites[1].prototype);
    const auto projected = ProjectClassMembers(graph, {}, sites.sites);
    if (input == Input::kInterleaved || input == Input::kBarrier) {
      test::Check(std::get<ClassInitializerError>(projected) == ClassInitializerError::kFlow);
      continue;
    }
    const auto& checked = std::get<ClassProjection>(projected);
    std::optional<OpId> previous;
    for (const auto& site : sites.sites) {
      auto call = AccessorKeyCall(graph, std::get<ComputedMemberKey>(site.key).use);
      test::Check(call && call != previous && !checked.owners[call->value]);
      previous = call;
    }
  }
}

void Accessors(abc::ProfileId profile, unsigned count, bool prototype, bool setter, AccessorCase kind = AccessorCase::kValid, bool ordinary = false, StaticTail tail = StaticTail::kNone, bool object = false, bool buffered = false, std::uint64_t* evaluation_work = nullptr) {
  std::vector<std::uint8_t> bytes;
  const bool converted_pair = kind == AccessorCase::kConvertedPair;
  const bool name_setting = kind == AccessorCase::kNameFlag || kind == AccessorCase::kComputedPair || converted_pair;
  const bool pair = kind == AccessorCase::kPair || kind == AccessorCase::kComputedPair || converted_pair;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t n) { bytes.push_back(n); bytes.push_back(n >> 8); };
  const auto load = [&](std::uint8_t r) { op(abc::Opcode::kLDA_V8); bytes.push_back(r); };
  const auto save = [&](std::uint8_t r) { op(abc::Opcode::kSTA_V8); bytes.push_back(r); };
  op(abc::Opcode::kLDHOLE); save(0);
  if (converted_pair) {
    op(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16); bytes.push_back(0); word(15);
    word(static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE)); save(3);
  }
  if (object && buffered) {
    op(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16); bytes.push_back(0); word(9);
  } else if (object) op(abc::Opcode::kCREATEEMPTYOBJECT);
  else {
    op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
    bytes.push_back(0); word(7); word(9); word(0); bytes.push_back(0);
  }
  save(1);
  for (unsigned i = 0; i < count; ++i) {
    const auto conditional = bytes.size();
    if (kind == AccessorCase::kConditionalInstall) { load(6); op(abc::Opcode::kJEQZ_IMM8); bytes.push_back(0); }
    load(1);
    if (prototype) { op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13); }
    save(2);
    if (kind == AccessorCase::kPrototypeEscape) { op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (kind == AccessorCase::kClassEscape) { load(1); op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (kind == AccessorCase::kBarrier) op(abc::Opcode::kDEBUGGER);
    if (kind == AccessorCase::kEnvironment) { op(abc::Opcode::kNEWLEXENV_IMM8); bytes.push_back(0); }
    if (!converted_pair) { op(abc::Opcode::kLDA_STR_ID16); word(15); save(3); }
    if (kind == AccessorCase::kPureDiamond || kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kBalancedEffects) {
      load(6); op(abc::Opcode::kJEQZ_IMM8); bytes.push_back(5);
      op(kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kBalancedEffects ? abc::Opcode::kDEBUGGER : abc::Opcode::kNOP);
      op(abc::Opcode::kJMP_IMM8); bytes.push_back(3); op(kind == AccessorCase::kBalancedEffects ? abc::Opcode::kDEBUGGER : abc::Opcode::kNOP);
    }
    if (kind == AccessorCase::kPureLoop) { load(6); op(abc::Opcode::kJNEZ_IMM8); bytes.push_back(static_cast<std::uint8_t>(-2)); }
    const auto repeated = bytes.size();
    load(kind == AccessorCase::kWrongHome ? 3 : 2);
    op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(0); word(11); bytes.push_back(setter ? 1 : 0);
    save(setter ? 5 : 4);
    if (kind == AccessorCase::kSplitInstall) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    if (kind == AccessorCase::kEscape) { op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (ordinary) {
      if (kind == AccessorCase::kNameFlag) {
        op(abc::Opcode::kSTOWNBYVALUEWITHNAMESET_IMM8_V8_V8);
        bytes.insert(bytes.end(), {0, 2, 3});
      } else {
        op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8); bytes.push_back(0); word(15); bytes.push_back(2);
      }
      continue;
    }
    if (pair) {
      load(2); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(0); word(11); bytes.push_back(1); save(5);
    } else { op(abc::Opcode::kLDUNDEFINED); save(setter ? 4 : 5); }
    op(name_setting ? abc::Opcode::kLDTRUE : abc::Opcode::kLDFALSE);
    op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
    bytes.insert(bytes.end(), {2, 3, 4, 5});
    if (kind == AccessorCase::kRepeatedInstall) {
      load(6); const auto branch = bytes.size(); op(abc::Opcode::kJNEZ_IMM8);
      bytes.push_back(static_cast<std::uint8_t>(static_cast<int>(repeated) - static_cast<int>(branch)));
    }
    if (kind == AccessorCase::kConditionalInstall) bytes[conditional + 3] = bytes.size() - (conditional + 2);
  }
  if (tail != StaticTail::kNone) {
    load(1);
    if (tail == StaticTail::kEscape) { op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (tail == StaticTail::kBarrier) op(abc::Opcode::kDEBUGGER);
    if (tail == StaticTail::kSplit) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(0); word(11); bytes.push_back(0);
    op(abc::Opcode::kCALLTHIS0_IMM8_V8); bytes.push_back(0); bytes.push_back(tail == StaticTail::kWrongReceiver ? 2 : 1);
  }
  const bool later_flow = kind == AccessorCase::kLaterBlock || kind == AccessorCase::kLaterPhi || kind == AccessorCase::kLaterLoop;
  const bool installs = kind == AccessorCase::kSplitInstall || kind == AccessorCase::kPureDiamond || kind == AccessorCase::kPureLoop;
  if (kind == AccessorCase::kLaterBlock) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
  if (kind == AccessorCase::kLaterLoop) {
    load(6); op(abc::Opcode::kJNEZ_IMM8); bytes.push_back(static_cast<std::uint8_t>(-2));
  }
  if (kind == AccessorCase::kLaterPhi) {
    load(6); op(abc::Opcode::kJEQZ_IMM8); bytes.push_back(8);
    load(1); save(0); op(abc::Opcode::kJMP_IMM8); bytes.push_back(6);
    load(2); save(0); load(0); op(abc::Opcode::kRETURN);
  } else if (later_flow || kind == AccessorCase::kLaterClassUse || kind == AccessorCase::kLaterPrototypeUse) {
    load(kind == AccessorCase::kLaterClassUse ? 1 : 2);
    op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
  }
  if (installs || kind == AccessorCase::kConditionalInstall || kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kRepeatedInstall) load(1);
  if (kind != AccessorCase::kLaterPhi) op(kind == AccessorCase::kUsedResult || installs || kind == AccessorCase::kConditionalInstall || kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kRepeatedInstall ? abc::Opcode::kRETURN : abc::Opcode::kRETURNUNDEFINED);
  const auto body = test::Body(bytes);
  const auto args = later_flow || installs || kind == AccessorCase::kConditionalInstall || kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kRepeatedInstall || kind == AccessorCase::kBalancedEffects ? 1U : 0U;
  const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, 6 + args));
  const auto proof = std::get<SemanticProof>(VerifySemanticSource(body, method, 6, args));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(6, args, {false, false, false, false}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto result = std::get<MemberDefinitionSites>(FindMemberDefinitions(
      graph, object ? DefinitionReceiver::kObject : DefinitionReceiver::kClass));
  // Name-setting installations retain the key use for both object and class homes.
  const bool computed = name_setting;
  const bool candidate = kind != AccessorCase::kWrongHome && kind != AccessorCase::kEscape &&
      !(ordinary && kind == AccessorCase::kUsedResult);
  test::Check(result.sites.size() == (candidate ? count : 0));
  for (const auto& site : result.sites) {
    test::Check(site.creation < site.definition && site.prototype.has_value() == prototype);
    if (computed) {
      const auto& use = graph.uses[std::get<ComputedMemberKey>(site.key).use.value];
      test::Check(std::get<OpId>(use.owner) == site.definition && use.role == OperandRole::kKey);
    } else test::Check(std::get<abc::PoolIndex>(site.key).value == 15);
    test::Check(site.Method(abc::ClassMethodKind::kOrdinary).has_value() == ordinary);
    test::Check(site.Method(abc::ClassMethodKind::kGetter).has_value() == (!ordinary && !setter));
    test::Check(site.Method(abc::ClassMethodKind::kSetter).has_value() == (!ordinary && (setter || pair)));
  }
  if (object) {
    test::Check(std::get<ClassDefinitionSites>(FindClassDefinitions(graph)).sites.empty());
    if (!result.sites.empty())
      test::Check(std::holds_alternative<ClassDefinitionError>(ProjectClassDefinitions(graph, result.sites)));
    test::Check(std::holds_alternative<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kObject)));

    if (candidate) {
      const auto projected = ProjectObjectDefinitions(graph, result.sites);
      std::vector<FunctionBinding> functions;
      for (std::size_t i = 0; i < graph.ops.size(); ++i)
        if (graph.ops[i].life == ValueLife::kLive && std::holds_alternative<ValueFunctionCreation>(graph.ops[i].operation))
          functions.push_back({{static_cast<std::uint32_t>(i)}, {static_cast<std::uint32_t>(functions.size() + 1)}});
      const auto evaluate = [&](std::span<const MemberDefinitionSite> sites) {
        return BuildEvaluationPlan(graph, IncomingCells::kReject, functions, {}, {}, {},
            ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {}, nullptr, {}, sites);
      };
      if (kind == AccessorCase::kClassEscape || kind == AccessorCase::kBarrier || kind == AccessorCase::kUsedResult ||
          kind == AccessorCase::kConditionalInstall || kind == AccessorCase::kRepeatedInstall ||
          kind == AccessorCase::kEffectDiamond || kind == AccessorCase::kBalancedEffects) {
        test::Check(std::holds_alternative<MemberDefinitionError>(projected));
        test::Check(std::holds_alternative<EvaluationFailure>(evaluate(result.sites)));
      } else {
        test::Check(std::holds_alternative<MemberDefinitionProjection>(projected));
        const auto& proof = std::get<MemberDefinitionProjection>(projected);
        test::Check(proof.prototypes.empty());
        test::Check(std::holds_alternative<MemberDefinitionProjection>(ProjectObjectDefinitions(graph, result.sites)));
        auto changed = result.sites; ++changed.front().order.value;
        test::Check(std::holds_alternative<MemberDefinitionError>(ProjectObjectDefinitions(graph, changed)));
        auto evaluated = evaluate(result.sites);
        test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
        const auto& evaluation = std::get<EvaluationPlan>(evaluated);
        if (evaluation_work) *evaluation_work = evaluation.operations.size();
        test::Check(evaluation.functions.size() == functions.size());
        const auto verified = VerifyEvaluationPlan(graph, evaluation);
        test::Check(std::holds_alternative<std::uint64_t>(verified));
        if (count == 1) {
          test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, evaluation)));
        }
        auto damaged = evaluation;
        damaged.member_owners[result.sites.front().definition.value].reset();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, damaged)));
        damaged = evaluation;
        auto& key = damaged.object_definitions.front().key;
        if (computed) ++std::get<ComputedMemberKey>(key).use.value;
        else ++std::get<abc::PoolIndex>(key).value;
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, damaged)));
        damaged = evaluation; damaged.functions.pop_back();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, damaged)));
        damaged = evaluation;
        damaged.operations[result.sites.front().definition.value].kind = EvaluationKind::kElidedPure;
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, damaged)));
        test::Check(std::holds_alternative<EvaluationFailure>(evaluate({})));
        // Cross-domain collision must not be accepted even with the same owner.
        test::Check(std::get<MemberDefinitionError>(ProjectEvaluationMembers(
            graph, proof.owners, result.sites, {})) == MemberDefinitionError::kInput);
        std::cout << "object evaluation=" << count << " operations=" << evaluation.operations.size() << '\n';
        std::cout << "object projection=" << count << " owners=" << proof.owners.size() << '\n';
      }
    }
    std::cout << "object definitions=" << count << " sites=" << result.sites.size() << '\n';
    return;
  }
  if (tail != StaticTail::kNone) {
    const auto calls = std::get<ClassInitializerCalls>(FindClassInitializerCalls(graph));
    if (tail == StaticTail::kWrongReceiver) {
      test::Check(calls.calls.empty()); return;
    }
    test::Check(calls.calls.size() == 1 && result.sites.size() == count);
    const auto projected = [&] {
      unsigned solves = 0;
      MethodPerformanceSession measure({}, [](void* state, const MethodPerformanceSample& sample) noexcept {
        if (sample.phase == MethodPhase::kEffectOrder) ++*static_cast<unsigned*>(state);
      }, &solves);
      auto projection = ProjectClassMembers(graph, calls.calls, result.sites);
      if (tail == StaticTail::kValid || tail == StaticTail::kSplit) {
        std::cout << "installations=" << count << " order solves=" << solves << std::endl;
        test::Check(solves == 1);
      }
      return projection;
    }();
    if (tail == StaticTail::kBarrier || tail == StaticTail::kEscape) {
      test::Check(std::holds_alternative<ClassInitializerError>(projected)); return;
    }
    test::Check(std::holds_alternative<ClassProjection>(projected));
    const auto& proof = std::get<ClassProjection>(projected);

    test::Check(std::holds_alternative<ClassProjection>(ProjectClassMembers(graph, calls.calls, result.sites)));

    test::Check(std::holds_alternative<ClassProjection>(ProjectClassMembers(graph, calls.calls, result.sites)));
    auto planned = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, calls.calls, ClosureWrites::kUnknown, result.sites);
    test::Check(std::holds_alternative<EvaluationPlan>(planned));
    auto& plan = std::get<EvaluationPlan>(planned);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
    plan.class_projection.owners[result.sites.front().definition.value].reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
    auto wrong = result.sites; ++wrong.front().order.value;
    test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(graph, calls.calls, wrong)));
    wrong = result.sites; wrong.erase(wrong.begin());
    test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(graph, calls.calls, wrong)));
    return;
  }
  if (candidate) {
    const auto projected = ProjectClassDefinitions(graph, result.sites);
    if (computed || installs || later_flow || kind == AccessorCase::kValid || kind == AccessorCase::kLaterClassUse || kind == AccessorCase::kLaterPrototypeUse || kind == AccessorCase::kPair) {
      test::Check(std::holds_alternative<ClassDefinitionProjection>(projected));
      const auto& projection = std::get<ClassDefinitionProjection>(projected);
      test::Check(projection.prototypes.size() == (prototype ? count : 0));
      for (const auto& site : result.sites) {
        test::Check(projection.owners[site.definition.value] == site.creation);
        for (const auto& method : site.Methods())
          if (method.operation) test::Check(projection.owners[method.operation->value] == site.creation);
        if (site.prototype) {
          const bool retain = (kind == AccessorCase::kLaterPrototypeUse || later_flow) && site == result.sites.back();
          test::Check(projection.owners[site.prototype->value] == (retain ? std::optional<OpId>{} : site.creation));
        }
      }
      if (converted_pair) {
        EvaluationPlan plan;
        plan.class_definitions = result.sites;
        plan.class_projection.key_evaluations = projection.key_evaluations;
        const auto& keys = projection.key_evaluations;
        test::Check(keys.size() == 1);
        const auto& key = keys.front();
        const ClassKeyOperands normal(graph, plan);
        const ClassKeyOperands diagnostic(graph, plan, ClassKeyDiagnostics::kRetain);
        constexpr auto destination = FamilySourceDestination::kArkTsModule;
        test::Check(!normal.Refusal(key.definition, destination));
        const auto* issue = diagnostic.Refusal(key.definition, destination);
        // The installation is first blocked by one conversion feeding two
        // native accessors. Its unknown key is not a tested placement yet.
        test::Check(issue && issue->shared_accessor_conversion &&
            !issue->heritage_order && !issue->static_installation_order);
        test::Check(diagnostic.Refusal(key.conversion, destination) == issue && !diagnostic.Conversion(key.conversion));
        test::Check(!diagnostic.Definition(key.definition) && diagnostic.ForClass(key.creation).empty());
      }
      if (!computed) {
        auto evaluated = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {}, ClosureWrites::kUnknown, result.sites);
        test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
        auto& evaluation = std::get<EvaluationPlan>(evaluated);
        test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, evaluation)));
        evaluation.class_projection.owners[result.sites.front().definition.value].reset();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, evaluation)));
      }
      auto forged = result.sites;
      if (computed) ++std::get<ComputedMemberKey>(forged.front().key).use.value;
      else ++std::get<abc::PoolIndex>(forged.front().key).value;
      test::Check(std::get<ClassDefinitionError>(ProjectClassDefinitions(graph, forged)) == ClassDefinitionError::kInput);
      forged = result.sites; ++forged.front().order.value;
      test::Check(std::get<ClassDefinitionError>(ProjectClassDefinitions(graph, forged)) == ClassDefinitionError::kInput);
      if (count > 1) {
        forged = result.sites; std::swap(forged[0], forged[1]);
        test::Check(std::get<ClassDefinitionError>(ProjectClassDefinitions(graph, forged)) == ClassDefinitionError::kInput);
      }
      if (later_flow) {
        auto invalid = graph;
        invalid.edges.front().target = {static_cast<std::uint32_t>(invalid.blocks.size())};
        test::Check(std::get<ClassDefinitionError>(ProjectClassDefinitions(invalid, result.sites)) == ClassDefinitionError::kFlow);
        if (count == 1) {
          invalid = graph;
          const auto& creation = invalid.ops[result.sites.front().creation.value];
          // Keep CFG and def-use chains valid while introducing an unavailable
          // class result at its own heritage read. No stale proof may admit it.
          test::Check(!ReplaceUse(invalid, creation.first_use, *creation.result));
          test::Check(std::get<ClassDefinitionError>(ProjectClassDefinitions(invalid, result.sites)) == ClassDefinitionError::kFlow);
        }
      }
    } else test::Check(std::get<ClassDefinitionError>(projected) == ClassDefinitionError::kFlow);
  }
}
enum class Case { kSingle, kRepeated, kEscape, kUsedResult, kWrongReceiver, kClassEscape, kBarrier, kPrototype, kLaterBlock, kSelfStore, kSelfOverwrite, kSelfExposed, kSplitCreation, kSplitCall, kDiamondCreation, kDiamondCall, kBypassCall, kDivergentCall, kRepeatedCall, kBranchEffects, kSelfSplitAllocation, kSelfSplitStore, kSelfDiamondAllocation, kSelfDiamondStore, kSelfSplitCall, kSelfDiamondCall, kSelfObserved, kSelfLaterRead, kSelfDivergence, kSelfBranchEffects, kSelfAmbientPrefix, kSelfSplitAmbientPrefix, kSelfBufferedPrefix };
enum class OverwriteCase { kValid, kEscape, kRead, kWrongKey, kKeyOrder, kExistingKey, kAliasedKeyOrder, kAliasedExistingKey, kComputedKey, kComputedPrefix, kComputedBetween };
std::uint64_t Overwrites(unsigned count, bool split = false, OverwriteCase change = OverwriteCase::kValid, bool static_home = false) {
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t n) { bytes.push_back(n); bytes.push_back(n >> 8); };
  const auto load = [&](std::uint8_t r) { op(abc::Opcode::kLDA_V8); bytes.push_back(r); };
  const auto save = [&](std::uint8_t r) { op(abc::Opcode::kSTA_V8); bytes.push_back(r); };
  const std::uint8_t home = split ? 3 : 2;
  op(abc::Opcode::kLDHOLE); save(0);
  op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
  bytes.push_back(0); word(7); word(9); word(0); bytes.push_back(0); save(1);
  if (!static_home) { op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13); }
  save(home);
  const auto store = [&](std::uint16_t key) {
    op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8); bytes.push_back(0); word(key); bytes.push_back(home);
  };
  const auto method = [&](std::uint16_t key) {
    load(home); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(0); word(11); bytes.push_back(0); store(key);
  };
  const auto computed = [&] {
    // Read the same fixed prototype again, so the possible key collision is
    // visible across distinct SSA home values as well as through copies.
    load(1);
    if (!static_home) { op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13); }
    save(home);
    op(abc::Opcode::kLDA_STR_ID16); word(15); save(0);
    load(home); op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(0); word(11); bytes.push_back(0);
    op(abc::Opcode::kSTOWNBYVALUEWITHNAMESET_IMM8_V8_V8); bytes.insert(bytes.end(), {0, home, 0});
  };
  if (change == OverwriteCase::kComputedPrefix) computed();
  if (change == OverwriteCase::kExistingKey || change == OverwriteCase::kAliasedExistingKey) method(14);
  if (change == OverwriteCase::kAliasedKeyOrder) method(12);
  for (unsigned i = 0; i < count; ++i) {
    const auto key = static_cast<std::uint16_t>(15 + i);
    load(home); save(4); load(4); store(key);
    load(home); store(key);
    if (split) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    if (change == OverwriteCase::kEscape) { load(home); op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (change == OverwriteCase::kRead) {
      load(home); op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(key);
      // Make the read externally observable; an unused constructor read can
      // conditionally denote its prototype until source spelling is resolved.
      op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    }
    if (change == OverwriteCase::kAliasedKeyOrder || change == OverwriteCase::kAliasedExistingKey) {
      load(1); op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13); save(home);
    }
    if (change == OverwriteCase::kKeyOrder || change == OverwriteCase::kExistingKey ||
        change == OverwriteCase::kAliasedKeyOrder || change == OverwriteCase::kAliasedExistingKey) method(14);
    if (change == OverwriteCase::kComputedBetween) computed();
    method(change == OverwriteCase::kWrongKey ? key + 1 : key);
  }
  if (change == OverwriteCase::kComputedKey) computed();
  load(1); op(abc::Opcode::kRETURN);
  const auto body = test::Body(bytes);
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  const auto semantic = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, 5));
  const auto input = std::get<SemanticProof>(VerifySemanticSource(body, semantic, 5, 0));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 0, {false, false, false, false}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, semantic, input, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto sites = std::get<ClassDefinitionSites>(FindClassDefinitions(graph));
  if (change == OverwriteCase::kComputedKey)
    test::Check(sites.sites.size() == count + 1 && std::holds_alternative<ComputedMemberKey>(sites.sites.back().key));
  if (change == OverwriteCase::kComputedPrefix || change == OverwriteCase::kComputedBetween)
    test::Check(sites.sites.size() == count + 1 && std::holds_alternative<ComputedMemberKey>(sites.sites.front().key));
  const auto checked = ProjectClassDefinitions(graph, sites.sites);
  test::Check(!sites.sites.empty());
  std::vector<ClassDefinitionSite> installed;
  EffectOrder order;
  const auto self = ProjectClassInstallations(graph, sites.sites.front().creation,
                                             nullptr, nullptr, {}, installed, order);
  if (change != OverwriteCase::kValid && change != OverwriteCase::kExistingKey &&
      change != OverwriteCase::kAliasedExistingKey && change != OverwriteCase::kComputedPrefix) {
    test::Check(std::get<ClassDefinitionError>(self) == ClassDefinitionError::kFlow);
    test::Check(std::holds_alternative<ClassDefinitionError>(checked));
    test::Check(std::get<ClassDefinitionError>(checked) == ClassDefinitionError::kFlow);
    return 0;
  }
  test::Check(std::holds_alternative<ClassDefinitionProjection>(checked));
  const auto& proof = std::get<ClassDefinitionProjection>(checked);
  test::Check(std::get<ClassDefinitionProjection>(self).owners == proof.owners);
  test::Check(installed == sites.sites);
  for (const auto& site : installed)
    test::Check(order->position[site.definition.value] == site.order.value);
  std::size_t writes = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueOwnWrite>(graph.ops[i].operation)) { test::Check(proof.owners[i].has_value()); ++writes; }
  test::Check(writes >= 3 * count);
  std::cout << "overwrites=" << count << " split=" << split << " owners=" << proof.owners.size() << '\n';
  return proof.owners.size();
}
void Run(abc::ProfileId profile, unsigned count, Case kind, std::uint64_t* projection_work = nullptr) {
  const bool self = kind == Case::kSelfStore || kind == Case::kSelfOverwrite || kind == Case::kSelfExposed || kind >= Case::kSelfSplitAllocation;
  constexpr std::uint8_t kSelfSlot = 2, kSlotShift = 4;
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode code) { bytes.push_back(static_cast<std::uint8_t>(code)); };
  const auto word = [&](std::uint16_t n) { bytes.push_back(n); bytes.push_back(n >> 8); };
  const bool cross = kind >= Case::kSplitCreation;
  const auto corridor = [&](bool effects = false) {
    op(abc::Opcode::kLDA_V8); bytes.push_back(3);
    op(abc::Opcode::kJEQZ_IMM8); bytes.push_back(5);
    op(effects ? abc::Opcode::kDEBUGGER : abc::Opcode::kNOP);
    op(abc::Opcode::kJMP_IMM8); bytes.push_back(3);
    op(effects ? abc::Opcode::kDEBUGGER : abc::Opcode::kNOP);
  };
  op(abc::Opcode::kLDHOLE); op(abc::Opcode::kSTA_V8); bytes.push_back(0);
  for (unsigned i = 0; i < count; ++i) {
    if (self) {
      op(abc::Opcode::kNEWLEXENV_IMM8); bytes.push_back(kSelfSlot+1);
      if (kind == Case::kSelfExposed) op(abc::Opcode::kDEBUGGER);
      if (kind == Case::kSelfSplitAllocation) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
      if (kind == Case::kSelfDiamondAllocation || kind == Case::kSelfBranchEffects) corridor(kind == Case::kSelfBranchEffects);
      if (kind == Case::kSelfAmbientPrefix || kind == Case::kSelfSplitAmbientPrefix) {
        // A getter on an argument has no access to the fresh local frame.
        op(abc::Opcode::kLDA_V8); bytes.push_back(3);
        op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13);
        if (kind == Case::kSelfSplitAmbientPrefix) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
      }
      if (kind == Case::kSelfBufferedPrefix) {
        // The buffer may create a method that captures this frame.
        op(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16); bytes.push_back(0); word(9);
      }
    }
    op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
    bytes.push_back(0); word(7); word(9); word(0); bytes.push_back(0);
    op(abc::Opcode::kSTA_V8); bytes.push_back(1);
    if (self) {
      if (kind == Case::kSelfSplitStore) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
      if (kind == Case::kSelfDiamondStore) { corridor(); op(abc::Opcode::kLDA_V8); bytes.push_back(1); }
      if (kind == Case::kSelfDivergence) {
        op(abc::Opcode::kLDA_V8); bytes.push_back(3);
        op(abc::Opcode::kJNEZ_IMM8); bytes.push_back(static_cast<std::uint8_t>(-2));
        op(abc::Opcode::kLDA_V8); bytes.push_back(1);
      }
      op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); bytes.push_back(kSelfSlot << kSlotShift);
      if (kind == Case::kSelfOverwrite) { op(abc::Opcode::kSTLEXVAR_IMM4_IMM4); bytes.push_back(kSelfSlot << kSlotShift); }
      if (kind == Case::kSelfObserved) {
        op(abc::Opcode::kJMP_IMM8); bytes.push_back(2);
        op(abc::Opcode::kLDLEXVAR_IMM4_IMM4); bytes.push_back(kSelfSlot << kSlotShift);
        op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
        op(abc::Opcode::kLDA_V8); bytes.push_back(1);
      }
    }
    if (kind == Case::kClassEscape) { op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    if (kind == Case::kBarrier) op(abc::Opcode::kDEBUGGER);
    if (kind == Case::kPrototype) {
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.push_back(0); word(13);
      op(abc::Opcode::kLDA_V8); bytes.push_back(1);
    }
    if (kind == Case::kSplitCreation) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    if (kind == Case::kDiamondCreation) corridor();
    if (cross) { op(abc::Opcode::kLDA_V8); bytes.push_back(1); }
    op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8); bytes.push_back(1); word(11); bytes.push_back(0);
    op(abc::Opcode::kSTA_V8); bytes.push_back(2);
    if (kind == Case::kSplitCall || kind == Case::kSelfSplitCall) { op(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    if (kind == Case::kDiamondCall || kind == Case::kBranchEffects || kind == Case::kSelfDiamondCall) corridor(kind == Case::kBranchEffects);
    if (kind == Case::kDivergentCall) {
      op(abc::Opcode::kLDA_V8); bytes.push_back(3);
      op(abc::Opcode::kJNEZ_IMM8); bytes.push_back(static_cast<std::uint8_t>(-2));
    }
    std::optional<std::size_t> bypass;
    if (kind == Case::kBypassCall) {
      op(abc::Opcode::kLDA_V8); bytes.push_back(3);
      op(abc::Opcode::kJEQZ_IMM8); bypass = bytes.size(); bytes.push_back(0);
      op(abc::Opcode::kLDA_V8); bytes.push_back(2);
    }
    if (kind == Case::kEscape) { op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0); }
    const auto call_pc = bytes.size();
    if (cross) { op(abc::Opcode::kLDA_V8); bytes.push_back(2); }
    op(abc::Opcode::kCALLTHIS0_IMM8_V8); bytes.push_back(2); bytes.push_back(kind == Case::kWrongReceiver ? 2 : 1);
    if (kind == Case::kRepeatedCall) {
      op(abc::Opcode::kLDA_V8); bytes.push_back(3);
      const auto branch = bytes.size(); op(abc::Opcode::kJNEZ_IMM8);
      bytes.push_back(static_cast<std::uint8_t>(static_cast<int>(call_pc) - static_cast<int>(branch)));
    }
    if (bypass) bytes[*bypass] = bytes.size() - (*bypass - 1);
    if (kind == Case::kSelfLaterRead) {
      op(abc::Opcode::kJMP_IMM8); bytes.push_back(2);
      op(abc::Opcode::kLDLEXVAR_IMM4_IMM4); bytes.push_back(kSelfSlot << kSlotShift);
    }
    if (kind == Case::kLaterBlock) {
      constexpr std::uint8_t kJumpSize = 2;
      op(abc::Opcode::kJMP_IMM8); bytes.push_back(kJumpSize);
      op(abc::Opcode::kLDA_V8); bytes.push_back(1);
      op(abc::Opcode::kSTMODULEVAR_IMM8); bytes.push_back(0);
    }
    if (kind == Case::kRepeated) {
      op(abc::Opcode::kLDA_V8); bytes.push_back(2);
      op(abc::Opcode::kCALLTHIS0_IMM8_V8); bytes.push_back(3); bytes.push_back(1);
    }
  }
  op(kind == Case::kUsedResult ? abc::Opcode::kRETURN : abc::Opcode::kRETURNUNDEFINED);
  const auto body = test::Body(bytes);
  const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, 3 + cross));
  const auto proved = VerifySemanticSource(body, method, 3, cross, CapturedValues::kReject, {},
      self ? ClosureWrites::kLanguage : ClosureWrites::kUnknown);
  if (const auto* failure = std::get_if<SemanticProofFailure>(&proved)) std::cerr << "self fixture kind " << static_cast<unsigned>(kind) << " count " << count << " proof " << static_cast<unsigned>(failure->kind) << '\n';
  const auto& proof = std::get<SemanticProof>(proved);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, cross, {false, false, false, false}));
  auto graph = std::get<ValueProgram>(ImportNormalValues(body, method, proof, frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto found = FindClassInitializerCalls(graph);
  test::Check(std::holds_alternative<ClassInitializerCalls>(found));
  const auto& calls = std::get<ClassInitializerCalls>(found);
  test::Check(calls.Matches(graph));
  if (kind == Case::kSingle && count == 1) {
    const auto scanned = std::get<ClassDefinitionSites>(FindClassDefinitions(graph));
    const auto retained = std::get<ClassDefinitionSites>(FindClassDefinitions(graph, &calls));
    test::Check(scanned.sites == retained.sites);
    const auto original = std::get<ClassProjection>(ProjectClassMembers(graph, calls.calls));
    const auto reused = std::get<ClassProjection>(ProjectClassMembers(graph, calls.calls, {}, nullptr, {}, nullptr, ClassStorageSource::kExplicit, &calls));
    test::Check(original.owners == reused.owners && original.prototypes == reused.prototypes);
    const auto other = graph;
    test::Check(!calls.Matches(other));
    test::Check(std::get<ClassDefinitionError>(FindClassDefinitions(other, &calls)) ==
        ClassDefinitionError::kInput);
    ++graph.cfg_revision.value;
    test::Check(!calls.Matches(graph));
    test::Check(std::get<ClassInitializerError>(ProjectClassMembers(graph, calls.calls, {}, nullptr, {}, nullptr, ClassStorageSource::kExplicit, &calls)) == ClassInitializerError::kInput);
    --graph.cfg_revision.value;
  }

  test::Check(std::holds_alternative<ClassInitializerCalls>(FindClassInitializerCalls(graph)));

  test::Check(calls.calls.size() == ((kind == Case::kSingle || kind == Case::kClassEscape || kind == Case::kBarrier || kind == Case::kPrototype || kind == Case::kLaterBlock || self || cross) ? count : 0));
  for (const auto& call : calls.calls) {
    test::Check(call.creation < call.method && call.method < call.call);
    test::Check(graph.ops[call.creation.value].result == call.receiver);
    test::Check(std::holds_alternative<ValueClassCreation>(graph.ops[call.creation.value].operation));
  }
  if (calls.calls.empty()) return;
  if (self) {
    const auto environments = std::get<ValueEnvironments>(BuildValueEnvironments(graph));
    const auto cells = std::get<CellPlan>(BuildCellPlan(graph,environments));
    const auto result = std::get<ClassSelfStores>(FindClassSelfStores(graph, environments, cells,
        calls.calls));
    if (projection_work) *projection_work = result.stores.size();
    const bool private_self = kind == Case::kSelfStore || (kind >= Case::kSelfSplitAllocation && kind <= Case::kSelfDiamondCall) ||
        kind == Case::kSelfLaterRead || kind == Case::kSelfAmbientPrefix || kind == Case::kSelfSplitAmbientPrefix;
    test::Check(result.stores.size() == (private_self ? count : 0));
    for (const auto& binding : result.stores) {
      test::Check(std::get<AllocatedCell>(cells.cells[binding.cell.value].storage).slot.value == kSelfSlot);
      test::Check(binding.creation < binding.store && binding.store < binding.initializer);
    }
    if (!calls.calls.empty()) {
      auto wrong = calls.calls; ++wrong.front().call.value;
      test::Check(std::get<ClassSelfError>(FindClassSelfStores(graph,environments,cells,wrong)) == ClassSelfError::kInput);
    }

    test::Check(std::holds_alternative<ClassSelfStores>(FindClassSelfStores(graph,environments,cells,calls.calls)));
    auto stale = cells; ++stale.revision.value;
    test::Check(std::holds_alternative<ClassSelfError>(FindClassSelfStores(graph,environments,stale,calls.calls)));
    test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(graph,calls.calls)));
    return;
  }
  const auto projected = ProjectClassMembers(graph, calls.calls);
  if (kind == Case::kClassEscape || kind == Case::kBarrier || kind == Case::kBypassCall || kind == Case::kDivergentCall || kind == Case::kRepeatedCall || kind == Case::kBranchEffects) {
    test::Check(std::get<ClassInitializerError>(projected) == ClassInitializerError::kFlow);
    return;
  }
  const auto& projection = std::get<ClassProjection>(projected);
  if (projection_work) *projection_work = projection.owners.size();
  test::Check(std::holds_alternative<ClassProjection>(ProjectClassMembers(graph, calls.calls)));

  test::Check(projection.prototypes.size() == (kind == Case::kPrototype ? count : 0));
  for (const auto& call : calls.calls) {
    test::Check(projection.owners[call.method.value] == call.creation);
    test::Check(projection.owners[call.call.value] == call.creation);
  }
  auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, calls.calls));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, evaluation)));
  evaluation.class_projection.owners[calls.calls.front().call.value].reset();
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, evaluation)));
  auto forged = calls.calls; ++forged.front().call.value;
  test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(graph, forged)));

  auto& creation = std::get<ValueFunctionCreation>(graph.ops[calls.calls[0].method.value].operation);
  creation.length = 1;
  test::Check(std::get<ClassInitializerCalls>(FindClassInitializerCalls(graph)).calls.size() == count - 1);
  creation.length = 0;
  const auto use = graph.ops[calls.calls[0].method.value].first_use;
  graph.uses[use.value].purpose = ReadPurpose::kOperand;
  test::Check(std::get<ClassInitializerError>(FindClassInitializerCalls(graph)) == ClassInitializerError::kInput);
}
}
int main(int argc, char** argv) {
  SavedAccessorKeys();
  if (argc == 1) {
    InitializerCreationOrigin();
    InstanceInitializerResultUses();
    CapturedDerivedInitializerOwnership();
    StaticPrivateWindowOwnership();
    BaseInitializerPrefixControl();
    for (const auto change : {SendableOrderCase::kDirect, SendableOrderCase::kCopies,
        SendableOrderCase::kWrongValue, SendableOrderCase::kPublished,
        SendableOrderCase::kReplacedHead, SendableOrderCase::kInheritedSlot, SendableOrderCase::kSlotRead,
        SendableOrderCase::kNoInitializer, SendableOrderCase::kNoInitializerWrongValue})
      SendableInitializerOrder(change);
    const auto sendable_store_work = SendableClassStoreScale(200);
    SendableClassStoreScale(1, true);
    test::Check(SendableClassStoreScale(201) < 2 * sendable_store_work);
    test::Check(SendableClassStoreScale(402) < 3 * sendable_store_work);
    NativeSendableClassAliases();
    SendableReadSchedule();
    PhasedPrototype(false);
    PhasedPrototype(true);
    DerivedClassKeys(false, true);
    DerivedClassKeys(true, true);
    DerivedClassKeys(false, false);
    DerivedClassKeys(true, false);
    PhasedPrototypeObservations();
    for (const auto profile : {abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
      for (const auto copies : {0U, 1U, 200U, 201U})
        PhasedStoredInitializer(profile, copies, false);
      PhasedStoredInitializer(profile, 201, true);
    }
    for (const auto change : {KeyCase::kCopies, KeyCase::kBranchEffects, KeyCase::kLoop, KeyCase::kReversed,
        KeyCase::kObserved, KeyCase::kShared, KeyCase::kImplicit, KeyCase::kBypass, KeyCase::kProtected}) ComputedKeys(change);
    std::uint64_t previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = ComputedKeys(KeyCase::kValid, count);
      if (count >= 201) test::Check(work < 3 * previous);
      previous = work;
    }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--object-definitions") {
    MixedMembers();
    // Setters may have one defaulted parameter, but never two formals.
    MixedMembers(0);
    MixedMembers(1);
    MixedMembers(2);
    ObjectFieldSelections(1, ObjectFieldFlow::kDirect);
    ObjectFieldSelections(1, ObjectFieldFlow::kGuardedChoice);
    ObjectFieldSelections(1, ObjectFieldFlow::kUnrelatedGuard);
    ObjectFieldSelections(1, ObjectFieldFlow::kExtraEffect);
    ObjectFieldSelections(1, ObjectFieldFlow::kEarlyEscape);
    for (const auto flow : {ObjectOperandFlow::kDirect, ObjectOperandFlow::kInterveningEffect,
        ObjectOperandFlow::kReused, ObjectOperandFlow::kExposed}) ObjectOperands(1, flow);
    for (const auto count : {1U, 200U, 201U, 400U}) ObjectOperands(count, ObjectOperandFlow::kSplit);
    auto field_work = ObjectFieldSelections(200, ObjectFieldFlow::kCopies);
    for (const auto count : {201U, 402U, 804U}) {
      const auto work = ObjectFieldSelections(count, ObjectFieldFlow::kCopies);
      test::Check(work < 3 * field_work);
      field_work = work;
    }
    for (const bool buffered : {false, true})
      for (const auto kind : {AccessorCase::kPureDiamond, AccessorCase::kPureLoop,
          AccessorCase::kConditionalInstall, AccessorCase::kRepeatedInstall,
          AccessorCase::kEffectDiamond, AccessorCase::kBalancedEffects,
          AccessorCase::kLaterClassUse, AccessorCase::kLaterBlock})
        Accessors(abc::ProfileId::kDynamic1206, 1, false, false, kind, false, StaticTail::kNone, true, buffered);
    std::array<std::uint64_t, 5> previous{};
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      std::size_t index = 0;
      for (const auto kind : {AccessorCase::kValid, AccessorCase::kPair, AccessorCase::kSplitInstall})
        for (const bool setter : {false, true}) {
          if (setter && kind == AccessorCase::kPair) continue;
          std::uint64_t work = 0;
          Accessors(abc::ProfileId::kDynamic1206, count, false, setter, kind, false, StaticTail::kNone, true, false, &work);
          if (count >= 201) test::Check(work < 3 * previous[index]);
          previous[index++] = work;
        }
    }
    for (const auto kind : {AccessorCase::kWrongHome, AccessorCase::kEscape, AccessorCase::kNameFlag,
        AccessorCase::kClassEscape, AccessorCase::kBarrier, AccessorCase::kUsedResult})
      Accessors(abc::ProfileId::kDynamic1206, 1, false, false, kind, false, StaticTail::kNone, true);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--overwrites") {
    for (const bool split : {false, true}) for (const bool static_home : {false, true}) {
      std::uint64_t previous = 0;
      for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
        const auto work = Overwrites(count, split, OverwriteCase::kValid, static_home);
        if (count >= 201) test::Check(work < 3 * previous);
        previous = work;
      }
      Overwrites(1, split, OverwriteCase::kExistingKey, static_home);
      Overwrites(1, split, OverwriteCase::kComputedKey, static_home);
      Overwrites(2, split, OverwriteCase::kComputedPrefix, static_home);
      Overwrites(1, split, OverwriteCase::kComputedBetween, static_home);
      if (!static_home) Overwrites(1, split, OverwriteCase::kAliasedExistingKey);
      for (auto change : {OverwriteCase::kEscape, OverwriteCase::kRead, OverwriteCase::kWrongKey, OverwriteCase::kKeyOrder}) Overwrites(1, split, change, static_home);
      if (!static_home) Overwrites(1, split, OverwriteCase::kAliasedKeyOrder);
    }
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--static-installations") {
    for (const auto count : {200U, 201U, 400U, 800U})
      for (const auto tail : {StaticTail::kValid, StaticTail::kSplit})
        Accessors(abc::ProfileId::kDynamic1206, count, true, false, AccessorCase::kValid, false, tail);
    for (const auto tail : {StaticTail::kBarrier, StaticTail::kEscape, StaticTail::kWrongReceiver})
      Accessors(abc::ProfileId::kDynamic1206, 1, true, false, AccessorCase::kValid, false, tail);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--cross-install") {
    for (const auto kind : {AccessorCase::kSplitInstall, AccessorCase::kPureDiamond, AccessorCase::kPureLoop})
      Accessors(abc::ProfileId::kDynamic1206, 1, true, false, kind);
    return 0;
  }
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    std::array<std::uint64_t, 4> previous{};
    std::array<std::uint64_t, 9> self_previous{};
    for (const auto count : {1U, 200U, 201U, 402U}) {
      Accessors(profile, count, false, false); Accessors(profile, count, true, true);
      Accessors(profile, count, false, false, AccessorCase::kValid, true);
      Accessors(profile, count, true, true, AccessorCase::kValid, true);
      for (const auto kind : {AccessorCase::kLaterBlock, AccessorCase::kLaterPhi, AccessorCase::kLaterLoop}) {
        Accessors(profile, count, true, true, kind);
        Accessors(profile, count, true, false, kind, true);
      }
      for (const auto kind : {AccessorCase::kSplitInstall, AccessorCase::kPureDiamond, AccessorCase::kPureLoop})
        Accessors(profile, count, true, false, kind);
      Run(profile, count, Case::kSingle); Run(profile, count, Case::kPrototype); Run(profile,count,Case::kLaterBlock); Run(profile,count,Case::kSelfStore); Run(profile,count,Case::kSelfOverwrite); Run(profile,count,Case::kSelfExposed);
      std::size_t self_index = 0;
      for (const auto kind : {Case::kSelfSplitAllocation, Case::kSelfSplitStore, Case::kSelfDiamondAllocation, Case::kSelfDiamondStore,
                             Case::kSelfSplitCall, Case::kSelfDiamondCall, Case::kSelfLaterRead,
                             Case::kSelfAmbientPrefix, Case::kSelfSplitAmbientPrefix}) {
        std::uint64_t work = 0; Run(profile, count, kind, &work);
        if (count == 201 || count == 402) test::Check(work < 3 * self_previous[self_index]);
        self_previous[self_index++] = work;
        if (profile == abc::ProfileId::kDynamic1206) std::cout << "class self count=" << count << " kind=" << static_cast<unsigned>(kind) << " work=" << work << '\n';
      }
      std::size_t index = 0;
      for (const auto kind : {Case::kSplitCreation, Case::kSplitCall, Case::kDiamondCreation, Case::kDiamondCall}) {
        std::uint64_t work = 0; Run(profile, count, kind, &work);
        if (count == 201 || count == 402) test::Check(work < 3 * previous[index]);
        previous[index++] = work;
        if (profile == abc::ProfileId::kDynamic1206) std::cout << "class projection count=" << count << " kind=" << static_cast<unsigned>(kind) << " work=" << work << '\n';
      }
    }
    for (const auto kind : {AccessorCase::kWrongHome, AccessorCase::kEscape, AccessorCase::kNameFlag, AccessorCase::kClassEscape, AccessorCase::kPrototypeEscape, AccessorCase::kBarrier, AccessorCase::kUsedResult, AccessorCase::kLaterClassUse, AccessorCase::kLaterPrototypeUse, AccessorCase::kPair, AccessorCase::kEnvironment})
      Accessors(profile, 1, true, false, kind);
    Accessors(profile, 1, true, false, AccessorCase::kNameFlag, true);
    Accessors(profile, 1, false, true, AccessorCase::kNameFlag);
    Accessors(profile, 1, true, false, AccessorCase::kComputedPair);
    if (profile == abc::ProfileId::kDynamic1206)
      Accessors(profile, 1, false, false, AccessorCase::kConvertedPair);
    for (const auto kind : {AccessorCase::kConditionalInstall, AccessorCase::kEffectDiamond, AccessorCase::kRepeatedInstall, AccessorCase::kBalancedEffects})
      Accessors(profile, 1, true, false, kind);
    for (const auto kind : {AccessorCase::kWrongHome, AccessorCase::kEscape, AccessorCase::kClassEscape,
        AccessorCase::kPrototypeEscape, AccessorCase::kBarrier, AccessorCase::kUsedResult,
        AccessorCase::kLaterClassUse, AccessorCase::kLaterPrototypeUse, AccessorCase::kEnvironment})
      Accessors(profile, 1, true, false, kind, true);
    Run(profile, 1, Case::kClassEscape); Run(profile, 1, Case::kBarrier);
    for (const auto kind : {Case::kRepeated, Case::kEscape, Case::kUsedResult, Case::kWrongReceiver}) Run(profile, 1, kind);
    for (const auto kind : {Case::kBypassCall, Case::kDivergentCall, Case::kRepeatedCall, Case::kBranchEffects}) Run(profile, 1, kind);
    for (const auto kind : {Case::kSelfObserved, Case::kSelfDivergence, Case::kSelfBranchEffects, Case::kSelfBufferedPrefix})
      Run(profile, 1, kind);
  }
}
