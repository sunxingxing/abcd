// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/arm64/decode.h"

#include <array>
#include <bit>
#include <limits>

#include "decode_internal.h"
#include "encoding_table.h"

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
native::Decoded LinkOperation(std::size_t pc, Features features, bool key_b,
                              bool sign, bool returns, native::LinkModifier modifier,
                              unsigned backwards = 0) {
  using enum native::PointerAction;
  using enum native::LinkModifier;
  if (modifier == kStack) {
    if (!features.pointer_authentication) return native::Failure{pc, "requires_pauth"};
    if (features.pointer_authentication_lr) modifier = kDynamic;
  } else if (!features.pointer_authentication_lr) {
    return native::Failure{pc, "requires_pauth_lr"};
  }
  Operation op{returns ? Op::kReturn : Op::kPointerTransform, 64,
               returns ? 31u : 30u, 30, 31, 31};
  op.link_modifier = modifier;
  op.right_stack = true;
  op.pointer_action = sign ? (key_b ? kSignCodeB : kSignCodeA)
                           : (key_b ? kAuthenticateCodeB : kAuthenticateCodeA);
  if (op.UsesLinkPC()) op.displacement = static_cast<std::int64_t>(pc) - backwards;
  return op;
}

native::Decoded DecodePointerTransform(unsigned word, std::size_t pc,
                                       Features features, bool generic) {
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
      return native::Failure{pc, "requires_pauth_lr"};
    op.dst = op.left = 17;
    op.right = 16;
    op.extra = 15;
    op.pointer_action = code == 34 ? kSignCodeA : code == 35 ? kSignCodeB
                        : code == 46 ? kAuthenticateCodeA : kAuthenticateCodeB;
  } else {
    return native::Failure{pc, "unknown_encoding"};
  }
  if (!features.pointer_authentication) return native::Failure{pc, "requires_pauth"};
  return op;
}

native::Decoded DecodeRegisterData(unsigned word, Operation op, std::size_t pc,
                                   Features features) {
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
    if (!features.memory_tagging) return native::Failure{pc, "requires_mte"};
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
    if (!features.crc) return native::Failure{pc, "requires_crc"};
    // Only the data input can be X-sized. Accumulator and result are W.
    op.source_bits = static_cast<std::uint8_t>(width);
    op.bits = 32;
  }
  if (form.feature == Requirement::kCssc && !features.cssc)
    return native::Failure{pc, "requires_cssc"};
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
  kNop,
  kConsumptionOfSpeculativeDataBarrier,
  kDataGatheringHint,
  kYieldHint,
  kSendEvent,
  kSendLocalEvent,
  kReadFlags,
  kWriteFlags,
  kInvertCarry,
  kFromExternalFlags,
  kToExternalFlags
};

constexpr Encoding<ControlForm> kControlPatterns[] = {
    {0x7c000000, 0x14000000, ControlForm::kImmediateBranch},
    {0xfedff800, 0xd61f0800, ControlForm::kAuthenticatedBranch},
    {0xffdffc1f, 0xd61f0000, ControlForm::kRegisterBranch},
    {0xfffffc1f, 0xd65f0000, ControlForm::kReturn},
    {0xffffff3f, 0xd503233f, ControlForm::kLinkHint},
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
    {0xffffffff, 0xd503201f, ControlForm::kNop},
    {0xffffffff, 0xd503203f, ControlForm::kYieldHint},
    {0xffffffff, 0xd503209f, ControlForm::kSendEvent},
    {0xffffffff, 0xd50320bf, ControlForm::kSendLocalEvent},
    {0xffffffff, 0xd503229f, ControlForm::kConsumptionOfSpeculativeDataBarrier},
    {0xffffffff, 0xd50320df, ControlForm::kDataGatheringHint},
    {0xffffffe0, 0xd53b4200, ControlForm::kReadFlags},
    {0xffffffe0, 0xd51b4200, ControlForm::kWriteFlags},
    {0xffffffff, 0xd500401f, ControlForm::kInvertCarry},
    {0xffffffff, 0xd500403f, ControlForm::kFromExternalFlags},
    {0xffffffff, 0xd500405f, ControlForm::kToExternalFlags},
};

