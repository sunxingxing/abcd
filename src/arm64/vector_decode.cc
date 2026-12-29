// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "vector_decode.h"

#include <bit>

#include "decode_internal.h"
#include "encoding_table.h"
namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::RegisterView;
// The parent floating table has already separated scalar FP and vector
// encodings. Split the scalar SIMD and packed forms explicitly so that an
// unallocated scalar word cannot fall through to packed arithmetic.
enum class VectorForm {
  kInvalid,
  kImmediate,
  kIndexedProduct,
  kRoundedProduct,
  kComplex,
  kByteProduct,
  kBFloatProduct,
  kHalfDot,
  kHalfMatrix,
  kBFloatDot,
  kBFloatMatrix,
  kTable,
  kPackedLookup,
  kCopy,
  kFloatMinMaxNumber,
  kFloatMinMax,
  kFloatPairAdd,
  kPackedHalf,
  kPacked,
  kExtract,
  kPermute,
  kMixedWidth,
  kPairSum,
  kIntegerMisc,
  kFloatZeroMask,
  kFloatSign,
  kFloatRoot,
  kFloatEstimate,
  kFloatExponent,
  kUnsignedEstimate,
  kFloatRound,
  kFloatInteger,
  kFloat8Dot,
  kFloat8Matrix,
  kFloat8Multiply,
  kFloat8Widen,
  kFloat8Narrow,
  kFloatConvert,
  kFloatLimitedRound,
  kFullWidthShift,
  kNarrow,
  kSaturatingNarrow,
  kAddAcross,
  kWidenAddAcross,
  kMaxAcross,
  kMinAcross
};
constexpr Encoding<VectorForm> kVectorPatterns[]{
    {0xbfa0fc00, 0x0e00fc00, VectorForm::kFloat8Dot},
    {0xff60fc00, 0x6e00ec00, VectorForm::kFloat8Matrix},
    {0xbfe0fc00, 0x0ec0fc00, VectorForm::kFloat8Multiply},
    {0xbfa0fc00, 0x0e00c400, VectorForm::kFloat8Multiply},
    {0xbf3ffc00, 0x2e217800, VectorForm::kFloat8Widen},
    {0xbfa0fc00, 0x0e00f400, VectorForm::kFloat8Narrow},
    {0xbf20f400, 0x2e008400, VectorForm::kRoundedProduct},
    {0xbf20e400, 0x2e00c400, VectorForm::kComplex},
    {0xbf20ec00, 0x2e00e400, VectorForm::kComplex},
    {0xff20f400, 0x7e008400, VectorForm::kRoundedProduct},
    {0xbfe0fc00, 0x2ec0fc00, VectorForm::kBFloatProduct},
    {0xff60fc00, 0x4e40ec00, VectorForm::kHalfMatrix},
    {0xbfe0fc00, 0x0e80fc00, VectorForm::kHalfDot},
    {0xbfe0fc00, 0x2e40fc00, VectorForm::kBFloatDot},
    {0xffe0fc00, 0x6e40ec00, VectorForm::kBFloatMatrix},
    {0x9fe0fc00, 0x0e809400, VectorForm::kByteProduct},
    {0xbfe0fc00, 0x0e809c00, VectorForm::kByteProduct},
    {0xdfe0fc00, 0x4e80a400, VectorForm::kByteProduct},
    {0xffe0fc00, 0x4e80ac00, VectorForm::kByteProduct},
    {0x9f000400, 0x0f000000, VectorForm::kIndexedProduct},
    {0xdf000400, 0x5f000000, VectorForm::kIndexedProduct},
    {0x9f800400, 0x0f000400, VectorForm::kImmediate},
    {0xdf800400, 0x5f000400, VectorForm::kImmediate},
    {0xdf200400, 0x5e200400, VectorForm::kPacked},
    {0xff200c00, 0x5e200000, VectorForm::kMixedWidth},
    {0xff3ffc00, 0x7e212800, VectorForm::kNarrow},
    {0xdf3ffc00, 0x5e214800, VectorForm::kSaturatingNarrow},
    {0xbfe08c00, 0x0e000000, VectorForm::kTable},
    {0xffe09c00, 0x4e801000, VectorForm::kPackedLookup},
    {0xffe08c00, 0x4ec00000, VectorForm::kPackedLookup},
    {0xffe0bc00, 0x4e402000, VectorForm::kPackedLookup},
    {0xffe09c00, 0x4e401000, VectorForm::kPackedLookup},
    {0x9fe08400, 0x0e000400, VectorForm::kCopy},
    {0xffe0fc00, 0x5e000400, VectorForm::kCopy},
    {0x9f3ffc00, 0x0e30c800, VectorForm::kFloatMinMaxNumber},
    {0xdf3ffc00, 0x5e30c800, VectorForm::kFloatMinMaxNumber},
    {0x9f3ffc00, 0x0e30f800, VectorForm::kFloatMinMax},
    {0xdf3ffc00, 0x5e30f800, VectorForm::kFloatMinMax},
    {0xdf3ffc00, 0x5e30d800, VectorForm::kFloatPairAdd},
    {0x8f60c400, 0x0e400400, VectorForm::kPackedHalf},
    {0x9f200400, 0x0e200400, VectorForm::kPacked},
    {0xbfe08400, 0x2e000000, VectorForm::kExtract},
    {0xbf208c00, 0x0e000800, VectorForm::kPermute},
    {0x9f200c00, 0x0e200000, VectorForm::kMixedWidth},
    {0xfffffc00, 0x5ef1b800, VectorForm::kPairSum},
    {0x9f3f8c00, 0x0e200800, VectorForm::kIntegerMisc},
    {0x9f3fcc00, 0x0e208800, VectorForm::kIntegerMisc},
    {0x9fbffc00, 0x0ea0f800, VectorForm::kFloatSign},
    {0x9ffffc00, 0x0ef8f800, VectorForm::kFloatSign},
    {0x8fbffc00, 0x0ea1d800, VectorForm::kFloatEstimate},
    {0x8ffffc00, 0x0ef9d800, VectorForm::kFloatEstimate},
    {0xffbffc00, 0x5ea1f800, VectorForm::kFloatExponent},
    {0xfffffc00, 0x5ef9f800, VectorForm::kFloatExponent},
    {0x9ffffc00, 0x0ea1c800, VectorForm::kUnsignedEstimate},
    {0xbfbffc00, 0x2ea1f800, VectorForm::kFloatRoot},
    {0xbffffc00, 0x2ef9f800, VectorForm::kFloatRoot},
    {0xbf3fec00, 0x0e216800, VectorForm::kFloatConvert},
    {0xbffffc00, 0x2e616800, VectorForm::kFloatConvert},
    {0xfffffc00, 0x7e616800, VectorForm::kFloatConvert},
    {0x9f3fec00, 0x0e21a800, VectorForm::kFloatInteger},
    {0x9fbfec00, 0x0e21c800, VectorForm::kFloatInteger},
    {0x9f7fec00, 0x0e79a800, VectorForm::kFloatInteger},
    {0x9fffec00, 0x0e79c800, VectorForm::kFloatInteger},
    {0xdf3fec00, 0x5e21a800, VectorForm::kFloatInteger},
    {0xdfbfec00, 0x5e21c800, VectorForm::kFloatInteger},
    {0xdf7fec00, 0x5e79a800, VectorForm::kFloatInteger},
    {0xdfffec00, 0x5e79c800, VectorForm::kFloatInteger},
    {0x9f3fec00, 0x0e218800, VectorForm::kFloatRound},
    {0x9f7fec00, 0x0e798800, VectorForm::kFloatRound},
    {0x9fbfec00, 0x0e21e800, VectorForm::kFloatLimitedRound},
    {0xdf3f8c00, 0x5e200800, VectorForm::kIntegerMisc},
    {0xdf3fcc00, 0x5e208800, VectorForm::kIntegerMisc},
    {0x8fbfec00, 0x0ea0c800, VectorForm::kFloatZeroMask},
    {0xaffffc00, 0x0ef8e800, VectorForm::kFloatZeroMask},
    {0x8fffec00, 0x0ef8c800, VectorForm::kFloatZeroMask},
    {0xafbffc00, 0x0ea0e800, VectorForm::kFloatZeroMask},
    {0xbf3ffc00, 0x2e213800, VectorForm::kFullWidthShift},
    {0x9f3ffc00, 0x0e212800, VectorForm::kNarrow},
    {0x9f3ffc00, 0x0e214800, VectorForm::kSaturatingNarrow},
    {0x9f3ffc00, 0x0e31b800, VectorForm::kAddAcross},
    {0x9f3ffc00, 0x0e303800, VectorForm::kWidenAddAcross},
    {0x9f3ffc00, 0x0e30a800, VectorForm::kMaxAcross},
    {0x9f3ffc00, 0x0e31a800, VectorForm::kMinAcross},
};
constexpr unsigned VectorIndex(unsigned w) {
  return ((w >> 24) & 16) | ((w >> 21) & 8) | ((w >> 19) & 4) | ((w >> 10) & 3);
}
using VectorTable =
    EncodingTable<0x8e000000, 0x0e000000, VectorIndex, kVectorPatterns>;

