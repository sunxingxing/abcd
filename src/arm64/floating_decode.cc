// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "decode_internal.h"
#include "encoding_table.h"
#include "vector_decode.h"
#include "vector_transform.h"

namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::RegisterView;
enum class TransformId : std::uint8_t { kInvalid = 255 };
constexpr auto kTransformPatterns = [] {
  std::array<Encoding<TransformId>, std::size(kTransforms)> table{};
  using I = TransformInputs;
  for (unsigned i = 0; i < table.size(); ++i) {
    const auto inputs = kTransforms[i].inputs;
    const unsigned mask =
        inputs == I::kN || inputs == I::kScalarN || inputs == I::kDN ? 0xfffffc00
        : inputs == I::kNMA ? 0xffe08000
        : inputs == I::kIndexedDNM ? 0xffe0cc00 : 0xffe0fc00;
    table[i] = {mask, kTransforms[i].bits, static_cast<TransformId>(i)};
  }
  return table;
}();
constexpr unsigned TransformIndex(unsigned w) { return (w >> 10) & 31; }
using TransformTable = EncodingTable<kFloatingMask, kFloatingBits, TransformIndex,
                                     kTransformPatterns>;

native::Decoded DecodeTransform(TransformId id, unsigned w, std::size_t pc,
                                const Features& features) {
  const auto index = static_cast<std::uint8_t>(id);
  const auto& descriptor = kTransforms[index];
  if (!(features.*descriptor.enabled)) return native::Failure::Disabled(pc, descriptor.missing);
  using I = TransformInputs;
  const auto inputs = descriptor.inputs;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
  Operation op{Op::kVectorIntrinsic, inputs == I::kScalarN ? 32u : 128u, d, n};
  op.vector_intrinsic = index;
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = descriptor.element;
  switch (inputs) {
    case I::kScalarN:
      op.data_view = op.left_view = RegisterView::kVectorLow;
      break;
    case I::kN:
      break;
    case I::kNMA:
      op.extra = (w >> 10) & 31;
      [[fallthrough]];
    case I::kNM:
      op.right = m;
      break;
    case I::kIndexedDNM:
      op.source_lane = (w >> 12) & 3;
      [[fallthrough]];
    case I::kDNM:
    case I::kDScalarNM:
      op.extra = m;
      [[fallthrough]];
    case I::kDN:
      op.left = d;
      op.right = n;
      break;
  }
  return op;
}

