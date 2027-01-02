// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/arm64/decode.h"
#include "abcd/arm64/scalable_vector_length.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>

#include "decode_internal.h"
#include "encoding_table.h"
#include "system_register.h"

namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::Shift;

// For these two families bit 30 selects the operand layout, and bits
// 15:10 select the operation. Keep the descriptor private to this decoder.
enum class Layout : unsigned { kBinary, kUnary };
enum class Requirement { kBase, kCssc, kCrc, kMemoryTagging };
struct RegisterForm {
  Op narrow;
  Op wide;
  Requirement feature;
};

consteval auto RegisterTable() {
  std::array<RegisterForm, 128> table{};
  using enum Layout;
  using enum Requirement;
  auto define = [&](Layout layout, unsigned code, Op narrow, Op wide,
                    Requirement feature = kBase) {
    if (code >= 64 || wide == Op::kNop) throw "invalid register form";
    auto& slot = table[static_cast<unsigned>(layout) * 64 + code];
    if (slot.wide != Op::kNop) throw "overlapping register encodings";
    slot = {narrow, wide, feature};
  };
  define(kBinary, 2, Op::kUDiv, Op::kUDiv);
  define(kBinary, 3, Op::kSDiv, Op::kSDiv);
  define(kBinary, 4, Op::kNop, Op::kRandomTag, kMemoryTagging);
  define(kBinary, 5, Op::kNop, Op::kSetIndexedBit, kMemoryTagging);
  define(kBinary, 8, Op::kLsl, Op::kLsl);
  define(kBinary, 9, Op::kLsr, Op::kLsr);
  define(kBinary, 10, Op::kAsr, Op::kAsr);
  define(kBinary, 11, Op::kRor, Op::kRor);
  for (unsigned size = 0; size < 4; ++size) {
    define(kBinary, 16 + size, Op::kCrc32, Op::kCrc32, kCrc);
    define(kBinary, 20 + size, Op::kCrc32Castagnoli, Op::kCrc32Castagnoli,
           kCrc);
  }
  define(kBinary, 24, Op::kMaxSigned, Op::kMaxSigned, kCssc);
  define(kBinary, 25, Op::kMaxUnsigned, Op::kMaxUnsigned, kCssc);
  define(kBinary, 26, Op::kMinSigned, Op::kMinSigned, kCssc);
  define(kBinary, 27, Op::kMinUnsigned, Op::kMinUnsigned, kCssc);
  define(kUnary, 0, Op::kRbit, Op::kRbit);
  define(kUnary, 1, Op::kReverse16, Op::kReverse16);
  define(kUnary, 2, Op::kRev, Op::kReverse32);
  define(kUnary, 3, Op::kNop, Op::kRev);
  define(kUnary, 4, Op::kClz, Op::kClz);
  define(kUnary, 5, Op::kCountLeadingSign, Op::kCountLeadingSign);
  define(kUnary, 6, Op::kCtz, Op::kCtz, kCssc);
  define(kUnary, 7, Op::kPopcount, Op::kPopcount, kCssc);
  define(kUnary, 8, Op::kAbs, Op::kAbs, kCssc);
  return table;
}

// Keep the signing site relative to the function for ABI comparisons.
// The loader resolves the runtime address independently of that identity.
native::Decoded LinkOperation(std::size_t pc, const Features& features, bool key_b,
                              bool sign, bool returns, native::LinkModifier modifier,
                              unsigned backwards = 0) {
  using enum native::PointerAction;
  using enum native::LinkModifier;
  if (modifier == kStack || modifier == kZero) {
    if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
    if (modifier == kStack && features.pointer_authentication_lr) modifier = kDynamic;
  } else if (!features.pointer_authentication_lr) {
    return native::Failure::Disabled(pc, "requires_pauth_lr");
  }
  Operation op{returns ? Op::kReturn : Op::kPointerTransform, 64,
               returns ? 31u : 30u, 30, 31, 31};
  op.link_modifier = modifier;
  op.right_stack = modifier != kZero;
  op.pointer_action = sign ? (key_b ? kSignCodeB : kSignCodeA)
                           : (key_b ? kAuthenticateCodeB : kAuthenticateCodeA);
  if (op.UsesLinkPC()) op.displacement = static_cast<std::int64_t>(pc) - backwards;
  return op;
}

native::Decoded DecodePointerTransform(unsigned word, std::size_t pc,
                                       const Features& features, bool generic) {
  using enum native::PointerAction;
  const unsigned d = word & 31, n = (word >> 5) & 31, m = (word >> 16) & 31;
  const unsigned code = (word >> 10) & 63;
  constexpr auto zero = kRegisters.zero;
  Operation op{Op::kPointerTransform, 64, d, d, zero, zero};
  if (generic) {
    op.pointer_action = kGenericCode;
    op.left = n;
    op.right = m;
    op.right_stack = m == zero;
  } else if (code < 16) {
    constexpr native::PointerAction actions[]{
        kSignCodeA, kSignCodeB, kSignDataA, kSignDataB,
        kAuthenticateCodeA, kAuthenticateCodeB, kAuthenticateDataA, kAuthenticateDataB};
    const bool zero_modifier = code & 8;
    if (zero_modifier && n != zero)
      return native::Failure{pc, "reserved_pointer_modifier"};
    op.pointer_action = actions[code & 7];
    op.right = n;
    op.right_stack = !zero_modifier && n == zero;
  } else if ((code == 16 || code == 17) && n == zero) {
    op.pointer_action = code == 16 ? kStripCode : kStripData;
  } else if (d == 30 && (code == 36 || code == 37)) {
    auto auth = LinkOperation(pc, features, code & 1, false, false,
                              native::LinkModifier::kRegister);
    if (auto* link = std::get_if<Operation>(&auth)) link->extra = n;
    return auth;
  } else if (n == zero && d == 30 && (code == 32 || code == 33 ||
                                      code == 40 || code == 41)) {
    return LinkOperation(pc, features, code & 1, true, false,
                         code < 40 ? native::LinkModifier::kNonLandingProgramCounter
                                   : native::LinkModifier::kProgramCounter);
  } else if (n == zero && d == 30 && (code == 34 || code == 35 ||
                                     code == 46 || code == 47)) {
    if (!features.pointer_authentication_lr)
      return native::Failure::Disabled(pc, "requires_pauth_lr");
    op.dst = op.left = 17;
    op.right = 16;
    op.extra = 15;
    op.pointer_action = code == 34 ? kSignCodeA : code == 35 ? kSignCodeB
                        : code == 46 ? kAuthenticateCodeA : kAuthenticateCodeB;
  } else {
    return native::Failure{pc, "unknown_encoding"};
  }
  if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
  return op;
}

native::Decoded DecodeRegisterData(unsigned word, Operation op, std::size_t pc,
                                   const Features& features) {
  static constexpr auto forms = RegisterTable();
  const unsigned unary = (word >> 30) & 1;
  if (op.bits == 64 && (unary ? op.right == 1 : ((word >> 10) & 63) == 12))
    return DecodePointerTransform(word, pc, features, !unary);
  if (unary && op.right) return native::Failure{pc, "unknown_encoding"};
  const auto& form = forms[unary * 64 + ((word >> 10) & 63)];
  if (form.wide == Op::kNop) return native::Failure{pc, "unknown_encoding"};
  op.op = op.bits == 64 ? form.wide : form.narrow;
  if (op.op == Op::kNop)
    return native::Failure{pc, unary ? "reserved_reverse" : "unknown_encoding"};
  if (form.feature == Requirement::kMemoryTagging) {
    if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
    if (op.op == Op::kRandomTag) {
      op.left_stack = op.left == kRegisters.zero;
      op.destination_stack = op.dst == kRegisters.zero;
      return op;
    }
    // GMI selects a mask bit using the allocation tag. Only Rn can be SP.
    op.left_stack = op.left == kRegisters.zero;
    op.field = {56, 0, 4};
  }
  if (form.feature == Requirement::kCrc) {
    const auto width = 8u << ((word >> 10) & 3);
    if ((width == 64) != (op.bits == 64))
      return native::Failure{pc, "reserved_crc_width"};
    if (!features.crc) return native::Failure::Disabled(pc, "requires_crc");
    // Only the data input can be X-sized. Accumulator and result are W.
    op.source_bits = static_cast<std::uint8_t>(width);
    op.bits = 32;
  }
  if (form.feature == Requirement::kCssc && !features.cssc)
    return native::Failure::Disabled(pc, "requires_cssc");
  return op;
}

// All branch, exception and system encodings have bits 28:26 = 101.
// Use the other five high bits to index only compatible forms. Overlap is
// an error even when two patterns have different specificity.
constexpr unsigned kControlMask = 0x1c000000;
constexpr unsigned kControlBits = 0x14000000;

