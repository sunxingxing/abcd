// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/arm64/decode.h"

#include <array>
#include <bit>
#include <limits>

#include "encoding_table.h"
#include "vector_decode.h"

namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::RegisterView;
using native::Shift;

// For these two families bit 30 selects the operand layout, and bits
// 15:10 select the operation. Keep the descriptor private to this decoder.
enum class Layout : unsigned { kBinary, kUnary };
enum class Requirement { kBase, kCssc, kCrc };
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

native::Decoded DecodeRegisterData(unsigned word, Operation op, std::size_t pc,
                                   Features features) {
  static constexpr auto forms = RegisterTable();
  const unsigned unary = (word >> 30) & 1;
  if (unary && op.right) return native::Failure{pc, "unknown_encoding"};
  const auto& form = forms[unary * 64 + ((word >> 10) & 63)];
  if (form.wide == Op::kNop) return native::Failure{pc, "unknown_encoding"};
  op.op = op.bits == 64 ? form.wide : form.narrow;
  if (op.op == Op::kNop) return native::Failure{pc, "reserved_reverse"};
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

std::int64_t SignedField(unsigned field, unsigned width) {
  const auto sign = 1u << (width - 1);
  return static_cast<std::int64_t>(field ^ sign) - sign;
}

std::int64_t Relative(unsigned field, unsigned width) {
  return SignedField(field, width) * 4;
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
  kReturn,
  kConditionalBranch,
  kConsistentBranch,
  kCompareBranch,
  kTestBranch,
  kBarrier,
  kClearExclusive,
  kNop,
  kInvertCarry,
  kFromExternalFlags,
  kToExternalFlags
};

constexpr Encoding<ControlForm> kControlPatterns[] = {
    {0x7c000000, 0x14000000, ControlForm::kImmediateBranch},
    {0xffdffc1f, 0xd61f0000, ControlForm::kRegisterBranch},
    {0xfffffc1f, 0xd65f0000, ControlForm::kReturn},
    {0xff000010, 0x54000000, ControlForm::kConditionalBranch},
    {0xff000010, 0x54000010, ControlForm::kConsistentBranch},
    {0x7e000000, 0x34000000, ControlForm::kCompareBranch},
    {0x7e000000, 0x36000000, ControlForm::kTestBranch},
    {0xfffff09f, 0xd503309f, ControlForm::kBarrier},
    {0xfffff0ff, 0xd503305f, ControlForm::kClearExclusive},
    {0xffffffff, 0xd503201f, ControlForm::kNop},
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
    case ControlForm::kNop:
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
    case ControlForm::kRegisterBranch: {
      op.op = (w & (1u << 21)) ? Op::kCall : Op::kBranch;
      op.register_target = true;
      return op;
    }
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
      op.op = (w & 15) >= 14 ? Op::kBranch : Op::kConditional;
      op.condition = w & 15;
      op.displacement = Relative((w >> 5) & 0x7ffff, 19);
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

native::Decoded DecodeMemory(
    Operation op, unsigned word, std::size_t pc, bool pair,
    native::MemoryOrder order = native::MemoryOrder::kPlain) {
  using native::AddressMode;
  const auto size = word >> 30;
  const bool scaled =
      order == native::MemoryOrder::kPlain && !pair && (word & (1u << 24));
  const bool vector = (word & (1u << 26)) != 0;
  if (vector) op.data_view = RegisterView::kVectorLow;
  auto& access = op.memory;
  access.stack =
      op.left == kRegisters.zero;  // Encoding 31 denotes SP only as base.
  access.pair = pair;
  access.order = order;
  if (pair) {
    const auto mode = (word >> 23) & 3;
    const bool load = (word >> 22) & 1;
    if (!mode || (vector ? size > 2 : size == 3 || (size == 1 && !load)))
      return native::Failure{pc, "unsupported_pair"};
    op.op = load ? Op::kLoad : Op::kStore;
    access.second = (word >> 10) & 31;
    if (load && op.dst == access.second)
      return native::Failure{pc, "duplicate_load_destination"};
    access.sign = !vector && size == 1;
    op.bits = vector ? 32u << size : size == 0 ? 32 : 64;
    access.bits = vector ? op.bits : size == 2 ? 64 : 32;
    if (vector && size == 2) op.data_view = RegisterView::kVectorFull;
    access.mode = mode == 1   ? AddressMode::kPostIndex
                  : mode == 3 ? AddressMode::kPreIndex
                              : AddressMode::kOffset;
    op.displacement = SignedField((word >> 15) & 127, 7) * (access.bits / 8);
  } else {
    const auto kind = (word >> 22) & 3;
    const bool quad = vector && kind >= 2;
    if (quad && size != 0) return native::Failure{pc, "reserved_vector_width"};
    const unsigned scale = quad ? 4 : size;
    if (quad) op.data_view = RegisterView::kVectorFull;
    if ((size == 3 && kind >= 2) || (size == 2 && kind == 3))
      return native::Failure{pc, "unsupported_memory_kind"};
    op.op = (kind == 0 || (quad && kind == 2)) ? Op::kStore : Op::kLoad;
    access.bits = static_cast<std::uint8_t>(8u << scale);
    access.sign = !vector && kind >= 2;
    op.bits = vector ? access.bits : (size == 3 || kind == 2 ? 64 : 32);
    if (scaled)
      op.displacement = ((word >> 10) & 4095) << scale;
    else if (word & (1u << 21)) {
      const auto option = (word >> 13) & 7;
      if (!(option & 2)) return native::Failure{pc, "reserved_memory_index"};
      access.mode = AddressMode::kRegisterOffset;
      op.right_extension.width = (option & 1) ? 64 : 32;
      op.right_extension.sign = (option & 4) != 0;
      op.distance = (word & (1u << 12)) ? scale : 0;
    } else {
      const auto mode = (word >> 10) & 3;
      if (mode == 2) return native::Failure{pc, "unprivileged_access"};
      access.mode = mode == 1   ? AddressMode::kPostIndex
                    : mode == 3 ? AddressMode::kPreIndex
                                : AddressMode::kOffset;
      op.displacement = SignedField((word >> 12) & 511, 9);
    }
  }
  if (!vector && access.Writeback() && !access.stack &&
      (op.left == op.dst || (pair && op.left == access.second)))
    return native::Failure{pc, "overlapping_writeback"};
  return op;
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
    {0x3fe00000, 0x1ac00000, IntegerForm::kRegisterData},
};
using RegisterEncodings =
    EncodingTable<0x0e000000, 0x0a000000, IntegerIndex, kRegisterPatterns>;

native::Decoded DecodeInteger(unsigned w, std::size_t pc, Features features,
                              IntegerForm encoding) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  const unsigned opc = (w >> 29) & 3;
  Operation op{Op::kNop, bits, d, n, m, a};
  switch (encoding) {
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
    case IntegerForm::kAddImmediate: {
      op.op = (opc & 2) ? Op::kSub : Op::kAdd;
      op.flags = opc & 1;
      op.immediate = true;
      op.value = ((w >> 10) & 4095) << ((w & (1u << 22)) ? 12 : 0);
      if (n == 31 && d == 31 && !op.flags && bits == 64) {
        op.displacement =
            static_cast<std::int64_t>(op.value) * (op.op == Op::kSub ? -1 : 1);
        op.op = Op::kAdjustStack;
      } else if (n == 31 && d != 31 && bits == 64 && op.op == Op::kAdd &&
                 !op.flags) {
        op.op = Op::kStackAddress;
        op.displacement = static_cast<std::int64_t>(op.value);
      } else if (n == 31 || (d == 31 && !op.flags))
        return fail("stack_pointer_operand");
      return op;
    }
    case IntegerForm::kAddExtended: {
      op.op = (opc & 2) ? Op::kSub : Op::kAdd;
      op.flags = opc & 1;
      if (n == 31 || (d == 31 && !op.flags))
        return fail("stack_pointer_operand");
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
    case IntegerForm::kProduct: {
      // op31 selects the product width and signedness. High products
      // reserve the subtract bit and require the accumulator field to be 31.
      enum class Product {
        kLow,
        kSignedLong,
        kUnsignedLong,
        kSignedHigh,
        kUnsignedHigh,
        kReserved
      };
      constexpr Product forms[]{Product::kLow,          Product::kSignedLong,
                                Product::kSignedHigh,   Product::kReserved,
                                Product::kReserved,     Product::kUnsignedLong,
                                Product::kUnsignedHigh, Product::kReserved};
      const auto form = forms[(w >> 21) & 7];
      const bool subtract = w & 0x8000;
      if (form == Product::kReserved || (bits == 32 && form != Product::kLow))
        return fail("unknown_encoding");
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
      op.op = (opc & 2) ? Op::kCompareSub : Op::kCompareAdd;
      op.flags = true;
      op.dst = kRegisters.zero;  // Low bits are flags, never a register write.
      op.fallback_flags = w & 15;
      op.condition = (w >> 12) & 15;
      op.immediate = w & 0x800;
      if (op.immediate) op.value = m;
      return op;
    }
    case IntegerForm::kSelect: {
      constexpr Op selects[]{Op::kSelect, Op::kSelectIncrement,
                             Op::kSelectInvert, Op::kSelectNegate};
      op.op = selects[((w >> 29) & 2) | ((w >> 10) & 1)];
      op.condition = (w >> 12) & 15;
      return op;
    }
    case IntegerForm::kRegisterData:
      return DecodeRegisterData(w, op, pc, features);
    case IntegerForm::kInvalid:
      break;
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
    kCrc = 2048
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
                                      {"lse", kLse},
                                      {"sb", kSpeculationBarrier},
                                      {"fp16", kFp16},
                                      {"frintts", kFrintts},
                                      {"hbc", kHbc},
                                      {"crc", kCrc}};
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
        return Decode(word, at,
                      {.cssc = bool(bits & kCssc),
                       .flagm = bool(bits & kFlagM),
                       .flagm2 = bool(bits & kFlagM2),
                       .lor = bool(bits & kLor),
                       .rcpc = bool(bits & kRcpc),
                       .rcpc2 = bool(bits & kRcpc2),
                       .lse = bool(bits & kLse),
                       .speculation_barrier = bool(bits & kSpeculationBarrier),
                       .fp16 = bool(bits & kFp16),
                       .frintts = bool(bits & kFrintts),
                       .hbc = bool(bits & kHbc),
                       .crc = bool(bits & kCrc)});
      },
      mask};
}

