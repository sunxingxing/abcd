// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/arm64/decode.h"

#include <bit>
#include <limits>

namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::Shift;

std::int64_t SignedField(unsigned field, unsigned width) {
  const auto sign = 1u << (width - 1);
  return static_cast<std::int64_t>(field ^ sign) - sign;
}

std::int64_t Relative(unsigned field, unsigned width) {
  return SignedField(field, width) * 4;
}

native::Decoded DecodeMemory(Operation op, unsigned word, std::size_t pc,
                             bool pair) {
  using native::AddressMode;
  const auto size = word >> 30;
  const bool scaled = !pair && (word & (1u << 24));
  auto& access = op.memory;
  access.stack =
      op.left == kRegisters.zero;  // Encoding 31 denotes SP only as base.
  access.pair = pair;
  if (pair) {
    const auto mode = (word >> 23) & 3;
    const bool load = (word >> 22) & 1;
    if (!mode || size == 3 || (size == 1 && !load))
      return native::Failure{pc, "unsupported_pair"};
    op.op = load ? Op::kLoad : Op::kStore;
    op.right = (word >> 10) & 31;
    if (load && op.dst == op.right)
      return native::Failure{pc, "duplicate_load_destination"};
    access.sign = size == 1;
    op.bits = size == 0 ? 32 : 64;
    access.bits = size == 2 ? 64 : 32;
    access.mode = mode == 1   ? AddressMode::kPostIndex
                  : mode == 3 ? AddressMode::kPreIndex
                              : AddressMode::kOffset;
    op.displacement = SignedField((word >> 15) & 127, 7) * (access.bits / 8);
  } else {
    const auto kind = (word >> 22) & 3;
    if ((size == 3 && kind >= 2) || (size == 2 && kind == 3))
      return native::Failure{pc, "unsupported_memory_kind"};
    op.op = kind == 0 ? Op::kStore : Op::kLoad;
    access.bits = static_cast<std::uint8_t>(8u << size);
    access.sign = kind >= 2;
    op.bits = size == 3 || kind == 2 ? 64 : 32;
    if (scaled)
      op.displacement = ((word >> 10) & 4095) << size;
    else {
      const auto mode = (word >> 10) & 3;
      if (mode == 2) return native::Failure{pc, "unprivileged_access"};
      access.mode = mode == 1   ? AddressMode::kPostIndex
                    : mode == 3 ? AddressMode::kPreIndex
                                : AddressMode::kOffset;
      op.displacement = SignedField((word >> 12) & 511, 9);
    }
  }
  if (access.Writeback() && !access.stack &&
      (op.left == op.dst || (pair && op.left == op.right)))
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
}  // namespace