enum class ControlForm {
  kInvalid,
  kImmediateBranch,
  kRegisterBranch,
  kAuthenticatedBranch,
  kReturn,
  kLinkHint,
  kScratchPointerHint,
  kStripLinkHint,
  kPointerModeHint,
  kAuthenticatedReturn,
  kAuthenticatedExceptionReturn,
  kReturnSite,
  kConditionalBranch,
  kConsistentBranch,
  kCompareBranch,
  kCompareOperands,
  kTestBranch,
  kBarrier,
  kClearExclusive,
  kSoftwareBreakpoint,
  kSupervisorCall,
  kHypervisorCall,
  kMonitorCall,
  kDebugHalt,
  kDebugChangeState,
  kFeatureCheck,
  kSystemReadPair,
  kSystemWritePair,
  kSystemInstruction,
  kSystemInstructionPair,
  kSystemInstructionResult,
  kNop,
  kConsumptionOfSpeculativeDataBarrier,
  kDataGatheringHint,
  kYieldHint,
  kSendEvent,
  kSendLocalEvent,
  kWaitEvent,
  kWaitInterrupt,
  kWaitEventTimed,
  kWaitInterruptTimed,
  kBranchTargetIdentification,
  kClearBranchHistory,
  kSharedUpdateHint,
  kStorePriorityHint,
  kStoreSharedHint,
  kErrorSyncBarrier,
  kGuardedStackBarrier,
  kProfileSyncBarrier,
  kTraceSyncBarrier,
  kDataSyncBarrierNonXS,
  kExceptionReturn,
  kDebugRestore,
  kSystemRead,
  kSystemWrite,
  kInvertCarry,
  kFromExternalFlags,
  kToExternalFlags
};

constexpr Encoding<ControlForm> kControlPatterns[] = {
    {0x7c000000, 0x14000000, ControlForm::kImmediateBranch},
    {0xfedff800, 0xd61f0800, ControlForm::kAuthenticatedBranch},
    {0xffdffc1f, 0xd61f0000, ControlForm::kRegisterBranch},
    {0xfffffc1f, 0xd65f0000, ControlForm::kReturn},
    {0xffffff1f, 0xd503231f, ControlForm::kLinkHint},
    {0xffffff3f, 0xd503211f, ControlForm::kScratchPointerHint},
    {0xffffffff, 0xd50320ff, ControlForm::kStripLinkHint},
    {0xffffffff, 0xd50324ff, ControlForm::kPointerModeHint},
    {0xfffffbff, 0xd69f0bff, ControlForm::kAuthenticatedExceptionReturn},
    {0xfffffbe0, 0xd65f0be0, ControlForm::kAuthenticatedReturn},
    {0xffc0001f, 0x5500001f, ControlForm::kReturnSite},
    {0xff000010, 0x54000000, ControlForm::kConditionalBranch},
    {0xff000010, 0x54000010, ControlForm::kConsistentBranch},
    {0x7e000000, 0x34000000, ControlForm::kCompareBranch},
    {0x7e000000, 0x74000000, ControlForm::kCompareOperands},
    {0x7e000000, 0x36000000, ControlForm::kTestBranch},
    {0xfffff09f, 0xd503309f, ControlForm::kBarrier},
    {0xfffff0ff, 0xd503305f, ControlForm::kClearExclusive},
    {0xffe0001f, 0xd4200000, ControlForm::kSoftwareBreakpoint},
    {0xffe0001f, 0xd4000001, ControlForm::kSupervisorCall},
    {0xffe0001f, 0xd4000002, ControlForm::kHypervisorCall},
    {0xffe0001f, 0xd4000003, ControlForm::kMonitorCall},
    {0xffe0001f, 0xd4400000, ControlForm::kDebugHalt},
    {0xffe0001f, 0xd4a00001, ControlForm::kDebugChangeState},
    {0xffe0001f, 0xd4a00002, ControlForm::kDebugChangeState},
    {0xffe0001f, 0xd4a00003, ControlForm::kDebugChangeState},
    {0xffffffff, 0xd503251f, ControlForm::kFeatureCheck},
    {0xfff00000, 0xd5700000, ControlForm::kSystemReadPair},
    {0xfff00000, 0xd5500000, ControlForm::kSystemWritePair},
    {0xfff80000, 0xd5080000, ControlForm::kSystemInstruction},
    {0xfff80000, 0xd5480000, ControlForm::kSystemInstructionPair},
    {0xfff80000, 0xd5280000, ControlForm::kSystemInstructionResult},
    {0xffffffff, 0xd503201f, ControlForm::kNop},
    {0xffffffff, 0xd503203f, ControlForm::kYieldHint},
    {0xffffffff, 0xd503209f, ControlForm::kSendEvent},
    {0xffffffff, 0xd50320bf, ControlForm::kSendLocalEvent},
    {0xffffffff, 0xd503205f, ControlForm::kWaitEvent},
    {0xffffffff, 0xd503207f, ControlForm::kWaitInterrupt},
    {0xffffffe0, 0xd5031000, ControlForm::kWaitEventTimed},
    {0xffffffe0, 0xd5031020, ControlForm::kWaitInterruptTimed},
    {0xffffff3f, 0xd503241f, ControlForm::kBranchTargetIdentification},
    {0xffffffff, 0xd50322df, ControlForm::kClearBranchHistory},
    {0xffffffdf, 0xd503265f, ControlForm::kSharedUpdateHint},
    {0xffffffff, 0xd503269f, ControlForm::kStorePriorityHint},
    {0xffffffdf, 0xd503261f, ControlForm::kStoreSharedHint},
    {0xffffffff, 0xd503221f, ControlForm::kErrorSyncBarrier},
    {0xffffffff, 0xd503227f, ControlForm::kGuardedStackBarrier},
    {0xffffffff, 0xd503223f, ControlForm::kProfileSyncBarrier},
    {0xffffffff, 0xd503225f, ControlForm::kTraceSyncBarrier},
    {0xfffff3ff, 0xd503323f, ControlForm::kDataSyncBarrierNonXS},
    {0xffffffff, 0xd69f03e0, ControlForm::kExceptionReturn},
    {0xffffffff, 0xd6bf03e0, ControlForm::kDebugRestore},
    {0xffffffff, 0xd503229f, ControlForm::kConsumptionOfSpeculativeDataBarrier},
    {0xffffffff, 0xd50320df, ControlForm::kDataGatheringHint},
    {0xfff00000, 0xd5300000, ControlForm::kSystemRead},
    {0xfff00000, 0xd5100000, ControlForm::kSystemWrite},
    {0xffffffff, 0xd500401f, ControlForm::kInvertCarry},
    {0xffffffff, 0xd500403f, ControlForm::kFromExternalFlags},
    {0xffffffff, 0xd500405f, ControlForm::kToExternalFlags},
};

constexpr unsigned ControlIndex(unsigned word) {
  return ((word >> 27) & 28) | ((word >> 24) & 3);
}

using ControlTable =
    EncodingTable<kControlMask, kControlBits, ControlIndex, kControlPatterns>;

// The three flag aliases were dispatched before this class. Keep the
// full immediate for privilege checks even for a single-bit state field.
native::Decoded DecodeProcessorState(unsigned w, std::size_t pc, const Features& features) {
  const auto field = ((w >> 13) & 56) | ((w >> 5) & 7);
  const auto operand = (w >> 8) & 15;
  const auto fail = [pc](std::string_view reason) { return native::Failure{pc, reason}; };
  switch (field) {
    case 3:
      if (!features.uao) return native::Failure::Disabled(pc, "requires_uao");
      break;
    case 4:
      if (!features.pan) return native::Failure::Disabled(pc, "requires_pan");
      break;
    case 5:
      // Selecting another SP bank invalidates the current ABI frame.
      return fail("unproven_stack_selection");
    case 8:
      if (operand > 3) return fail("reserved_processor_state");
      if (operand < 2 && !features.nmi) return native::Failure::Disabled(pc, "requires_nmi");
      if (operand >= 2 && !features.ebep) return native::Failure::Disabled(pc, "requires_ebep");
      break;
    case 25:
      if (!features.ssbs) return native::Failure::Disabled(pc, "requires_ssbs");
      break;
    case 26:
      if (!features.dit) return native::Failure::Disabled(pc, "requires_dit");
      break;
    case 27:
      return fail(operand >= 2 && operand <= 7 ? "unsupported_streaming_state"
                                               : "reserved_processor_state");
    case 28:
      if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
      break;
    case 30:
    case 31:
      break;
    default:
      return fail("reserved_processor_state");
  }
  Operation op{Op::kWriteProcessorState, 0, kRegisters.zero};
  op.value = (field << 4) | operand;
  return op;
}

