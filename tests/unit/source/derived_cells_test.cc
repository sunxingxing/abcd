// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/phased_derived_projection.h"
#include "../../../src/source/phased_function_file.h"
#include "../../../src/source/derived_result_domains.h"
#include "../../../src/source/derived_value_states.h"
#include "../../../src/source/prepared_family.h"
#include "../../../src/source/family_emission.h"
#include "abcd/source/capture_preservation.h"
#include "abcd/analysis/local_ssa.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <unistd.h>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <source_location>
#include <memory>
#include <type_traits>
namespace {
using namespace abcd;
using namespace abcd::source;
using namespace abcd::analysis;
void Check(bool value, const std::source_location& at = std::source_location::current()) {
  if (!value) { std::cerr << "check failed at " << at.line() << '\n'; std::abort(); }
}
enum class Child { kReadOnly, kWrite, kWriteOtherCell, kArgumentsSnapshot, kEscape,
  kPrivateReadOnly, kPrivateReadThroughLocal, kPrivateReadOwnLocal,
  kPrivateStoreAndLexicalWrite, kPrivateInstallLocal, kPrivateInstallCaptured };
enum class CellBranch { kNone, kReceiver, kMixed };
enum class CaptureScenario { kSkippedLoop, kSkippedArguments, kJoinedResult, kStaleResult, kBase, kReceiver, kUndefined, kForwarded, kUninitializedGuard,
  kInitialUndefined, kEarlyCreation, kBranchInitialization, kBufferedMethod,
  kBufferedDescendant, kSelfGuard, kCopiedSelfGuard, kCopiedBaseGuard, kCopiedArgumentGuard, kParameterGuard };
enum class PropertyReceiver { kNone, kCaptured, kOverwritten };
enum class Layout { kForward, kReversedCapture, kReversedInitialization };
std::uint64_t Run(abc::ProfileId profile, std::size_t copies, Child child, bool print,
    CellBranch branch = CellBranch::kNone, bool literal = false, bool reference = false,
    CaptureScenario scenario = CaptureScenario::kReceiver, bool receiver_literal = false,
    bool guarded = true, Layout layout = Layout::kForward,
    PropertyReceiver property = PropertyReceiver::kNone) {
  // Pinned dynamic ISA fixture: actual derived class occurrence and closure,
  // receiver saved into local cell after super, read again after DEFINEFUNC.
  constexpr std::uint32_t kPool = 64, kOwner = 80, kLiteral = 128,
      kCaller = 256, kConstructor = 300, kChild = 350, kCallerCode = 400,
      kName = 500, kConstructorCode = 600;
  constexpr std::uint8_t kLoad = 0x60, kStore = 0x61, kReturn = 0x64,
      kUndefined = 0x00, kLexLoad = 0x3c, kLexStore = 0x3d, kDefine = 0x33,
      kSuper = 0x32, kCheckPrefix = 0xfe, kSuperCheck = 7;
  constexpr std::uint8_t kReceiver = 6, kArgument = 7, kSavedReceiver = 1, kResult = 0;
  constexpr auto kOtherCell = std::uint8_t{1 << 4}; // slot 1, depth 0.
  const bool buffered_method = scenario == CaptureScenario::kBufferedMethod;
  const bool buffered_descendant = scenario == CaptureScenario::kBufferedDescendant;
  const bool buffered_capture = buffered_method || buffered_descendant;
  constexpr auto kCreateObject =
      static_cast<std::uint8_t>(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);
  constexpr std::uint8_t kObjectSlot = 4;
  std::vector<std::uint8_t> constructor{
      static_cast<std::uint8_t>(abc::Opcode::kNEWLEXENV_IMM8), 1,
      static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8), kSavedReceiver, kReceiver,
      kSuper, 0, 1, kArgument, kStore, kResult};
  if (guarded) constructor.insert(constructor.end(), {kLoad, kSavedReceiver, kCheckPrefix, kSuperCheck, 1});
  constructor.insert(constructor.end(), {kLoad, kResult, kStore, kReceiver, kLoad, kReceiver, kLexStore, 0});
  const bool copied_guard = scenario == CaptureScenario::kCopiedBaseGuard ||
      scenario == CaptureScenario::kCopiedArgumentGuard;
  const bool base = scenario == CaptureScenario::kBase || copied_guard;
  if (base) constructor = {static_cast<std::uint8_t>(abc::Opcode::kNEWLEXENV_IMM8), 1,
      kLoad, kReceiver, kLexStore, 0};
  if (child == Child::kWriteOtherCell || child == Child::kArgumentsSnapshot) {
    constructor[1] = 2;
    constructor.insert(constructor.end(), {kUndefined, kLexStore, kOtherCell});
  }
  if (scenario == CaptureScenario::kInitialUndefined || scenario == CaptureScenario::kForwarded ||
      scenario == CaptureScenario::kEarlyCreation) {
    constructor.insert(constructor.begin() + 2, {kLoad, kReceiver, kLexStore, 0});
    if (scenario == CaptureScenario::kEarlyCreation)
      constructor.insert(constructor.begin() + 6, {kDefine, 0, 2, 0, 0, kStore, 2});
  }
  if (scenario == CaptureScenario::kUndefined || scenario == CaptureScenario::kBranchInitialization) {
    constructor[1] = 2;
    constructor.insert(constructor.end(), {kUndefined, kLexStore, 0x10});
  }
  if (scenario == CaptureScenario::kBranchInitialization) {
    // Slot 1 is initialized to undefined on every path, but its receiver store
    // is branch-local and cannot certify a child created at the join.
    constexpr auto kPastStore = std::uint8_t{6}; // branch(2) + load/store(4)
    constructor.insert(constructor.end(), {kLoad, kArgument,
        static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), kPastStore,
        kLoad, kReceiver, kLexStore, 0x10});
  }
  if (branch != CellBranch::kNone) {
    std::vector<std::uint8_t> alternate = branch == CellBranch::kMixed ?
        std::vector<std::uint8_t>{kUndefined} : std::vector<std::uint8_t>{kLoad, kReceiver};
    alternate.insert(alternate.end(), {kLexStore, 0});
    constexpr std::uint8_t kToAlternate = 8; // branch + receiver load/store + jump
    const auto to_join = static_cast<std::uint8_t>(2 + alternate.size());
    constructor.insert(constructor.end(), {kLoad, kArgument,
        static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), kToAlternate,
        kLoad, kReceiver, kLexStore, 0,
        static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), to_join});
    constructor.insert(constructor.end(), alternate.begin(), alternate.end());
  }
  if (layout != Layout::kForward) constructor.insert(constructor.end(), {kLexLoad, 0, kStore, 3});
  const auto capture_start = constructor.size();
  if (literal) constructor.insert(constructor.end(), {
      static_cast<std::uint8_t>(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16), 0, 4, 0,
      kStore, 2});
  if (buffered_method) constructor.insert(constructor.end(), {kCreateObject, 0, kObjectSlot, 0});
  else if (scenario == CaptureScenario::kEarlyCreation) constructor.insert(constructor.end(), {kLoad, 2});
  else constructor.insert(constructor.end(), {kDefine, 0, 2, 0, 0});
  if (literal) {
    constructor.insert(constructor.end(), {
        static_cast<std::uint8_t>(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8), 0, 3, 0, 2});
    if (receiver_literal) {
      // A proved initialized receiver check sits inside the literal interval,
      // immediately before the getter used by its second property. It must
      // keep its PC anchor without becoming an extra observable effect.
      for (std::size_t i = 0; guarded && i < copies; ++i)
        constructor.insert(constructor.end(), {kLoad, kReceiver, kCheckPrefix, kSuperCheck, 0});
      // The getter always reads the receiver. With no guards, the accumulator
      // still holds the closure stored in the first property, not that receiver.
      constructor.insert(constructor.end(), {kLoad, kReceiver});
      constructor.insert(constructor.end(), {
          static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 5, 0,
          static_cast<std::uint8_t>(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8), 0, 5, 0, 2});
    }
    constructor.insert(constructor.end(), {kLoad, 2});
  }
  constructor.insert(constructor.end(), {
      static_cast<std::uint8_t>(abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8), 0, 3, 0, kReceiver});
  for (std::size_t i = 0; i < copies; ++i) constructor.insert(constructor.end(), {kLexLoad, 0, kStore, 3});
  if (property == PropertyReceiver::kNone) {
    constructor.insert(constructor.end(), {kLexLoad, 0});
    if (guarded) constructor.insert(constructor.end(), {kCheckPrefix, kSuperCheck, 0});
  } else {
    // Overwriting the captured cell changes the property's receiver without
    // changing the original receiver returned by the constructor.
    if (property == PropertyReceiver::kOverwritten)
      constructor.insert(constructor.end(), {kLoad, kArgument, kLexStore, 0});
    constructor.insert(constructor.end(), {kLexLoad, 0, kStore, kSavedReceiver,
        static_cast<std::uint8_t>(abc::Opcode::kLDAI_IMM32), 1, 0, 0, 0,
        static_cast<std::uint8_t>(abc::Opcode::kLDSUPERBYVALUE_IMM8_V8), 0, kSavedReceiver,
        kLoad, kReceiver});
  }
  constructor.push_back(kReturn);
  const bool joined = scenario == CaptureScenario::kJoinedResult || scenario == CaptureScenario::kStaleResult;
  if (joined) {
    // The first arm returns a defined result. The other arm has two optional calls.
    // The second binding sees a mixed cell. A saved copy from before that
    // binding must never count as the initialized receiver on the final edge.
    constexpr auto branch_zero = static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8);
    const std::vector<std::uint8_t> bind{kSuper, 0, 1, kArgument, kStore, kResult,
        kLexLoad, 0, kCheckPrefix, kSuperCheck, 1, kLoad, kResult, kLexStore, 0};
    constructor = {static_cast<std::uint8_t>(abc::Opcode::kNEWLEXENV_IMM8), 1,
        kLoad, kReceiver, kLexStore, 0, kLoad, kArgument, branch_zero, 5,
        static_cast<std::uint8_t>(abc::Opcode::kLDTRUE), static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 0,
        kLoad, 8, branch_zero, static_cast<std::uint8_t>(2 + bind.size())};
    constructor.insert(constructor.end(), bind.begin(), bind.end());
    constructor.insert(constructor.end(), {kLexLoad, 0, kStore, kSavedReceiver,
        kLoad, 9, branch_zero, static_cast<std::uint8_t>(2 + bind.size())});
    constructor.insert(constructor.end(), bind.begin(), bind.end());
    constructor.insert(constructor.end(), {kLexLoad, 0, kCheckPrefix, kSuperCheck, 0});
    if (scenario == CaptureScenario::kStaleResult) constructor.insert(constructor.end(), {kLoad, kSavedReceiver});
    else constructor.insert(constructor.end(), {kLexLoad, 0});
    constructor.insert(constructor.end(), {static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8), 2});
    constructor[12] = static_cast<std::uint8_t>(constructor.size() - 11);
    constructor.push_back(kReturn);
  }
  if (layout != Layout::kForward) {
    Check((scenario == CaptureScenario::kInitialUndefined || scenario == CaptureScenario::kForwarded) &&
        branch == CellBranch::kNone && !literal);
    // Same execution: initialize undefined, invoke super/store its receiver,
    // create/call the closure. Only the last two blocks exchange physical PCs.
    constexpr std::size_t kInitialPrefix = 6; // NEWLEXENV and first cell store.
    constexpr std::size_t kAllocationPrefix = 2; // NEWLEXENV only.
    const auto prefix = layout == Layout::kReversedCapture ? kInitialPrefix : kAllocationPrefix;
    std::vector<std::uint8_t> reordered(constructor.begin(), constructor.begin() + prefix);
    constexpr auto jump = static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32);
    constexpr auto kJumpWidth = 1 + sizeof(std::int32_t); // pinned JMP_IMM32 encoding
    const auto append_jump = [&](std::int32_t displacement) {
      reordered.push_back(jump);
      const auto bits = static_cast<std::uint32_t>(displacement);
      for (std::size_t i = 0; i < sizeof(bits); ++i) reordered.push_back(bits >> (i * 8));
    };
    Check(constructor.size() + kJumpWidth <= INT32_MAX);
    if (layout == Layout::kReversedCapture) {
      const auto capture_size = constructor.size() - capture_start;
      append_jump(static_cast<std::int32_t>(capture_size + kJumpWidth));
      const auto destination = reordered.size();
      reordered.insert(reordered.end(), constructor.begin() + capture_start, constructor.end());
      reordered.insert(reordered.end(), constructor.begin() + kInitialPrefix, constructor.begin() + capture_start);
      append_jump(static_cast<std::int32_t>(static_cast<std::ptrdiff_t>(destination) - reordered.size()));
    } else {
      // The initial undefined write is physically after super/closure/return,
      // yet entry jumps to it and it jumps back to the super block.
      append_jump(static_cast<std::int32_t>(constructor.size() - kInitialPrefix + kJumpWidth));
      const auto destination = reordered.size();
      reordered.insert(reordered.end(), constructor.begin() + kInitialPrefix, constructor.end());
      reordered.insert(reordered.end(), constructor.begin() + kAllocationPrefix, constructor.begin() + kInitialPrefix);
      append_jump(static_cast<std::int32_t>(static_cast<std::ptrdiff_t>(destination) - reordered.size()));
    }
    constructor = std::move(reordered);
  }
  std::vector<std::uint8_t> descendant{kLexLoad, 0, kReturn};
  // LD/STLEXVAR_IMM4_IMM4 packs depth in the low nibble and slot in the high
  // nibble (the pinned dynamic ISA). Slot 1 is Language but stores undefined.
  constexpr auto kUndefinedCellAddress = std::uint8_t{1 << 4};
  const auto captured = scenario == CaptureScenario::kUndefined || scenario == CaptureScenario::kBranchInitialization ?
      kUndefinedCellAddress : std::uint8_t{0};
  const auto check = scenario == CaptureScenario::kUninitializedGuard ? std::uint8_t{1} : std::uint8_t{0};
  if (reference) descendant = {
      kLexLoad, captured, kCheckPrefix, kSuperCheck, check, kStore, 3,
      kLoad, 3, static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 4, 0, kStore, 0,
      kLexLoad, captured, kCheckPrefix, kSuperCheck, check, kStore, 2,
      kLoad, 2, static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 5, 0, kStore, 2,
      kLoad, 0, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 2, kReturn};
  if (reference) {
    descendant.pop_back();
    const auto call = descendant;
    for (std::size_t i = 1; i < copies; ++i) descendant.insert(descendant.end(), call.begin(), call.end());
    descendant.push_back(kReturn);
  }
  if (child == Child::kWrite) descendant.insert(descendant.begin(), {kUndefined, kLexStore, 0});
  if (child == Child::kWriteOtherCell || child == Child::kArgumentsSnapshot)
    descendant.insert(descendant.begin(), {kUndefined, kLexStore, kOtherCell});
  if (child == Child::kArgumentsSnapshot)
    descendant.insert(descendant.begin(), static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS));
  if (child == Child::kEscape) descendant.insert(descendant.begin(), {0xfc, 0x00});
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  if (scenario == CaptureScenario::kSkippedLoop) {
    // An impossible loop creates a lexical frame at the join. Any live
    // child write following it still disqualifies a captured receiver.
    descendant.insert(descendant.begin(), {byte(Op::kLDAI_IMM32), 0, 0, 0, 0,
        byte(Op::kJEQZ_IMM8), 6, byte(Op::kNEWLEXENV_IMM8), 1, byte(Op::kJNEZ_IMM8), 0xfe});
  }
  if (scenario == CaptureScenario::kSkippedArguments) {
    // The constant jump skips the entire loop. Its arguments snapshot
    // cannot expose the receiver, but a store after the join still can.
    descendant.insert(descendant.begin(), {byte(Op::kLDAI_IMM32), 1, 0, 0, 0,
        byte(Op::kJNEZ_IMM16), 8, 0, byte(Op::kLDTRUE), byte(Op::kGETUNMAPPEDARGS),
        byte(Op::kJNSTRICTEQUNDEFINED_IMM16), 0xfe, 0xff});
  }
  const bool local_private_read = child == Child::kPrivateReadThroughLocal || child == Child::kPrivateReadOwnLocal;
  if (child == Child::kPrivateReadOnly || local_private_read) {
    const auto level = static_cast<std::uint8_t>(child == Child::kPrivateReadThroughLocal ? 1 : 0);
    descendant.insert(descendant.begin(), {kLexLoad, 0, byte(Op::kLDPRIVATEPROPERTY_IMM8_IMM16_IMM16), 0, level, 0, 0, 0});
    if (local_private_read) {
      descendant.insert(descendant.begin() + 8, byte(Op::kPOPLEXENV));
      descendant.insert(descendant.begin(), {byte(Op::kNEWLEXENV_IMM8), 1});
    }
  }
  if (child == Child::kPrivateStoreAndLexicalWrite)
    descendant.insert(descendant.begin(), {kUndefined, kLexStore, 0,
        byte(Op::kSTPRIVATEPROPERTY_IMM8_IMM16_IMM16_V8), 0, 0, 0, 0, 0, 0});
  if (child == Child::kPrivateInstallLocal || child == Child::kPrivateInstallCaptured) {
    constexpr auto install = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CREATEPRIVATEPROPERTY_PREF_IMM16_ID16);
    descendant.insert(descendant.begin(), {static_cast<std::uint8_t>(install),
        static_cast<std::uint8_t>(install >> 8), 1, 0, 1, 0});
    if (child == Child::kPrivateInstallLocal) {
      descendant.insert(descendant.begin() + 6, byte(Op::kPOPLEXENV));
      descendant.insert(descendant.begin(), {byte(Op::kNEWLEXENV_IMM8), 1});
    }
  }
  std::vector<std::uint8_t> caller{kLoad, 4, kStore, 0, 0x35, 0, 0, 0, 1, 0, 1, 0, 0, kReturn};
  const auto child_code = kConstructorCode + static_cast<std::uint32_t>(constructor.size()) + 32;
  const bool copied = scenario == CaptureScenario::kCopiedSelfGuard;
  const bool self_guard = copied || scenario == CaptureScenario::kSelfGuard ||
      scenario == CaptureScenario::kParameterGuard;
  if (self_guard) {
    // The invocation function follows the locals. A parameter can still
    // be undefined, even with a literal undefined default.
    const std::uint8_t self = copied ? 1 : 0;
    constexpr std::uint8_t first_parameter = 3;
    const auto input = scenario == CaptureScenario::kParameterGuard ? first_parameter : self;
    const auto parameter = static_cast<std::uint8_t>(self + first_parameter);
    // Literal default keeps the declared length at zero.
    constexpr std::uint8_t skip_default = 5;
    descendant = {kUndefined, byte(Op::kSTRICTEQ_IMM8_V8), 0, parameter,
                  byte(Op::kJEQZ_IMM8), skip_default, kUndefined, kStore, parameter,
                  kLoad, input};
    if (copied) descendant.insert(descendant.end(), {kStore, 0, kLoad, 0});
    descendant.insert(descendant.end(), {kCheckPrefix, kSuperCheck, 0, kLoad, self, kReturn});
  }
  const auto grandchild_code = child_code + static_cast<std::uint32_t>(descendant.size()) + 32;
  const bool forwarded = scenario == CaptureScenario::kForwarded || buffered_descendant;
  std::vector<std::uint8_t> bytes(grandchild_code + descendant.size() + 32);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < sizeof(value); ++i) bytes[at + i] = value >> (8 * i);
  };
  word(kPool, kConstructor); word(kPool + 4, kLiteral); word(kPool + 8, kChild); word(kPool + 12, kName);
  word(kLiteral, 2); bytes[kLiteral + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger); word(kLiteral + 5, 0);
  constexpr std::string_view kMemberName = "callback";
  bytes[kName] = (kMemberName.size() << 1) | 1;
  std::copy(kMemberName.begin(), kMemberName.end(), bytes.begin() + kName + 1);
  if (reference || receiver_literal) {
    constexpr std::uint32_t kActionName = 520, kArgumentName = 540;
    word(kPool + 16, kActionName); word(kPool + 20, kArgumentName);
    for (const auto [at, name] : {std::pair{kActionName, std::string_view{"action"}},
        std::pair{kArgumentName, std::string_view{"argument"}}}) {
      bytes[at] = (name.size() << 1) | 1;
      std::copy(name.begin(), name.end(), bytes.begin() + at + 1);
    }
  }
  constexpr std::uint32_t kGrandchild = 380;
  if (forwarded) word(kPool + 24, kGrandchild);
  constexpr std::uint32_t kObjectBuffer = 160;
  if (literal || buffered_capture) {
    word(kPool + 16, kObjectBuffer); word(kObjectBuffer, buffered_capture ? 6 : 4);
    bytes[kObjectBuffer + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
    word(kObjectBuffer + 5, kName);
    bytes[kObjectBuffer + 9] = static_cast<std::uint8_t>(
        buffered_capture ? abc::LiteralTag::kMethod : abc::LiteralTag::kInteger);
    word(kObjectBuffer + 10, buffered_method ? kChild : buffered_descendant ? kGrandchild : 0);
    if (buffered_capture)
      bytes[kObjectBuffer + 14] = static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate);
  }
  const auto write_body = [&](std::uint32_t at, std::uint32_t locals, std::uint32_t arguments,
      const std::vector<std::uint8_t>& code) {
    auto cursor = at;
    const auto uleb = [&](std::uint32_t value) {
      do { auto byte = value & 0x7f; value >>= 7; bytes[cursor++] = byte | (value ? 0x80 : 0); } while (value);
    };
    const bool guarded_body = copied_guard && at == kConstructorCode;
    uleb(locals); uleb(arguments); uleb(code.size()); uleb(guarded_body);
    const auto start = cursor; std::copy(code.begin(), code.end(), bytes.begin() + start);
    if (guarded_body) {
      cursor += code.size();
      uleb(0); uleb(5); uleb(1); uleb(0); uleb(6); uleb(1);
    }
    return abc::CodeInfo{{at}, {start}, locals, arguments, static_cast<std::uint32_t>(code.size()), guarded_body};
  };
  if (base) {
    caller.erase(caller.begin());
    caller.front() = static_cast<std::uint8_t>(abc::Opcode::kLDHOLE);
  }
  const auto caller_info = write_body(kCallerCode, 1, 4, caller);
  if (copied_guard) {
    // A real catch forces phased import, retaining the LDA as an SSA copy.
    const auto source = scenario == CaptureScenario::kCopiedBaseGuard ? kReceiver : kArgument;
    constructor = {kLoad, source, kCheckPrefix, kSuperCheck, 0, kReturn, kReturn};
  }
  const auto constructor_info = write_body(kConstructorCode, 4, joined ? 6 : 4, constructor);
  const auto child_info = write_body(child_code, reference && !forwarded ? 4 : copied ? 1 : 0, self_guard ? 4 : 3,
      buffered_descendant ? std::vector<std::uint8_t>{kCreateObject, 0, kObjectSlot, 0, kReturn} :
      forwarded ? std::vector<std::uint8_t>{kDefine, 0, 6, 0, 0, kReturn} : descendant);
  std::optional<abc::CodeInfo> grandchild_info;
  if (forwarded) grandchild_info = write_body(grandchild_code, 4, 3, descendant);
  char path[] = "/tmp/abcd-derived-cells-XXXXXX"; const int fd = mkstemp(path); Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size())); Check(close(fd) == 0);
  const auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header; header.kind = abc::AbcKind::kDynamic; header.profile = profile;
  header.version = profile == abc::ProfileId::kDynamic1202 ? abc::AbcVersion{12, 0, 2, 0} :
      profile == abc::ProfileId::kDynamic1301 ? abc::AbcVersion{13, 0, 1, 0} : abc::AbcVersion{12, 0, 6, 0};
  header.layout = abc::DynamicLayout{}; header.file_size = bytes.size();
  abc::MetadataIndex index; index.regions.push_back({kCaller, kCallerCode, {}, {forwarded ? 7U : reference || receiver_literal ? 6U : literal || buffered_capture ? 5U : 4U, kPool}, {}, {}});
  index.methods.resize(forwarded ? 4 : 3);
  for (auto& method : index.methods) method.owner_offset = {kOwner};
  index.methods[0].offset = {kCaller}; index.methods[0].code = caller_info;
  index.methods[1].offset = {kConstructor}; index.methods[1].code = constructor_info;
  index.methods[1].name = "Fixture"; index.methods[1].name_utf16_length = 7;
  index.methods[2].offset = {kChild}; index.methods[2].code = child_info;
  index.methods[2].name = "#*#"; index.methods[2].name_utf16_length = 3;
  constexpr auto kKindShift = 8;
  index.methods[2].access_flags = static_cast<std::uint32_t>(
      buffered_method ? abc::FunctionKind::kNone : abc::FunctionKind::kArrow) << kKindShift;
  if (forwarded) {
    index.methods[3] = index.methods[2]; index.methods[3].offset = {kGrandchild};
    index.methods[3].code = *grandchild_info;
    if (buffered_descendant)
      index.methods[3].access_flags = static_cast<std::uint32_t>(abc::FunctionKind::kNone) << kKindShift;
  }
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(file, header, index, lookup));
  const auto identity = MakeRouteInputIdentity(std::get<corpus::FileFingerprint>(file.Fingerprint()), header);
  auto loaded_parent = ReadFunctionValues(file, header, index, {0}, identity, InputCaptureMode::kClosed);
  Check(std::holds_alternative<FileFunction>(loaded_parent));
  const auto& parent = std::get<FileFunction>(loaded_parent);
  Check(parent.values.classes.classes.size() == 1); const auto creation = parent.values.classes.classes.front().operation;
  auto resolved = ClassTreeContext::ResolveConstructor(file, header, index, lookup, roles, parent, creation, identity);
  Check(std::holds_alternative<ClassTreeContext>(resolved));
  FunctionContext context{std::get<ClassTreeContext>(std::move(resolved))};
  if (copied_guard) {
    Check(context.Callable() == CallableKind::kBaseConstructor);
    const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
    auto prepared = PreparedFamily::PrepareConstructor(file, header, index, lookup, roles, functions, parent, creation,
        identity, {Strictness::kStrict, nullptr, FunctionFragment::kClassMember});
    Check(std::holds_alternative<PreparedFamily>(prepared) == (scenario == CaptureScenario::kCopiedBaseGuard));
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return 0;
  }
  if (joined) {
    auto loaded = FilePhasedFunction::Read(file, header, index, context);
    Check(std::holds_alternative<FilePhasedFunction>(loaded));
    auto proof = PhasedDerivedProjection::Prove(std::get<FilePhasedFunction>(loaded), context);
    if (scenario == CaptureScenario::kStaleResult)
      Check(std::get<DerivedProjectionError>(proof) == DerivedProjectionError::kOperand);
    else {
      const auto& projection = std::get<PhasedDerivedProjection>(proof);
      Check(projection.Native() && projection.Native()->bindings.size() == 2);
    }
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return 0;
  }
  auto loaded = ReadFunctionValues(file, header, index, {1}, identity, InputCaptureMode::kConditional, nullptr, &context);
  Check(std::holds_alternative<FileFunction>(loaded)); auto& function = std::get<FileFunction>(loaded);
  if (layout == Layout::kReversedCapture) {
    const auto& input = function.input.Input();
    auto built = BuildLocalSsa(function.body, input.flow, input.ssa, function.frame.registers,
        profile);
    Check(std::holds_alternative<LocalSsa>(built));
    const auto& local = std::get<LocalSsa>(built);
    Check(local.unpreserved_capture.has_value());
    const auto super = std::find_if(input.instructions.begin(), input.instructions.end(), [](const auto& site) {
      return std::holds_alternative<SuperRange>(site.operation);
    });
    Check(super != input.instructions.end());
    const InstructionId super_site{static_cast<std::uint32_t>(super - input.instructions.begin())};
    std::size_t safe = 0, exposed = 0;
    for (const auto& read : local.values.AllReads()) {
      if (read.instruction > super_site) {
        // Physically higher but executed before creation: still a valid read.
        Check(local.PreservesRead(read.instruction)); ++safe;
      } else {
        Check(!local.PreservesRead(read.instruction)); ++exposed;
      }
    }
    Check(safe == 1 && exposed == copies + 1);
    Check(!local.PreservesRead({static_cast<std::uint32_t>(input.instructions.size())}));
  }
  if (base) {
    Check(context.Callable() == CallableKind::kBaseConstructor);
    const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
    auto prepared = PreparedFamily::PrepareConstructor(file, header, index, lookup, roles, functions, parent, creation,
        identity, {Strictness::kStrict, nullptr, FunctionFragment::kClassMember});
    Check(std::holds_alternative<PreparedFamily>(prepared) ==
        (branch != CellBranch::kMixed && child != Child::kWrite));
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return 0;
  }
  if (child == Child::kArgumentsSnapshot) {
    const auto inspect = [&](const abc::MetadataIndex& metadata) {
      MethodConstants constants(file, header, metadata, context.Target(), {});
      return std::get<CapturePreservations>(
          ProveCapturePreservation(function.body, constants, &lookup, CaptureDetail::kPrivateAccesses));
    };
    const auto proof = inspect(index);
    Check(proof.sites.size() == 1 && proof.sites.front().writes.size() == 1);
    const auto cell = proof.sites.front().writes.front();
    Check(cell.depth.value == 0 && cell.slot.value == 1);
    auto malformed = index;
    malformed.methods[2].code->arguments = 2;
    Check(inspect(malformed).sites.empty());
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return 0;
  }
  const DerivedCaptureInput captures{file, header, index, lookup};
  const auto projected = ProjectDerivedConstructor(function, context, &captures);
  if (property != PropertyReceiver::kNone) {
    Check(std::holds_alternative<DerivedProjection>(projected));
    const auto& protocol = std::get<DerivedProjection>(projected);
    Check(!VerifyDerivedProjection(function, context, protocol, &captures));
    const bool receiver = property == PropertyReceiver::kCaptured;
    Check(protocol.property_receivers.has_value() == receiver);
    if (receiver) {
      Check(protocol.property_receivers->Matches(function, function.values.graph));
      Check(protocol.property_receivers->Uses().size() == 1);
      auto incomplete = protocol;
      incomplete.property_receivers.reset();
      Check(VerifyDerivedProjection(function, context, incomplete, &captures) ==
          DerivedProjectionError::kCoverage);
    }
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0);
    return 0;
  }
  if (buffered_capture) {
    MethodConstants constants(file, header, index, context.Target(), {});
    const auto proof = std::get<CapturePreservations>(
        ProveCapturePreservation(function.body, constants, &lookup, CaptureDetail::kPrivateAccesses));
    if (child == Child::kPrivateReadOnly || local_private_read || child == Child::kPrivateStoreAndLexicalWrite ||
        child == Child::kPrivateInstallLocal || child == Child::kPrivateInstallCaptured) {
      if (child == Child::kPrivateInstallCaptured) {
        Check(proof.sites.empty());
      } else {
        Check(proof.sites.size() == 1);
        const auto& writes = proof.sites.front().writes;
        if (child == Child::kPrivateStoreAndLexicalWrite) {
          Check(writes.size() == 1 && writes.front().depth.value == 0 && writes.front().slot.value == 0);
        } else {
          Check(writes.empty());
        }
      }
      const bool observes_name = child == Child::kPrivateReadOnly || child == Child::kPrivateReadThroughLocal ||
          child == Child::kPrivateStoreAndLexicalWrite;
      if (observes_name) {
        Check(proof.private_accesses.size() == 1 && proof.private_targets.size() == 1);
        const auto& use = proof.private_accesses.front();
        const auto& creation = proof.private_targets.front();
        Check(use.method == creation.method && creation.creation == proof.sites.front().pc);
        Check(use.cell.depth.value == 0 && use.cell.slot.value == 0);
      } else {
        Check(proof.private_accesses.empty() && proof.private_targets.empty());
      }
      Check(!file.CheckUnchanged()); Check(unlink(path) == 0);
      return proof.work_units;
    }
    if (child == Child::kEscape) {
      Check(proof.sites.empty() && proof.lexical_reads.empty());
    } else {
      Check(proof.sites.size() == 1);
      Check(proof.lexical_reads.size() == 1 && proof.lexical_reads.front().creation == proof.sites.front().pc);
      Check(proof.lexical_reads.front().cell.depth.value == 0 && proof.lexical_reads.front().cell.slot.value == 0);
      const auto& writes = proof.sites.front().writes;
      if (child == Child::kReadOnly) Check(writes.empty());
      else {
        Check(writes.size() == 1 && writes.front().depth.value == 0);
        Check(writes.front().slot.value == (child == Child::kWrite ? 0 : 1));
      }
    }
    if (child == Child::kReadOnly || child == Child::kWriteOtherCell) {
      Check(std::holds_alternative<DerivedProjection>(projected));
      Check(!VerifyDerivedProjection(function, context, std::get<DerivedProjection>(projected), &captures));
    } else {
      Check(std::get<DerivedProjectionError>(projected) == DerivedProjectionError::kProtocol);
    }
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0);
    return proof.work_units;
  }
  if (child == Child::kWrite || child == Child::kEscape || branch == CellBranch::kMixed) {
    if (const auto* error = std::get_if<DerivedProjectionError>(&projected))
      Check(*error == DerivedProjectionError::kProtocol);
    else {
      // Register initialization alone can succeed without root guards, but a
      // writable/mixed cell grants no immutable receiver fact. The descendant's
      // real initialized guard cannot be omitted or falsely published.
      Check(!guarded && reference);
      const auto& protocol = std::get<DerivedProjection>(projected);
      Check(protocol.receiver_cells.empty());
      if (child != Child::kReadOnly) Check(protocol.receiver_initializations.empty());
      const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
      Check(std::holds_alternative<FamilyPrepareFailure>(PreparedFamily::PrepareConstructor(
          file, header, index, lookup, roles, functions, parent, creation, identity,
          {Strictness::kStrict, nullptr, FunctionFragment::kClassMember})));
    }
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return 0;
  }
  if (const auto* error = std::get_if<DerivedProjectionError>(&projected)) std::cerr << "projection error " << static_cast<unsigned>(*error) << '\n';
  Check(std::holds_alternative<DerivedProjection>(projected));
  const auto& protocol = std::get<DerivedProjection>(projected);
  if (layout == Layout::kReversedInitialization) {
    Check(protocol.receiver_initializations.size() == 1);
    const auto& input = function.input.Input();
    const auto other = std::find_if(input.instructions.rbegin(), input.instructions.rend(), [](const auto& site) {
      return std::holds_alternative<LexicalStore>(site.operation);
    });
    Check(other != input.instructions.rend());
    const auto other_site = static_cast<std::uint32_t>(input.instructions.rend() - other - 1);
    Check(protocol.receiver_initializations.front().store.value < other_site);
  }
  Check(protocol.guards.size() == (guarded ? (receiver_literal ? copies + 2 : 2) : 0));
  Check(protocol.receiver_cells.size() + protocol.receiver_initializations.size() ==
      (scenario == CaptureScenario::kBranchInitialization ? 2 : 1));
  Check(!VerifyDerivedProjection(function, context, protocol, &captures));
  const auto without_captures = ProjectDerivedConstructor(function, context);
  if (guarded) Check(std::get<DerivedProjectionError>(without_captures) == DerivedProjectionError::kProtocol);
  else {
    // With no lexical guards to omit, register initialization alone is valid.
    // It does not grant receiver origins to captured cells without preservation.
    Check(std::holds_alternative<DerivedProjection>(without_captures));
    const auto& isolated = std::get<DerivedProjection>(without_captures);
    Check(isolated.receiver_cells.empty() && isolated.receiver_initializations.empty());
  }
  MethodConstants constants(file, header, index, context.Target(), {});
  const auto preserved = std::get<CapturePreservations>(ProveCapturePreservation(function.body, constants, &lookup));
  if (child == Child::kWriteOtherCell) {
    Check(preserved.sites.size() == 1 && preserved.sites.front().writes.size() == 1);
    const auto write = preserved.sites.front().writes.front();
    Check(write.depth.value == 0 && write.slot.value == 1);
  }
  const auto classified = BuildDerivedValueStates(function, protocol.calls, preserved.sites);
  Check(std::holds_alternative<DerivedValueStates>(classified));
  const auto work = std::get<DerivedValueStates>(classified).values.size();
  if (copies == 1) for (const std::size_t unused : {200U, 201U, 400U, 800U}) {
    auto unrelated = index; unrelated.methods.resize(index.methods.size() + unused);
    for (std::size_t i = index.methods.size(); i < unrelated.methods.size(); ++i)
      unrelated.methods[i].offset = {static_cast<std::uint32_t>(10000 + i)};
    const auto large_lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(unrelated.methods));
    MethodConstants large_constants(file, header, unrelated, context.Target(), {});
    const auto sparse = std::get<CapturePreservations>(ProveCapturePreservation(function.body,
        large_constants, &large_lookup));
    Check(sparse.sites.size() == preserved.sites.size());
    // Only logarithmic method-target lookups change; no ambient-file census.
  }

  auto& graph = function.values.graph;
  {
    Check(protocol.calls.size() == 1);
    auto& call = graph.ops[protocol.calls.front().value];
    Check(call.use_count == 1);
    auto& argument = graph.uses[call.first_use.value];
    Check(argument.input && argument.role == OperandRole::kArgument);
    const auto saved = argument;
    const auto reject = [&] {
      Check(VerifyDerivedProjection(function, context, protocol, &captures) == DerivedProjectionError::kOperand);
      argument = saved;
    };
    argument.role = OperandRole::kConstructor;
    reject();
    argument.purpose = ReadPurpose::kProtocol;
    reject();
    argument.owner = ValueId{0};
    reject();
    argument.life = ValueLife::kRemoved;
    reject();
    ++argument.input->ordinal;
    reject();
    ++argument.input->site.value;
    reject();
    argument.input.reset();
    reject();
    argument.incoming.emplace();
    reject();
    Check(!VerifyDerivedProjection(function, context, protocol, &captures));
  }
  auto load = std::find_if(graph.ops.begin(), graph.ops.end(), [](const auto& op) { return std::holds_alternative<ValueLexicalLoad>(op.operation); });
  Check(load != graph.ops.end()); auto& address = std::get<ValueLexicalLoad>(load->operation).address;
  ++address.slot.value;
  Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &captures)) == DerivedProjectionError::kOperand);
  --address.slot.value;
  auto store = std::find_if(graph.ops.rbegin(), graph.ops.rend(), [](const auto& op) {
    const auto* store = std::get_if<ValueLexicalStore>(&op.operation);
    return store && store->address.slot.value == 0;
  });
  Check(store != graph.ops.rend()); auto& operand = graph.uses[store->first_use.value].operand;
  const auto original = operand; operand = SpecialValue::kUndefined;
  if (guarded)
    Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &captures)) == DerivedProjectionError::kOperand);
  else {
    // The edited store needs no guard omission, but loses its receiver fact.
    // A cached projection cannot keep the original cell initialization claim.
    const auto changed = ProjectDerivedConstructor(function, context, &captures);
    if (const auto* error = std::get_if<DerivedProjectionError>(&changed))
      Check(*error == DerivedProjectionError::kOperand);
    else {
      const auto& changed_protocol = std::get<DerivedProjection>(changed);
      Check(changed_protocol.receiver_cells != protocol.receiver_cells ||
          changed_protocol.receiver_initializations != protocol.receiver_initializations);
    }
    Check(VerifyDerivedProjection(function, context, protocol, &captures).has_value());
  }
  operand = original;
  // A later cell read cannot retroactively initialize the store that defines
  // that cell. Reject working-graph feedback before solving receiver origins.
  Check(load->result.has_value()); operand = *load->result;
  Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &captures)) == DerivedProjectionError::kOperand);
  operand = original;
  auto& stored_address = std::get<ValueLexicalStore>(store->operation).address;
  ++stored_address.slot.value;
  Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &captures)) == DerivedProjectionError::kOperand);
  --stored_address.slot.value;
  const auto saved_origin = graph.origins[load->origin.value].pc;
  ++graph.origins[load->origin.value].pc.value;
  Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &captures)) == DerivedProjectionError::kOrigin);
  graph.origins[load->origin.value].pc = saved_origin;
  auto wrong_header = header; ++wrong_header.version.bytes[0];
  const DerivedCaptureInput wrong_input{file, wrong_header, index, lookup};
  Check(std::get<DerivedProjectionError>(ProjectDerivedConstructor(function, context, &wrong_input)) == DerivedProjectionError::kOwner);

  auto missing = protocol;
  if (missing.guards.empty()) missing.guards.push_back(protocol.calls.at(0));
  else missing.guards.pop_back();
  Check(VerifyDerivedProjection(function, context, missing, &captures) == DerivedProjectionError::kCoverage);
  auto wrong_receiver = protocol; wrong_receiver.receiver_cells.clear(); wrong_receiver.receiver_initializations.clear();
  Check(VerifyDerivedProjection(function, context, wrong_receiver, &captures) == DerivedProjectionError::kCoverage);
  const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
  auto prepared = PreparedFamily::PrepareConstructor(file, header, index, lookup, roles, functions, parent, creation,
      identity, {Strictness::kStrict, nullptr, FunctionFragment::kClassMember});
  if (scenario == CaptureScenario::kUndefined || scenario == CaptureScenario::kUninitializedGuard ||
      scenario == CaptureScenario::kBranchInitialization) {
    Check(std::holds_alternative<FamilyPrepareFailure>(prepared));
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return work;
  }
  if (scenario == CaptureScenario::kParameterGuard) {
    Check(std::holds_alternative<FamilyPrepareFailure>(prepared));
    const auto& failure = std::get<FamilyPrepareFailure>(prepared);
    const auto& tree = std::get<FamilyTreeFailure>(failure.cause);
    Check(std::get<FunctionTreeFailure>(tree.cause) == FunctionTreeError::kExpression);
    Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return work;
  }
  if (const auto* error = std::get_if<FamilyPrepareFailure>(&prepared)) {
    std::cerr << "family failure " << error->cause.index() << " copies " << copies << " guarded " << guarded
              << " literal " << literal << " scenario " << static_cast<unsigned>(scenario);
    if (const auto* kind = std::get_if<FamilyPrepareError>(&error->cause))
      std::cerr << " preparation error " << static_cast<unsigned>(*kind);
    if (const auto* tree = std::get_if<FamilyTreeFailure>(&error->cause)) {
      std::cerr << " member " << tree->member.value << " tree cause " << tree->cause.index();
      std::visit([](const auto& cause) {
        using T = std::decay_t<decltype(cause)>;
        if constexpr (std::is_enum_v<T>) std::cerr << " error " << static_cast<unsigned>(cause);
        if constexpr (std::is_same_v<T, FunctionTreeFailure>) {
          std::cerr << " function kind " << static_cast<unsigned>(cause.kind) << " cause " << cause.cause.index();
          std::visit([](const auto& inner) {
            using U = std::decay_t<decltype(inner)>;
            if constexpr (std::is_enum_v<U>) std::cerr << " value " << static_cast<unsigned>(inner);
            if constexpr (requires { inner.kind; }) std::cerr << " inner kind " << static_cast<unsigned>(inner.kind);
            if constexpr (std::is_same_v<U, TreeSemanticFailure>)
              if (const auto* flow = std::get_if<TreeFlowError>(&inner.cause)) std::cerr << " flow " << static_cast<unsigned>(*flow);
          }, cause.cause);
        }
      }, tree->cause);
    }
    std::cerr << '\n';
  }
  Check(std::holds_alternative<PreparedFamily>(prepared));
  if (self_guard) {
    const auto& arrow = std::get<PreparedFamily>(prepared).Family().members.at(1).tree;
    Check(arrow.self && arrow.self_form == SelfForm::kCreationBinding);
    Check(arrow.receiver_guards.size() == 1);
    Check(arrow.parameters.size() == 1 && arrow.parameters.front().initializer);
  }
  const auto family_work = std::get<PreparedFamily>(prepared).Family().members.front().tree.operations.size();
  Check(std::get<PreparedFamily>(prepared).Family().members.front().tree.receiver_guards == protocol.guards);
  if (receiver_literal) {
    const auto& tree = std::get<PreparedFamily>(prepared).Family().members.front().tree;
    Check(tree.receiver_guards.size() == (guarded ? copies + 2 : 0));
    std::size_t anchors = 0;
    for (const auto& placement : tree.operations)
      if (std::binary_search(tree.receiver_guards.begin(), tree.receiver_guards.end(), placement.operation)) {
        Check(std::holds_alternative<AnchorId>(placement.node)); ++anchors;
      }
    Check(anchors == tree.receiver_guards.size());
  }
  if (reference) {
    const auto& family = std::get<PreparedFamily>(prepared).Family();
    const auto& descendant = family.members.back().tree;
    if (scenario == CaptureScenario::kEarlyCreation) {
      // The closure exists before super commits. Its first receiver check
      // remains a native lexical this read, which proves the later check.
      Check(descendant.receiver_guards.size() + 1 == copies * 2);
      Check(std::ranges::count_if(descendant.statements, [&](const auto& node) {
        const auto* statement = std::get_if<ExpressionStmt>(&node.statement);
        return statement && std::holds_alternative<ThisExpr>(
            descendant.expressions[statement->expression.value].expression);
      }) == 1);
    } else {
      Check(descendant.receiver_guards.size() == copies * 2);
    }
  }
  std::ostringstream output;
  const auto emitted = FamilyEmission::Write(std::get<PreparedFamily>(std::move(prepared)),
      {Strictness::kStrict, nullptr, FunctionFragment::kClassMember}, output, {});
  Check(std::holds_alternative<FamilyEmission>(emitted));
  if (print) std::cout << nlohmann::json{{"source", output.str()}}.dump() << '\n';
  Check(!file.CheckUnchanged()); Check(unlink(path) == 0); return reference || receiver_literal ? family_work : work;
}
}
int main(int argc, char** argv) {
  if (argc == 1) Run(abc::ProfileId::kDynamic1206, 1, Child::kArgumentsSnapshot, false);
  for (const auto scenario : {CaptureScenario::kJoinedResult, CaptureScenario::kStaleResult})
    Run(abc::ProfileId::kDynamic1206, 1, Child::kReadOnly, false, CellBranch::kNone, false, false, scenario);
  const RegisterValue joined{{}, PhiValue{{7}}};
  Check(DerivedResultDomains::JoinedAtReturn(joined, {7}, {}));
  Check(!DerivedResultDomains::JoinedAtReturn(joined, {8}, {}));
  Check(!DerivedResultDomains::JoinedAtReturn(joined, {7}, 0));
  Check(!DerivedResultDomains::JoinedAtReturn({{}, InstructionValue{{7}}}, {7}, {}));
  if (argc == 1) {
    for (auto scenario : {CaptureScenario::kSelfGuard, CaptureScenario::kCopiedSelfGuard,
                          CaptureScenario::kParameterGuard})
      Run(abc::ProfileId::kDynamic1301, 1, Child::kReadOnly, false, CellBranch::kNone, false, false, scenario);
  }
  const std::string_view mode = argc == 2 ? argv[1] : "";
  if (mode == "--early-reference-source") {
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
      Run(profile, 1, Child::kReadOnly, true, CellBranch::kNone, false, true,
          CaptureScenario::kEarlyCreation, false, false);
    return 0;
  }
  const bool reversed = mode == "--reversed-reference-source" || mode == "--unguarded-reversed-reference-source" ||
      mode == "--reversed-forward-reference-source" || mode == "--unguarded-reversed-forward-reference-source";
  const bool initialization = mode == "--reversed-initialization-reference-source" || mode == "--unguarded-reversed-initialization-reference-source" ||
      mode == "--reversed-initialization-forward-reference-source" || mode == "--unguarded-reversed-initialization-forward-reference-source";
  if (reversed || initialization) {
    const bool forwarded = mode == "--reversed-forward-reference-source" || mode == "--unguarded-reversed-forward-reference-source" ||
        mode == "--reversed-initialization-forward-reference-source" || mode == "--unguarded-reversed-initialization-forward-reference-source";
    const bool guarded = mode == "--reversed-reference-source" || mode == "--reversed-forward-reference-source" ||
        mode == "--reversed-initialization-reference-source" || mode == "--reversed-initialization-forward-reference-source";
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
      Run(profile, 1, Child::kReadOnly, true, CellBranch::kNone, false, true,
          forwarded ? CaptureScenario::kForwarded : CaptureScenario::kInitialUndefined, false, guarded,
          initialization ? Layout::kReversedInitialization : Layout::kReversedCapture);
    return 0;
  }
  Check(argc == 1 || (argc == 2 && (std::string_view(argv[1]) == "--source" ||
      std::string_view(argv[1]) == "--literal-source" || std::string_view(argv[1]) == "--reference-source" ||
      std::string_view(argv[1]) == "--forward-reference-source" || std::string_view(argv[1]) == "--receiver-literal-source" ||
      std::string_view(argv[1]) == "--unguarded-source" || std::string_view(argv[1]) == "--unguarded-literal-source" ||
      std::string_view(argv[1]) == "--unguarded-receiver-literal-source" ||
      std::string_view(argv[1]) == "--unguarded-reference-source" || std::string_view(argv[1]) == "--unguarded-forward-reference-source" ||
      std::string_view(argv[1]) == "--reversed-reference-source")));
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    if (argc == 2) { Run(profile, 1, Child::kReadOnly, true, CellBranch::kNone,
        (std::string_view(argv[1]) == "--literal-source" || std::string_view(argv[1]) == "--receiver-literal-source" ||
         std::string_view(argv[1]) == "--unguarded-literal-source" ||
         std::string_view(argv[1]) == "--unguarded-receiver-literal-source"), std::string_view(argv[1]) == "--reference-source" ||
        std::string_view(argv[1]) == "--forward-reference-source" || std::string_view(argv[1]) == "--unguarded-reference-source" ||
        std::string_view(argv[1]) == "--unguarded-forward-reference-source" || std::string_view(argv[1]) == "--reversed-reference-source",
        std::string_view(argv[1]) == "--forward-reference-source" || std::string_view(argv[1]) == "--unguarded-forward-reference-source" ? CaptureScenario::kForwarded :
        std::string_view(argv[1]) == "--reference-source" || std::string_view(argv[1]) == "--unguarded-reference-source" ||
        std::string_view(argv[1]) == "--reversed-reference-source" ? CaptureScenario::kInitialUndefined : CaptureScenario::kReceiver,
        std::string_view(argv[1]) == "--receiver-literal-source" || std::string_view(argv[1]) == "--unguarded-receiver-literal-source",
        std::string_view(argv[1]) != "--unguarded-source" && std::string_view(argv[1]) != "--unguarded-literal-source" &&
        std::string_view(argv[1]) != "--unguarded-receiver-literal-source" &&
        std::string_view(argv[1]) != "--unguarded-reference-source" && std::string_view(argv[1]) != "--unguarded-forward-reference-source",
        std::string_view(argv[1]) == "--reversed-reference-source" ? Layout::kReversedCapture : Layout::kForward); continue; }
    for (const auto scenario : {CaptureScenario::kCopiedBaseGuard, CaptureScenario::kCopiedArgumentGuard})
      Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, false, scenario);
    for (const auto branch : {CellBranch::kNone, CellBranch::kReceiver, CellBranch::kMixed})
      Run(profile, 1, Child::kReadOnly, false, branch, false, false, CaptureScenario::kBase);
    for (auto child : {Child::kReadOnly, Child::kWrite})
      for (auto skipped : {CaptureScenario::kSkippedLoop, CaptureScenario::kSkippedArguments})
        Run(profile, 1, child, false, CellBranch::kNone, false, false, skipped);
    // The child checks its captured receiver independently of the parent's
    // guard. Mutating another slot preserves the proof, aliasing it does not.
    for (auto child : {Child::kReadOnly, Child::kWriteOtherCell, Child::kWrite})
      Run(profile, 1, child, false, CellBranch::kNone, false, true, CaptureScenario::kBase);
    Run(profile, 1, Child::kWrite, false, CellBranch::kNone, false, false, CaptureScenario::kBase);
    // These are real file bodies with the same owner and protocol, not edited
    // cached trees. Guard presence cannot stand in for initialization proof.
    for (const auto layout : {Layout::kReversedCapture, Layout::kReversedInitialization})
      for (const auto guarded : {false, true}) {
      std::uint64_t previous = 0;
      for (const auto count : {1U, 200U, 201U, 402U}) {
        const auto work = Run(profile, count, Child::kReadOnly, false, CellBranch::kNone,
            false, true, CaptureScenario::kInitialUndefined, false, guarded, layout);
        if (count > 201) Check(work < previous * 3);
        previous = work;
      }
      for (const auto child : {Child::kWrite, Child::kEscape})
        Run(profile, 1, child, false, CellBranch::kNone, false, true,
            CaptureScenario::kInitialUndefined, false, guarded, layout);
    }
    for (const auto count : {1U, 200U, 201U, 402U}) {
      Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, false, false,
          CaptureScenario::kReceiver, false, false);
      Run(profile, count, Child::kReadOnly, false, CellBranch::kReceiver, true, false,
          CaptureScenario::kInitialUndefined, false, false);
      Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, true, false,
          CaptureScenario::kReceiver, true, false);
      Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, false, true,
          CaptureScenario::kInitialUndefined, false, false);
      Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, false, true,
          CaptureScenario::kForwarded, false, false);
    }
    Run(profile, 1, Child::kWrite, false, CellBranch::kNone, false, true,
        CaptureScenario::kReceiver, false, false);
    Run(profile, 1, Child::kEscape, false, CellBranch::kNone, false, true,
        CaptureScenario::kReceiver, false, false);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kMixed, false, true,
        CaptureScenario::kReceiver, false, false);
    for (const auto scenario : {CaptureScenario::kUndefined, CaptureScenario::kUninitializedGuard,
        CaptureScenario::kEarlyCreation, CaptureScenario::kBranchInitialization})
      Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, scenario, false, false);
    std::uint64_t previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = Run(profile, count, Child::kReadOnly, false);
      if (count > 201) Check(work < previous * 3); previous = work;
    }
    previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, true, false,
          CaptureScenario::kReceiver, true);
      if (count > 201) Check(work < previous * 3); previous = work;
    }
    Run(profile, 1, Child::kWrite, false); Run(profile, 1, Child::kEscape, false);
    Run(profile, 1, Child::kWriteOtherCell, false);
    if (profile == abc::ProfileId::kDynamic1301)
      for (const auto child : {Child::kPrivateReadOnly, Child::kPrivateReadThroughLocal, Child::kPrivateReadOwnLocal,
          Child::kPrivateStoreAndLexicalWrite,
          Child::kPrivateInstallLocal, Child::kPrivateInstallCaptured})
        Run(profile, 1, child, false, CellBranch::kNone, false, false, CaptureScenario::kBufferedMethod);
    for (const auto scenario : {CaptureScenario::kBufferedMethod, CaptureScenario::kBufferedDescendant})
      for (const auto child : {Child::kReadOnly, Child::kWrite, Child::kWriteOtherCell, Child::kEscape})
        Run(profile, 1, child, false, CellBranch::kNone, false, false, scenario);
    Run(profile, 1, Child::kWriteOtherCell, false, CellBranch::kNone, false, true,
        CaptureScenario::kForwarded);
    Run(profile, 1, Child::kWrite, false, CellBranch::kNone, false, true,
        CaptureScenario::kForwarded);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kReceiver);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kMixed);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, true);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, CaptureScenario::kUndefined);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, CaptureScenario::kUninitializedGuard);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, CaptureScenario::kInitialUndefined);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, CaptureScenario::kEarlyCreation);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, true, CaptureScenario::kBranchInitialization);
    Run(profile, 1, Child::kReadOnly, false, CellBranch::kReceiver, false, true, CaptureScenario::kInitialUndefined);
    for (const auto property : {PropertyReceiver::kCaptured, PropertyReceiver::kOverwritten})
      Run(profile, 1, Child::kReadOnly, false, CellBranch::kNone, false, false,
          CaptureScenario::kInitialUndefined, false, true, Layout::kForward, property);
    previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = Run(profile, count, Child::kReadOnly, false, CellBranch::kNone, false, true,
          CaptureScenario::kForwarded);
      if (count > 201) Check(work < previous * 3); previous = work;
    }
  }
}