native::Decoded Decode(std::uint32_t w, std::size_t pc, Features features) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  if (pc % 4) return fail("unaligned_pc");
  if (ControlTable::Matches(w)) return DecodeControl(w, pc, features);
  if (ImmediateEncodings::Matches(w))
    return DecodeInteger(w, pc, features, ImmediateEncodings::Classify(w));
  if (RegisterEncodings::Matches(w))
    return DecodeInteger(w, pc, features, RegisterEncodings::Classify(w));
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  if ((w & 0x3b000000) == 0x18000000) {
    const bool vector = w & (1u << 26);
    const auto kind = w >> 30;
    if (kind == 3)
      return fail(vector ? "reserved_vector_width"
                         : "unsupported_literal_prefetch");
    Operation load{Op::kRelativeLoad,
                   vector      ? 32u << kind
                   : kind == 0 ? 32u
                               : 64u,
                   d};
    load.displacement = Relative((w >> 5) & 0x7ffffu, 19);
    load.memory.bits = vector ? load.bits : kind == 1 ? 64 : 32;
    load.memory.sign = !vector && kind == 2;
    if (vector)
      load.data_view =
          kind == 2 ? RegisterView::kVectorFull : RegisterView::kVectorLow;
    load.memory.mode = native::AddressMode::kLiteral;
    return load;
  }
  if ((w & 0xbe000000u) == 0x0c000000u) return DecodeStructure(w, pc);
  if ((w & 0x9e000000u) == 0x0e000000u || (w & 0xdf000000u) == 0x5e000000u)
    return DecodeVector(w, pc, features);
  Operation op{Op::kNop, bits, d, n, m, a};
  using native::MemoryOrder;
  // Scalar FP type 10 is reserved here. The upper-lane transfer below
  // has its own encoding class and uses those same bits differently.
  const unsigned type = (w >> 22) & 3;
  const unsigned scalar_bits = type == 3 ? 16 : type == 1 ? 64 : 32;
  if (type != 2 && (w & 0xff000000u) == 0x1f000000u) {
    if (type == 3 && !features.fp16) return fail("requires_fp16");
    constexpr Op fused[] = {Op::kFloatMultiplyAdd, Op::kFloatMultiplySubtract,
                            Op::kFloatNegatedMultiplyAdd,
                            Op::kFloatNegatedMultiplySubtract};
    op.op = fused[((w >> 20) & 2) | ((w >> 15) & 1)];
    op.bits = scalar_bits;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  // FCVT with a half operand predates the optional FP16 arithmetic feature.
  if (type != 2 && (w & 0xff3e7c00u) == 0x1e224000u) {
    const unsigned dest = (w >> 15) & 3;
    if (dest == 2 || dest == type) return fail("unknown_encoding");
    op.op = Op::kFloatConvert;
    op.source_bits = scalar_bits;
    op.bits = dest == 3 ? 16 : dest == 1 ? 64 : 32;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  if (type < 2 && (w & 0xff3e7c00u) == 0x1e284000u) {
    if (!features.frintts) return fail("requires_frintts");
    op.op = Op::kFloatRound;
    op.bits = scalar_bits;
    op.rounding =
        (w & (1u << 15)) ? native::Rounding::kCurrent : native::Rounding::kZero;
    op.signal_inexact = true;
    op.signed_range_bits = (w & (1u << 16)) ? 64 : 32;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  if (type != 2 && (w & 0xff3c7c00u) == 0x1e244000u) {
    const unsigned mode = (w >> 15) & 7;
    if (mode == 5) return fail("unknown_encoding");
    if (type == 3 && !features.fp16) return fail("requires_fp16");
    op.op = Op::kFloatRound;
    op.bits = scalar_bits;
    op.rounding = mode < 5 ? static_cast<native::Rounding>(mode)
                           : native::Rounding::kCurrent;
    op.signal_inexact = mode == 6;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  const bool compare = (w & 0xff20fc07u) == 0x1e202000u;
  const bool conditional = (w & 0xff200c00u) == 0x1e200400u;
  const bool select = (w & 0xff200c00u) == 0x1e200c00u;
  const bool absolute = (w & 0xff3ffc00u) == 0x1e20c000u;
  const bool negate = (w & 0xff3ffc00u) == 0x1e214000u;
  constexpr Op binary_ops[] = {
      Op::kFloatMultiply,  Op::kFloatDivide,    Op::kFloatAdd,
      Op::kFloatSubtract,  Op::kFloatMax,       Op::kFloatMin,
      Op::kFloatMaxNumber, Op::kFloatMinNumber, Op::kFloatNegatedMultiply};
  const unsigned opcode = (w >> 12) & 15;
  const bool square_root = (w & 0xff3ffc00u) == 0x1e21c000u;
  const bool binary =
      (w & 0xff200c00u) == 0x1e200800u && opcode < std::size(binary_ops);
  if (type != 2 && (compare || conditional || select || absolute || negate ||
                    square_root || binary)) {
    if (type == 3 && !features.fp16) return fail("requires_fp16");
    op.bits = scalar_bits;
    op.left_view = RegisterView::kVectorLow;
    if (conditional || select) op.condition = (w >> 12) & 15;
    if (compare || conditional) {
      op.op = conditional ? Op::kFloatConditionalCompare : Op::kFloatCompare;
      op.dst = kRegisters.zero;
      op.flags = true;
      op.signal_all_nans = (w & 16) != 0;
      op.immediate = compare && (w & 8);
      if (op.immediate && m) return fail("reserved_float_compare");
      if (conditional) op.fallback_flags = w & 15;
    } else {
      op.data_view = RegisterView::kVectorLow;
      op.op = square_root ? Op::kFloatSquareRoot
              : binary    ? binary_ops[opcode]
              : select    ? Op::kFloatSelect
              : absolute  ? Op::kFloatAbs
                          : Op::kFloatNegate;
    }
    return op;
  }
  // Integer and fixed-point conversions share the same register views.
  // Only round-toward-zero is defined for a fixed-point destination.
  const bool fixed = (w & 0x7f200000u) == 0x1e000000u;
  if (type != 2 && (fixed || (w & 0x7f20fc00u) == 0x1e200000u)) {
    const unsigned kind = m & ~1u;
    const bool from_integer = kind == 2;
    const bool to_integer =
        kind == 24 ||
        (!fixed && (kind == 0 || kind == 4 || kind == 8 || kind == 16));
    if (from_integer || to_integer) {
      const unsigned fractional = fixed ? 64 - ((w >> 10) & 63) : 0;
      if (fractional > bits) return fail("reserved_fixed_scale");
      if (type == 3 && !features.fp16) return fail("requires_fp16");
      op.op = from_integer ? Op::kIntegerToFloat : Op::kFloatToInteger;
      op.bits = from_integer ? scalar_bits : bits;
      op.source_bits = from_integer ? bits : scalar_bits;
      op.unsigned_integer = m & 1;
      op.fractional_bits = fractional;
      if (from_integer) {
        op.data_view = RegisterView::kVectorLow;
      } else {
        op.left_view = RegisterView::kVectorLow;
        op.rounding = kind == 4 ? native::Rounding::kNearestAway
                                : static_cast<native::Rounding>(kind >> 3);
        op.signal_inexact = true;
      }
      return op;
    }
  }
  // Bit transfers never route through host floating point. Keep the upper
  // lane distinct from a scalar destination, which clears the other bits.
  const auto transfer = w & 0xfffefc00u;
  const bool half_transfer = (transfer & 0x7fffffffu) == 0x1ee60000;
  if (half_transfer || transfer == 0x1e260000 || transfer == 0x9e660000 ||
      transfer == 0x9eae0000) {
    op.op = Op::kBitMove;
    if (half_transfer) {
      if (!features.fp16) return fail("requires_fp16");
      op.bits = 16;
    }
    const auto view = transfer == 0x9eae0000 ? RegisterView::kVectorHigh
                                             : RegisterView::kVectorLow;
    ((w & (1u << 16)) ? op.data_view : op.left_view) = view;
    return op;
  }
  if (type != 2 &&
      ((w & 0xff3ffc00u) == 0x1e204000 || (w & 0xff201fe0u) == 0x1e201000)) {
    if (type == 3 && !features.fp16) return fail("requires_fp16");
    op.op = Op::kBitMove;
    op.bits = scalar_bits;
    op.data_view = RegisterView::kVectorLow;
    if (w & (1u << 12)) {
      op.immediate = true;
      const unsigned imm = (w >> 13) & 255;
      op.value = ExpandFloatImmediate(imm, op.bits);
    } else
      op.left_view = RegisterView::kVectorLow;
    return op;
  }
  const bool exclusive_pair = (w & 0xbfa00000) == 0x88200000;
  if (exclusive_pair || (w & 0x3fa07c00) == 0x08007c00) {
    const bool load = w & (1u << 22);
    if (load && m != kRegisters.zero) return fail("reserved_exclusive_status");
    if (load && exclusive_pair && d == a)
      return fail("duplicate_load_destination");
    if (!load && (m == d || (exclusive_pair && m == a) ||
                  (n != kRegisters.zero && m == n)))
      return fail("overlapping_exclusive_status");
    op.op = load ? Op::kLoad : Op::kStore;
    op.bits = (w >> 30) == 3 ? 64 : 32;
    auto& access = op.memory;
    access.bits = static_cast<std::uint8_t>(8u << (w >> 30));
    access.stack = n == kRegisters.zero;
    access.exclusive = true;
    access.pair = exclusive_pair;
    if (exclusive_pair) access.second = static_cast<std::uint8_t>(a);
    if (!load) access.status = static_cast<std::uint8_t>(m);
    if (w & 0x8000)
      access.order = load ? MemoryOrder::kAcquire : MemoryOrder::kRelease;
    return op;
  }
  const bool pair_exchange = (w & 0xbfa07c00) == 0x08207c00;
  const bool compare_exchange = pair_exchange || (w & 0x3fa07c00) == 0x08a07c00;
  const auto action = (w >> 12) & 15;
  if (compare_exchange || ((w & 0x3f200c00) == 0x38200000 && action <= 8)) {
    if (!features.lse) return fail("requires_lse");
    using native::AtomicAction;
    constexpr AtomicAction actions[] = {
        AtomicAction::kAdd,         AtomicAction::kClear,
        AtomicAction::kXor,         AtomicAction::kSet,
        AtomicAction::kSignedMax,   AtomicAction::kSignedMin,
        AtomicAction::kUnsignedMax, AtomicAction::kUnsignedMin,
        AtomicAction::kExchange};
    op.op = Op::kAtomic;
    if (pair_exchange) {
      if ((m | d) & 1) return fail("unaligned_atomic_register_pair");
      op.memory.pair = true;
      op.memory.second = static_cast<std::uint8_t>(m + 1);
      op.extra = d + 1;
      op.bits = (w & (1u << 30)) ? 64 : 32;
      op.memory.bits = static_cast<std::uint8_t>(op.bits);
    } else {
      op.bits = (w >> 30) == 3 ? 64 : 32;
      op.memory.bits = static_cast<std::uint8_t>(8u << (w >> 30));
    }
    op.memory.stack = n == kRegisters.zero;
    op.memory.action =
        compare_exchange ? AtomicAction::kCompareExchange : actions[action];
    op.dst = compare_exchange ? m : d;
    op.right = compare_exchange ? d : m;
    const bool acquire = compare_exchange
                             ? (w & (1u << 22))
                             : (d != kRegisters.zero && (w & (1u << 23)));
    const bool release = w & (1u << (compare_exchange ? 15 : 22));
    op.memory.order =
        acquire
            ? (release ? MemoryOrder::kAcquireRelease : MemoryOrder::kAcquire)
            : (release ? MemoryOrder::kRelease : MemoryOrder::kPlain);
    return op;
  }
  const bool acquire_rcpc = (w & 0x3ffffc00) == 0x38bfc000;
  if ((w & 0x3fbf7c00) == 0x089f7c00 || acquire_rcpc) {
    const bool load = acquire_rcpc || (w & (1u << 22));
    const bool limited = !acquire_rcpc && !(w & 0x8000);
    if (limited && !features.lor) return fail("requires_lor");
    if (acquire_rcpc && !features.rcpc && !features.rcpc2)
      return fail("requires_rcpc");
    op.op = load ? Op::kLoad : Op::kStore;
    op.bits = (w >> 30) == 3 ? 64 : 32;
    op.memory.bits = static_cast<std::uint8_t>(8u << (w >> 30));
    op.memory.stack = n == kRegisters.zero;
    if (acquire_rcpc)
      op.memory.order = MemoryOrder::kAcquireRcpc;
    else if (limited)
      op.memory.order =
          load ? MemoryOrder::kLimitedAcquire : MemoryOrder::kLimitedRelease;
    else
      op.memory.order = load ? MemoryOrder::kAcquire : MemoryOrder::kRelease;
    return op;
  }
  if ((w & 0x3f200c00) == 0x19000000) {
    if (!features.rcpc2) return fail("requires_rcpc2");
    const auto order = ((w >> 22) & 3) == 0 ? MemoryOrder::kRelease
                                            : MemoryOrder::kAcquireRcpc;
    return DecodeMemory(op, w, pc, false, order);
  }
  if ((w & 0x3a000000) == 0x28000000) return DecodeMemory(op, w, pc, true);
  if ((w & 0x3b000000) == 0x39000000 || (w & 0x3b200000) == 0x38000000 ||
      (w & 0x3b200c00) == 0x38200800)
    return DecodeMemory(op, w, pc, false);
  return fail("unknown_encoding");
}

native::Decoded Baseline(std::uint32_t word, std::size_t offset) {
  return Decode(word, offset, {});
}
}  // namespace abcd::arm64