native::Decoded DecodeControl(unsigned w, std::size_t pc, const Features& features) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  Operation op{Op::kNop,      (w >> 31) ? 64u : 32u, w & 31,
               (w >> 5) & 31, (w >> 16) & 31,        (w >> 10) & 31};
  const auto form = ControlTable::Classify(w);
  const auto exception = [w](Op action) {
    Operation result{action, 32, kRegisters.zero};
    result.value = (w >> 5) & 0xffff;
    if (action == Op::kDebugChangeState) result.destination_level = w & 3;
    return result;
  };
  switch (form) {
    case ControlForm::kSupervisorCall:
      return exception(Op::kSupervisorCall);
    case ControlForm::kHypervisorCall:
      return exception(Op::kHypervisorCall);
    case ControlForm::kMonitorCall:
      return exception(Op::kMonitorCall);
    case ControlForm::kDebugHalt:
      return exception(Op::kDebugHalt);
    case ControlForm::kDebugChangeState:
      return exception(Op::kDebugChangeState);
    case ControlForm::kSoftwareBreakpoint:
      return exception(Op::kSoftwareBreakpoint);
    case ControlForm::kSystemReadPair:
    case ControlForm::kSystemWritePair:
    case ControlForm::kSystemInstruction:
    case ControlForm::kSystemInstructionResult:
    case ControlForm::kSystemInstructionPair: {
      const auto rt = w & 31;
      const bool registers = form == ControlForm::kSystemReadPair ||
                             form == ControlForm::kSystemWritePair;
      const bool pair = form == ControlForm::kSystemInstructionPair;
      if (registers && !features.sysreg128) return native::Failure::Disabled(pc, "requires_sysreg128");
      if (pair && !features.sysinstr128) return native::Failure::Disabled(pc, "requires_sysinstr128");
      if ((rt & 1) && (registers || (pair && rt != kRegisters.zero)))
        return fail("reserved_system_pair");
      if (form == ControlForm::kSystemReadPair)
        op = Operation{Op::kSystemReadPair, 64, rt};
      else if (form == ControlForm::kSystemInstructionResult)
        op = Operation{Op::kSystemInstructionResult, 64, rt};
      else {
        const auto action = registers ? Op::kSystemWritePair
                          : pair ? Op::kSystemInstructionPair : Op::kSystemInstruction;
        op = Operation{action, 64, kRegisters.zero, rt};
        if (registers || pair) op.right = rt == kRegisters.zero ? rt : rt + 1;
      }
      // op0:op1:CRn:CRm:op2, excluding Rt and the read/write direction.
      op.value = (w >> 5) & 0xffff;
      return op;
    }
    case ControlForm::kFeatureCheck:
      if (!features.feature_check) return native::Failure::Disabled(pc, "requires_chk");
      // The pinned revision defines only selector bit zero (FEAT_GCS).
      if (!features.guarded_control_stack) return Operation{Op::kNop, 64, kRegisters.zero};
      return Operation{Op::kFeatureCheck, 64, 16, 16};
    case ControlForm::kNop:
      return op;
    case ControlForm::kConsumptionOfSpeculativeDataBarrier:
      return Operation{Op::kConsumptionOfSpeculativeDataBarrier, 64,
                       kRegisters.zero};
    case ControlForm::kYieldHint:
      return Operation{Op::kYieldHint, 64, kRegisters.zero};
    case ControlForm::kSendEvent:
      return Operation{Op::kSendEvent, 64, kRegisters.zero};
    case ControlForm::kSendLocalEvent:
      return Operation{Op::kSendLocalEvent, 64, kRegisters.zero};
    case ControlForm::kWaitEvent:
      return Operation{Op::kWaitEvent, 64, kRegisters.zero};
    case ControlForm::kWaitInterrupt:
      return Operation{Op::kWaitInterrupt, 64, kRegisters.zero};
    case ControlForm::kWaitEventTimed:
      if (!features.wfxt) return native::Failure::Disabled(pc, "requires_wfxt");
      return Operation{Op::kWaitEventTimed, 64, kRegisters.zero, w & 31};
    case ControlForm::kWaitInterruptTimed:
      if (!features.wfxt) return native::Failure::Disabled(pc, "requires_wfxt");
      return Operation{Op::kWaitInterruptTimed, 64, kRegisters.zero, w & 31};
    case ControlForm::kBranchTargetIdentification:
      if (!features.bti) return native::Failure::Disabled(pc, "requires_bti");
      op = Operation{Op::kBranchTargetIdentification, 64, kRegisters.zero};
      op.value = (w >> 6) & 3;
      return op;
    case ControlForm::kClearBranchHistory:
      if (!features.clrbhb) return native::Failure::Disabled(pc, "requires_clrbhb");
      return Operation{Op::kClearBranchHistory, 64, kRegisters.zero};
    case ControlForm::kSharedUpdateHint:
      if (!features.cmh) return native::Failure::Disabled(pc, "requires_cmh");
      op = Operation{Op::kSharedUpdateHint, 64, kRegisters.zero};
      op.value = (w >> 5) & 1;
      return op;
    case ControlForm::kStorePriorityHint:
      if (!features.cmh) return native::Failure::Disabled(pc, "requires_cmh");
      return Operation{Op::kStorePriorityHint, 64, kRegisters.zero};
    case ControlForm::kStoreSharedHint:
      if (!features.prefetch_intent_read) return native::Failure::Disabled(pc, "requires_pcdphint");
      op = Operation{Op::kStoreSharedHint, 64, kRegisters.zero};
      op.value = (w >> 5) & 1;
      return op;
    case ControlForm::kErrorSyncBarrier:
      if (!features.ras) return native::Failure::Disabled(pc, "requires_ras");
      return Operation{Op::kErrorSyncBarrier, 64, kRegisters.zero};
    case ControlForm::kGuardedStackBarrier:
      if (!features.guarded_control_stack) return native::Failure::Disabled(pc, "requires_gcs");
      return Operation{Op::kGuardedStackBarrier, 64, kRegisters.zero};
    case ControlForm::kProfileSyncBarrier:
      if (!features.spe) return native::Failure::Disabled(pc, "requires_spe");
      return Operation{Op::kProfileSyncBarrier, 64, kRegisters.zero};
    case ControlForm::kTraceSyncBarrier:
      if (!features.trf) return native::Failure::Disabled(pc, "requires_trf");
      return Operation{Op::kTraceSyncBarrier, 64, kRegisters.zero};
    case ControlForm::kDataSyncBarrierNonXS:
      if (!features.xs) return native::Failure::Disabled(pc, "requires_xs");
      op = Operation{Op::kDataSyncBarrierNonXS, 64, kRegisters.zero};
      op.value = (w >> 10) & 3;
      return op;
    case ControlForm::kExceptionReturn:
      return Operation{Op::kExceptionReturn, 64, kRegisters.zero};
    case ControlForm::kDebugRestore:
      return Operation{Op::kDebugRestore, 64, kRegisters.zero};
    case ControlForm::kDataGatheringHint:
      return Operation{Op::kDataGatheringHint, 64, kRegisters.zero};
    case ControlForm::kSystemRead:
    case ControlForm::kSystemWrite: {
      const auto selector = (w >> 5) & 0xffff;
      const bool read = form == ControlForm::kSystemRead;
      if (selector == kNzcvSelector) {
        if (read) return Operation{Op::kReadFlags, 64, w & 31};
        op = Operation{Op::kWriteFlags, 64, kRegisters.zero, w & 31};
        op.flags = true;
        return op;
      }
      const auto* reg = DataRegister(selector);
      if (!reg) {
        auto refusal = fail("unknown_encoding");
        refusal.unmodeled_operand = true;
        return refusal;
      }
      if (!read && !reg->writable) return fail("readonly_system_register");
      op = read ? Operation{Op::kSystemRead, 64, w & 31}
                : Operation{Op::kSystemWrite, 64, kRegisters.zero, w & 31};
      op.value = selector;
      return op;
    }
    case ControlForm::kInvertCarry:
    case ControlForm::kFromExternalFlags:
    case ControlForm::kToExternalFlags:
      op.dst = kRegisters.zero;
      op.flags = true;
      if (form == ControlForm::kInvertCarry) {
        if (!features.flagm && !features.flagm2) return native::Failure::Disabled(pc, "requires_flagm");
        op.op = Op::kInvertCarry;
      } else {
        if (!features.flagm2) return native::Failure::Disabled(pc, "requires_flagm2");
        op.op = form == ControlForm::kFromExternalFlags ? Op::kFromExternalFlags
                                                        : Op::kToExternalFlags;
      }
      return op;
    case ControlForm::kBarrier: {
      const unsigned option = (w >> 8) & 15;
      const unsigned kind = (w >> 5) & 3;
      if (kind == 3 && option == 0 && !features.speculation_barrier)
        return native::Failure::Disabled(pc, "requires_sb");
      if ((kind == 3 && option != 0) || (kind == 2 && option != 15) ||
          (kind < 2 && !(option & 3) &&
           !(kind == 0 && (option == 0 || option == 4))))
        return fail("unsupported_barrier_option");
      constexpr Op barriers[] = {Op::kDataSyncBarrier, Op::kDataMemoryBarrier,
                                 Op::kInstructionSyncBarrier,
                                 Op::kSpeculationBarrier};
      Operation barrier{barriers[kind], 0};
      barrier.value = option;
      return barrier;
    }
    case ControlForm::kClearExclusive: {
      op.op = Op::kClearExclusive;
      op.value = (w >> 8) & 15;
      return op;
    }
    case ControlForm::kAuthenticatedBranch: {
      const bool explicit_modifier = w & (1u << 24);
      if (!explicit_modifier && op.dst != kRegisters.zero)
        return fail("reserved_pointer_modifier");
      if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
      op.pointer_action = w & 1024 ? native::PointerAction::kAuthenticateCodeB
                                   : native::PointerAction::kAuthenticateCodeA;
      op.right = op.dst;
      op.right_stack = explicit_modifier && op.right == kRegisters.zero;
      op.dst = kRegisters.zero;
      [[fallthrough]];
    }
    case ControlForm::kRegisterBranch: {
      op.op = (w & (1u << 21)) ? Op::kCall : Op::kBranch;
      op.register_target = true;
      return op;
    }
    case ControlForm::kLinkHint:
      return LinkOperation(pc, features, w & 64, !(w & 128), false,
                           w & 32 ? native::LinkModifier::kStack : native::LinkModifier::kZero);
    case ControlForm::kPointerModeHint:
      if (!features.pointer_authentication_lr) return native::Failure::Disabled(pc, "requires_pauth_lr");
      return Operation{Op::kSetPointerModifierMode, 64, kRegisters.zero};
    case ControlForm::kStripLinkHint:
    case ControlForm::kScratchPointerHint: {
      if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
      using enum native::PointerAction;
      if (form == ControlForm::kStripLinkHint) {
        Operation strip{Op::kPointerTransform, 64, 30, 30, kRegisters.zero, kRegisters.zero};
        strip.pointer_action = kStripCode;
        return strip;
      }
      Operation transform{Op::kPointerTransform, 64, 17, 17, 16, kRegisters.zero};
      transform.pointer_action = w & 128 ? (w & 64 ? kAuthenticateCodeB : kAuthenticateCodeA)
                                         : (w & 64 ? kSignCodeB : kSignCodeA);
      if (features.pointer_authentication_lr) {
        transform.conditional_second_modifier = true;
        transform.extra = 15;
      }
      return transform;
    }
    case ControlForm::kAuthenticatedExceptionReturn:
      if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
      // ELR and saved PSTATE are implicit system state, not the ABI link.
      op = Operation{Op::kExceptionReturn, 64, kRegisters.zero};
      op.right_stack = true;
      op.pointer_action = w & 1024 ? native::PointerAction::kAuthenticateCodeB
                                   : native::PointerAction::kAuthenticateCodeA;
      return op;
    case ControlForm::kAuthenticatedReturn: {
      // Rm=31 is the original stack form, not a zero second modifier.
      const auto modifier = op.dst == kRegisters.zero ? native::LinkModifier::kStack
                                                       : native::LinkModifier::kRegister;
      auto ret = LinkOperation(pc, features, w & 1024, false, true, modifier);
      if (auto* link = std::get_if<Operation>(&ret)) link->extra = op.dst;
      return ret;
    }
    case ControlForm::kReturnSite:
      return LinkOperation(pc, features, w & (1u << 21), false, true,
                           native::LinkModifier::kProgramCounter, ((w >> 5) & 65535) * 4);
    case ControlForm::kReturn: {
      op.op = Op::kReturn;
      return op;
    }
    case ControlForm::kImmediateBranch: {
      op.op = (w >> 31) ? Op::kCall : Op::kBranch;
      op.displacement = Relative(w & 0x3ffffff, 26);
      return op;
    }
    case ControlForm::kConsistentBranch:
      if (!features.hbc) return native::Failure::Disabled(pc, "requires_hbc");
      [[fallthrough]];
    case ControlForm::kConditionalBranch: {
      // AL and NV both always pass. Do not invent a fallthrough edge.
      op.op = AlwaysHolds(w & 15) ? Op::kBranch : Op::kConditional;
      op.condition = w & 15;
      op.displacement = Relative((w >> 5) & 0x7ffff, 19);
      return op;
    }
    case ControlForm::kCompareOperands: {
      using Relation = native::IntegerRelation;
      const unsigned code = (w >> 21) & 7;
      op.immediate = (w >> 24) & 1;
      if (code == 4 || code == 5) return fail("unknown_encoding");
      if (op.immediate) {
        if (w & (1u << 14)) return fail("unknown_encoding");
        op.value = (w >> 15) & 63;
      } else {
        const unsigned narrow = (w >> 14) & 3;
        if (narrow == 1 || (narrow && op.bits == 64))
          return fail("unknown_encoding");
        if (narrow) op.bits = narrow == 2 ? 8 : 16;
      }
      if (!features.compare_branch) return native::Failure::Disabled(pc, "requires_cmpbr");
      op.op = Op::kCompareBranch;
      op.left = w & 31;
      op.displacement = Relative((w >> 5) & 511, 9);
      // Odd ordering codes mean >= for register pairs but < for immediates.
      // The assembler implements the other relations by exchanging operands
      // or adjusting the immediate. Preserve the encoded comparison.
      op.unsigned_integer = code >= 2;
      if (code >= 6)
        op.relation = code == 6 ? Relation::kEqual : Relation::kNotEqual;
      else if (!(code & 1))
        op.relation = Relation::kGreater;
      else
        op.relation = op.immediate ? Relation::kLess : Relation::kGreaterEqual;
      return op;
    }
    case ControlForm::kCompareBranch:
    case ControlForm::kTestBranch: {
      const bool test = form == ControlForm::kTestBranch;
      const bool nonzero = w & (1u << 24);
      op.op = test ? (nonzero ? Op::kBitSet : Op::kBitClear)
                   : (nonzero ? Op::kNonzero : Op::kZero);
      op.left = w & 31;
      op.value = ((w >> 26) & 32) | ((w >> 19) & 31);
      op.displacement = test ? Relative((w >> 5) & 0x3fff, 14)
                             : Relative((w >> 5) & 0x7ffff, 19);
      return op;
    }
    case ControlForm::kInvalid:
      if ((w & 0xfff8f01f) == 0xd500401f) return DecodeProcessorState(w, pc, features);
      // Only unallocated HINT slots in the pinned architecture are NOPs.
      // Never absorb an allocated extension that still lacks a decoder.
      if ((w & 0xfffff01f) == 0xd503201f) {
        const auto hint = (w >> 5) & 127;
        if ((hint >= 9 && hint <= 15 && (hint & 1)) || hint == 21 || hint == 23 ||
            (hint >= 33 && hint <= 37 && (hint & 1)) ||
            (hint >= 41 && hint <= 47) || hint >= 53)
          return Operation{Op::kNop, 64, kRegisters.zero};
      }
      break;
  }
  return fail("unknown_encoding");
}