native::Decoded WidenFloatProduct(Operation op, bool subtract, bool upper,
                                  std::size_t pc, const Features& features) {
  if (!features.widening_float_multiply)
    return native::Failure::Disabled(pc, "requires_fp16fml");
  op.op = subtract ? Op::kFloatMultiplySubtract : Op::kFloatMultiplyAdd;
  op.extra = op.dst;
  op.element_bits = 32;
  op.input_element_bits = 16;
  op.lane_pattern = native::LanePattern::kWiden;
  op.upper_half = upper;
  return op;
}

native::Decoded BFloatProduct(unsigned word, std::size_t pc, const Features& features,
                              bool indexed) {
  if (!features.bf16) return native::Failure::Disabled(pc, "requires_bf16");
  Operation op{Op::kBFloatMultiplyAdd, 128, word & 31, (word >> 5) & 31,
               (word >> 16) & (indexed ? 15u : 31u)};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.extra = op.dst;
  op.element_bits = 32;
  op.input_element_bits = 16;
  op.lane_pattern = native::LanePattern::kWidenInterleaved;
  op.upper_half = word & (1u << 30);
  if (indexed) {
    // H:L:M form the index. M no longer selects the high register bank.
    op.indexed_right = true;
    op.source_lane = ((word >> 9) & 4) | ((word >> 20) & 3);
  }
  return op;
}

