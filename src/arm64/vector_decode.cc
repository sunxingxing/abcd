// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "vector_decode.h"

#include <bit>
namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::RegisterView;
// Advanced SIMD three-register, same-width operations. Normalize
// destructive operands here, before either ABI checking or rendering.
native::Decoded PackedOperation(unsigned word, std::size_t pc, bool half,
                                Features features) {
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
  if (code >= 24) {
    // Half precision uses a different prefix but the same three low
    // opcode bits. For S/D the low size bit selects the precision.
    const bool subtract = size & 2;
    op.element_bits = half ? 16 : (size & 1) ? 64 : 32;
    if (op.element_bits == 64 && width == 64) return unknown;
    if (alternate && (code == 24 || code == 30 || (code == 26 && !subtract))) {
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
    if (half && !features.fp16) return native::Failure{pc, "requires_fp16"};
    return op;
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
    case 1:
    case 5:
      op.op = code == 1 ? Op::kSaturatingAdd : Op::kSaturatingSubtract;
      op.unsigned_integer = alternate;
      break;
    case 8:
    case 10:
      op.op = Op::kShiftLanes;
      op.round_shift = code == 10;
      op.unsigned_integer = alternate;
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
      if (size == 3 || alternate) return unknown;
      op.op = Op::kMultiply;
      break;
    default:
      return unknown;
  }
  return op;
}

void SetNarrow(Operation& op, bool q, bool u, bool same_sign) {
  // The upper form updates only bits 127:64. Keep that distinction
  // visible to the ABI pass even when the input aliases the destination.
  op.data_view = q ? RegisterView::kVectorHigh : RegisterView::kVectorLow;
  op.bits = 64;
  op.input_element_bits = 2 * op.element_bits;
  op.right = 0;
  op.op = !same_sign ? (u ? Op::kNarrowSignedToUnsigned : Op::kNarrow)
                     : (u ? Op::kNarrowUnsigned : Op::kNarrowSigned);
}

// Decode cross-lane operations separately from same-width arithmetic.
// The Q bit selects a source half for widening and a width otherwise.
native::Decoded CrossLane(unsigned word, std::size_t pc) {
  const bool q = word & (1u << 30);
  const bool u = word & (1u << 29);
  const unsigned size = (word >> 22) & 3;
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  Operation op{Op::kNop, q ? 128u : 64u, word & 31, (word >> 5) & 31,
               (word >> 16) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  op.element_bits = 8u << size;
  if ((word & 0xbfe08400u) == 0x2e000000u) {
    op.op = Op::kExtractBytes;
    op.distance = (word >> 11) & 15;
    if (op.distance >= op.bits / 8) return unknown;
    return op;
  }
  if ((word & 0xbf208c00u) == 0x0e000800u) {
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
  if (size == 3) return unknown;
  if ((word & 0x9f200c00u) == 0x0e200000u) {
    op.lane_pattern = native::LanePattern::kWiden;
    op.unsigned_integer = u;
    op.upper_half = q;
    op.bits = 128;
    op.input_element_bits = op.element_bits;
    op.element_bits *= 2;
    switch ((word >> 12) & 15) {
      case 0:
        op.op = Op::kAdd;
        break;
      case 2:
        op.op = Op::kSub;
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
  const auto narrow = word & 0x9f3ffc00u;
  if (narrow == 0x0e212800u || narrow == 0x0e214800u) {
    SetNarrow(op, q, u, narrow == 0x0e214800u);
    return op;
  }
  if (!q && size == 2) return unknown;
  op.lane_pattern = native::LanePattern::kReduction;
  op.right = 0;
  switch (word & 0x9f3ffc00u) {
    case 0x0e31b800u:
      if (u) return unknown;
      op.op = Op::kAdd;
      break;
    case 0x0e303800u:
      op.op = Op::kAdd;
      op.unsigned_integer = u;
      op.input_element_bits = op.element_bits;
      op.element_bits *= 2;
      break;
    case 0x0e30a800u:
      op.op = u ? Op::kMaxUnsigned : Op::kMaxSigned;
      break;
    case 0x0e31a800u:
      op.op = u ? Op::kMinUnsigned : Op::kMinSigned;
      break;
    default:
      return unknown;
  }
  return op;
}

}  // namespace
native::Decoded DecodeVector(std::uint32_t w, std::size_t pc,
                             Features features) {
  const auto unknown = native::Failure{pc, "unknown_encoding"};
  const bool q = w & (1u << 30), u = w & (1u << 29);
  const bool scalar = w & (1u << 28);
  const unsigned width = q ? 128 : 64;
  Operation op{Op::kNop, width, w & 31, (w >> 5) & 31};
  op.left_view = op.data_view = RegisterView::kVectorFull;
  if (w & (1u << 24)) {
    if ((w & 0x9f800400u) != 0x0f000400u) return unknown;
    const unsigned imm = (w >> 16) & 127;
    const unsigned element = std::bit_floor(imm);
    const unsigned code = (w >> 12) & 15;
    const bool odd = w & (1u << 11);
    if (element < 8 || element >= width) return unknown;
    if (code == 8 || code == 9) {
      if (element == 64) return unknown;
      op.element_bits = element;
      SetNarrow(op, q, u, code == 9);
      op.distance = 2 * element - imm;
      op.round_shift = odd;
      return op;
    }
    if (code == 10 && !odd && element != 64) {
      op.op = Op::kLsl;
      op.lane_pattern = native::LanePattern::kWiden;
      op.bits = 128;
      op.input_element_bits = element;
      op.element_bits = 2 * element;
      op.upper_half = q;
      op.unsigned_integer = u;
      op.distance = imm - element;
      return op;
    }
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
  // Copy encoding: the lowest set bit gives the element width, and
  // the remaining high bits identify a lane in the complete 128-bit source.
  if ((w & 0x9fe08400u) == 0x0e000400u || (w & 0xffe0fc00u) == 0x5e000400u) {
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
  const auto reduction = w & 0x8f3ffc00u;
  if (reduction == 0x0e30c800u || reduction == 0x0e30f800u ||
      (scalar && reduction == 0x0e30d800u)) {
    const bool minimum = w & (1u << 23), wide = w & (1u << 22);
    if ((wide && !(scalar && u)) || (!scalar && u && !q)) return unknown;
    if (!u && !features.fp16) return native::Failure{pc, "requires_fp16"};
    op.element_bits = !u ? 16 : wide ? 64 : 32;
    if (scalar) op.bits = 2 * op.element_bits;
    op.lane_pattern = native::LanePattern::kTreeReduction;
    if (reduction == 0x0e30d800u) {
      if (minimum) return unknown;
      op.op = Op::kFloatAdd;
    } else if (reduction == 0x0e30c800u)
      op.op = minimum ? Op::kFloatMinNumber : Op::kFloatMaxNumber;
    else
      op.op = minimum ? Op::kFloatMin : Op::kFloatMax;
    return op;
  }
  if (scalar) return unknown;
  const bool packed_half = (w & 0x9f60c400u) == 0x0e400400u;
  if (packed_half || (w & 0x9f200400u) == 0x0e200400u)
    return PackedOperation(w, pc, packed_half, features);
  if ((w & 0x9f000000u) == 0x0e000000u) return CrossLane(w, pc);
  return unknown;
}
}  // namespace abcd::arm64