// DecodeBitMasks with immediate=true. Never shift a host value by its full
// width.
bool LogicalMask(Operation& op, unsigned word) {
  const auto n = (word >> 22) & 1u;
  const auto s = (word >> 10) & 63u;
  const auto r = (word >> 16) & 63u;
  const auto pattern = (n << 6) | (~s & 63u);
  if (pattern < 2 || (op.bits == 32 && n)) return false;
  const unsigned width = std::bit_floor(pattern);
  const unsigned ones = (s & (width - 1)) + 1;
  if (ones == width) return false;
  std::uint64_t value = 0;
  for (unsigned bit = 0; bit < op.bits; ++bit) {
    if (((bit + r) & (width - 1)) < ones) value |= std::uint64_t{1} << bit;
  }
  op.immediate = true;
  op.value = value;
  return true;
}
enum class IntegerForm {
  kInvalid,
  kAddress,
  kBitfield,
  kExtract,
  kMoveWide,
  kMinMax,
  kAddImmediate,
  kTaggedOffset,
  kAuthenticateSite,
  kLogicalImmediate,
  kRotateFlags,
  kEvaluateFlags,
  kAddExtended,
  kAddShifted,
  kLogicalShifted,
  kProduct,
  kAddCarry,
  kCompare,
  kSelect,
  kPointerDifference,
  kCheckedPointerOffset,
  kRegisterData
};
constexpr unsigned IntegerIndex(unsigned word) { return (word >> 21) & 31; }
constexpr Encoding<IntegerForm> kImmediatePatterns[] = {
    {0x1f000000, 0x10000000, IntegerForm::kAddress},
    {0x1f800000, 0x13000000, IntegerForm::kBitfield},
    {0x7fa00000, 0x13800000, IntegerForm::kExtract},
    {0x1f800000, 0x12800000, IntegerForm::kMoveWide},
    {0x7ff00000, 0x11c00000, IntegerForm::kMinMax},
    {0x1f800000, 0x11000000, IntegerForm::kAddImmediate},
    {0xbfc0c000, 0x91800000, IntegerForm::kTaggedOffset},
    {0xffc0001f, 0xf380001f, IntegerForm::kAuthenticateSite},
    {0x1f800000, 0x12000000, IntegerForm::kLogicalImmediate},
};
using ImmediateEncodings =
    EncodingTable<0x1c000000, 0x10000000, IntegerIndex, kImmediatePatterns>;
constexpr Encoding<IntegerForm> kRegisterPatterns[] = {
    {0xffe07c10, 0xba000400, IntegerForm::kRotateFlags},
    {0xffffbc1f, 0x3a00080d, IntegerForm::kEvaluateFlags},
    {0x1fe00000, 0x0b200000, IntegerForm::kAddExtended},
    {0x1f200000, 0x0b000000, IntegerForm::kAddShifted},
    {0x1f000000, 0x0a000000, IntegerForm::kLogicalShifted},
    {0x7f000000, 0x1b000000, IntegerForm::kProduct},
    {0x1fe0fc00, 0x1a000000, IntegerForm::kAddCarry},
    {0x3fe00410, 0x3a400000, IntegerForm::kCompare},
    {0x3fe00800, 0x1a800000, IntegerForm::kSelect},
    {0xbfe0e000, 0x9a002000, IntegerForm::kCheckedPointerOffset},
    {0xffe0fc00, 0xbac00000, IntegerForm::kPointerDifference},
    {0x3fe00000, 0x1ac00000, IntegerForm::kRegisterData},
};
using RegisterEncodings =
    EncodingTable<0x0e000000, 0x0a000000, IntegerIndex, kRegisterPatterns>;