enum class FloatingForm {
  kInvalid,
  kVector,
  kEor3,
  kBcax,
  kRax1,
  kXar,
  kFused,
  kConvert,
  kRoundLimited,
  kRound,
  kCompare,
  kConditional,
  kSelect,
  kAbsolute,
  kNegate,
  kSquareRoot,
  kBinary,
  kFixed,
  kIntegerOrTransfer,
  kMove,
  kImmediate
};
constexpr Encoding<FloatingForm> kFloatingPatterns[]{
    {0xffe08000, 0xce000000, FloatingForm::kEor3},
    {0xffe08000, 0xce200000, FloatingForm::kBcax},
    {0xffe0fc00, 0xce608c00, FloatingForm::kRax1},
    {0xffe00000, 0xce800000, FloatingForm::kXar},
    {0x9e000000, 0x0e000000, FloatingForm::kVector},
    {0xde000000, 0x5e000000, FloatingForm::kVector},
    {0xff000000, 0x1f000000, FloatingForm::kFused},
    {0xff3e7c00, 0x1e224000, FloatingForm::kConvert},
    {0xff3e7c00, 0x1e284000, FloatingForm::kRoundLimited},
    {0xff3c7c00, 0x1e244000, FloatingForm::kRound},
    {0xff20fc07, 0x1e202000, FloatingForm::kCompare},
    {0xff200c00, 0x1e200400, FloatingForm::kConditional},
    {0xff200c00, 0x1e200c00, FloatingForm::kSelect},
    {0xff3ffc00, 0x1e20c000, FloatingForm::kAbsolute},
    {0xff3ffc00, 0x1e214000, FloatingForm::kNegate},
    {0xff3ffc00, 0x1e21c000, FloatingForm::kSquareRoot},
    {0xff200c00, 0x1e200800, FloatingForm::kBinary},
    {0x7f200000, 0x1e000000, FloatingForm::kFixed},
    {0x7f20fc00, 0x1e200000, FloatingForm::kIntegerOrTransfer},
    {0xff3ffc00, 0x1e204000, FloatingForm::kMove},
    {0xff201fe0, 0x1e201000, FloatingForm::kImmediate},
};
constexpr unsigned FloatingIndex(unsigned w) {
  return ((w >> 26) & 16) | ((w >> 25) & 8) | ((w >> 22) & 4) | ((w >> 10) & 3);
}
using FloatingTable = EncodingTable<kFloatingMask, kFloatingBits, FloatingIndex,
                                    kFloatingPatterns>;
}  // namespace
native::Decoded DecodeFloatingGroup(std::uint32_t w, std::size_t pc,
                                    const Features& features) {
  if (const auto id = TransformTable::Classify(w); id != TransformId::kInvalid)
    return DecodeTransform(id, w, pc, features);
  const auto form = FloatingTable::Classify(w);
  if (form == FloatingForm::kVector) return DecodeVector(w, pc, features);
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  if (form == FloatingForm::kEor3 || form == FloatingForm::kBcax ||
      form == FloatingForm::kRax1 || form == FloatingForm::kXar) {
    if (!features.sha3) return native::Failure::Disabled(pc, "requires_sha3");
    Operation op{Op::kNop, 128, w & 31, (w >> 5) & 31, (w >> 16) & 31};
    op.left_view = op.data_view = RegisterView::kVectorFull;
    if (form == FloatingForm::kEor3 || form == FloatingForm::kBcax) {
      op.op = form == FloatingForm::kEor3 ? Op::kXorThree : Op::kXorAndNot;
      op.element_bits = 8;
      op.extra = (w >> 10) & 31;
    } else {
      const bool input = form == FloatingForm::kRax1;
      op.op = input ? Op::kXorRotatedRightOperand : Op::kRotateXorResult;
      op.element_bits = 64;
      // Normalize ROL by one to a right rotation within the same lane.
      op.distance = input ? 63 : (w >> 10) & 63;
    }
    return op;
  }
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  Operation op{Op::kNop, bits, d, n, m, a};
  // Scalar FP type 10 is reserved here. The upper-lane transfer below
  // has its own encoding class and uses those same bits differently.
  const unsigned type = (w >> 22) & 3;
  const unsigned scalar_bits = type == 3 ? 16 : type == 1 ? 64 : 32;
  if (type != 2 && form == FloatingForm::kFused) {
    if (type == 3 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    constexpr Op fused[] = {Op::kFloatMultiplyAdd, Op::kFloatMultiplySubtract,
                            Op::kFloatNegatedMultiplyAdd,
                            Op::kFloatNegatedMultiplySubtract};
    op.op = fused[((w >> 20) & 2) | ((w >> 15) & 1)];
    op.bits = scalar_bits;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  // FCVT with a half operand predates the optional FP16 arithmetic feature.
  if (type != 2 && form == FloatingForm::kConvert) {
    if ((w & 0xfffffc00) == 0x1e634000) {
      if (!features.bf16) return native::Failure::Disabled(pc, "requires_bf16");
      op.op = Op::kBFloatConvert;
      op.source_bits = 32;
      op.bits = 16;
      op.left_view = op.data_view = RegisterView::kVectorLow;
      return op;
    }
    const unsigned dest = (w >> 15) & 3;
    if (dest == 2 || dest == type) return fail("unknown_encoding");
    op.op = Op::kFloatConvert;
    op.source_bits = scalar_bits;
    op.bits = dest == 3 ? 16 : dest == 1 ? 64 : 32;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  if (type < 2 && form == FloatingForm::kRoundLimited) {
    if (!features.frintts) return native::Failure::Disabled(pc, "requires_frintts");
    SetLimitedRounding(op, w & (1u << 16), w & (1u << 15));
    op.bits = scalar_bits;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  if (type != 2 && form == FloatingForm::kRound) {
    const unsigned mode = (w >> 15) & 7;
    if (!SetIntegralRounding(op, mode)) return fail("unknown_encoding");
    if (type == 3 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    op.bits = scalar_bits;
    op.left_view = op.data_view = RegisterView::kVectorLow;
    return op;
  }
  const bool compare = form == FloatingForm::kCompare;
  const bool conditional = form == FloatingForm::kConditional;
  const bool select = form == FloatingForm::kSelect;
  const bool absolute = form == FloatingForm::kAbsolute;
  const bool negate = form == FloatingForm::kNegate;
  constexpr Op binary_ops[] = {
      Op::kFloatMultiply,  Op::kFloatDivide,    Op::kFloatAdd,
      Op::kFloatSubtract,  Op::kFloatMax,       Op::kFloatMin,
      Op::kFloatMaxNumber, Op::kFloatMinNumber, Op::kFloatNegatedMultiply};
  const unsigned opcode = (w >> 12) & 15;
  const bool square_root = form == FloatingForm::kSquareRoot;
  const bool binary =
      form == FloatingForm::kBinary && opcode < std::size(binary_ops);
  if (type != 2 && (compare || conditional || select || absolute || negate ||
                    square_root || binary)) {
    if (type == 3 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    op.bits = scalar_bits;
    op.left_view = RegisterView::kVectorLow;
    const bool guarded = (conditional || select) && !AlwaysHolds(opcode);
    if (compare || conditional) {
      op.op = guarded ? Op::kFloatConditionalCompare : Op::kFloatCompare;
      op.dst = kRegisters.zero;
      op.flags = true;
      op.signal_all_nans = (w & 16) != 0;
      op.immediate = compare && (w & 8);
      if (op.immediate && m) return fail("reserved_float_compare");
      if (guarded) {
        op.condition = opcode;
        op.fallback_flags = w & 15;
      }
    } else {
      op.data_view = RegisterView::kVectorLow;
      if (select && (!guarded || n == m)) {
        op.op = Op::kBitMove;
        op.right = 0;
        return op;
      }
      if (select) op.condition = opcode;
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
  const bool fixed = form == FloatingForm::kFixed;
  if (type != 2 && (fixed || form == FloatingForm::kIntegerOrTransfer)) {
    const unsigned kind = m & ~1u;
    // Mixed-width scalar conversions keep both operands in the vector
    // register file. Equal widths belong to a separate SIMD encoding.
    if (!fixed && (kind == 10 || kind == 18 || kind == 20 || kind == 22 ||
                   kind == 26 || kind == 28)) {
      if (bits == scalar_bits) return fail("unknown_encoding");
      if (!features.fprcvt) return native::Failure::Disabled(pc, "requires_fprcvt");
      using native::Rounding;
      const auto rounding = kind == 10   ? Rounding::kNearestEven
                            : kind == 18 ? Rounding::kPositive
                            : kind == 20 ? Rounding::kNegative
                            : kind == 22 ? Rounding::kZero
                            : kind == 26 ? Rounding::kNearestAway
                                         : Rounding::kCurrent;
      const bool from_integer = kind == 28;
      op.bits = from_integer ? scalar_bits : bits;
      op.left_view = op.data_view = RegisterView::kVectorLow;
      SetIntegerConversion(op, from_integer, m & 1,
                           from_integer ? bits : scalar_bits, 0, rounding);
      return op;
    }
    const bool from_integer = kind == 2;
    const bool to_integer =
        kind == 24 ||
        (!fixed && (kind == 0 || kind == 4 || kind == 8 || kind == 16));
    if (from_integer || to_integer) {
      const unsigned fractional = fixed ? 64 - ((w >> 10) & 63) : 0;
      if (fractional > bits) return fail("reserved_fixed_scale");
      if (type == 3 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
      op.bits = from_integer ? scalar_bits : bits;
      SetIntegerConversion(op, from_integer, m & 1,
                           from_integer ? bits : scalar_bits, fractional,
                           kind == 4
                               ? native::Rounding::kNearestAway
                               : static_cast<native::Rounding>(kind >> 3));
      if (from_integer)
        op.data_view = RegisterView::kVectorLow;
      else
        op.left_view = RegisterView::kVectorLow;
      return op;
    }
  }
  // FJCVTZS has one legal width pair, Wd and Dn. Reject neighboring
  // encodings independently of whether the extension is enabled.
  if ((w & 0xfffffc00u) == 0x1e7e0000u) {
    if (!features.javascript_conversion) return native::Failure::Disabled(pc, "requires_jscvt");
    op.op = Op::kFloatToInt32Modulo;
    op.source_bits = 64;
    op.left_view = RegisterView::kVectorLow;
    op.flags = true;
    return op;
  }
  // Bit transfers never route through host floating point. Keep the upper
  // lane distinct from a scalar destination, which clears the other bits.
  if (form == FloatingForm::kIntegerOrTransfer) {
    const auto transfer = w & 0xfffefc00u;
    const bool half_transfer = (transfer & 0x7fffffffu) == 0x1ee60000;
    if (half_transfer || transfer == 0x1e260000 || transfer == 0x9e660000 ||
        transfer == 0x9eae0000) {
      op.op = Op::kBitMove;
      if (half_transfer) {
        if (!features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
        op.bits = 16;
      }
      const auto view = transfer == 0x9eae0000 ? RegisterView::kVectorHigh
                                               : RegisterView::kVectorLow;
      ((w & (1u << 16)) ? op.data_view : op.left_view) = view;
      return op;
    }
  }
  if (type != 2 &&
      (form == FloatingForm::kMove || form == FloatingForm::kImmediate)) {
    if (type == 3 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    op.op = Op::kBitMove;
    op.bits = scalar_bits;
    op.data_view = RegisterView::kVectorLow;
    if (form == FloatingForm::kImmediate) {
      op.immediate = true;
      const unsigned imm = (w >> 13) & 255;
      op.value = ExpandFloatImmediate(imm, op.bits);
    } else
      op.left_view = RegisterView::kVectorLow;
    return op;
  }
  return fail("unknown_encoding");
}
}  // namespace abcd::arm64