constexpr unsigned ControlIndex(unsigned word) {
  return ((word >> 27) & 28) | ((word >> 24) & 3);
}

using ControlTable =
    EncodingTable<kControlMask, kControlBits, ControlIndex, kControlPatterns>;

native::Decoded DecodeControl(unsigned w, std::size_t pc, Features features) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  Operation op{Op::kNop,      (w >> 31) ? 64u : 32u, w & 31,
               (w >> 5) & 31, (w >> 16) & 31,        (w >> 10) & 31};
  const auto form = ControlTable::Classify(w);
  switch (form) {
    case ControlForm::kSoftwareBreakpoint:
      op = Operation{Op::kSoftwareBreakpoint, 32, kRegisters.zero};
      op.value = (w >> 5) & 0xffff;
      return op;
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
    case ControlForm::kDataGatheringHint:
      return Operation{Op::kDataGatheringHint, 64, kRegisters.zero};
    case ControlForm::kReadFlags:
      return Operation{Op::kReadFlags, 64, w & 31};
    case ControlForm::kWriteFlags:
      op = Operation{Op::kWriteFlags, 64, kRegisters.zero, w & 31};
      op.flags = true;
      return op;
    case ControlForm::kInvertCarry:
    case ControlForm::kFromExternalFlags:
    case ControlForm::kToExternalFlags:
      op.dst = kRegisters.zero;
      op.flags = true;
      if (form == ControlForm::kInvertCarry) {
        if (!features.flagm && !features.flagm2) return fail("requires_flagm");
        op.op = Op::kInvertCarry;
      } else {
        if (!features.flagm2) return fail("requires_flagm2");
        op.op = form == ControlForm::kFromExternalFlags ? Op::kFromExternalFlags
                                                        : Op::kToExternalFlags;
      }
      return op;
    case ControlForm::kBarrier: {
      const unsigned option = (w >> 8) & 15;
      const unsigned kind = (w >> 5) & 3;
      if (kind == 3 && option == 0 && !features.speculation_barrier)
        return fail("requires_sb");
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
      if (!features.pointer_authentication) return fail("requires_pauth");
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
                           native::LinkModifier::kStack);
    case ControlForm::kAuthenticatedExceptionReturn:
      if (!features.pointer_authentication) return fail("requires_pauth");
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
      if (!features.hbc) return fail("requires_hbc");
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
      if (!features.compare_branch) return fail("requires_cmpbr");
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
bool ClassifyStackArithmetic(Operation& op) {
  const bool writes_sp = op.dst == 31 && !op.flags;
  if (op.left != 31 && !writes_sp) return true;
  // A write to WSP discards the high address bits and loses frame identity.
  if (writes_sp && op.bits != 64) return false;
  op.subtract_offset = op.op == Op::kSub;
  if (op.immediate)
    op.displacement =
        static_cast<std::int64_t>(op.value) * (op.subtract_offset ? -1 : 1);
  op.op = !writes_sp      ? Op::kStackAddress
          : op.left == 31 ? Op::kAdjustStack
                          : Op::kSetStack;
  return true;
}

native::Decoded DecodeInteger(unsigned w, std::size_t pc, Features features,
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
      if (!features.flagm && !features.flagm2) return fail("requires_flagm");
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
      if (!features.cssc) return fail("requires_cssc");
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
      if (!features.memory_tagging) return fail("requires_mte");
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
      if (!ClassifyStackArithmetic(op)) return fail("stack_pointer_operand");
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
      if (d == 31 && opc != 3) return fail("stack_pointer_operand");
      constexpr Op ops[] = {Op::kAnd, Op::kOr, Op::kXor, Op::kAnd};
      op.op = ops[opc];
      op.flags = opc == 3;
      return op;
    }
    case IntegerForm::kCheckedPointerOffset:
      if (!features.checked_pointer_arithmetic) return fail("requires_cpa");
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
        if (!features.checked_pointer_arithmetic) return fail("requires_cpa");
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
      if (!features.memory_tagging) return fail("requires_mte");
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
// Fold only register forms with ordinary zero sources. Run after feature
// checks, before discovery, so address facts and SSA see the same inputs.
void FoldRegisterInputs(Operation& op) {
  if (op.flags || op.left_stack || op.right_stack ||
      (op.op == Op::kSub && op.left_extension.width))
    return;
  constexpr auto zero = kRegisters.zero;
  const bool left_zero = op.left == zero, right_zero = op.right == zero;
  const bool same = !op.distance && op.left == op.right;
  auto constant = [&](std::uint64_t value) {
    op = Operation{Op::kConstant, op.bits, op.dst};
    op.value = value;
  };
  auto copy = [&](unsigned source) {
    if (source == zero) return constant(0);
    op = Operation{Op::kOr, op.bits, op.dst, zero, source};
  };
  switch (op.op) {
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
                                  Features features, bool lift) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  if (pc % 4) return fail("unaligned_pc");
  if (ControlTable::Matches(w)) return DecodeControl(w, pc, features);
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
        form == IntegerForm::kProduct || form == IntegerForm::kRegisterData)
      FoldRegisterInputs(*op);
    // A W-register write clears the upper word. Only a full-width copy
    // preserves the register and its incoming ABI and address proofs.
    if (op->bits == 64 && !op->flags && !op->distance &&
        ((op->op == Op::kOr && !op->immediate && op->left == kRegisters.zero &&
          op->right == op->dst) ||
         ((op->op == Op::kAdd || op->op == Op::kSub) && op->immediate &&
          !op->value && op->left == op->dst))) {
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

std::optional<native::Decoder> SelectDecoder(std::string_view profile) {
  if (!profile.starts_with("arm64")) return std::nullopt;
  profile.remove_prefix(5);
  enum : std::uint64_t {
    kCssc = 1,
    kFlagM = 2,
    kFlagM2 = 4,
    kLor = 8,
    kRcpc = 16,
    kRcpc2 = 32,
    kLse = 64,
    kSpeculationBarrier = 128,
    kFp16 = 256,
    kFrintts = 512,
    kHbc = 1024,
    kCrc = 2048,
    kDotProduct = 4096,
    kIntegerMatrix = 8192,
    kRoundingDoubleMultiply = 16384,
    kComplexArithmetic = 32768,
    kJavascriptConversion = 65536,
    kWideningFloatMultiply = 131072,
    kPolynomialMultiply64 = 262144,
    kCompareBranch = 524288,
    kRangePrefetch = 1u << 20,
    kPrefetchIntentRead = 1u << 21,
    kRcpc3 = 1u << 22,
    kLse128 = 1u << 23,
    kLsui = 1u << 24,
    kFprcvt = 1u << 25,
    kLsfe = 1u << 26,
    kLut = 1u << 27,
    kFaminmax = 1u << 28,
    kBf16 = 1u << 29,
    kF16F32Dot = 1u << 30,
    kF16Matrix = 1ull << 31,
    kF16F32Matrix = 1ull << 32,
    kMemoryTagging = 1ull << 33,
    kSha3 = 1ull << 34,
    kLscp = 1ull << 35,
    kMops = 1ull << 36,
    kTranslationHardening = 1ull << 37,
    kDescriptor128 = 1ull << 38,
    kPointerAuthentication = 1ull << 39,
    kPointerAuthenticationLR = 1ull << 40,
    kMemoryTagging2 = 1ull << 41,
    kCheckedPointerArithmetic = 1ull << 42,
    kLs64 = 1ull << 43,
    kLs64V = 1ull << 44,
    kLs64AccessData = 1ull << 45,
    kGuardedControlStack = 1ull << 46,
    kFp8 = 1ull << 47,
    kFp8Dot2 = 1ull << 48,
    kFp8Dot4 = 1ull << 49,
    kFp8Fma = 1ull << 50,
    kF8F16Mm = 1ull << 51,
    kF8F32Mm = 1ull << 52,
    kAes = 1ull << 53,
    kSha1 = 1ull << 54,
    kSha256 = 1ull << 55,
    kSha512 = 1ull << 56,
    kSm3 = 1ull << 57,
    kSm4 = 1ull << 58
  };
  struct Extension {
    std::string_view name;
    std::uint64_t bits;
  };
  constexpr Extension extensions[] = {{"cssc", kCssc},
                                      {"flagm", kFlagM},
                                      {"flagm2", kFlagM | kFlagM2},
                                      {"lor", kLor},
                                      {"rcpc", kRcpc},
                                      {"rcpc2", kRcpc | kRcpc2},
                                      {"rcpc3", kRcpc | kRcpc2 | kRcpc3},
                                      {"lse", kLse},
                                      {"lse128", kLse | kLse128},
                                      {"lsui", kLsui},
                                      {"lsfe", kLsfe},
                                      {"lut", kLut},
                                      {"faminmax", kFaminmax},
                                      {"bf16", kBf16},
                                      {"f16f32dot", kF16F32Dot},
                                      {"f16mm", kF16Matrix},
                                      {"f16f32mm", kF16F32Matrix},
                                      {"sb", kSpeculationBarrier},
                                      {"fp16", kFp16},
                                      {"frintts", kFrintts},
                                      {"fprcvt", kFprcvt},
                                      {"fp8", kFp8},
                                      {"fp8dot2", kFp8Dot2},
                                      {"fp8dot4", kFp8Dot4},
                                      {"fp8fma", kFp8Fma},
                                      {"f8f16mm", kF8F16Mm},
                                      {"f8f32mm", kF8F32Mm},
                                      {"hbc", kHbc},
                                      {"cmpbr", kCompareBranch},
                                      {"crc", kCrc},
                                      {"dotprod", kDotProduct},
                                      {"i8mm", kIntegerMatrix},
                                      {"rdm", kRoundingDoubleMultiply},
                                      {"fcma", kComplexArithmetic},
                                      {"jscvt", kJavascriptConversion},
                                      {"fp16fml", kWideningFloatMultiply},
                                      {"pmull", kPolynomialMultiply64},
                                      {"rprfm", kRangePrefetch},
                                      {"mte", kMemoryTagging},
                                      {"mte2", kMemoryTagging | kMemoryTagging2},
                                      {"cpa", kCheckedPointerArithmetic},
                                      {"gcs", kGuardedControlStack},
                                      {"ls64", kLs64},
                                      {"ls64-v", kLs64 | kLs64V},
                                      {"ls64-accdata", kLs64 | kLs64V | kLs64AccessData},
                                      {"aes", kAes},
                                      {"sha1", kSha1},
                                      {"sha256", kSha256},
                                      {"sha512", kSha512},
                                      {"sm3", kSm3},
                                      {"sm4", kSm4},
                                      {"sha3", kSha3},
                                      {"lscp", kLscp},
                                      {"mops", kMops},
                                      {"the", kTranslationHardening},
                                      {"d128", kDescriptor128},
                                      {"pauth", kPointerAuthentication},
                                      {"pauth-lr", kPointerAuthentication | kPointerAuthenticationLR},
                                      {"pcdphint", kPrefetchIntentRead}};
  std::uint64_t mask = 0;
  while (!profile.empty()) {
    if (profile.front() != '+') return std::nullopt;
    profile.remove_prefix(1);
    const auto name = profile.substr(0, profile.find('+'));
    std::uint64_t requested = 0;
    for (const auto& extension : extensions)
      if (extension.name == name) requested = extension.bits;
    if (!requested || (mask & requested)) return std::nullopt;
    mask |= requested;
    profile.remove_prefix(name.size());
  }
  return native::Decoder{
      [](std::uint32_t word, std::size_t at, std::uint64_t bits) {
        return DecodeInstruction(
            word, at,
            {.cssc = bool(bits & kCssc),
             .flagm = bool(bits & kFlagM),
             .flagm2 = bool(bits & kFlagM2),
             .lor = bool(bits & kLor),
             .rcpc = bool(bits & kRcpc),
             .rcpc2 = bool(bits & kRcpc2),
             .rcpc3 = bool(bits & kRcpc3),
             .lse = bool(bits & kLse),
             .lse128 = bool(bits & kLse128),
             .lsui = bool(bits & kLsui),
             .lsfe = bool(bits & kLsfe),
             .lut = bool(bits & kLut),
             .faminmax = bool(bits & kFaminmax),
             .bf16 = bool(bits & kBf16),
             .f16f32dot = bool(bits & kF16F32Dot),
             .f16mm = bool(bits & kF16Matrix),
             .f16f32mm = bool(bits & kF16F32Matrix),
             .speculation_barrier = bool(bits & kSpeculationBarrier),
             .fp16 = bool(bits & kFp16),
             .frintts = bool(bits & kFrintts),
             .fprcvt = bool(bits & kFprcvt),
             .fp8 = bool(bits & kFp8),
             .fp8dot2 = bool(bits & kFp8Dot2),
             .fp8dot4 = bool(bits & kFp8Dot4),
             .fp8fma = bool(bits & kFp8Fma),
             .f8f16mm = bool(bits & kF8F16Mm),
             .f8f32mm = bool(bits & kF8F32Mm),
             .hbc = bool(bits & kHbc),
             .compare_branch = bool(bits & kCompareBranch),
             .crc = bool(bits & kCrc),
             .dot_product = bool(bits & kDotProduct),
             .integer_matrix = bool(bits & kIntegerMatrix),
             .rounding_double_multiply = bool(bits & kRoundingDoubleMultiply),
             .complex_arithmetic = bool(bits & kComplexArithmetic),
             .javascript_conversion = bool(bits & kJavascriptConversion),
             .widening_float_multiply = bool(bits & kWideningFloatMultiply),
             .polynomial_multiply_64 = bool(bits & kPolynomialMultiply64),
             .range_prefetch = bool(bits & kRangePrefetch),
             .prefetch_intent_read = bool(bits & kPrefetchIntentRead),
             .memory_tagging = bool(bits & kMemoryTagging),
             .memory_tagging2 = bool(bits & kMemoryTagging2),
             .checked_pointer_arithmetic = bool(bits & kCheckedPointerArithmetic),
             .ls64 = bool(bits & kLs64),
             .ls64_v = bool(bits & kLs64V),
             .ls64_accdata = bool(bits & kLs64AccessData),
             .guarded_control_stack = bool(bits & kGuardedControlStack),
             .aes = bool(bits & kAes),
             .sha1 = bool(bits & kSha1),
             .sha256 = bool(bits & kSha256),
             .sha512 = bool(bits & kSha512),
             .sm3 = bool(bits & kSm3),
             .sm4 = bool(bits & kSm4),
             .sha3 = bool(bits & kSha3),
             .lscp = bool(bits & kLscp),
             .mops = bool(bits & kMops),
             .translation_hardening = bool(bits & kTranslationHardening),
             .descriptor128 = bool(bits & kDescriptor128),
             .pointer_authentication = bool(bits & kPointerAuthentication),
             .pointer_authentication_lr = bool(bits & kPointerAuthenticationLR)},
            true);
      },
      mask};
}

native::Decoded Decode(std::uint32_t w, std::size_t pc, Features features) {
  return DecodeInstruction(w, pc, features, false);
}

native::Decoded Baseline(std::uint32_t word, std::size_t offset) {
  return Decode(word, offset, {});
}
}  // namespace abcd::arm64