// Rn can name SP in either form. Rd names SP only without flags, so
// CMP/CMN with Rd=31 discard the result. Rm always uses the zero register.
void ClassifyStackArithmetic(Operation& op) {
  const bool writes_sp = op.dst == 31 && !op.flags;
  if (op.left != 31 && !writes_sp) return;
  op.subtract_offset = op.op == Op::kSub;
  if (op.immediate)
    op.displacement =
        static_cast<std::int64_t>(op.value) * (op.subtract_offset ? -1 : 1);
  op.op = !writes_sp      ? Op::kStackAddress
          : op.left == 31 ? Op::kAdjustStack
                          : Op::kSetStack;
}

native::Decoded DecodeInteger(unsigned w, std::size_t pc, const Features& features,
                              IntegerForm encoding) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  const unsigned opc = (w >> 29) & 3;
  Operation op{Op::kNop, bits, d, n, m, a};
  switch (encoding) {
    case IntegerForm::kAuthenticateSite:
      return LinkOperation(pc, features, w & (1u << 21), false, false,
                           native::LinkModifier::kProgramCounter, ((w >> 5) & 65535) * 4);
    case IntegerForm::kAddress: {
      Operation address{Op::kRelativeAddress, 64, d};
      const auto imm = (((w >> 5) & 0x7ffffu) << 2) | opc;
      address.distance = (w >> 31) ? 12 : 0;
      address.displacement = SignedField(imm, 21) * (1 << address.distance);
      return address;
    }
    case IntegerForm::kRotateFlags:
    case IntegerForm::kEvaluateFlags: {
      op.dst = kRegisters.zero;
      op.flags = true;
      if (!features.flagm && !features.flagm2) return native::Failure::Disabled(pc, "requires_flagm");
      if (encoding == IntegerForm::kRotateFlags) {
        op.op = Op::kRotateFlags;
        op.distance = (w >> 15) & 63;
        op.value = w & 15;
      } else {
        op.op = Op::kEvaluateFlags;
        op.field.width = (w & 0x4000) ? 16 : 8;
      }
      return op;
    }
    case IntegerForm::kBitfield: {
      const unsigned rotate = (w >> 16) & 63, last = (w >> 10) & 63;
      if (opc == 3 || ((w >> 22) & 1) != (w >> 31) || rotate >= bits ||
          last >= bits)
        return fail("reserved_bitfield");
      op.op = opc == 0   ? Op::kSignedField
              : opc == 1 ? Op::kMergeField
                         : Op::kUnsignedField;
      // Normalize aliases to a single transfer between contiguous ranges.
      const bool wraps = last < rotate;
      op.field.source = static_cast<std::uint8_t>(wraps ? 0 : rotate);
      op.field.destination =
          static_cast<std::uint8_t>(wraps ? bits - rotate : 0);
      op.field.width = static_cast<std::uint8_t>(last + 1 - op.field.source);
      return op;
    }
    case IntegerForm::kExtract: {
      const auto shift = (w >> 10) & 63;
      if (((w >> 22) & 1) != (w >> 31) || shift >= bits)
        return fail("reserved_extract");
      op.op = Op::kExtractPair;
      op.value = shift;
      return op;
    }
    case IntegerForm::kMoveWide: {
      const unsigned shift = ((w >> 21) & 3) * 16;
      if (shift >= bits || opc == 1) return fail("reserved_move_wide");
      op.op = opc == 3 ? Op::kInsert : Op::kConstant;
      op.value = std::uint64_t{(w >> 5) & 0xffff} << shift;
      op.distance = shift;
      if (!opc) op.value = ~op.value;
      if (bits == 32) op.value &= UINT32_MAX;
      return op;
    }
    case IntegerForm::kMinMax: {
      if (!features.cssc) return native::Failure::Disabled(pc, "requires_cssc");
      constexpr Op choices[]{Op::kMaxSigned, Op::kMaxUnsigned, Op::kMinSigned,
                             Op::kMinUnsigned};
      const auto choice = (w >> 18) & 3;
      op.op = choices[choice];
      op.immediate = true;
      op.value = (w >> 10) & 255;
      if (!(choice & 1) && op.value >= 128) {
        op.value |= ~std::uint64_t{255};
        if (bits == 32) op.value &= UINT32_MAX;
      }
      return op;
    }
    case IntegerForm::kTaggedOffset: {
      if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
      Operation offset{Op::kTaggedOffset, 64, d, n};
      offset.left_stack = n == kRegisters.zero;
      offset.destination_stack = d == kRegisters.zero;
      offset.displacement = static_cast<int>((w >> 16) & 63) *
                            ((opc & 2) ? -16 : 16);
      offset.value = (w >> 10) & 15;
      return offset;
    }
    case IntegerForm::kAddImmediate:
    case IntegerForm::kAddExtended: {
      op.op = (opc & 2) ? Op::kSub : Op::kAdd;
      op.flags = opc & 1;
      op.immediate = encoding == IntegerForm::kAddImmediate;
      if (op.immediate)
        op.value = ((w >> 10) & 4095) << ((w & (1u << 22)) ? 12 : 0);
      ClassifyStackArithmetic(op);
      if (op.immediate) return op;
      const auto option = (w >> 13) & 7;
      op.distance = (w >> 10) & 7;
      if (op.distance > 4) return fail("reserved_extend_shift");
      const unsigned width = 8u << (option & 3);
      op.right_extension = {
          static_cast<std::uint8_t>(width > bits ? bits : width),
          (option & 4) != 0};
      return op;
    }
    case IntegerForm::kAddShifted:
    case IntegerForm::kLogicalShifted: {
      op.shift = static_cast<Shift>((w >> 22) & 3);
      op.distance = (w >> 10) & 63;
      if (op.distance >= bits) return fail("reserved_shift");
      if (encoding == IntegerForm::kAddShifted) {
        if (op.shift == Shift::kRotate) return fail("reserved_shift");
        op.op = (opc & 2) ? Op::kSub : Op::kAdd;
        op.flags = opc & 1;
      } else {
        constexpr Op ops[] = {Op::kAnd, Op::kAndNot, Op::kOr,  Op::kOrNot,
                              Op::kXor, Op::kXorNot, Op::kAnd, Op::kAndNot};
        op.op = ops[opc * 2 + ((w >> 21) & 1)];
        op.flags = opc == 3;
      }
      return op;
    }
    case IntegerForm::kLogicalImmediate: {
      if (!LogicalMask(op, w)) return fail("reserved_bitmask");
      op.destination_stack = d == kRegisters.zero && opc != 3;
      constexpr Op ops[] = {Op::kAnd, Op::kOr, Op::kXor, Op::kAnd};
      op.op = ops[opc];
      op.flags = opc == 3;
      return op;
    }
    case IntegerForm::kCheckedPointerOffset:
      if (!features.checked_pointer_arithmetic) return native::Failure::Disabled(pc, "requires_cpa");
      op.op = Op::kCheckedPointerOffset;
      op.subtract_offset = w & (1u << 30);
      op.distance = (w >> 10) & 7;
      op.left_stack = n == kRegisters.zero;
      op.destination_stack = d == kRegisters.zero;
      return op;
    case IntegerForm::kProduct: {
      // op31 selects the product width and signedness. High products
      // reserve the subtract bit and require the accumulator field to be 31.
      enum class Product {
        kLow,
        kSignedLong,
        kUnsignedLong,
        kSignedHigh,
        kUnsignedHigh,
        kCheckedPointer,
        kReserved
      };
      constexpr Product forms[]{Product::kLow,          Product::kSignedLong,
                                Product::kSignedHigh,   Product::kCheckedPointer,
                                Product::kReserved,     Product::kUnsignedLong,
                                Product::kUnsignedHigh, Product::kReserved};
      const auto form = forms[(w >> 21) & 7];
      const bool subtract = w & 0x8000;
      if (form == Product::kReserved || (bits == 32 && form != Product::kLow))
        return fail("unknown_encoding");
      if (form == Product::kCheckedPointer) {
        if (!features.checked_pointer_arithmetic) return native::Failure::Disabled(pc, "requires_cpa");
        op.op = Op::kCheckedPointerProduct;
        op.subtract_offset = subtract;
        return op;
      }
      if (form == Product::kSignedHigh || form == Product::kUnsignedHigh) {
        if (subtract || a != 31) return fail("unknown_encoding");
        op.op = form == Product::kSignedHigh ? Op::kSignedMultiplyHigh
                                             : Op::kUnsignedMultiplyHigh;
      } else {
        op.op = subtract ? Op::kMultiplySub : Op::kMultiplyAdd;
        if (form != Product::kLow)
          op.left_extension =
              op.right_extension = {32, form == Product::kSignedLong};
      }
      return op;
    }
    case IntegerForm::kAddCarry: {
      op.op = (opc & 2) ? Op::kSubCarry : Op::kAddCarry;
      op.flags = opc & 1;
      return op;
    }
    case IntegerForm::kCompare: {
      const unsigned condition = (w >> 12) & 15;
      if (AlwaysHolds(condition)) {
        op.op = (opc & 2) ? Op::kSub : Op::kAdd;
      } else {
        op.op = (opc & 2) ? Op::kCompareSub : Op::kCompareAdd;
        op.condition = condition;
        op.fallback_flags = w & 15;
      }
      op.flags = true;
      op.dst = kRegisters.zero;  // Low bits are flags, never a register write.
      op.immediate = w & 0x800;
      if (op.immediate) op.value = m;
      return op;
    }
    case IntegerForm::kSelect: {
      constexpr Op selects[]{Op::kSelect, Op::kSelectIncrement,
                             Op::kSelectInvert, Op::kSelectNegate};
      const auto kind = selects[((w >> 29) & 2) | ((w >> 10) & 1)];
      const unsigned condition = (w >> 12) & 15;
      // Use the ordinary MOV transfer so SSA and ABI inference see one
      // source. Only plain CSEL leaves the false operand unmodified.
      if (AlwaysHolds(condition) || (kind == Op::kSelect && n == m))
        return Operation{Op::kOr, bits, d, kRegisters.zero, n};
      op.op = kind;
      op.condition = condition;
      return op;
    }
    case IntegerForm::kRegisterData:
      if ((w & 0xffe0fc00) != 0x9ac00000)
        return DecodeRegisterData(w, op, pc, features);
      [[fallthrough]];
    case IntegerForm::kPointerDifference:
      if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
      op.op = Op::kSub;
      op.flags = opc & 1;
      op.left_stack = n == kRegisters.zero;
      op.right_stack = m == kRegisters.zero;
      op.left_extension = op.right_extension = {56, true};
      return op;
    case IntegerForm::kInvalid:
      break;
  }
  return fail("unknown_encoding");
}
// Fold after feature and register-role checks, before discovery, so address
// facts and SSA see the same inputs. A W copy still clears the upper word.
void FoldScalarInputs(Operation& op) {
  if (op.flags || op.left_stack || op.right_stack ||
      (op.op == Op::kSub && op.left_extension.width))
    return;
  constexpr auto zero = kRegisters.zero;
  const bool left_zero = op.left == zero;
  const bool right_zero = op.immediate ? op.value == 0 : op.right == zero;
  // Matching register numbers alone do not imply matching values after
  // extension. Only full-width extensions preserve every input bit.
  const bool same = !op.immediate && !op.distance && op.left == op.right &&
                    (!op.right_extension.width || op.right_extension.width == op.bits);
  auto constant = [&](std::uint64_t value) {
    op = Operation{Op::kConstant, op.bits, op.dst};
    op.value = value;
  };
  auto copy = [&](unsigned source) {
    if (source == zero) return constant(0);
    op = Operation{Op::kOr, op.bits, op.dst, zero, source};
  };
  switch (op.op) {
    case Op::kExtractPair:
      // At zero distance the high half contributes no bits. Normalize
      // before building register identities, even when Rd aliases Rn.
      if (!op.value) return copy(op.right);
      if (same) {
        if (left_zero) return constant(0);
        op.op = Op::kRor;
        op.immediate = true;
      } else if (left_zero || right_zero) {
        // A zero high half leaves the top bits of the low operand.
        // A zero low half moves the low bits of the high operand to the top.
        const auto shift = static_cast<std::uint8_t>(op.value);
        const auto remaining = static_cast<std::uint8_t>(op.bits - shift);
        op = Operation{Op::kUnsignedField, op.bits, op.dst, left_zero ? op.right : op.left};
        op.field = left_zero ? native::BitField{shift, 0, remaining}
                             : native::BitField{0, remaining, shift};
      }
      break;
    case Op::kMinUnsigned:
      if (left_zero || right_zero) return constant(0);
      if (same) return copy(op.left);
      break;
    case Op::kMaxUnsigned:
      if (left_zero && !op.immediate) return copy(op.right);
      if (left_zero) return constant(op.value);
      if (right_zero) return copy(op.left);
      [[fallthrough]];
    case Op::kMaxSigned:
    case Op::kMinSigned:
      if (same) return copy(op.left);
      break;
    case Op::kSignedField:
    case Op::kUnsignedField:
      if (left_zero) return constant(0);
      [[fallthrough]];
    case Op::kMergeField:
      if (op.field.width == op.bits ||
          (op.op == Op::kMergeField && op.left == op.dst &&
           op.field.source == op.field.destination))
        return copy(op.left);
      break;
    case Op::kAnd:
      if (left_zero || right_zero) return constant(0);
      if (same) return copy(op.left);
      break;
    case Op::kOrNot:
    case Op::kXorNot:
      if (same || (op.op == Op::kOrNot && right_zero))
        return constant(op.bits == 32 ? UINT32_MAX : UINT64_MAX);
      break;
    case Op::kAndNot:
      if (left_zero) return constant(0);
      [[fallthrough]];
    case Op::kSub:
    case Op::kXor:
      if (same) return constant(0);
      [[fallthrough]];
    case Op::kOr:
    case Op::kAdd:
      if (right_zero || (op.op == Op::kOr && same)) return copy(op.left);
      if (left_zero && !op.distance && op.op != Op::kSub) return copy(op.right);
      break;
    case Op::kMultiplyAdd:
    case Op::kMultiplySub:
      if (left_zero || right_zero) return copy(op.extra);
      break;
    case Op::kSignedMultiplyHigh:
    case Op::kUnsignedMultiplyHigh:
    case Op::kSDiv:
    case Op::kUDiv:
      if (left_zero || right_zero) return constant(0);
      break;
    case Op::kLsl:
    case Op::kLsr:
    case Op::kAsr:
    case Op::kRor:
      if (left_zero) return constant(0);
      if (right_zero) return copy(op.left);
      break;
    default:
      break;
  }
}