native::Decoded Decode(std::uint32_t w, std::size_t pc, Features features) {
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  if (pc % 4) return fail("unaligned_pc");
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  const unsigned opc = (w >> 29) & 3;
  Operation op{Op::kNop, bits, d, n, m, a};
  if ((w & 0x3e000000) == 0x28000000) return DecodeMemory(op, w, pc, true);
  if ((w & 0x3f000000) == 0x39000000 || (w & 0x3f200000) == 0x38000000)
    return DecodeMemory(op, w, pc, false);
  if (w == 0xd503201f) return op;
  if ((w & 0xfffffc1f) == 0xd65f0000) {
    op.op = Op::kReturn;
    return op;
  }
  if ((w & 0x7c000000) == 0x14000000) {
    op.op = (w >> 31) ? Op::kCall : Op::kBranch;
    op.displacement = Relative(w & 0x3ffffff, 26);
    return op;
  }
  if ((w & 0xff000010) == 0x54000000) {
    op.op = Op::kConditional;
    op.condition = w & 15;
    op.displacement = Relative((w >> 5) & 0x7ffff, 19);
    return op;
  }
  if ((w & 0x7e000000) == 0x34000000 || (w & 0x7e000000) == 0x36000000) {
    const bool test = w & (1u << 25);
    const bool nonzero = w & (1u << 24);
    op.op = test ? (nonzero ? Op::kBitSet : Op::kBitClear)
                 : (nonzero ? Op::kNonzero : Op::kZero);
    op.left = d;
    op.value = ((w >> 26) & 32) | ((w >> 19) & 31);
    op.displacement = test ? Relative((w >> 5) & 0x3fff, 14)
                           : Relative((w >> 5) & 0x7ffff, 19);
    return op;
  }
  if ((w & 0x1f800000) == 0x13000000) {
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
    op.field.destination = static_cast<std::uint8_t>(wraps ? bits - rotate : 0);
    op.field.width = static_cast<std::uint8_t>(last + 1 - op.field.source);
    return op;
  }
  if ((w & 0x7fa00000) == 0x13800000) {
    const auto shift = (w >> 10) & 63;
    if (((w >> 22) & 1) != (w >> 31) || shift >= bits)
      return fail("reserved_extract");
    op.op = Op::kExtractPair;
    op.value = shift;
    return op;
  }
  if ((w & 0x1f800000) == 0x12800000) {
    const unsigned shift = ((w >> 21) & 3) * 16;
    if (shift >= bits || opc == 1) return fail("reserved_move_wide");
    op.op = opc == 3 ? Op::kInsert : Op::kConstant;
    op.value = std::uint64_t{(w >> 5) & 0xffff} << shift;
    op.distance = shift;
    if (!opc) op.value = ~op.value;
    if (bits == 32) op.value &= UINT32_MAX;
    return op;
  }
  if ((w & 0x7ff00000) == 0x11c00000) {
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
  if ((w & 0x1f800000) == 0x11000000) {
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
  if ((w & 0x1fe00000) == 0x0b200000) {
    op.op = (opc & 2) ? Op::kSub : Op::kAdd;
    op.flags = opc & 1;
    if (n == 31 || (d == 31 && !op.flags)) return fail("stack_pointer_operand");
    const auto option = (w >> 13) & 7;
    op.distance = (w >> 10) & 7;
    if (op.distance > 4) return fail("reserved_extend_shift");
    const unsigned width = 8u << (option & 3);
    op.right_extension = {
        static_cast<std::uint8_t>(width > bits ? bits : width),
        (option & 4) != 0};
    return op;
  }
  if ((w & 0x1f200000) == 0x0b000000 || (w & 0x1f000000) == 0x0a000000) {
    op.shift = static_cast<Shift>((w >> 22) & 3);
    op.distance = (w >> 10) & 63;
    if (op.distance >= bits) return fail("reserved_shift");
    if (w & (1u << 24)) {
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
  if ((w & 0x1f800000) == 0x12000000) {
    if (!LogicalMask(op, w)) return fail("reserved_bitmask");
    if (d == 31 && opc != 3) return fail("stack_pointer_operand");
    constexpr Op ops[] = {Op::kAnd, Op::kOr, Op::kXor, Op::kAnd};
    op.op = ops[opc];
    op.flags = opc == 3;
    return op;
  }
  if ((w & 0xff600000) == 0x9b200000) {
    op.op = (w & 0x8000) ? Op::kMultiplySub : Op::kMultiplyAdd;
    op.left_extension = op.right_extension = {32, !(w & (1u << 23))};
    return op;
  }
  if ((w & 0x7fe00000) == 0x1b000000) {
    op.op = (w & 0x8000) ? Op::kMultiplySub : Op::kMultiplyAdd;
    return op;
  }
  if ((w & 0x1fe0fc00) == 0x1a000000) {
    op.op = (opc & 2) ? Op::kSubCarry : Op::kAddCarry;
    op.flags = opc & 1;
    return op;
  }
  if ((w & 0x3fe00410) == 0x3a400000) {
    op.op = (opc & 2) ? Op::kCompareSub : Op::kCompareAdd;
    op.flags = true;
    op.dst = kRegisters.zero;  // Low bits are flags, never a register write.
    op.fallback_flags = w & 15;
    op.condition = (w >> 12) & 15;
    op.immediate = w & 0x800;
    if (op.immediate) op.value = m;
    return op;
  }
  if ((w & 0x3fe00800) == 0x1a800000) {
    constexpr Op selects[]{Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert,
                           Op::kSelectNegate};
    op.op = selects[((w >> 29) & 2) | ((w >> 10) & 1)];
    op.condition = (w >> 12) & 15;
    return op;
  }
  switch (w & 0x7fe0fc00) {
    case 0x1ac00800:
      op.op = Op::kUDiv;
      return op;
    case 0x1ac00c00:
      op.op = Op::kSDiv;
      return op;
    case 0x1ac02000:
      op.op = Op::kLsl;
      return op;
    case 0x1ac02400:
      op.op = Op::kLsr;
      return op;
    case 0x1ac02800:
      op.op = Op::kAsr;
      return op;
    case 0x1ac02c00:
      op.op = Op::kRor;
      return op;
    case 0x1ac06000:
      op.op = Op::kMaxSigned;
      break;
    case 0x1ac06400:
      op.op = Op::kMaxUnsigned;
      break;
    case 0x1ac06800:
      op.op = Op::kMinSigned;
      break;
    case 0x1ac06c00:
      op.op = Op::kMinUnsigned;
      break;
    default:
      switch (w & 0x7ffffc00) {
        case 0x5ac00000:
          op.op = Op::kRbit;
          return op;
        case 0x5ac01000:
          op.op = Op::kClz;
          return op;
        case 0x5ac01400:
          op.op = Op::kCountLeadingSign;
          return op;
        case 0x5ac00400:
          op.op = Op::kReverse16;
          return op;
        case 0x5ac00800:
          op.op = bits == 64 ? Op::kReverse32 : Op::kRev;
          return op;
        case 0x5ac00c00:
          if (bits == 32) return fail("reserved_reverse");
          op.op = Op::kRev;
          return op;
        case 0x5ac01800:
          op.op = Op::kCtz;
          break;
        case 0x5ac01c00:
          op.op = Op::kPopcount;
          break;
        case 0x5ac02000:
          op.op = Op::kAbs;
          break;
        default:
          return fail("unknown_encoding");
      }
  }
  if (!features.cssc) return fail("requires_cssc");
  return op;
}

native::Decoded Baseline(std::uint32_t word, std::size_t offset) {
  return Decode(word, offset, {});
}
}  // namespace abcd::arm64