// Advanced SIMD three-register, same-width operations. Normalize
// destructive operands here, before either ABI checking or rendering.
native::Decoded PackedOperation(unsigned word, std::size_t pc, bool half,
                                const Features& features) {
  const unsigned width = (word & (1u << 30)) ? 128 : 64;
  const unsigned size = (word >> 22) & 3;
  const bool alternate = word & (1u << 29);
  const unsigned dest = word & 31, left = (word >> 5) & 31,
                 right = (word >> 16) & 31;
  Operation op{Op::kNop, width, dest, left, right};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = 8u << size;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  const unsigned code = ((word >> 11) & 31) + (half ? 24 : 0);
  const bool scalar = word & (1u << 28);
  if (code >= 24) {
    // Half precision uses a different prefix but the same three low
    // opcode bits. For S/D the low size bit selects the precision.
    const bool subtract = size & 2;
    if (!scalar && !half && !(size & 1) && code == (alternate ? 25u : 29u))
      return WidenFloatProduct(op, subtract, alternate, pc, features);
    op.element_bits = half ? 16 : (size & 1) ? 64 : 32;
    if (op.element_bits == 64 && width == 64) return unknown;
    if (scalar) op.bits = op.element_bits;
    if (!scalar && alternate && code == 31 && subtract) {
      if (!features.fp8) return native::Failure::Disabled(pc, "requires_fp8");
      op.op = Op::kFloatScale;
      return op;
    }
    if (!scalar && code == 27 && subtract) {
      // The half form belongs to FAMINMAX itself, independently of FP16.
      if (!features.faminmax) return native::Failure::Disabled(pc, "requires_faminmax");
      op.op = alternate ? Op::kFloatAbsoluteMin : Op::kFloatAbsoluteMax;
      return op;
    }
    if (code == 28 || code == 29) {
      const bool strict = subtract;
      if (!alternate && (strict || code == 29)) return unknown;
      if (!alternate)
        op.op = Op::kFloatEqualMask;
      else if (code == 29)
        op.op = strict ? Op::kFloatMagnitudeGreaterMask
                       : Op::kFloatMagnitudeGreaterEqualMask;
      else
        op.op = strict ? Op::kFloatGreaterMask : Op::kFloatGreaterEqualMask;
    } else if (alternate && code == 26 && subtract) {
      op.op = Op::kFloatAbsoluteDifference;
    } else if (!alternate && code == 27 && !subtract) {
      op.op = Op::kFloatMultiplyExtended;
    } else if (!alternate && code == 31) {
      op.op = subtract ? Op::kFloatReciprocalSquareRootStep
                       : Op::kFloatReciprocalStep;
    } else if (scalar) {
      // Other three-same floating forms are packed only.
      return unknown;
    } else if (alternate &&
               (code == 24 || code == 30 || (code == 26 && !subtract))) {
      op.lane_pattern = native::LanePattern::kPairs;
      if (code == 26)
        op.op = Op::kFloatAdd;
      else if (code == 24)
        op.op = subtract ? Op::kFloatMinNumber : Op::kFloatMaxNumber;
      else
        op.op = subtract ? Op::kFloatMin : Op::kFloatMax;
    } else if (alternate) {
      if (subtract || (code != 27 && code != 31)) return unknown;
      op.op = code == 27 ? Op::kFloatMultiply : Op::kFloatDivide;
    } else {
      switch (code) {
        case 24:
          op.op = subtract ? Op::kFloatMinNumber : Op::kFloatMaxNumber;
          break;
        case 25:
          op.op = subtract ? Op::kFloatMultiplySubtract : Op::kFloatMultiplyAdd;
          op.extra = dest;
          break;
        case 26:
          op.op = subtract ? Op::kFloatSubtract : Op::kFloatAdd;
          break;
        case 30:
          op.op = subtract ? Op::kFloatMin : Op::kFloatMax;
          break;
        default:
          return unknown;
      }
    }
    if (half && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    return op;
  }
  if (scalar) {
    // Saturation is available at all widths. Ordinary arithmetic, shifts
    // and masks in this scalar encoding require doubleword operands.
    const bool saturating = code == 1 || code == 5 || code == 9 || code == 11;
    const bool doubleword =
        size == 3 && (code == 6 || code == 7 || code == 8 || code == 10 ||
                      code == 16 || code == 17);
    if (!saturating && !doubleword && code != 22) return unknown;
    op.bits = op.element_bits;
  }
  if (code == 3) {
    op.element_bits = 8;
    constexpr Op logic[] = {Op::kAnd,       Op::kAndNot,   Op::kOr,
                            Op::kOrNot,     Op::kXor,      Op::kBitSelect,
                            Op::kBitSelect, Op::kBitSelect};
    op.op = logic[alternate * 4 + size];
    if (op.op == Op::kBitSelect) {
      op.extra = size == 1 ? dest : right;
      if (size == 2) op.right = dest;
      if (size == 3) {
        op.left = dest;
        op.right = left;
      }
    }
    return op;
  }
  if (size == 3 && width == 64) return unknown;
  switch (code) {
    case 0:
    case 2:
    case 4:
      if (size == 3) return unknown;
      op.op = code == 4   ? Op::kHalvingSubtract
              : code == 2 ? Op::kRoundedHalvingAdd
                          : Op::kHalvingAdd;
      op.unsigned_integer = alternate;
      break;
    case 14:
    case 15:
      if (size == 3) return unknown;
      op.op = code == 14 ? Op::kAbsoluteDifference
                         : Op::kAccumulateAbsoluteDifference;
      if (code == 15) op.extra = dest;
      op.unsigned_integer = alternate;
      break;
    case 1:
    case 5:
      op.op = code == 1 ? Op::kSaturatingAdd : Op::kSaturatingSubtract;
      op.unsigned_integer = alternate;
      break;
    case 9:
    case 11:
      op.op = Op::kSaturatingShift;
      op.round_shift = code == 11;
      op.unsigned_integer = alternate;
      break;
    case 8:
    case 10:
      op.op = Op::kShiftLanes;
      op.round_shift = code == 10;
      op.unsigned_integer = alternate;
      break;
    case 22:
      if (size != 1 && size != 2) return unknown;
      op.op = Op::kSaturatingDoubleMultiplyHigh;
      op.round_shift = alternate;
      break;
    case 23:
      if (alternate) return unknown;
      op.lane_pattern = native::LanePattern::kPairs;
      op.op = Op::kAdd;
      break;
    case 20:
    case 21:
      if (size == 3) return unknown;
      op.lane_pattern = native::LanePattern::kPairs;
      op.op = code == 20 ? (alternate ? Op::kMaxUnsigned : Op::kMaxSigned)
                         : (alternate ? Op::kMinUnsigned : Op::kMinSigned);
      break;
    case 6:
      op.op = alternate ? Op::kGreaterUnsignedMask : Op::kGreaterSignedMask;
      break;
    case 7:
      op.op = alternate ? Op::kGreaterEqualUnsignedMask
                        : Op::kGreaterEqualSignedMask;
      break;
    case 12:
    case 13:
      if (size == 3) return unknown;
      op.op = code == 12 ? (alternate ? Op::kMaxUnsigned : Op::kMaxSigned)
                         : (alternate ? Op::kMinUnsigned : Op::kMinSigned);
      break;
    case 16:
      op.op = alternate ? Op::kSub : Op::kAdd;
      break;
    case 17:
      op.op = alternate ? Op::kEqualMask : Op::kTestMask;
      break;
    case 18:
      if (size == 3) return unknown;
      op.op = alternate ? Op::kMultiplySub : Op::kMultiplyAdd;
      op.extra = dest;
      break;
    case 19:
      if (size == 3 || (alternate && size != 0)) return unknown;
      op.op = alternate ? Op::kPolynomialMultiply : Op::kMultiply;
      break;
    default:
      return unknown;
  }
  return op;
}

void SetNarrow(Operation& op, bool scalar, bool upper, bool u, bool same_sign) {
  // The upper form updates only bits 127:64. Keep that distinction
  // visible to the ABI pass even when the input aliases the destination.
  op.data_view =
      !scalar && upper ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
  op.bits = scalar ? op.element_bits : 64;
  op.input_element_bits = 2 * op.element_bits;
  op.right = 0;
  op.op = !same_sign ? (u ? Op::kNarrowSignedToUnsigned : Op::kNarrow)
                     : (u ? Op::kNarrowUnsigned : Op::kNarrowSigned);
}

// Two-register integer forms share fields, but the scalar subset has
// distinct size constraints. Never evaluate inactive lanes for saturation.
native::Decoded IntegerMisc(unsigned word, std::size_t pc) {
  const bool scalar = word & (1u << 28), u = word & (1u << 29);
  const unsigned size = (word >> 22) & 3, code = (word >> 12) & 15;
  const unsigned element = 8u << size;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  Operation op{Op::kNop, scalar ? element : (word & (1u << 30) ? 128u : 64u),
               word & 31, (word >> 5) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = element;
  if (scalar && code != 3 && code != 7 && (code < 8 || size != 3))
    return unknown;
  if (!scalar && size == 3 && op.bits == 64) return unknown;
  switch (code) {
    case 0:
    case 1:
      if (code && u) return unknown;
      op.op = Op::kReverseGroups;
      op.distance = code ? 16 : u ? 32 : 64;
      if (element >= op.distance) return unknown;
      break;
    case 2:
    case 6:
      if (size == 3) return unknown;
      op.lane_pattern = native::LanePattern::kWidenPairs;
      op.unsigned_integer = u;
      op.input_element_bits = element;
      op.element_bits *= 2;
      op.op = code == 6 ? Op::kAccumulateSum : Op::kAdd;
      if (code == 6) op.extra = op.dst;
      break;
    case 3:
      op.op = Op::kMixedSaturatingAdd;
      op.unsigned_integer = u;
      op.right = op.left;
      op.left = op.dst;
      break;
    case 4:
      if (size == 3) return unknown;
      op.op = u ? Op::kClz : Op::kCountLeadingSign;
      break;
    case 5:
      if (size > unsigned(u)) return unknown;
      op.element_bits = 8;
      op.op = !u ? Op::kPopcount : size ? Op::kRbit : Op::kComplement;
      break;
    case 7:
      op.op = u ? Op::kSaturatingNegate : Op::kSaturatingAbs;
      break;
    case 8:
    case 9:
    case 10:
      if (code == 10 && u) return unknown;
      op.immediate = true;
      if (code == 8)
        op.op = u ? Op::kGreaterEqualSignedMask : Op::kGreaterSignedMask;
      else if (code == 9)
        op.op = u ? Op::kLessEqualSignedMask : Op::kEqualMask;
      else
        op.op = Op::kLessSignedMask;
      break;
    case 11:
      op.op = u ? Op::kNegate : Op::kAbs;
      break;
    default:
      return unknown;
  }
  return op;
}

// Decode cross-lane operations separately from same-width arithmetic.
void SetWidening(Operation& op, bool scalar, bool upper, bool unsigned_input) {
  op.lane_pattern = native::LanePattern::kWiden;
  op.input_element_bits = op.element_bits;
  op.element_bits *= 2;
  op.bits = scalar ? op.element_bits : 128;
  op.upper_half = !scalar && upper;
  op.unsigned_integer = unsigned_input;
}

// SHLL shifts a full input width, so sign-extension and zero-extension
// have identical low 2*element bits. Use the unsigned widening operation.
Operation WidenShift(Operation op, unsigned element, bool upper,
                     bool unsigned_input, unsigned distance) {
  op.op = Op::kLsl;
  op.element_bits = element;
  SetWidening(op, false, upper, unsigned_input);
  op.distance = distance;
  return op;
}

// Both integer and BF16 products use a 32-bit accumulator and H:L
// selects one complete 32-bit group. M remains part of the register.
Operation GroupProduct(unsigned word, Op kind, unsigned input, bool indexed) {
  Operation op{kind, word & (1u << 30) ? 128u : 64u, word & 31,
               (word >> 5) & 31, (word >> 16) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = 32;
  op.input_element_bits = input;
  op.extra = op.dst;
  op.indexed_right = indexed;
  if (indexed) op.source_lane = ((word >> 10) & 2) | ((word >> 21) & 1);
  return op;
}

// Indexed products select a four-byte group, never an individual byte.
// SUDOT keeps the operand order because only the right input is indexed.
native::Decoded ByteProduct(unsigned word, std::size_t pc, const Features& features,
                            bool indexed) {
  const bool u = word & (1u << 29);
  const bool matrix = !indexed && (word & (1u << 13));
  const bool mixed = word & (1u << (indexed ? 12 : 11));
  const unsigned size = (word >> 22) & 3;
  if (indexed && ((word & (1u << 28)) || (mixed && u) ||
                  (size != 2 && !(mixed && size == 0))))
    return native::Failure{pc, "unknown_encoding"};
  if (matrix || mixed) {
    if (!features.integer_matrix) return native::Failure::Disabled(pc, "requires_i8mm");
  } else if (!features.dot_product) {
    return native::Failure::Disabled(pc, "requires_dotprod");
  }
  auto op = GroupProduct(word, matrix ? Op::kMatrixProduct : Op::kDotProduct,
                         8, indexed);
  op.unsigned_integer = mixed ? size == 2 : u;
  op.unsigned_right = mixed ? size == 0 : u;
  return op;
}

native::Decoded RoundedProduct(Operation op, bool subtract, std::size_t pc,
                               const Features& features) {
  if (op.element_bits != 16 && op.element_bits != 32)
    return native::Failure{pc, "unknown_encoding"};
  if (!features.rounding_double_multiply)
    return native::Failure::Disabled(pc, "requires_rdm");
  op.op = subtract ? Op::kRoundedDoubleMultiplySubHigh
                   : Op::kRoundedDoubleMultiplyAddHigh;
  op.extra = op.dst;
  return op;
}

native::Decoded ComplexOperation(unsigned word, std::size_t pc,
                                 const Features& features, bool indexed) {
  const unsigned size = (word >> 22) & 3;
  const bool q = word & (1u << 30);
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  if (!size || (size == 3 && (!q || indexed))) return unknown;
  const bool add = !indexed && (word & (1u << 13));
  Operation op{add ? Op::kComplexAdd : Op::kComplexMultiplyAdd, q ? 128u : 64u,
               word & 31, (word >> 5) & 31, (word >> 16) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = 8u << size;
  if (!add) op.extra = op.dst;
  if (indexed) {
    // H:L indexes a half-precision pair. Single uses H and reserves L.
    const unsigned h = (word >> 11) & 1, l = (word >> 21) & 1;
    if (size == 2 && (l || !q)) return unknown;
    op.indexed_right = true;
    op.source_lane = size == 1 ? 2 * h + l : h;
    if (op.source_lane >= op.bits / (2 * op.element_bits)) return unknown;
    op.quarter_turns = (word >> 13) & 3;
  } else {
    op.quarter_turns = add ? 1 + 2 * ((word >> 12) & 1) : (word >> 11) & 3;
  }
  if (!features.complex_arithmetic) return native::Failure::Disabled(pc, "requires_fcma");
  if (size == 1 && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
  return op;
}

native::Decoded Float8Product(unsigned word, std::size_t pc, const Features& features,
                              VectorForm form, bool indexed) {
  const unsigned q = (word >> 30) & 1, size = (word >> 22) & 3;
  Operation op{Op::kFloat8MultiplyAdd, 128, word & 31, (word >> 5) & 31,
               (word >> 16) & 31};
  op.extra = op.dst;
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.input_element_bits = 8;
  op.indexed_right = indexed;
  if (form == VectorForm::kFloat8Matrix) {
    if (size == 0 && !features.f8f16mm) return native::Failure::Disabled(pc, "requires_f8f16mm");
    if (size == 2 && !features.f8f32mm) return native::Failure::Disabled(pc, "requires_f8f32mm");
    op.op = Op::kFloat8MatrixProduct;
    op.element_bits = size == 0 ? 16 : 32;
  } else if (form == VectorForm::kFloat8Dot) {
    if (size == 1 && !features.fp8dot2) return native::Failure::Disabled(pc, "requires_fp8dot2");
    if (size == 0 && !features.fp8dot4) return native::Failure::Disabled(pc, "requires_fp8dot4");
    op.op = Op::kFloat8DotProduct;
    op.bits = 64u << q;
    op.element_bits = size == 1 ? 16 : 32;
  } else {
    if (!features.fp8fma) return native::Failure::Disabled(pc, "requires_fp8fma");
    op.element_bits = size == 3 ? 16 : 32;
    op.product_byte = size == 3 ? q : 2 * q + size;
  }
  if (indexed) {
    // H:L:M:Rm[3] selects a byte. For larger groups the low index
    // bits belong to the register number instead.
    const unsigned lane_bits = form == VectorForm::kFloat8Multiply ? 4 : size + 2;
    const unsigned index = ((word >> 8) & 8) | ((word >> 19) & 7);
    op.source_lane = index >> (4 - lane_bits);
    op.right &= (1u << (7 - lane_bits)) - 1;
  }
  return op;
}

native::Decoded IndexedProduct(unsigned word, std::size_t pc,
                               const Features& features) {
  const bool scalar = word & (1u << 28), q = word & (1u << 30);
  const bool u = word & (1u << 29);
  const unsigned size = (word >> 22) & 3, code = (word >> 12) & 15;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  if ((word & 0xbf80f400) == 0x0f000000)
    return Float8Product(word, pc, features, VectorForm::kFloat8Dot, true);
  if ((word & 0xbfc0f400) == 0x0fc00000 || (word & 0xbf80f400) == 0x2f008000)
    return Float8Product(word, pc, features, VectorForm::kFloat8Multiply, true);
  if ((word & 0xbfc0f400) == 0x0f409000) {
    if (!features.f16f32dot) return native::Failure::Disabled(pc, "requires_f16f32dot");
    return GroupProduct(word, Op::kHalfDotProduct, 16, true);
  }
  if ((word & 0xbfc0f400) == 0x0f40f000) {
    if (!features.bf16) return native::Failure::Disabled(pc, "requires_bf16");
    return GroupProduct(word, Op::kBFloatDotProduct, 16, true);
  }
  if ((word & 0xbfc0f400) == 0x0fc0f000)
    return BFloatProduct(word, pc, features, true);
  if (code == 14 || (code == 15 && !u))
    return ByteProduct(word, pc, features, true);
  if (u && !scalar && code < 8 && (code & 1))
    return ComplexOperation(word, pc, features, true);
  const bool floating = code == 1 || code == 5 || code == 9;
  if (floating) {
    if ((u && code != 9) || size == 1 ||
        (size == 3 && (!q || (word & (1u << 21)))))
      return unknown;
    if (size == 0 && !features.fp16)
      return native::Failure::Disabled(pc, "requires_fp16");
  } else if (size != 1 && size != 2) {
    return unknown;
  }

  const bool widening_float =
      !scalar && size == 2 && (code & ~4u) == (u ? 8u : 0u);
  const unsigned element = size == 0 || widening_float ? 16 : 8u << size;
  Operation op{Op::kNop, scalar ? element : (q ? 128u : 64u), word & 31,
               (word >> 5) & 31, (word >> 16) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = element;
  op.indexed_right = true;
  // H:L:M forms the halfword index. M instead extends the register
  // for words and doublewords. Only H indexes doublewords.
  const unsigned h = (word >> 11) & 1, l = (word >> 21) & 1;
  if (element == 16) {
    op.source_lane = (h << 2) | (l << 1) | (op.right >> 4);
    op.right &= 15;
  } else {
    op.source_lane = element == 32 ? (h << 1) | l : h;
  }
  if (widening_float)
    return WidenFloatProduct(op, code & 4, u, pc, features);
  if (u && (code == 13 || code == 15))
    return RoundedProduct(op, code == 15, pc, features);
  switch (code) {
    case 1:
    case 5:
    case 9:
      op.op = u           ? Op::kFloatMultiplyExtended
              : code == 9 ? Op::kFloatMultiply
              : code == 1 ? Op::kFloatMultiplyAdd
                          : Op::kFloatMultiplySubtract;
      if (code != 9) op.extra = op.dst;
      break;
    case 0:
    case 4:
    case 8:
      if (scalar || u != (code != 8)) return unknown;
      op.op = code == 8   ? Op::kMultiply
              : code == 0 ? Op::kMultiplyAdd
                          : Op::kMultiplySub;
      if (code != 8) op.extra = op.dst;
      break;
    case 2:
    case 6:
    case 10:
      if (scalar) return unknown;
      SetWidening(op, false, q, u);
      op.op = code == 10  ? Op::kMultiply
              : code == 2 ? Op::kMultiplyAdd
                          : Op::kMultiplySub;
      if (code != 10) op.extra = op.dst;
      break;
    case 3:
    case 7:
    case 11:
      if (u) return unknown;
      SetWidening(op, scalar, q, false);
      op.op = code == 11  ? Op::kSaturatingDoubleMultiply
              : code == 3 ? Op::kSaturatingDoubleMultiplyAdd
                          : Op::kSaturatingDoubleMultiplySub;
      if (code != 11) op.extra = op.dst;
      break;
    case 12:
    case 13:
      if (u) return unknown;
      op.op = Op::kSaturatingDoubleMultiplyHigh;
      op.round_shift = code == 13;
      break;
    default:
      return unknown;
  }
  return op;
}

// Q selects a source half, destination half or vector width by form.
native::Decoded CrossLane(unsigned word, std::size_t pc, VectorForm form,
                          const Features& features) {
  const bool scalar = word & (1u << 28);
  const bool q = word & (1u << 30);
  const bool u = word & (1u << 29);
  const unsigned size = (word >> 22) & 3;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  Operation op{Op::kNop, q ? 128u : 64u, word & 31, (word >> 5) & 31,
               (word >> 16) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = 8u << size;
  if (form == VectorForm::kExtract) {
    op.op = Op::kExtractBytes;
    op.distance = (word >> 11) & 15;
    if (op.distance >= op.bits / 8) return unknown;
    return op;
  }
  if (form == VectorForm::kPermute) {
    if (size == 3 && !q) return unknown;
    op.upper_half = word & (1u << 14);
    switch ((word >> 12) & 3) {
      case 1:
        op.op = Op::kUnzip;
        break;
      case 2:
        op.op = Op::kTranspose;
        break;
      case 3:
        op.op = Op::kZip;
        break;
      default:
        return unknown;
    }
    return op;
  }
  if (form == VectorForm::kPairSum) {
    op.op = Op::kAdd;
    op.right = 0;
    op.lane_pattern = native::LanePattern::kReduction;
    return op;
  }
  if (form == VectorForm::kMixedWidth && ((word >> 12) & 15) == 14) {
    if (scalar || u || (size != 0 && size != 3)) return unknown;
    if (size == 3 && !features.polynomial_multiply_64)
      return native::Failure::Disabled(pc, "requires_pmull");
    op.op = Op::kPolynomialMultiply;
    SetWidening(op, false, q, true);
    return op;
  }
  if (size == 3) return unknown;
  if (form == VectorForm::kMixedWidth) {
    const unsigned code = (word >> 12) & 15;
    if (code == 9 || code == 11 || code == 13) {
      if (u || size == 0) return unknown;
      op.op = code == 9    ? Op::kSaturatingDoubleMultiplyAdd
              : code == 11 ? Op::kSaturatingDoubleMultiplySub
                           : Op::kSaturatingDoubleMultiply;
      SetWidening(op, scalar, q, false);
      if (code != 13) op.extra = op.dst;
      return op;
    }
    if (scalar) return unknown;
    if (code == 4 || code == 6) {
      op.op = code == 4 ? Op::kAdd : Op::kSub;
      op.lane_pattern = native::LanePattern::kNarrowHigh;
      op.input_element_bits = 2 * op.element_bits;
      op.round_shift = u;
      op.bits = 64;
      op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
      return op;
    }
    SetWidening(op, false, q, u);
    switch (code) {
      case 1:
      case 3:
        op.lane_pattern = native::LanePattern::kWidenRight;
        op.op = code == 1 ? Op::kAdd : Op::kSub;
        break;
      case 0:
        op.op = Op::kAdd;
        break;
      case 2:
        op.op = Op::kSub;
        break;
      case 5:
        op.op = Op::kAccumulateAbsoluteDifference;
        op.extra = op.dst;
        break;
      case 7:
        op.op = Op::kAbsoluteDifference;
        break;
      case 8:
        op.op = Op::kMultiplyAdd;
        op.extra = op.dst;
        break;
      case 10:
        op.op = Op::kMultiplySub;
        op.extra = op.dst;
        break;
      case 12:
        op.op = Op::kMultiply;
        break;
      default:
        return unknown;
    }
    return op;
  }
  if (form == VectorForm::kNarrow || form == VectorForm::kSaturatingNarrow) {
    SetNarrow(op, scalar, q, u, form == VectorForm::kSaturatingNarrow);
    return op;
  }
  if (!q && size == 2) return unknown;
  op.lane_pattern = native::LanePattern::kReduction;
  op.right = 0;
  switch (form) {
    case VectorForm::kAddAcross:
      if (u) return unknown;
      op.op = Op::kAdd;
      break;
    case VectorForm::kWidenAddAcross:
      op.op = Op::kAdd;
      op.unsigned_integer = u;
      op.input_element_bits = op.element_bits;
      op.element_bits *= 2;
      break;
    case VectorForm::kMaxAcross:
      op.op = u ? Op::kMaxUnsigned : Op::kMaxSigned;
      break;
    case VectorForm::kMinAcross:
      op.op = u ? Op::kMinUnsigned : Op::kMinSigned;
      break;
    default:
      return unknown;
  }
  return op;
}

}  // namespace
// Expand the modified immediate once. Keep only the destination element
// and its width, independent of the original encoding.
static native::Decoded ModifiedImmediate(Operation op, unsigned word,
                                         std::size_t pc, const Features& features) {
  const bool invert = word & (1u << 29), half = word & (1u << 11);
  const unsigned mode = (word >> 12) & 15;
  const unsigned imm = ((word >> 11) & 0xe0) | ((word >> 5) & 31);
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  op.op = Op::kBroadcast;
  op.left = 0;
  op.immediate = true;
  if (half && (mode != 15 || invert)) return unknown;
  if (mode == 15) {
    if (invert && op.bits == 64) return unknown;
    if (half && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    op.element_bits = half ? 16 : invert ? 64 : 32;
    op.value = ExpandFloatImmediate(imm, op.element_bits);
  } else if (mode == 14) {
    op.element_bits = invert ? 64 : 8;
    if (invert) {
      for (unsigned i = 0; i < 8; ++i)
        if (imm & (1u << i)) op.value |= std::uint64_t{255} << (8 * i);
    } else
      op.value = imm;
  } else {
    op.element_bits = mode >= 8 && mode < 12 ? 16 : 32;
    const unsigned shift = mode >= 12 ? 8 * (mode - 11) : 8 * ((mode >> 1) & 3);
    op.value = std::uint64_t{imm} << shift;
    if (mode >= 12) op.value |= (1u << shift) - 1;
    if (mode < 12 && (mode & 1)) {
      op.op = invert ? Op::kAndNot : Op::kOr;
      op.left = op.dst;
    } else if (invert)
      op.value ^= (std::uint64_t{1} << op.element_bits) - 1;
  }
  return op;
}

native::Decoded DecodeStructure(std::uint32_t w, std::size_t pc,
                                const Features& features) {
  using native::StructureLayout;
  const bool single = w & (1u << 24), post = w & (1u << 23),
             load = w & (1u << 22);
  const bool q = w & (1u << 30), extra = w & (1u << 21);
  const unsigned index = (w >> 16) & 31, size = (w >> 10) & 3;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  // LDAP1/STL1 use the otherwise reserved o2 bit of the D lane form.
  const bool ordered = (w & 0xbfbffc00u) == 0x0d018400u;
  if (!post && index && !ordered) return unknown;
  if (ordered && !features.rcpc3) return native::Failure::Disabled(pc, "requires_rcpc3");
  Operation op{load ? Op::kLoad : Op::kStore, q ? 128u : 64u, w & 31,
               (w >> 5) & 31};
  auto& access = op.memory;
  op.data_view = RegisterView::kVectorFull;
  access.stack = op.left == 31;
  access.bits = 8u << size;
  if (ordered)
    access.order = load ? native::MemoryOrder::kAcquireRcpc
                        : native::MemoryOrder::kRelease;
  if (!single) {
    if (extra) return unknown;
    const unsigned code = (w >> 12) & 15;
    switch (code) {
      case 7:
        op.register_count = 1;
        break;
      case 10:
      case 8:
        op.register_count = 2;
        break;
      case 6:
      case 4:
        op.register_count = 3;
        break;
      case 2:
      case 0:
        op.register_count = 4;
        break;
      default:
        return unknown;
    }
    const bool interleaved = code == 0 || code == 4 || code == 8;
    if (interleaved && !q && size == 3) return unknown;
    access.layout = interleaved ? StructureLayout::kInterleaved
                                : StructureLayout::kContiguous;
  } else {
    const unsigned scale = (w >> 14) & 3;
    op.register_count = 1 + unsigned(extra) + ((w >> 12) & 2);
    const bool s = w & (1u << 12);
    if (scale == 3) {
      if (!load || s) return unknown;
      access.layout = StructureLayout::kReplicate;
    } else {
      if ((scale == 1 && (size & 1)) ||
          (scale == 2 && (size > 1 || (size == 1 && s))))
        return unknown;
      access.layout = StructureLayout::kLane;
      const unsigned log_bytes = scale == 2 ? 2 + size : scale;
      access.bits = 8u << log_bytes;
      const unsigned lane = ((q ? 8 : 0) + (s ? 4 : 0) + size) >> log_bytes;
      if (load)
        op.destination_lane = lane;
      else
        op.source_lane = lane;
      op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
      op.bits = 128;
    }
  }
  if (post) {
    access.mode = native::AddressMode::kPostIndex;
    if (index == 31)
      op.displacement = op.TransferBytes();
    else {
      access.register_post_index = true;
      op.right = index;
      op.right_extension.width = 64;
    }
  }
  return op;
}

native::Decoded DecodeVector(std::uint32_t w, std::size_t pc,
                             const Features& features) {
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  const bool q = w & (1u << 30), u = w & (1u << 29);
  const bool scalar = w & (1u << 28);
  const unsigned width = q ? 128 : 64;
  Operation op{Op::kNop, width, w & 31, (w >> 5) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  const auto form = VectorTable::Classify(w);
  if (form == VectorForm::kFloat8Matrix || form == VectorForm::kFloat8Dot ||
      form == VectorForm::kFloat8Multiply)
    return Float8Product(w, pc, features, form, false);
  if (form == VectorForm::kFloat8Widen) {
    if (!features.fp8) return native::Failure::Disabled(pc, "requires_fp8");
    op.op = w & (1u << 23) ? Op::kFloat8ToBFloat : Op::kFloat8ToHalf;
    op.bits = 128;
    op.element_bits = 16;
    op.input_element_bits = 8;
    op.upper_half = q;
    op.second_float8_format = w & (1u << 22);
    return op;
  }
  if (form == VectorForm::kFloat8Narrow) {
    if (!features.fp8) return native::Failure::Disabled(pc, "requires_fp8");
    op.op = Op::kFloatToFloat8;
    op.right = (w >> 16) & 31;
    op.element_bits = 8;
    op.input_element_bits = w & (1u << 22) ? 16 : 32;
    // Single precision always consumes both full sources. Q selects
    // the destination half, unlike the vector-length bit for half inputs.
    if (op.input_element_bits == 32) {
      op.bits = 64;
      op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
    }
    return op;
  }
  if (form == VectorForm::kFloatZeroMask) {
    const bool half = w & (1u << 19);
    op.element_bits = half ? 16 : (w & (1u << 22)) ? 64 : 32;
    if (op.element_bits == 64 && width == 64) return unknown;
    if (half && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    if (scalar) op.bits = op.element_bits;
    op.immediate = true;
    const auto code = (w >> 12) & 15;
    if (code == 12)
      op.op = u ? Op::kFloatGreaterEqualMask : Op::kFloatGreaterMask;
    else if (code == 13)
      op.op = u ? Op::kFloatLessEqualMask : Op::kFloatEqualMask;
    else
      op.op = Op::kFloatLessMask;
    return op;
  }
  if (form == VectorForm::kFloatConvert) {
    if ((w & 0xbffffc00) == 0x0ea16800) {
      if (!features.bf16) return native::Failure::Disabled(pc, "requires_bf16");
      op.op = Op::kBFloatConvert;
      op.bits = 64;
      op.element_bits = 16;
      op.input_element_bits = 32;
      op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
      return op;
    }
    // Conversion to/from half precision is part of base SIMD. Q selects
    // the source half for widening, the destination half for narrowing.
    const unsigned size = (w >> 22) & 3;
    if (size > 1) return unknown;
    const bool widen = w & (1u << 12);
    const unsigned narrow = 16u << size;
    op.op = Op::kFloatConvert;
    op.rounding = u ? native::Rounding::kOdd : native::Rounding::kCurrent;
    if (scalar) {
      op.bits = 32;
      op.source_bits = 64;
      op.data_view = op.left_view = RegisterView::kVectorLow;
    } else {
      op.bits = widen ? 128 : 64;
      op.element_bits = widen ? 2 * narrow : narrow;
      op.input_element_bits = widen ? narrow : 2 * narrow;
      op.upper_half = widen && q;
      if (!widen)
        op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
    }
    return op;
  }
  if (form == VectorForm::kComplex) return ComplexOperation(w, pc, features, false);
  if (form == VectorForm::kRoundedProduct) {
    op.element_bits = 8u << ((w >> 22) & 3);
    if (scalar) op.bits = op.element_bits;
    op.right = (w >> 16) & 31;
    return RoundedProduct(op, w & (1u << 11), pc, features);
  }
  if (form == VectorForm::kUnsignedEstimate) {
    op.element_bits = 32;
    op.op = u ? Op::kUnsignedReciprocalSquareRootEstimate
              : Op::kUnsignedReciprocalEstimate;
    return op;
  }
  if (form == VectorForm::kFloatEstimate ||
      form == VectorForm::kFloatExponent || form == VectorForm::kFloatSign ||
      form == VectorForm::kFloatRoot || form == VectorForm::kFloatInteger ||
      form == VectorForm::kFloatRound ||
      form == VectorForm::kFloatLimitedRound) {
    const bool half = w & (1u << 19);
    op.element_bits = half ? 16 : (w & (1u << 22)) ? 64 : 32;
    if (!q && op.element_bits == 64) return unknown;
    if (scalar) op.bits = op.element_bits;
    if (form == VectorForm::kFloatEstimate) {
      op.op = u ? Op::kFloatReciprocalSquareRootEstimate
                : Op::kFloatReciprocalEstimate;
    } else if (form == VectorForm::kFloatExponent) {
      op.op = Op::kFloatReciprocalExponent;
    } else if (form == VectorForm::kFloatInteger) {
      const unsigned code = (w >> 12) & 15;
      const auto rounding = code == 12
                                ? native::Rounding::kNearestAway
                                : static_cast<native::Rounding>(
                                      ((code & 1) << 1) | ((w >> 23) & 1));
      SetIntegerConversion(op, code == 13, u, op.element_bits, 0, rounding);
    } else if (form == VectorForm::kFloatSign) {
      op.op = u ? Op::kFloatNegate : Op::kFloatAbs;
    } else if (form == VectorForm::kFloatRoot) {
      op.op = Op::kFloatSquareRoot;
    } else {
      const bool high = w & (1u << 12);
      if (form == VectorForm::kFloatLimitedRound) {
        if (!features.frintts) return native::Failure::Disabled(pc, "requires_frintts");
        SetLimitedRounding(op, high, u);
      } else {
        const unsigned mode =
            (unsigned(u) << 2) | (unsigned(high) << 1) | ((w >> 23) & 1);
        if (!SetIntegralRounding(op, mode)) return unknown;
      }
    }
    if (half && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    return op;
  }
  if (form == VectorForm::kFullWidthShift) {
    const unsigned element = 8u << ((w >> 22) & 3);
    if (element == 64) return unknown;
    return WidenShift(op, element, q, true, element);
  }
  if (form == VectorForm::kIntegerMisc) return IntegerMisc(w, pc);
  if (form == VectorForm::kHalfMatrix) {
    const bool half = w & (1u << 23);
    if (half ? !features.f16mm : !features.f16f32mm)
      return native::Failure::Disabled(pc, half ? "requires_f16mm" : "requires_f16f32mm");
    auto matrix = GroupProduct(w, Op::kHalfMatrixProduct, 16, false);
    matrix.element_bits = half ? 16 : 32;
    return matrix;
  }
  if (form == VectorForm::kHalfDot) {
    if (!features.f16f32dot) return native::Failure::Disabled(pc, "requires_f16f32dot");
    return GroupProduct(w, Op::kHalfDotProduct, 16, false);
  }
  if (form == VectorForm::kBFloatDot || form == VectorForm::kBFloatMatrix) {
    if (!features.bf16) return native::Failure::Disabled(pc, "requires_bf16");
    return GroupProduct(w, form == VectorForm::kBFloatMatrix
                               ? Op::kBFloatMatrixProduct : Op::kBFloatDotProduct,
                        16, false);
  }
  if (form == VectorForm::kBFloatProduct)
    return BFloatProduct(w, pc, features, false);
  if (form == VectorForm::kByteProduct)
    return ByteProduct(w, pc, features, false);
  if (form == VectorForm::kIndexedProduct)
    return IndexedProduct(w, pc, features);
  if (form == VectorForm::kImmediate) {
    const unsigned imm = (w >> 16) & 127;
    if (imm < 8) {
      if (scalar) return unknown;
      return ModifiedImmediate(op, w, pc, features);
    }
    const unsigned element = std::bit_floor(imm);
    const unsigned code = (w >> 12) & 15;
    const bool odd = w & (1u << 11);
    if (element >= width) return unknown;
    if (scalar) op.bits = element;
    if ((!odd && code == 14) || (odd && code == 15)) {
      if (element < 16) return unknown;
      if (element == 16 && !features.fp16)
        return native::Failure::Disabled(pc, "requires_fp16");
      op.element_bits = element;
      SetIntegerConversion(op, code == 14, u, element, 2 * element - imm,
                           native::Rounding::kZero);
      return op;
    }
    if (!odd && (code == 7 || (code == 6 && u))) {
      op.op = code == 6 ? Op::kSaturatingShiftToUnsigned : Op::kSaturatingShift;
      op.unsigned_integer = code == 7 && u;
      op.element_bits = element;
      op.immediate = true;
      op.distance = imm - element;
      return op;
    }
    if (code == 8 || code == 9) {
      if (element == 64) return unknown;
      op.element_bits = element;
      if (scalar && code == 8 && !u) return unknown;
      SetNarrow(op, scalar, q, u, code == 9);
      op.distance = 2 * element - imm;
      op.round_shift = odd;
      return op;
    }
    if (scalar && element != 64) return unknown;
    if (code == 10 && !odd && element != 64)
      return WidenShift(op, element, q, u, imm - element);
    if (odd || (code > 5) || (code == 4 && !u)) return unknown;
    op.op = Op::kShiftLanes;
    op.immediate = true;
    op.element_bits = element;
    op.shift = code == 5 ? native::Shift::kLeft
               : u       ? native::Shift::kRight
                         : native::Shift::kArithmetic;
    op.distance = code == 5 ? imm - element : 2 * element - imm;
    op.insert_shift = code == 4 || (code == 5 && u);
    op.round_shift = code == 2 || code == 3;
    op.accumulate_shift = code == 1 || code == 3;
    if (op.insert_shift || op.accumulate_shift) op.right = op.dst;
    return op;
  }
  if (form == VectorForm::kPackedLookup) {
    if (!features.lut) return native::Failure::Disabled(pc, "requires_lut");
    const auto encoding = (w >> 22) & 3;
    const bool four = encoding == 1;
    const bool half = four ? (w & (1u << 12)) != 0 : encoding == 3;
    op.op = Op::kTableLookup;
    op.right = (w >> 16) & 31;
    op.element_bits = half ? 16 : 8;
    op.source_bits = four ? 4 : 2;
    op.register_count = four && half ? 2 : 1;
    const unsigned parts = op.element_bits / op.source_bits;
    op.source_lane = ((w >> 12) & 7) / (8 / parts);
    return op;
  }
  if (form == VectorForm::kTable) {
    op.op = (w & (1u << 12)) ? Op::kTableExtend : Op::kTableLookup;
    op.register_count = 1 + ((w >> 13) & 3);
    op.right = (w >> 16) & 31;
    if (op.op == Op::kTableExtend) op.extra = op.dst;
    op.element_bits = 8;
    return op;
  }
  // Copy encoding: the lowest set bit gives the element width, and
  // the remaining high bits identify a lane in the complete 128-bit source.
  if (form == VectorForm::kCopy) {
    const unsigned imm = (w >> 16) & 31, field = (w >> 11) & 15;
    if (!(imm & 15)) return unknown;
    const unsigned size = std::countr_zero(imm);
    const unsigned element = 8u << size;
    const unsigned index = imm >> (size + 1);
    op.element_bits = element;
    if (scalar || (!u && (field == 0 || field == 1))) {
      if (!scalar && width == element) return unknown;
      op.op = Op::kBroadcast;
      if (scalar) {
        op.bits = element;
        op.data_view = RegisterView::kVectorLow;
      }
      if (field == 1) {
        op.left_view = RegisterView::kGeneral;
        op.source_bits = element == 64 ? 64 : 32;
      } else
        op.source_lane = index;
    } else if (q && (u || field == 3)) {
      op.op = Op::kInsertLane;
      op.destination_lane = index;
      op.data_view = index * element >= 64 ? RegisterView::kVectorHigh
                                           : RegisterView::kVectorLow;
      op.extra = op.dst;
      if (u)
        op.source_lane = field >> size;
      else {
        op.left_view = RegisterView::kGeneral;
        op.source_bits = element == 64 ? 64 : 32;
      }
    } else if (!u && (field == 5 || field == 7)) {
      op.op = Op::kExtractLane;
      op.bits = q ? 64 : 32;
      op.unsigned_integer = field == 7;
      if (field == 7 ? (q != (element == 64)) : element >= op.bits)
        return unknown;
      op.source_lane = index;
      op.data_view = RegisterView::kGeneral;
    } else
      return unknown;
    return op;
  }
  if (form == VectorForm::kFloatMinMaxNumber ||
      form == VectorForm::kFloatMinMax || form == VectorForm::kFloatPairAdd) {
    const bool minimum = w & (1u << 23), wide = w & (1u << 22);
    if ((wide && !(scalar && u)) || (!scalar && u && !q)) return unknown;
    if (!u && !features.fp16) return native::Failure::Disabled(pc, "requires_fp16");
    op.element_bits = !u ? 16 : wide ? 64 : 32;
    if (scalar) op.bits = 2 * op.element_bits;
    op.lane_pattern = native::LanePattern::kTreeReduction;
    if (form == VectorForm::kFloatPairAdd) {
      if (minimum) return unknown;
      op.op = Op::kFloatAdd;
    } else if (form == VectorForm::kFloatMinMaxNumber)
      op.op = minimum ? Op::kFloatMinNumber : Op::kFloatMaxNumber;
    else
      op.op = minimum ? Op::kFloatMin : Op::kFloatMax;
    return op;
  }
  if (form == VectorForm::kPackedHalf || form == VectorForm::kPacked)
    return PackedOperation(w, pc, form == VectorForm::kPackedHalf, features);
  if (form == VectorForm::kInvalid) return unknown;
  return CrossLane(w, pc, form, features);
}
}  // namespace abcd::arm64