native::Decoded DecodeInstruction(std::uint32_t w, std::size_t pc,
                                  const Features& features, bool lift) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  if (pc % 4) return fail("unaligned_pc");
  if (ControlTable::Matches(w)) return DecodeControl(w, pc, features);
  // A byte count is ALL lanes of width eight with a signed multiplier.
  // The normalized operation covers RDVL and CNTB/H/W/D, not INC/DEC
  // or scalable stack-address updates (Arm A64 XML 2026-03).
  if (const bool bytes = (w & 0xfffff800) == 0x04bf5000;
      bytes || (w & 0xff30fc00) == 0x0420e000) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalableElementCount, 64, w & 31};
    op.element_bits = bytes ? 8 : 8u << ((w >> 22) & 3);
    op.value = bytes ? 31 : (w >> 5) & 31;
    op.displacement = bytes ? SignedField((w >> 5) & 63, 6) : int((w >> 16) & 15) + 1;
    return op;
  }
  // ADDVL/ADDPL share operand fields but measure vector or predicate bytes.
  constexpr unsigned length_add_mask = 0xffe0f800;
  constexpr unsigned add_vector = 0x04205000, add_predicate = 0x04605000;
  if (const auto form = w & length_add_mask;
      form == add_vector || form == add_predicate) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalableLengthAdd, 64, w & 31, (w >> 16) & 31};
    op.left_stack = op.left == kRegisters.zero;
    op.destination_stack = op.dst == kRegisters.zero;
    op.element_bits = form == add_vector ? 8 : 64;
    op.value = 31;  // ALL vector or predicate bytes.
    op.displacement = SignedField((w >> 5) & 63, 6);
    return op;
  }
  // The GPR INC/DEC forms use Rd as the old input (31 is XZR, not
  // SP). Their Z-register counterparts have a different fixed field.
  constexpr unsigned count_update_mask = 0xff30fc00;
  constexpr unsigned increment = 0x0430e000, decrement = 0x0430e400;
  if (const auto form = w & count_update_mask; form == increment || form == decrement) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    const auto reg = w & 31;
    Operation op{Op::kScalableLengthAdd, 64, reg, reg};
    op.element_bits = 8u << ((w >> 22) & 3);
    op.value = (w >> 5) & 31;
    const auto scale = static_cast<int>(((w >> 16) & 15) + 1);
    op.displacement = form == decrement ? -scale : scale;
    return op;
  }
  // PTRUE/PTRUES differ only in S (bit 16); PFALSE has its own fixed form.
  // Arm A64 XML 2026-03. PN encodings stay outside this register bank.
  constexpr unsigned set_flags = 1u << 16;
  constexpr unsigned ptrue_mask = 0xff3ffc10 & ~set_flags, ptrue = 0x2518e000;
  constexpr unsigned pfalse_mask = 0xfffffff0, pfalse = 0x2518e400;
  if (const bool clear = (w & pfalse_mask) == pfalse;
      clear || (w & ptrue_mask) == ptrue) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalablePredicateInit, 0, w & 15};
    op.data_view = native::RegisterView::kScalablePredicate;
    op.flags = !clear && (w & set_flags);
    // Width zero denotes unconditional clear; otherwise preserve DecodePredCount inputs.
    op.element_bits = clear ? 0 : 8u << ((w >> 22) & 3);
    op.value = clear ? 0 : (w >> 5) & 31;
    return op;
  }
  // Scalar increasing WHILE predicates. Input width is independent of lane size.
  if ((w & 0xff20e400u) == 0x25200400u) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{(w & 16) ? Op::kScalableWhileLessEqual : Op::kScalableWhileLess,
                 (w & (1u << 12)) ? 64u : 32u, w & 15, (w >> 5) & 31, (w >> 16) & 31};
    op.data_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 8u << ((w >> 22) & 3);
    op.unsigned_integer = (w & (1u << 11)) != 0;
    op.flags = true;
    return op;
  }
  // Both forms take Pg and Pn. In CNTP the fixed bit 9 excludes PN forms.
  constexpr unsigned ptest_mask = 0xffffc21f, ptest = 0x2550c000;
  constexpr unsigned cntp_mask = 0xff3fc200, cntp = 0x25208000;
  if (const bool test = (w & ptest_mask) == ptest;
      test || (w & cntp_mask) == cntp) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{test ? Op::kScalablePredicateTest : Op::kScalablePredicateCount,
                 test ? 0u : 64u, w & 31, (w >> 10) & 15, (w >> 5) & 15};
    op.left_view = native::RegisterView::kScalablePredicate;
    op.element_bits = test ? 8 : 8u << ((w >> 22) & 3);
    op.flags = test;
    return op;
  }
  // PFIRST is byte-only. PNEXT takes its element size from bits 23:22.
  // Both read the old destination before replacing it and NZCV.
  constexpr unsigned first_mask = 0xfffffe10u, first_word = 0x2558c000u;
  constexpr unsigned next_mask = 0xff3ffe10u, next_word = 0x2519c400u;
  if (const bool first = (w & first_mask) == first_word; first || (w & next_mask) == next_word) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{first ? Op::kScalablePredicateFirst : Op::kScalablePredicateNext,
                 0, w & 15, (w >> 5) & 15, w & 15};
    op.left_view = op.data_view = native::RegisterView::kScalablePredicate;
    op.element_bits = first ? 8 : 8u << ((w >> 22) & 3);
    op.flags = true;
    return op;
  }
  // Predicate partition break. Flag-setting forms only allow zeroing.
  if ((w & 0xff3fc200u) == 0x25104000u) {
    const bool flags = w & (1u << 22), merge = w & (1u << 4);
    if (flags && merge) return fail("unknown_encoding");
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{w & (1u << 23) ? Op::kScalableBreakBefore : Op::kScalableBreakAfter,
                 0, w & 15, (w >> 10) & 15, (w >> 5) & 15};
    op.left_view = op.data_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 8;
    op.flags = flags;
    op.merge_inactive = merge;
    return op;
  }
  // Predicate logical group (Arm A64 XML 2026-03): op, o2 and o3
  // select a Boolean operation; the S slot above SEL is unallocated.
  if ((w & 0xff30c000) == 0x25004000) {
    using Logic = native::PredicateLogic;
    constexpr std::array actions{Logic::kAnd, Logic::kBitClear, Logic::kXor, Logic::kSelect,
                                 Logic::kOr, Logic::kOrNot, Logic::kNor, Logic::kNand};
    const auto action = actions[((w >> 21) & 4) | ((w >> 8) & 2) | ((w >> 4) & 1)];
    const bool set_nzcv = (w & (1u << 22)) != 0;
    if (set_nzcv && action == Logic::kSelect) return fail("unknown_encoding");
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalablePredicateLogic, 0, w & 15, (w >> 10) & 15,
                 (w >> 5) & 15, (w >> 16) & 15};
    op.left_view = op.data_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 8;
    op.flags = set_nzcv;
    op.predicate_logic = action;
    return op;
  }
  // PUNPKLO/HI widen B predicate bits to H groups. Bit 16 selects
  // the source half, not a second register or a fixed vector width.
  if ((w & 0xfffefe10u) == 0x05304000u) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalablePredicateUnpack, 0, w & 15, (w >> 5) & 15};
    op.data_view = op.left_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 16;
    op.upper_half = (w & (1u << 16)) != 0;
    return op;
  }
  // REV Pd.T, Pn.T reverses whole predicate groups across the active VL.
  if ((w & 0xff3ffe10u) == 0x05344000u) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalablePredicateReverse, 0, w & 15, (w >> 5) & 15};
    op.data_view = op.left_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 8u << ((w >> 22) & 3);
    return op;
  }
  // The two parts share their lane permutation, with a scalable P result.
  // Arm A64 XML 2026-03: size[23:22], Pm[19:16], part[10], Pn[8:5], Pd[3:0].
  constexpr unsigned predicate_permute_mask = 0xff30fa10;
  constexpr unsigned zip = 0x05204000, unzip = 0x05204800, transpose = 0x05205000;
  if (const auto form = w & predicate_permute_mask;
      form == zip || form == unzip || form == transpose) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{form == zip ? Op::kZip : form == unzip ? Op::kUnzip : Op::kTranspose,
                 0, w & 15, (w >> 5) & 15, (w >> 16) & 15};
    op.data_view = op.left_view = native::RegisterView::kScalablePredicate;
    op.element_bits = 8u << ((w >> 22) & 3);
    op.upper_half = (w & (1u << 10)) != 0;
    return op;
  }
  // DUP (scalar). Register 31 denotes SP, including the WSP view.
  if ((w & 0xff3ffc00) == 0x05203800) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{Op::kScalableBroadcast, 0, w & 31, (w >> 5) & 31};
    op.data_view = native::RegisterView::kScalableVector;
    op.element_bits = 8u << ((w >> 22) & 3);
    op.left_stack = op.left == kRegisters.zero;
    return op;
  }
  // SVE LD1/ST1 (scalar plus immediate, one Z register). For zero
  // extension and truncation the memory width never exceeds the lane.
  // Signed widening loads complement both width fields. Store encodings
  // in that part of dtype space are not truncating ST1 operations.
  constexpr unsigned contiguous_mask = 0xfe10e000;
  constexpr unsigned load_vector = 0xa400a000, store_vector = 0xe400e000;
  if (const auto form = w & contiguous_mask; form == load_vector || form == store_vector) {
    const unsigned msize = (w >> 23) & 3, esize = (w >> 21) & 3;
    const bool sign = msize > esize;
    if (sign && form == store_vector) return fail("unknown_encoding");
    const unsigned memory = sign ? 3 - msize : msize;
    const unsigned lane = sign ? 3 - esize : esize;
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{form == load_vector ? Op::kLoadScalableVector : Op::kStoreScalableVector,
                 0, w & 31, (w >> 5) & 31, (w >> 10) & 7};
    op.data_view = native::RegisterView::kScalableVector;
    op.element_bits = 8u << lane;
    op.memory.bits = 8u << memory;
    op.memory.sign = sign;
    op.memory.stack = op.left == kRegisters.zero;
    op.memory.mode = native::AddressMode::kRuntimeScaled;
    op.displacement = SignedField((w >> 16) & 15, 4);
    const auto divisor = 8u << (lane - memory);
    op.value = std::bit_cast<std::uint64_t>(native::ScaledByteLimits{
        kMinScalableVectorBits / divisor, kMaxScalableVectorBits / divisor});
    return op;
  }
  // Non-streaming SVE predicate memory: signed imm9 is in predicate bytes.
  constexpr unsigned predicate_memory_mask = 0xffc0e010;
  constexpr unsigned load_predicate = 0x85800000, store_predicate = 0xe5800000;
  if (const auto form = w & predicate_memory_mask; form == load_predicate || form == store_predicate) {
    if (!features.scalable_vectors) return native::Failure::Disabled(pc, "requires_sve");
    Operation op{form == load_predicate ? Op::kLoadScalablePredicate : Op::kStoreScalablePredicate,
                 0, w & 15, (w >> 5) & 31};
    op.data_view = native::RegisterView::kScalablePredicate;
    op.memory.stack = op.left == kRegisters.zero;
    op.memory.bits = 8;
    op.memory.mode = native::AddressMode::kRuntimeScaled;
    op.value = std::bit_cast<std::uint64_t>(
        native::ScaledByteLimits{kMinScalablePredicateBytes, kMaxScalablePredicateBytes});
    op.displacement = SignedField(((w >> 16) & 63) << 3 | ((w >> 10) & 7), 9);
    return op;
  }
  if (ImmediateEncodings::Matches(w) || RegisterEncodings::Matches(w)) {
    const auto form = ImmediateEncodings::Matches(w)
                          ? ImmediateEncodings::Classify(w)
                          : RegisterEncodings::Classify(w);
    auto decoded = DecodeInteger(w, pc, features, form);
    auto* op = std::get_if<Operation>(&decoded);
    if (!lift || !op) return decoded;
    // A discarded integer result cannot make its operands live. Check
    // effects after decoding SP roles, feature gates and all flag writes.
    // Keep the physical word so branch targets and offsets stay stable.
    if (op->dst == kRegisters.zero && !op->AdjustsStack() &&
        !native::ProjectEffects(*op).Observable())
      return Operation{Op::kNop, op->bits, kRegisters.zero};
    if (form == IntegerForm::kAddShifted || form == IntegerForm::kLogicalShifted ||
        form == IntegerForm::kProduct || form == IntegerForm::kRegisterData ||
        form == IntegerForm::kAddExtended || form == IntegerForm::kMinMax ||
        form == IntegerForm::kBitfield || form == IntegerForm::kExtract ||
        form == IntegerForm::kAddImmediate)
      FoldScalarInputs(*op);
    // A W-register write clears the upper word. Only a full-width copy
    // preserves the register and its incoming ABI and address proofs.
    if (op->bits == 64 && !op->flags && !op->distance &&
        op->RegisterMove(kRegisters.zero) && op->right == op->dst) {
      Operation identity{Op::kNop, 64, op->dst};
      identity.identity_write = true;
      return identity;
    }
    return decoded;
  }
  if ((w & kMemoryMask) == kMemoryBits)
    return DecodeMemoryGroup(w, pc, features);
  if ((w & kFloatingMask) == kFloatingBits)
    return DecodeFloatingGroup(w, pc, features);
  // Permanently undefined encoding. Preserve the ignored immediate as
  // instruction metadata, without assigning meaning to any other hole.
  if ((w >> 16) == 0) {
    Operation trap{Op::kUndefinedInstruction, 32, kRegisters.zero};
    trap.value = w;
    return trap;
  }
  return fail("unknown_encoding");
}

}  // namespace

