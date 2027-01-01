// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include "abcd/native/operation.h"

namespace abcd::arm64 {
// Reconstruct the encoding from the lowered register group and element
// sequence. A lane transfer always preserves the rest of the 128-bit bank.
inline bool PlainStructure(const native::Operation& op) {
  const auto& m = op.memory;
  return m.layout != native::StructureLayout::kNone &&
         (op.op == native::Op::kLoad || op.op == native::Op::kStore) &&
         m.order == native::MemoryOrder::kPlain && !m.pair && !m.combined_pair &&
         !m.exclusive && !m.non_temporal && !m.unprivileged_request && !m.Authenticated() &&
         m.write_check == ir::WriteCheck::kNone && !m.discard_result && !m.sign &&
         op.register_count && op.register_count <= 4 && !op.flags && !op.element_bits &&
         (op.bits == 64 || op.bits == 128) && op.left < 32 && op.dst < 32 &&
         m.stack == (op.left == 31) && !op.distance && !op.subtract_offset &&
         !op.left_extension.width && !op.right_extension.sign &&
         (m.bits == 8 || m.bits == 16 || m.bits == 32 || m.bits == 64);
}

inline bool MatchesStructure(std::uint32_t word, const native::Operation& op) {
  using enum native::StructureLayout;
  using enum native::RegisterView;
  if (!PlainStructure(op)) return false;
  const auto& m = op.memory;
  const unsigned count = op.register_count;
  const unsigned size = std::countr_zero(unsigned(m.bits)) - 3;
  const bool load = op.op == native::Op::kLoad;
  unsigned code = 0x0c000000u | (unsigned(load) << 22) | (op.left << 5) | op.dst;
  if (m.mode == native::AddressMode::kPostIndex) {
    code |= 1u << 23;
    if (m.register_post_index) {
      if (op.right >= 31 || op.right_extension.width != 64 || op.displacement) return false;
      code |= op.right << 16;
    } else {
      if (op.right_extension.width || op.displacement != op.TransferBytes()) return false;
      code |= 31u << 16;
    }
  } else if (m.mode != native::AddressMode::kOffset || m.register_post_index ||
             op.right_extension.width || op.displacement) return false;
  if (m.layout != kLane) {
    if (op.data_view != kVectorFull) return false;
    if (op.bits == 128) code |= 1u << 30;
    code |= size << 10;
  }
  if (m.layout == kContiguous || m.layout == kInterleaved) {
    if (m.layout == kInterleaved && (count == 1 || op.bits == m.bits)) return false;
    const unsigned form = count == 1 ? 7 : 4 * (4 - count) + (m.layout == kContiguous ? 2 : 0);
    return word == (code | (form << 12));
  }
  code |= (1u << 24) | (((count - 1) & 1) << 21) | (((count - 1) & 2) << 12);
  if (m.layout == kReplicate) return load && word == (code | 0xc000u);
  const unsigned lane = load ? op.destination_lane : op.source_lane;
  if (m.layout != kLane || op.bits != 128 || lane >= 128u / m.bits) return false;
  const auto offset = lane << size;
  if (op.data_view != (offset >= 8 ? kVectorHigh : kVectorLow)) return false;
  code |= ((offset >> 3) << 30) | ((offset & 7) << 10);
  code |= size == 3 ? 0x8400u : size << 14;
  return word == code;
}

// H:L:M select a halfword. For wider factors M extends the register
// number instead. The caller checks the encoding-specific size field.
inline bool MatchesIndexedFactor(std::uint32_t word, const native::Operation& op, unsigned bits) {
  const unsigned h = (word >> 11) & 1, l = (word >> 21) & 1, right = (word >> 16) & 31;
  if (bits == 16)
    return op.right == (right & 15) && op.source_lane == 4 * h + 2 * l + (right >> 4);
  if (op.right != right) return false;
  if (bits == 64) return !l && op.source_lane == h;
  return bits == 32 && op.source_lane == 2 * h + l;
}

bool MatchesVectorTransform(std::uint32_t word, const native::Operation& op);

inline bool PackedIntegerStep(const native::Operation& op) {
  if (!op.element_bits) return false;
  using enum native::Op;
  using native::LanePattern;
  const bool product = op.op == kMultiply || op.op == kMultiplyAdd || op.op == kMultiplySub;
  if (op.indexed_right && !product) return false;
  if (op.op == kPolynomialMultiply || op.op == kVectorIntrinsic) return !op.immediate;
  if (op.lane_pattern == LanePattern::kWidenPairs)
    return !op.immediate && (op.op == kAdd || op.op == kAccumulateSum);
  if (op.lane_pattern == LanePattern::kWidenRight)
    return !op.immediate && (op.op == kAdd || op.op == kSub);
  if (op.lane_pattern == LanePattern::kReduction || op.lane_pattern == LanePattern::kPairs)
    return !op.immediate && (op.op == kAdd || op.op == kMaxSigned || op.op == kMaxUnsigned ||
                             op.op == kMinSigned || op.op == kMinUnsigned);
  if (op.lane_pattern == LanePattern::kWiden)
    return !op.immediate && (product || op.op == kLsl || op.op == kAdd || op.op == kSub);
  if (op.lane_pattern == LanePattern::kNarrowHigh)
    return !op.immediate && (op.op == kAdd || op.op == kSub);
  if (op.lane_pattern != LanePattern::kIndependent) return false;
  if (op.input_element_bits) return !op.immediate && op.op == kNarrow;
  if (op.immediate)
    return op.op == kLessSignedMask || op.op == kLessEqualSignedMask || op.op == kEqualMask ||
           op.op == kGreaterSignedMask || op.op == kGreaterEqualSignedMask || op.op == kShiftLanes ||
           op.op == kOr || op.op == kAndNot;
  if (product) return true;
  switch (op.op) {
    case kFloatNegate: case kFloatAbs:  // Only the sign bit changes.
    case kMaxSigned: case kMaxUnsigned: case kMinSigned: case kMinUnsigned:
    case kGreaterSignedMask: case kGreaterUnsignedMask:
    case kGreaterEqualSignedMask: case kGreaterEqualUnsignedMask:
    case kComplement: case kRbit: case kClz: case kCountLeadingSign:
    case kExtractBytes: case kBitSelect: case kShiftLanes:
    case kTableLookup: case kTableExtend:
    case kInsertLane: case kExtractLane:
    case kZip: case kUnzip: case kTranspose:
    case kAnd: case kOr: case kAndNot: case kOrNot: case kXor:
    case kAdd: case kSub: case kEqualMask: case kTestMask:
    case kAbs: case kNegate: case kReverseGroups: case kPopcount:
    case kSaturatingAdd: case kSaturatingSubtract:
      return true;
    default: return false;
  }
}

inline bool MatchesShiftedVectorImmediate(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  const unsigned mode = (word >> 12) & 15;
  if ((word & 0x9ff80c00u) != 0x0f000400u || mode >= 14) return false;
  const unsigned width = mode >= 8 && mode < 12 ? 16 : 32;
  const unsigned shift = (mode >= 12 ? mode - 11 : (mode & 7) / 2) * 8;
  const unsigned imm = ((word >> 11) & 224) | ((word >> 5) & 31);
  const bool invert = word & (1u << 29);
  if (op.element_bits != width) return false;
  // ORR/BIC read the old destination. BIC complements the mask at
  // evaluation time, whereas MVNI stores the complemented literal.
  if (mode < 12 && (mode & 1))
    return op.op == (invert ? kAndNot : kOr) && op.left == op.dst &&
           op.left_view == native::RegisterView::kVectorFull && op.value == (imm << shift);
  const auto mask = (std::uint64_t{1} << width) - 1;
  const auto suffix = mode >= 12 ? (1u << shift) - 1 : 0;
  return op.op == kBroadcast && op.value == (((imm << shift) | suffix) ^ (invert ? mask : 0));
}

inline bool MatchesPackedInteger(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  using enum native::RegisterView;
  if (!PackedIntegerStep(op) || op.flags || op.dst != (word & 31)) return false;
  const bool wide = word & (1u << 30);
  const unsigned width = wide ? 128 : 64;
  const unsigned first = (word >> 5) & 31, second = (word >> 16) & 31;
  if (op.op == kVectorIntrinsic) return MatchesVectorTransform(word, op);
  if (op.op == kPolynomialMultiply) {
    if (op.left_view != kVectorFull || op.data_view != kVectorFull || op.left != first ||
        op.right != second || op.extra || op.source_lane) return false;
    const auto encoding = word & 0xbfe0fc00u;
    if (op.lane_pattern == native::LanePattern::kIndependent)
      return encoding == 0x2e209c00u && op.bits == width && op.element_bits == 8 &&
             !op.input_element_bits && !op.upper_half && !op.unsigned_integer;
    if (op.lane_pattern != native::LanePattern::kWiden || op.upper_half != wide ||
        op.bits != 128 || !op.unsigned_integer || op.element_bits != 2 * op.input_element_bits)
      return false;
    return (encoding == 0x0e20e000u && op.input_element_bits == 8) ||
           (encoding == 0x0ee0e000u && op.input_element_bits == 64);
  }
  if (op.immediate && (op.op == kOr || op.op == kAndNot))
    return op.bits == width && op.data_view == kVectorFull && MatchesShiftedVectorImmediate(word, op);
  if (op.op == kBitSelect) {
    if ((word & 0xbf20fc00u) != 0x2e201c00u || op.element_bits != 8 || op.bits != width ||
        op.left_view != kVectorFull || op.data_view != kVectorFull) return false;
    // The lifted expression is extra ? left : right, independently per bit.
    switch ((word >> 22) & 3) {
      case 1: return op.extra == op.dst && op.left == first && op.right == second;
      case 2: return op.extra == second && op.left == first && op.right == op.dst;
      case 3: return op.extra == second && op.left == op.dst && op.right == first;
      default: return false;
    }
  }
  if (op.left != first) return false;
  if (op.op == kInsertLane || op.op == kExtractLane) {
    const auto field = (word >> 16) & 31;
    if ((word & 0x9fe08400u) != 0x0e000400u || !(field & 15)) return false;
    const unsigned size = std::countr_zero(field);
    const unsigned bits = 8u << size;
    const unsigned lane = field >> (size + 1);
    const unsigned source = (word >> 11) & 15;
    const bool vector = word & (1u << 29);
    if (op.element_bits != bits) return false;
    if (op.op == kExtractLane)
      return !vector && (source == 5 || source == 7) && op.unsigned_integer == (source == 7) &&
             op.bits == width / 2 && op.left_view == kVectorFull && op.data_view == kGeneral &&
             op.source_lane == lane && (source == 7 ? wide == (bits == 64) : bits < op.bits);
    if (!wide || op.bits != 128 || op.destination_lane != lane || op.extra != op.dst ||
        op.data_view != (lane * bits >= 64 ? kVectorHigh : kVectorLow)) return false;
    if (vector) return op.left_view == kVectorFull && source == (unsigned(op.source_lane) << size);
    return source == 3 && op.left_view == kGeneral && op.source_bits == (bits == 64 ? 64 : 32);
  }
  const unsigned element = 8u << ((word >> 22) & 3);
  if (op.left_view != kVectorFull) return false;
  if (op.lane_pattern == native::LanePattern::kNarrowHigh)
    return (word & 0x9f20dc00u) == 0x0e204000u && element < 64 &&
           op.op == ((word & 0x2000) ? kSub : kAdd) && op.right == second &&
           op.round_shift == bool(word & (1u << 29)) && op.bits == 64 &&
           op.data_view == (wide ? kVectorHigh : kVectorLow) &&
           op.element_bits == element && op.input_element_bits == 2 * element;
  if (op.op == kNarrow)
    return (word & 0xbf3ffc00u) == 0x0e212800u && element < 64 && op.bits == 64 &&
           op.data_view == (wide ? kVectorHigh : kVectorLow) && !op.distance && !op.round_shift &&
           op.element_bits == element && op.input_element_bits == 2 * element;
  if (op.data_view != kVectorFull) return false;
  if (op.lane_pattern == native::LanePattern::kWidenPairs) {
    const bool accumulate = op.op == kAccumulateSum;
    return (word & 0x9f3ffc00u) == (accumulate ? 0x0e206800u : 0x0e202800u) &&
           op.bits == width && element < 64 && op.input_element_bits == element &&
           op.element_bits == 2 * element && op.unsigned_integer == bool(word & (1u << 29)) &&
           !op.upper_half && (!accumulate || op.extra == op.dst);
  }
  if (op.op == kLsl) {
    const unsigned input = op.input_element_bits;
    return (word & 0x9f80fc00u) == 0x0f00a400u && op.bits == 128 &&
           (input == 8 || input == 16 || input == 32) && op.element_bits == 2 * input &&
           op.upper_half == wide && op.unsigned_integer == bool(word & (1u << 29)) &&
           op.distance < input && ((word >> 16) & 127) == input + op.distance;
  }
  const bool widening = op.lane_pattern == native::LanePattern::kWiden;
  const bool wide_left = op.lane_pattern == native::LanePattern::kWidenRight;
  if ((op.op == kMultiplyAdd || op.op == kMultiplySub) && op.extra != op.dst) return false;
  if (widening || wide_left) {
    if (element == 64 || op.bits != 128 || op.upper_half != wide ||
        op.unsigned_integer != bool(word & (1u << 29)) ||
        op.input_element_bits != element || op.element_bits != 2 * element) return false;
    if (!op.indexed_right) {
      if (op.right != second) return false;
      switch (word & 0x9f20fc00u) {
        case 0x0e200000u: return widening && op.op == kAdd;
        case 0x0e201000u: return wide_left && op.op == kAdd;
        case 0x0e202000u: return widening && op.op == kSub;
        case 0x0e203000u: return wide_left && op.op == kSub;
        case 0x0e208000u: return op.op == kMultiplyAdd;
        case 0x0e20a000u: return op.op == kMultiplySub;
        case 0x0e20c000u: return op.op == kMultiply;
        default: return false;
      }
    }
  }
  if (op.indexed_right) {
    if ((element != 16 && element != 32) || !MatchesIndexedFactor(word, op, element)) return false;
    if (widening) {
      const auto form = word & 0x9f00f400u;
      return form == (op.op == kMultiply ? 0x0f00a000u :
                      op.op == kMultiplyAdd ? 0x0f002000u : 0x0f006000u);
    }
    const auto form = word & 0xbf00f400u;
    return op.bits == width && op.element_bits == element &&
           form == (op.op == kMultiply ? 0x0f008000u :
                    op.op == kMultiplyAdd ? 0x2f000000u : 0x2f004000u);
  }
  // In the scalar SIMD space Q is fixed, not a request for two D lanes.
  // Only these independent forms share all remaining fields with the
  // vector encoding. Keep the original width for validating encoded sizes.
  constexpr unsigned scalar_bit = 1u << 28;
  if ((word & scalar_bit) && op.lane_pattern == native::LanePattern::kIndependent) {
    if (!wide || op.bits != 64 || op.element_bits != 64 || op.input_element_bits) return false;
    switch (op.op) {
      case kShiftLanes: case kAdd: case kSub: case kNegate: case kAbs:
      case kEqualMask: case kTestMask: case kLessSignedMask: case kLessEqualSignedMask:
      case kGreaterSignedMask: case kGreaterUnsignedMask:
      case kGreaterEqualSignedMask: case kGreaterEqualUnsignedMask:
        word &= ~scalar_bit;
        break;
      default: return false;
    }
  } else if (op.bits != width) {
    return false;
  }
  if (op.lane_pattern == native::LanePattern::kPairs) {
    if (op.right != second || op.input_element_bits || element != op.element_bits ||
        element >= width) return false;
    if (op.op == kAdd) return (word & 0xbf20fc00u) == 0x0e20bc00u;
    if (element == 64) return false;
    const bool u = word & (1u << 29);
    switch (word & 0x9f20fc00u) {
      case 0x0e20a400u: return op.op == (u ? kMaxUnsigned : kMaxSigned);
      case 0x0e20ac00u: return op.op == (u ? kMinUnsigned : kMinSigned);
      default: return false;
    }
  }
  if (op.lane_pattern == native::LanePattern::kReduction) {
    if ((word & 0xfffffc00u) == 0x5ef1b800u)
      return op.op == kAdd && op.element_bits == 64 && !op.input_element_bits;
    if (element > width / 4) return false;
    const bool unsigned_input = word & (1u << 29);
    if ((word & 0x9f3ffc00u) == 0x0e303800u)
      return op.op == kAdd && op.element_bits == 2 * element &&
             op.input_element_bits == element && op.unsigned_integer == unsigned_input;
    if (op.input_element_bits || op.element_bits != element) return false;
    switch (word & 0x9f3ffc00u) {
      case 0x0e31b800u: return !unsigned_input && op.op == kAdd;
      case 0x0e30a800u: return op.op == (unsigned_input ? kMaxUnsigned : kMaxSigned);
      case 0x0e31a800u: return op.op == (unsigned_input ? kMinUnsigned : kMinSigned);
      default: return false;
    }
  }
  if (op.op == kShiftLanes && op.immediate) {
    const unsigned encoded = (word >> 16) & 127;
    const unsigned bits = std::bit_floor(encoded);
    const unsigned mode = (word >> 12) & 15;
    const bool logical = word & (1u << 29);
    if ((word & 0x9f800c00u) != 0x0f000400u || bits < 8 || bits >= width ||
        op.element_bits != bits || mode > 5 || (mode == 4 && !logical)) return false;
    const bool insert = mode == 4 || (mode == 5 && logical);
    const bool accumulate = mode == 1 || mode == 3;
    return op.insert_shift == insert && op.accumulate_shift == accumulate &&
           (!(insert || accumulate) || op.right == op.dst) && op.round_shift == (mode == 2 || mode == 3) &&
           op.shift == (mode == 5 ? native::Shift::kLeft :
                        logical ? native::Shift::kRight : native::Shift::kArithmetic) &&
           op.distance == (mode == 5 ? encoded - bits : 2 * bits - encoded);
  }
  // All remaining immediate comparisons are against zero. Do not let
  // their unused second register match a register comparison.
  if (op.immediate) {
    if (op.value || op.element_bits != element || element >= width) return false;
    switch (word & 0xbf3ffc00u) {
      case 0x0e208800u: return op.op == kGreaterSignedMask;
      case 0x2e208800u: return op.op == kGreaterEqualSignedMask;
      case 0x0e209800u: return op.op == kEqualMask;
      case 0x2e209800u: return op.op == kLessEqualSignedMask;
      case 0x0e20a800u: return op.op == kLessSignedMask;
      default: return false;
    }
  }
  if (op.op == kFloatNegate || op.op == kFloatAbs)
    return (word & 0xbfbffc00u) == (op.op == kFloatAbs ? 0x0ea0f800u : 0x2ea0f800u) &&
           op.element_bits == ((word & (1u << 22)) ? 64 : 32) && op.element_bits < width;
  if (op.op == kComplement || op.op == kRbit)
    return op.element_bits == 8 &&
           (word & 0xbffffc00u) == (op.op == kComplement ? 0x2e205800u : 0x2e605800u);
  if (op.op == kClz || op.op == kCountLeadingSign)
    return element < 64 && op.element_bits == element &&
           (word & 0xbf3ffc00u) == (op.op == kClz ? 0x2e204800u : 0x0e204800u);
  if (op.op == kPopcount) return (word & 0xbffffc00u) == 0x0e205800u && op.element_bits == 8;
  if (op.op == kAbs || op.op == kNegate)
    return (word & 0xbf3ffc00u) == (op.op == kAbs ? 0x0e20b800u : 0x2e20b800u) &&
           element == op.element_bits && element < width;
  if (op.op == kReverseGroups) {
    const auto form = word & 0xbf3ffc00u;
    const unsigned group = form == 0x0e200800u ? 64 : form == 0x2e200800u ? 32 :
                           form == 0x0e201800u ? 16 : 0;
    return element == op.element_bits && element < group && op.distance == group;
  }
  if (op.right != ((word >> 16) & 31)) return false;
  if (op.op == kTableLookup || op.op == kTableExtend) {
    if ((word & 0xbf208c00u) != 0x0e000000u) return false;
    const unsigned kind = (word >> 22) & 3;
    const unsigned field = (word >> 12) & 7;
    if (!kind) {
      const bool extend = field & 1;
      return !op.source_bits && !op.source_lane && op.element_bits == 8 &&
             op.register_count == 1 + (field >> 1) &&
             op.op == (extend ? kTableExtend : kTableLookup) && (!extend || op.extra == op.dst);
    }
    // LUTI2 and LUTI4 use the low field bits to select the element
    // width. The remaining bits select the packed index group.
    if (!wide || op.op != kTableLookup) return false;
    if (kind == 1) {
      const bool half = field & 1;
      return (field & 3) && op.source_bits == 4 && op.register_count == (half ? 2 : 1) &&
             op.element_bits == (half ? 16 : 8) && op.source_lane == (field >> (half ? 1 : 2));
    }
    return op.source_bits == 2 && op.register_count == 1 &&
           (kind == 2 ? (field & 1) && op.element_bits == 8 && op.source_lane == (field >> 1)
                      : op.element_bits == 16 && op.source_lane == field);
  }
  if (op.op == kExtractBytes)
    return (word & 0xbfe08400u) == 0x2e000000u && op.element_bits == 8 &&
           op.distance < width / 8 && op.distance == ((word >> 11) & 15);
  if ((word & 0x9f20fc00u) == 0x0e201c00u) {
    constexpr native::Op logic[]{kAnd, kAndNot, kOr, kOrNot, kXor};
    const unsigned kind = ((word >> 27) & 4) | ((word >> 22) & 3);
    return op.element_bits == 8 && kind < std::size(logic) && op.op == logic[kind];
  }
  if (op.element_bits != element || element >= width) return false;
  if ((word & 0xbf208c00u) == 0x0e000800u) {
    constexpr native::Op permutations[]{kNop, kUnzip, kTranspose, kZip};
    return op.op == permutations[(word >> 12) & 3] && op.upper_half == bool(word & 0x4000);
  }
  const bool alternate = word & (1u << 29);
  switch (word & 0x9f20fc00u) {
    case 0x0e204400u:
    case 0x0e205400u:
      return op.op == kShiftLanes && !op.insert_shift && !op.accumulate_shift &&
             op.unsigned_integer == alternate && op.round_shift == bool(word & 0x1000);
    case 0x0e203400u: return op.op == (alternate ? kGreaterUnsignedMask : kGreaterSignedMask);
    case 0x0e203c00u: return op.op == (alternate ? kGreaterEqualUnsignedMask : kGreaterEqualSignedMask);
    case 0x0e206400u: return element < 64 && op.op == (alternate ? kMaxUnsigned : kMaxSigned);
    case 0x0e206c00u: return element < 64 && op.op == (alternate ? kMinUnsigned : kMinSigned);
    case 0x0e208400u: return op.op == (alternate ? kSub : kAdd);
    case 0x0e208c00u: return op.op == (alternate ? kEqualMask : kTestMask);
    case 0x0e209400u: return element < 64 && op.op == (alternate ? kMultiplySub : kMultiplyAdd);
    case 0x0e209c00u: return element < 64 && !alternate && op.op == kMultiply;
    case 0x0e200c00u: return op.op == kSaturatingAdd && op.unsigned_integer == alternate;
    case 0x0e202c00u: return op.op == kSaturatingSubtract && op.unsigned_integer == alternate;
    default: return false;
  }
}
}  // namespace abcd::arm64