namespace {
  struct Extension {
    std::string_view name;
    std::array<bool Features::*, 3> members;
  };
  static constexpr Extension extensions[]{
      {"cssc", {&Features::cssc}},
      {"flagm", {&Features::flagm}},
      {"flagm2", {&Features::flagm, &Features::flagm2}},
      {"lor", {&Features::lor}},
      {"rcpc", {&Features::rcpc}},
      {"rcpc2", {&Features::rcpc, &Features::rcpc2}},
      {"rcpc3", {&Features::rcpc, &Features::rcpc2, &Features::rcpc3}},
      {"lse", {&Features::lse}},
      {"lse128", {&Features::lse, &Features::lse128}},
      {"lsui", {&Features::lsui}},
      {"lsfe", {&Features::lsfe}},
      {"lut", {&Features::lut}},
      {"faminmax", {&Features::faminmax}},
      {"bf16", {&Features::bf16}},
      {"f16f32dot", {&Features::f16f32dot}},
      {"f16mm", {&Features::f16mm}},
      {"f16f32mm", {&Features::f16f32mm}},
      {"sb", {&Features::speculation_barrier}},
      {"fp16", {&Features::fp16}},
      {"frintts", {&Features::frintts}},
      {"fprcvt", {&Features::fprcvt}},
      {"fp8", {&Features::fp8}},
      {"fp8dot2", {&Features::fp8dot2}},
      {"fp8dot4", {&Features::fp8dot4}},
      {"fp8fma", {&Features::fp8fma}},
      {"f8f16mm", {&Features::f8f16mm}},
      {"f8f32mm", {&Features::f8f32mm}},
      {"hbc", {&Features::hbc}},
      {"cmpbr", {&Features::compare_branch}},
      {"crc", {&Features::crc}},
      {"dotprod", {&Features::dot_product}},
      {"i8mm", {&Features::integer_matrix}},
      {"rdm", {&Features::rounding_double_multiply}},
      {"fcma", {&Features::complex_arithmetic}},
      {"jscvt", {&Features::javascript_conversion}},
      {"fp16fml", {&Features::widening_float_multiply}},
      {"pmull", {&Features::polynomial_multiply_64}},
      {"rprfm", {&Features::range_prefetch}},
      {"mte", {&Features::memory_tagging}},
      {"mte2", {&Features::memory_tagging, &Features::memory_tagging2}},
      {"cpa", {&Features::checked_pointer_arithmetic}},
      {"gcs", {&Features::guarded_control_stack}},
      {"ls64", {&Features::ls64}},
      {"ls64-v", {&Features::ls64, &Features::ls64_v}},
      {"ls64-accdata", {&Features::ls64, &Features::ls64_v, &Features::ls64_accdata}},
      {"aes", {&Features::aes}},
      {"sha1", {&Features::sha1}},
      {"sha256", {&Features::sha256}},
      {"sha512", {&Features::sha512}},
      {"sm3", {&Features::sm3}},
      {"sm4", {&Features::sm4}},
      {"sha3", {&Features::sha3}},
      {"lscp", {&Features::lscp}},
      {"mops", {&Features::mops}},
      {"the", {&Features::translation_hardening}},
      {"d128", {&Features::descriptor128}},
      {"pauth", {&Features::pointer_authentication}},
      {"pauth-lr", {&Features::pointer_authentication, &Features::pointer_authentication_lr}},
      {"pcdphint", {&Features::prefetch_intent_read}},
      {"sysreg128", {&Features::sysreg128}},
      {"sysinstr128", {&Features::sysinstr128}},
      {"uao", {&Features::uao}},
      {"pan", {&Features::pan}},
      {"nmi", {&Features::nmi}},
      {"ebep", {&Features::ebep}},
      {"dit", {&Features::dit}},
      {"ssbs", {&Features::ssbs}},
      {"chk", {&Features::feature_check}},
      {"wfxt", {&Features::wfxt}},
      {"xs", {&Features::xs}},
      {"bti", {&Features::bti}},
      {"clrbhb", {&Features::clrbhb}},
      {"ras", {&Features::ras}},
      {"spe", {&Features::spe}},
      {"trf", {&Features::trf}},
      {"cmh", {&Features::cmh}},
      {"sve", {&Features::scalable_vectors}},
  };
}  // namespace

native::Decoder ReadingDecoder(std::vector<std::string_view>& observed) {
  return [&observed](std::uint32_t word, std::size_t at) {
    Features features{};
    auto decoded = DecodeInstruction(word, at, features, true);
    if (std::holds_alternative<Operation>(decoded)) return decoded;
    // Each retry must enable at least one previously absent feature.
    // A recognized gate alone never validates operands or reserved bits.
    const auto mark = observed.size();
    while (auto* failure = std::get_if<native::Failure>(&decoded)) {
      if (!failure->feature_disabled || !failure->reason.starts_with("requires_")) break;
      auto gate = failure->reason.substr(9);
      if (gate == "pauth_lr") gate = "pauth-lr";
      if (gate == "ls64_v") gate = "ls64-v";
      if (gate == "ls64_accdata") gate = "ls64-accdata";
      bool changed = false;
      for (const auto& extension : extensions) {
        if (extension.name != gate) continue;
        for (auto member : extension.members) {
          if (!member) break;
          changed |= !(features.*member);
          features.*member = true;
        }
        if (changed && std::ranges::find(observed, extension.name) == observed.end())
          observed.push_back(extension.name);
        break;
      }
      if (!changed) break;
      decoded = DecodeInstruction(word, at, features, true);
    }
    if (std::holds_alternative<native::Failure>(decoded)) observed.resize(mark);
    return decoded;
  };
}

namespace {
std::optional<Features> ProfileFeatures(std::string_view profile) {
  if (!profile.starts_with("arm64")) return std::nullopt;
  profile.remove_prefix(5);
  Features features{};
  while (!profile.empty()) {
    if (profile.front() != '+') return std::nullopt;
    profile.remove_prefix(1);
    const auto name = profile.substr(0, profile.find('+'));
    bool matched = false;
    for (const auto& extension : extensions) {
      if (extension.name != name) continue;
      for (auto member : extension.members) {
        if (!member) break;
        if (features.*member) return std::nullopt;
        features.*member = true;
      }
      matched = true;
      break;
    }
    if (!matched) return std::nullopt;
    profile.remove_prefix(name.size());
  }
  return features;
}
}  // namespace

std::optional<native::Decoder> SelectDecoder(std::string_view profile) {
  auto parsed = ProfileFeatures(profile);
  if (!parsed) return {};
  return native::Decoder{[features = *parsed](std::uint32_t word, std::size_t at) {
    return DecodeInstruction(word, at, features, true);
  }};
}

std::optional<std::pair<std::string, native::Decoder>> ReplayDecoder(
    std::string_view base, std::span<const std::string_view> observed) {
  auto parsed = ProfileFeatures(base);
  if (!parsed || observed.empty()) return {};
  auto& required = *parsed;
  for (auto name : observed) {
    const auto* extension = std::ranges::find(extensions, name, &Extension::name);
    if (extension == std::end(extensions)) return {};
    for (auto member : extension->members)
      if (member) required.*member = true;
  }
  // Prefer the strongest implied level. Explicit profiles reject repeated
  // features, including prerequisites already provided by a stronger level.
  std::string profile = "arm64";
  for (auto width = extensions[0].members.size(); width; --width) {
    for (const auto& extension : extensions) {
      const auto& members = extension.members;
      if (!members[width - 1] || (width < members.size() && members[width])) continue;
      if (!std::ranges::all_of(members, [&](auto member) { return !member || required.*member; }))
        continue;
      profile += '+';
      profile += extension.name;
      for (auto member : members)
        if (member) required.*member = false;
    }
  }
  for (const auto& extension : extensions)
    for (auto member : extension.members)
      if (member && required.*member) return {};
  auto decoder = SelectDecoder(profile);
  if (!decoder) return {};
  return std::pair{std::move(profile), std::move(*decoder)};
}

native::Decoded Decode(std::uint32_t w, std::size_t pc, Features features) {
  return DecodeInstruction(w, pc, features, false);
}

native::Decoded Baseline(std::uint32_t word, std::size_t offset) {
  return Decode(word, offset, {});
}
}  // namespace abcd::arm64
