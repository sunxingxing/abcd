// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>

#include "abcd/arm64/decode.h"
#include "abcd/arm64/open_floating.h"
#include "abcd/arm64/open_integer.h"
#include "abcd/arm64/open_transfer.h"
#include "abcd/arm64/open_vector.h"
#include "abcd/arm64/scalable_vector_length.h"
#include "abcd/native/open_paths.h"

namespace abcd::arm64 {
// Check the operands of the direct machine-state lowering against the
// original word. Unsupported forms end the evidence, never the rendering.
// Memory callbacks must implement the same ordered accesses.
// Single-register integer updates. Only compare-exchange reads the old
// destination as an additional input before the indivisible request.
inline bool ScalarAtomicUpdate(const native::Operation& op, bool compare = false) {
  const auto& m = op.memory;
  return op.op == native::Op::kAtomic && op.GeneralData() &&
         (compare ? m.action == native::AtomicAction::kCompareExchange :
                    m.action <= native::AtomicAction::kExchange) && !m.exclusive &&
         !m.pair && !m.combined_pair && !m.unprivileged_request &&
         m.mode == native::AddressMode::kOffset && m.layout == native::StructureLayout::kNone &&
         !m.Authenticated() && m.write_check == ir::WriteCheck::kNone &&
         !m.non_temporal && !m.register_post_index && !m.discard_result && !m.sign &&
         !op.displacement && !op.left_extension.width && !op.right_extension.width &&
         !op.element_bits && !op.flags && !op.distance && !op.immediate &&
         m.stack == (op.left == kRegisters.zero);
}

inline bool MatchesAtomicUpdate(std::uint32_t word, const native::Operation& op) {
  using enum native::AtomicAction;
  using enum native::MemoryOrder;
  constexpr native::AtomicAction actions[]{kAdd, kClear, kXor, kSet, kSignedMax, kSignedMin,
                                           kUnsignedMax, kUnsignedMin, kExchange};
  const unsigned action = (word >> 12) & 15, size = word >> 30;
  if (op.memory.action == kCompareExchange) {
    if ((word & 0x3fa07c00u) != 0x08a07c00u || !ScalarAtomicUpdate(op, true) ||
        op.left != ((word >> 5) & 31) || op.dst != ((word >> 16) & 31) || op.right != (word & 31) ||
        op.memory.bits != (8u << size) || op.bits != (size == 3 ? 64u : 32u)) return false;
    const bool acquire = op.dst != kRegisters.zero && (word & (1u << 22));
    const bool release = word & (1u << 15);
    return op.memory.order == (acquire ? (release ? kAcquireRelease : kAcquire)
                                       : (release ? kRelease : kPlain));
  }
  if ((word & 0x3f200c00u) != 0x38200000u || action >= std::size(actions) ||
      !ScalarAtomicUpdate(op) || op.memory.action != actions[action] ||
      op.left != ((word >> 5) & 31) || op.right != ((word >> 16) & 31) || op.dst != (word & 31) ||
      op.memory.bits != (8u << size) || op.bits != (size == 3 ? 64u : 32u)) return false;
  // Rt == ZR discards the result and suppresses acquire, but not release.
  const bool acquire = op.dst != kRegisters.zero && (word & (1u << 23));
  const bool release = word & (1u << 22);
  return op.memory.order == (acquire ? (release ? kAcquireRelease : kAcquire)
                                     : (release ? kRelease : kPlain));
}

// Scalar LDAR/STLR and ordinary single/pair exclusive accesses.
// Unprivileged transfers require a separate permission contract.
inline bool SynchronizedTransfer(const native::Operation& op) {
  const auto& m = op.memory;
  const bool load = op.op == native::Op::kLoad;
  if ((!load && op.op != native::Op::kStore) || !op.GeneralData() ||
      m.combined_pair || m.mode != native::AddressMode::kOffset ||
      m.layout != native::StructureLayout::kNone || m.Authenticated() ||
      m.write_check != ir::WriteCheck::kNone || m.unprivileged_request ||
      m.non_temporal || m.register_post_index || m.discard_result || m.sign ||
      op.displacement || op.left_extension.width || op.right_extension.width ||
      op.element_bits || op.flags || op.left > 31 || op.dst > 31 ||
      m.stack != (op.left == kRegisters.zero)) return false;
  if (m.pair && (!m.exclusive || (m.bits != 32 && m.bits != 64) ||
                 m.second > 31 || (load && op.dst == m.second))) return false;
  return (m.exclusive && m.order == native::MemoryOrder::kPlain) ||
         m.order == (load ? native::MemoryOrder::kAcquire : native::MemoryOrder::kRelease);
}

inline bool MatchesSynchronizedAccess(std::uint32_t word, const native::Operation& op) {
  if (!SynchronizedTransfer(op)) return false;
  const auto& m = op.memory;
  const bool load = op.op == native::Op::kLoad;
  const unsigned size = word >> 30;
  const unsigned status = op.ConditionalStore() ? m.status : kRegisters.zero;
  if (m.bits != (8u << size) || op.bits != (size == 3 ? 64u : 32u) || status > 31 ||
      (op.ConditionalStore() && (status == op.dst || (m.pair && status == m.second) ||
                                 (!m.stack && status == op.left))))
    return false;
  const unsigned form = m.pair ? 0x08200000u | (m.second << 10) : 0x08007c00u;
  return word == ((size << 30) | form | (m.exclusive ? 0 : 1u << 23) |
                  (load ? 1u << 22 : 0) | (status << 16) |
                  (m.order == native::MemoryOrder::kPlain ? 0 : 1u << 15) |
                  (op.left << 5) | op.dst);
}

inline bool MatchesPlainAccess(std::uint32_t word, const native::Operation& op) {
  using native::AddressMode;
  const auto& access = op.memory;
  const bool vector = word & (1u << 26);
  const unsigned size = word >> 30;
  const bool direction = word & (1u << 22);
  // For a signed scalar load bit 22 selects W vs X, not load vs store.
  // LDPSW instead selects two signed words by size and still needs L=1.
  const bool sign = !vector && (access.pair ? size == 1 : bool(word & (1u << 23)));
  if (access.sign != sign) return false;
  if (sign && (access.pair ? !direction : size == 3 || (size == 2 && direction))) return false;
  if (vector) {
    const auto view = access.bits == 128 ? native::RegisterView::kVectorFull
                                         : native::RegisterView::kVectorLow;
    if (!op.PlainDataTransfer() || op.data_view != view || op.bits != access.bits) return false;
  } else {
    const bool wide = sign ? access.pair || !direction : access.bits == 64;
    if (!op.PlainIntegerTransfer() || op.bits != (wide ? 64u : 32u)) return false;
  }
  if (access.register_post_index || access.discard_result ||
      op.left_extension.width || (access.mode != AddressMode::kRegisterOffset && op.right_extension.width) ||
      access.stack != (op.left == kRegisters.zero) ||
      op.left != ((word >> 5) & 31) || op.dst != (word & 31) ||
      (op.op == native::Op::kLoad) != (sign || direction)) return false;
  const bool load = op.op == native::Op::kLoad;
  auto mode = AddressMode::kOffset;
  std::int64_t displacement;
  if (access.pair) {
    if ((word & 0x3a000000u) != 0x28000000u || size == 3 ||
        access.bits != (vector ? 32u << size : size == 2 ? 64u : 32u) ||
        access.second != ((word >> 10) & 31) || (load && access.second == op.dst)) return false;
    switch ((word >> 23) & 3) {
      case 1: mode = AddressMode::kPostIndex; break;
      case 2: break;
      case 3: mode = AddressMode::kPreIndex; break;
      default: return false;
    }
    const auto scaled = static_cast<int>((word >> 15) & 127);
    displacement = (scaled >= 64 ? scaled - 128 : scaled) * (access.bits / 8);
  } else {
    const bool quad = vector && (word & (1u << 23));
    if (quad && size != 0) return false;
    const auto scale = quad ? 4u : size;
    if (access.bits != (8u << scale)) return false;
    if ((word & 0x3b200c00u) == 0x38200800u) {
      const auto option = (word >> 13) & 7;
      return (option & 2) && access.mode == AddressMode::kRegisterOffset && !op.displacement &&
             !op.subtract_offset &&
             op.right == ((word >> 16) & 31) && op.right_extension.width == ((option & 1) ? 64 : 32) &&
             op.right_extension.sign == bool(option & 4) &&
             op.distance == ((word & 0x1000) ? scale : 0);
    } else if ((word & 0x3b000000u) == 0x39000000u) {
      displacement = ((word >> 10) & 4095) << scale;
    } else {
      if ((word & 0x3b200000u) != 0x38000000u) return false;
      switch ((word >> 10) & 3) {
        case 0: break;
        case 1: mode = AddressMode::kPostIndex; break;
        case 3: mode = AddressMode::kPreIndex; break;
        default: return false;
      }
      displacement = (word >> 12) & 511;
      if (displacement >= 256) displacement -= 512;
    }
  }
  if (!vector && mode != AddressMode::kOffset && !access.stack &&
      (op.left == op.dst || (access.pair && op.left == access.second))) return false;
  return access.mode == mode && op.displacement == displacement;
}

// FMOV copies the selected bits without floating-point conversion. Scalar
// writes clear the top of the vector even when the register numbers match.
// Validate the bit pattern without a host floating-point conversion. The
// exponent starts with the complement of bit 6, then repeats bit 6 up to
// the six low payload bits (two exponent bits and four fraction bits).
inline bool MatchesFloatLiteral(unsigned imm, unsigned width, std::uint64_t value) {
  const unsigned shift = width == 64 ? 48 : width == 32 ? 19 : 6;
  const auto top = std::uint64_t{1} << (width - 2);
  const auto prefix = (imm & 64) ? top - (std::uint64_t{64} << shift) : top;
  return value == ((std::uint64_t{imm >> 7} << (width - 1)) | prefix |
                   (std::uint64_t{imm & 63} << shift));
}

inline bool MatchesBitMove(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  if (op.flags || op.element_bits || op.dst != (word & 31) || op.indexed_right ||
      op.left_extension.width || op.right_extension.width || op.input_element_bits) return false;
  const auto type = (word >> 22) & 3;
  const bool scalar_width = type != 2 && op.bits == (type == 3 ? 16u : type ? 64u : 32u);
  if (op.immediate)
    return (word & 0xff201fe0u) == 0x1e201000u && op.data_view == kVectorLow && scalar_width &&
           MatchesFloatLiteral((word >> 13) & 255, op.bits, op.value);
  if (op.left != ((word >> 5) & 31)) return false;
  if (op.data_view == kVectorLow && op.left_view == kVectorLow) {
    if (!scalar_width) return false;
    if ((word & 0xff3ffc00u) == 0x1e204000u) return true;
    // FCSEL reads Rn regardless of NZCV only for AL/NV or identical inputs.
    return (word & 0xff200c00u) == 0x1e200c00u &&
           (((word >> 12) & 15) >= 14 || ((word >> 16) & 31) == op.left);
  }
  const bool to_vector = word & (1u << 16);
  const auto transfer = [&](unsigned width, native::RegisterView lane) {
    return op.bits == width && op.data_view == (to_vector ? lane : kGeneral) &&
           op.left_view == (to_vector ? kGeneral : lane);
  };
  switch (word & 0xfffefc00u) {
    case 0x9eae0000u: return transfer(64, kVectorHigh);
    case 0x9e660000u: return transfer(64, kVectorLow);
    case 0x1e260000u: return transfer(32, kVectorLow);
    case 0x1ee60000u:
    case 0x9ee60000u: return transfer(16, kVectorLow);
    default: return false;
  }
}

inline bool MatchesBroadcast(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  if (op.flags || op.dst != (word & 31) || op.indexed_right ||
      op.lane_pattern != native::LanePattern::kIndependent) return false;
  if ((word & 0xffe0fc00u) == 0x5e000400u) {
    const unsigned field = (word >> 16) & 31;
    if (!(field & 15)) return false;
    const unsigned size = std::countr_zero(field);
    return !op.immediate && op.data_view == kVectorLow && op.left_view == kVectorFull &&
           op.bits == (8u << size) && op.element_bits == op.bits &&
           op.left == ((word >> 5) & 31) && op.source_lane == (field >> (size + 1));
  }
  if (op.data_view != kVectorFull || op.bits != ((word & (1u << 30)) ? 128 : 64)) return false;
  if (!op.immediate) {
    // DUP from a general register or a lane of the original source.
    if ((word & 0xbfe0f400u) != 0x0e000400u || op.left != ((word >> 5) & 31)) return false;
    const unsigned field = (word >> 16) & 31;
    if (!(field & 15)) return false;
    const unsigned size = std::countr_zero(field);
    if (op.element_bits != (8u << size) || op.element_bits >= op.bits) return false;
    if (word & 0x800)
      return op.left_view == kGeneral && op.source_bits == (size == 3 ? 64 : 32);
    return op.left_view == kVectorFull && op.source_lane == (field >> (size + 1));
  }
  if ((word & 0x9ff80400u) != 0x0f000400u) return false;
  const unsigned imm = ((word >> 11) & 224) | ((word >> 5) & 31);
  const unsigned mode = (word >> 12) & 15;
  const bool invert = word & (1u << 29);
  const bool half = word & 0x800;
  if (mode == 15)
    return !(invert && (half || op.bits == 64)) &&
           op.element_bits == (half ? 16 : invert ? 64 : 32) &&
           MatchesFloatLiteral(imm, op.element_bits, op.value);
  if (half) return false;
  if (mode < 14) return MatchesShiftedVectorImmediate(word, op);
  if (!invert) return op.element_bits == 8 && op.value == imm;
  if (op.element_bits != 64) return false;
  for (unsigned lane = 0; lane < 8; ++lane)
    if (std::uint8_t(op.value >> (8 * lane)) != ((imm >> lane & 1) ? 255 : 0)) return false;
  return true;
}

// PRFM/PRFUM issue hints, not loads. Check the effective-address inputs and
// hint payload without inventing a memory transfer, writeback or fault point.
inline bool MatchesPrefetch(std::uint32_t word, const native::Operation& op,
                            std::optional<std::uint64_t> pc) {
  using enum native::AddressMode;
  using native::Op;
  const auto& m = op.memory;
  const unsigned hint = word & 31;
  if (!op.Prefetch() || op.bits != 64 || !op.GeneralData() || op.dst != kRegisters.zero ||
      op.flags || op.element_bits || op.subtract_offset || m.pair || m.unprivileged_request ||
      m.order != native::MemoryOrder::kPlain || m.layout != native::StructureLayout::kNone)
    return false;
  if (m.mode == kLiteral) {
    if (!pc || (*pc & 3) || op.op != Op::kPrefetch || op.distance || hint >= 24 ||
        m.prefetch_code != hint || (word >> 24) != 0xd8u) return false;
    const auto imm = (word >> 5) & 0x7ffffu;
    const auto delta = (std::int64_t(imm ^ 0x40000u) - 0x40000) * 4;
    return op.symbolic_pc ? op.displacement == delta
                          : !op.displacement && op.value == *pc + static_cast<std::uint64_t>(delta);
  }
  if (op.symbolic_pc || op.left != ((word >> 5) & 31) ||
      m.stack != (op.left == kRegisters.zero)) return false;
  if ((word & 0xffe00c00u) == 0xf8a00800u) {
    const auto option = (word >> 13) & 7;
    const bool scaled = word & 0x1000;
    if (!(option & 2) || op.displacement || op.right != ((word >> 16) & 31)) return false;
    if (hint >= 24) {
      // Range metadata is a separate register value, not an address index.
      const unsigned code = ((word >> 10) & 0x20) | ((word >> 9) & 0x18) | (hint & 7);
      return op.op == Op::kRangePrefetch && m.mode == kOffset && m.prefetch_code == code;
    }
    return op.op == Op::kPrefetch && m.mode == kRegisterOffset && m.prefetch_code == hint &&
           op.distance == (scaled ? 3 : 0) && op.right_extension.width == ((option & 1) ? 64 : 32) &&
           op.right_extension.sign == bool(option & 4);
  }
  if (m.mode != kOffset || op.op != Op::kPrefetch || m.prefetch_code != hint) return false;
  if ((word & 0xffc00000u) == 0xf9800000u)
    return hint <= 24 && op.displacement == std::int64_t((word >> 10) & 4095) * 8;
  return (word & 0xffe00c00u) == 0xf8800000u && hint < 24 &&
         op.displacement == std::int64_t(((word >> 12) & 511) ^ 256) - 256;
}

inline bool MatchesLiteralLoad(std::uint32_t word, const native::Operation& op, std::uint64_t pc) {
  const unsigned kind = word >> 30;
  if ((word & 0x3b000000u) != 0x18000000u || kind == 3 || (pc & 3) ||
      !op.PlainLiteralLoad() || op.flags || op.distance ||
      op.element_bits || op.dst != (word & 31)) return false;
  // Reconstruct the signed, scaled displacement from the original word.
  const auto imm = (word >> 5) & 0x7ffffu;
  const auto delta = (std::int64_t(imm ^ 0x40000u) - 0x40000) * 4;
  if (op.symbolic_pc ? op.displacement != delta
                     : op.displacement || op.value != pc + static_cast<std::uint64_t>(delta)) return false;
  if (word & (1u << 26)) {
    const auto view = kind == 2 ? native::RegisterView::kVectorFull : native::RegisterView::kVectorLow;
    return op.data_view == view && op.bits == (32u << kind) &&
           op.memory.bits == op.bits && !op.memory.sign;
  }
  return op.GeneralData() && op.bits == (kind ? 64u : 32u) &&
         op.memory.bits == (kind == 1 ? 64u : 32u) && op.memory.sign == (kind == 2);
}

// Reconstruct the scalar forms from the normalized count, not from the
// current vector length. Even a zero multiplier or XZR requires access.
inline bool MatchesScalableCount(std::uint32_t word, const native::Operation& op) {
  if (!op.ScalarScalableCount() || !op.GeneralData() || op.bits != 64 ||
      op.left_view != native::RegisterView::kGeneral || op.flags || op.immediate ||
      op.symbolic_pc || op.register_target || op.destination_stack || op.right_stack ||
      op.dst > kRegisters.zero || op.left > kRegisters.zero || op.value > 31 ||
      op.element_bits < 8 || op.element_bits > 64 ||
      !std::has_single_bit(unsigned(op.element_bits))) return false;
  const bool add = op.op == native::Op::kScalableLengthAdd;
  const auto scale = op.displacement;
  if (op.value == 31 && scale >= -32 && scale <= 31) {
    const auto operands = ((static_cast<unsigned>(scale) & 63u) << 5) | op.dst;
    if (!add && !op.left_stack && op.element_bits == 8 && word == (0x04bf5000u | operands))
      return true;  // RDVL
    if (add && op.dst != kRegisters.zero && op.left_stack == (op.left == kRegisters.zero) &&
        (op.element_bits == 8 || op.element_bits == 64)) {
      const auto opcode = op.element_bits == 8 ? 0x04205000u : 0x04605000u;
      if (word == (opcode | (op.left << 16) | operands)) return true;  // ADDVL, ADDPL
    }
  }
  // CNT, INC and DEC use an unsigned multiplier minus one. In the
  // updating forms the destination is also the input, including XZR.
  if (op.left_stack || !scale || scale < -16 || scale > 16 ||
      (add ? op.left != op.dst : scale < 0)) return false;
  const auto opcode = !add ? 0x0420e000u : scale < 0 ? 0x0430e400u : 0x0430e000u;
  const auto size = std::countr_zero(unsigned(op.element_bits)) - 3;
  const auto multiplier = static_cast<unsigned>(scale < 0 ? -scale : scale);
  return word == (opcode | (size << 22) | ((multiplier - 1) << 16) | (op.value << 5) | op.dst);
}

// Invert the normalized lane and memory widths. Signed widening loads
// complement both fields. The mask does not change the address stride.
inline bool MatchesScalableVector(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  using enum native::RegisterView;
  if (op.element_bits < 8 || op.element_bits > 64 || !std::has_single_bit(unsigned(op.element_bits)) ||
      op.left > 31 || op.dst > 31 || op.left_view != kGeneral || op.destination_stack ||
      op.right_stack || op.immediate || op.symbolic_pc || op.register_target) return false;
  const auto lane = unsigned(std::countr_zero(unsigned(op.element_bits)) - 3);
  const auto operands = (op.left << 5) | op.dst;
  if (op.ScalableWhile()) {
    if (op.dst >= 16 || op.right > 31 || op.left_stack || !op.flags ||
        op.data_view != kScalablePredicate || (op.bits != 32 && op.bits != 64)) return false;
    return word == (0x25200400u | (lane << 22) | (op.right << 16) |
                    (op.bits == 64 ? 1u << 12 : 0) | (op.unsigned_integer ? 1u << 11 : 0) |
                    (op.op == kScalableWhileLessEqual ? 16u : 0) | operands);
  }
  if (op.data_view != kScalableVector || op.flags || op.bits) return false;
  if (op.op == kScalableBroadcast)
    return op.left_stack == (op.left == kRegisters.zero) && word == (0x05203800u | (lane << 22) | operands);
  const auto& m = op.memory;
  if (!op.ScalableVectorMemory() || op.left_stack || op.right >= 8 ||
      m.stack != (op.left == kRegisters.zero) || m.mode != native::AddressMode::kRuntimeScaled ||
      m.pair || m.combined_pair || m.layout != native::StructureLayout::kNone || m.discard_result ||
      m.non_temporal || m.register_post_index || op.displacement < -8 || op.displacement > 7 ||
      m.bits < 8 || m.bits > op.element_bits || !std::has_single_bit(unsigned(m.bits)) ||
      (m.sign && (op.WritesMemory() || m.bits == op.element_bits))) return false;
  const auto memory = unsigned(std::countr_zero(unsigned(m.bits)) - 3);
  const auto divisor = 8u << (lane - memory);
  const auto limits = std::bit_cast<native::ScaledByteLimits>(op.value);
  const auto encoding = (op.ReadsMemory() ? 0xa400a000u : 0xe400e000u) |
                        (memory << 23) | (lane << 21) | ((unsigned(op.displacement) & 15) << 16) |
                        (op.right << 10) | operands;
  return word == (m.sign ? encoding ^ 0x01e00000u : encoding) &&
         limits.minimum == kMinScalableVectorBits / divisor && limits.maximum == kMaxScalableVectorBits / divisor &&
         ir::MatchesPredicatedTransfer(native::NativePhase::ProjectBoth(op), op.ReadsMemory(), m.bits / 8);
}

inline bool MatchesHintOrBarrier(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if (op.flags || op.register_target || !op.GeneralData() || op.element_bits) return false;
  if (op.SystemHint()) {
    if (op.bits != 64 || op.dst != kRegisters.zero || op.immediate || op.identity_write) return false;
    switch (op.op) {
      case Op::kClearBranchHistory: return !op.value && word == 0xd50322dfu;
      case Op::kStorePriorityHint: return !op.value && word == 0xd503269fu;
      case Op::kSharedUpdateHint: return op.value < 2 && word == (0xd503265fu | (op.value << 5));
      case Op::kStoreSharedHint: return op.value < 2 && word == (0xd503261fu | (op.value << 5));
      default: return false;  // BTI requires the landing address.
    }
  }
  if (op.ExecutionHint() || op.OrderedHint()) {
    if (op.bits != 64 || op.dst != kRegisters.zero || op.value) return false;
    switch (op.op) {
      case Op::kYieldHint: return word == 0xd503203fu;
      case Op::kSendEvent: return word == 0xd503209fu;
      case Op::kSendLocalEvent: return word == 0xd50320bfu;
      case Op::kDataGatheringHint: return word == 0xd50320dfu;
      case Op::kConsumptionOfSpeculativeDataBarrier: return word == 0xd503229fu;
      default: return false;
    }
  }
  if (op.op == Op::kDataSyncBarrierNonXS)
    return op.bits == 64 && op.dst == kRegisters.zero && op.value < 4 &&
           word == (0xd503323fu | (op.value << 10));
  if (op.bits || op.value > 15) return false;
  switch (op.op) {
    case Op::kDataMemoryBarrier:
      return (op.value & 3) && word == (0xd50330bfu | (op.value << 8));
    case Op::kDataSyncBarrier:
      // Options 0 and 4 denote the two speculative store bypass barriers.
      return ((op.value & 3) || op.value == 0 || op.value == 4) &&
             word == (0xd503309fu | (op.value << 8));
    case Op::kInstructionSyncBarrier: return op.value == 15 && word == 0xd5033fdfu;
    case Op::kSpeculationBarrier: return !op.value && word == 0xd50330ffu;
    default: return false;
  }
}

inline bool MatchesStateStep(std::uint32_t word, const native::Operation& op,
                             std::optional<std::uint64_t> pc = {},
                             std::optional<std::size_t> image_function = {}) {
  using native::Op;
  const bool pc_operand = (word & 0x1f000000u) == 0x10000000u ||
                          ((op.AccessesMemory() || op.Prefetch()) &&
                           op.memory.mode == native::AddressMode::kLiteral);
  if (op.symbolic_pc != (image_function.has_value() && pc_operand) ||
      (op.symbolic_pc && op.value != *image_function)) return false;
  if (op.TransformsLink() || op.left_stack || op.right_stack) return false;
  if (op.destination_stack && (!op.LogicalStackWrite() || op.dst != kRegisters.zero ||
      op.flags || (word & 0x1f800000u) != 0x12000000u)) return false;
  if (op.Prefetch()) return MatchesPrefetch(word, op, pc);
  if (op.ExecutionHint() || op.Barrier() || op.SystemHint()) return MatchesHintOrBarrier(word, op);
  if (op.op == Op::kClearExclusive)
    return !op.flags && op.value <= 15 && word == (0xd503305fu | (op.value << 8));
  if (op.PlainReturn())
    return !op.flags && op.bits == 64 && !op.immediate && !op.register_target &&
           op.left_view == native::RegisterView::kGeneral && op.left <= kRegisters.zero &&
           word == (0xd65f0000u | (op.left << 5));
  if (op.AccessesMemory()) {
    if (op.op == Op::kAtomic) return MatchesAtomicUpdate(word, op);
    if (op.memory.layout != native::StructureLayout::kNone) return MatchesStructure(word, op);
    if (op.memory.mode == native::AddressMode::kLiteral) return pc && MatchesLiteralLoad(word, op, *pc);
    if (op.memory.exclusive || op.memory.order != native::MemoryOrder::kPlain)
      return MatchesSynchronizedAccess(word, op);
    return !op.flags && MatchesPlainAccess(word, op);
  }
  if (op.op == Op::kBitMove) return MatchesBitMove(word, op);
  if (op.op == Op::kBroadcast) return MatchesBroadcast(word, op);
  if (FusedFloatingStep(op)) return MatchesFusedFloating(word, op);
  if (PackedFloatingBinary(op)) return MatchesPackedFloatingBinary(word, op);
  if (PackedSquareRoot(op)) return MatchesPackedSquareRoot(word, op);
  if (FloatingMaskStep(op)) return MatchesFloatingMask(word, op);
  if (PackedPrecisionChange(op)) return MatchesPrecisionChange(word, op);
  if (ConversionLanes(op)) return MatchesConversionLanes(word, op);
  if (op.element_bits) return MatchesPackedInteger(word, op);
  if (op.op == Op::kCrc32 || op.op == Op::kCrc32Castagnoli) {
    // Only the data operand can be 64-bit. Both result and accumulator are W.
    const auto width = 8u << ((word >> 10) & 3);
    const auto encoding = op.op == Op::kCrc32 ? 0x1ac04000u : 0x1ac05000u;
    return (word & 0x7fe0f000u) == encoding && (word >> 31) == (width == 64) &&
           op.bits == 32 && op.source_bits == width && op.GeneralData() &&
           op.left_view == native::RegisterView::kGeneral && !op.flags && !op.immediate &&
           !op.left_extension.width && !op.right_extension.width && !op.distance &&
           op.dst == (word & 31) && op.left == ((word >> 5) & 31) && op.right == ((word >> 16) & 31);
  }
  if ((word & 0x7f000000u) == 0x1e000000u) return MatchesScalarFloating(word, op);
  if ((word & 0x1f000000u) == 0x10000000u)
    return pc && !op.flags && op.GeneralData() && MatchesAddress(word, op, *pc);
  if (op.bits != ((word >> 31) ? 64u : 32u) || !op.GeneralData()) return false;
  if ((word & 0x3fe00410u) == 0x3a400000u) return MatchesConditionalCompare(word, op);
  if (op.dst != (word & 31) ||
      (op.dst == kRegisters.zero && !op.AdjustsStack() && !op.flags)) return false;
  if (op.op == Op::kOr && op.left == kRegisters.zero && !op.flags && !op.immediate &&
      !op.distance && op.shift == native::Shift::kLeft && !op.left_extension.width &&
      !op.right_extension.width && op.left_view == native::RegisterView::kGeneral &&
      MatchesFoldedCopy(word, op.bits, op.dst, op.right)) return true;
  if ((word & 0x7f000000u) == 0x1b000000u) return MatchesProduct(word, op);
  if (op.left_extension.width) return false;
  if ((word & 0x1fe00000u) == 0x0b200000u || (word & 0x1f800000u) == 0x11000000u)
    return MatchesStackArithmetic(word, op);
  if (op.right_extension.width) return false;
  if ((word & 0x7fa00000u) == 0x13800000u) return MatchesExtract(word, op);
  if ((word & 0x7fff0000u) == 0x5ac00000u) return MatchesUnaryStep(word, op);
  if ((word & 0x1f800000u) == 0x12000000u) return MatchesLogicalMask(word, op);
  if ((word & 0x1f800000u) == 0x13000000u) return MatchesFieldTransfer(word, op);
  if ((word & 0x1f000000u) == 0x1a000000u) return MatchesRegisterStep(word, op);
  // Logical shifted registers encode flag publication in opc, separately
  // from inversion of the shifted input. TST discards Rd but still sets NZCV.
  if (!op.immediate && (word & 0x1f000000u) == 0x0a000000u) {
    const auto kind = (word >> 29) & 3;
    const bool invert = word & (1u << 21);
    const auto expected = kind == 1 ? (invert ? Op::kOrNot : Op::kOr)
                        : kind == 2 ? (invert ? Op::kXorNot : Op::kXor)
                                    : (invert ? Op::kAndNot : Op::kAnd);
    if (op.op == Op::kConstant) {
      const auto left = (word >> 5) & 31, right = (word >> 16) & 31;
      const auto distance = (word >> 10) & 63;
      if (op.flags || kind == 3 || distance >= op.bits) return false;
      // A shift preserves zero, but only a zero distance proves equality
      // for arbitrary initial register values.
      const bool same = left == right && (!distance || left == kRegisters.zero);
      const bool zero = right == kRegisters.zero;
      if (!kind)
        return !op.value && (left == kRegisters.zero || (invert ? same : zero));
      if (invert)
        return op.value == (op.bits == 32 ? UINT32_MAX : UINT64_MAX) &&
               (kind == 1 ? zero : same);
      return !op.value && same && (kind == 2 || zero);
    }
    return op.flags == (kind == 3) && op.op == expected && op.left == ((word >> 5) & 31) &&
           op.right == ((word >> 16) & 31) && op.distance == ((word >> 10) & 63) &&
           op.distance < op.bits && unsigned(op.shift) == ((word >> 22) & 3);
  }
  if (op.flags && op.op != Op::kAdd && op.op != Op::kSub) return false;
  if ((word & 0x7f800000u) == 0x72800000u) {
    const auto shift = ((word >> 21) & 3) * 16;
    return op.op == Op::kInsert && op.distance == shift && shift < op.bits &&
           op.value == (std::uint64_t{(word >> 5) & 65535} << shift);
  }
  // Shifted operands name ZR, not SP. Do not accept an immediate, a
  // normalized copy from another encoding or a narrowed shift count.
  if (!op.immediate && (word & 0x1f200000u) == 0x0b000000u)
    return op.flags == bool(word & (1u << 29)) &&
           op.op == ((word & (1u << 30)) ? Op::kSub : Op::kAdd) &&
           op.left == ((word >> 5) & 31) && op.right == ((word >> 16) & 31) &&
           op.distance == ((word >> 10) & 63) && op.distance < op.bits &&
           op.shift != native::Shift::kRotate && unsigned(op.shift) == ((word >> 22) & 3);
  if (op.op == Op::kConstant && (word & 0x3f800000u) == 0x12800000u) {
    const auto shift = ((word >> 21) & 3) * 16;
    if (shift >= op.bits) return false;
    auto value = std::uint64_t{(word >> 5) & 65535} << shift;
    if (!(word & (1u << 30))) value = ~value;
    return op.value == (op.bits == 32 ? std::uint32_t(value) : value);
  }
  return false;
}

// Validate the original predicate and its physical edge, independently of
// structured polarity, lexical order and short-circuit grouping.
inline bool MatchesControlStep(std::uint32_t word, std::size_t site, const native::Point& point,
                               std::span<const native::Point> graph = {}, bool taken_exit = false) {
  using native::Op;
  if (!point.operation) return false;
  const auto& op = *point.operation;
  if (op.op == Op::kNop) {
    if (!op.identity_write) return word == 0xd503201fu;
    // Reconstruct a full X-register identity independently of the lift.
    // W writes clear upper bits. Exclude SP, flag writes and symbolic operands.
    if (op.bits != 64 || op.flags || op.dst >= kRegisters.zero || !op.GeneralData() ||
        op.symbolic_pc || op.relocated_call || op.destination_stack) return false;
    return MatchesFoldedCopy(word, op.bits, op.dst, op.dst);
  }
  if (op.PlainReturn()) return MatchesStateStep(word, op);
  if (op.register_target || op.TransformsLink() || op.flags) return false;
  const auto edge = [&](unsigned bits, unsigned shift) {
    const auto sign = std::int64_t{1} << (bits - 1);
    const auto encoded = (word >> shift) & (2 * sign - 1);
    const auto delta = (encoded ^ sign) - sign;
    if (op.displacement != 4 * delta) return false;
    if (taken_exit)
      return site < graph.size() && point.target >= graph.size() && op.op != Op::kBranch &&
             (delta < 0 ? std::size_t(-delta) > site : std::size_t(delta) >= graph.size() - site);
    if (!graph.empty() && (point.target >= graph.size() || !graph[point.target].operation)) return false;
    const auto target = graph.empty() ? point.target : graph[point.target].Word(point.target);
    return delta < 0 ? target <= site && site - target == std::size_t(-delta)
                     : target >= site && target - site == std::size_t(delta);
  };
  if (op.op == Op::kBranch)
    return (word & 0xfc000000u) == 0x14000000u && edge(26, 0);
  if (op.op == Op::kConditional)
    return (word & 0xff000010u) == 0x54000000u && op.condition < 14 &&
           op.condition == (word & 15) && edge(19, 5);
  if (op.bits != ((word >> 31) ? 64u : 32u) || op.left != (word & 31) ||
      op.left_view != native::RegisterView::kGeneral) return false;
  const bool nonzero = word & (1u << 24);
  if ((word & 0x7e000000u) == 0x34000000u)
    return op.op == (nonzero ? Op::kNonzero : Op::kZero) && edge(19, 5);
  return (word & 0x7e000000u) == 0x36000000u &&
         op.op == (nonzero ? Op::kBitSet : Op::kBitClear) &&
         op.value == (((word >> 26) & 32) | ((word >> 19) & 31)) && edge(14, 5);
}

// One witness per emitted memory statement. A plain pair is a single
// primitive with two ordered fault points. No load result or base update
// may be published until the primitive has returned both values.
class OpenMemoryOrder {
 public:
  explicit OpenMemoryOrder(const native::Operation& op) : op_(op) {}
  static bool Supports(const native::Operation& op) {
    return op.PlainDataTransfer() || op.PlainLiteralLoad() || PlainStructure(op) ||
           SynchronizedTransfer(op) || ScalarAtomicUpdate(op);
  }

  void Site(std::uint64_t pc, unsigned count) {
    if (pc_ || issued_ || next_ || count != op_.TransferSequence().count) valid_ = false;
    pc_ = pc;
  }
  bool At(std::uint64_t pc) const { return valid_ && pc_ == pc; }

  void StoreInput(unsigned id) {
    if (issued_ || op_.op != native::Op::kStore || next_ >= Count() || Register(next_) != id)
      valid_ = false;
    else ++next_;
  }
  void IssueAtomic(unsigned base, native::AtomicAction action, unsigned input,
                   unsigned bits, native::MemoryOrder order, std::optional<unsigned> expected = {}) {
    const bool compare = expected.has_value();
    if (!ScalarAtomicUpdate(op_, compare) || (compare && *expected != op_.dst) ||
        base != op_.left || input != op_.right ||
        action != op_.memory.action || bits != op_.memory.bits || issued_ ||
        native::VerifyMemoryRequest(op_, true, 1, bits / 8, {order, false, true, false, compare}) !=
            native::MemoryWitness::kOrdered) {
      valid_ = false;
      return;
    }
    issued_ = ordered_ = true;
    SkipDiscarded();
  }
  void Issue(bool load, unsigned bits, bool pair, ir::TransferProtocol protocol = {}) {
    if (op_.op == native::Op::kAtomic || protocol.atomic_update ||
        issued_ || op_.memory.layout != native::StructureLayout::kNone ||
        !Supports(op_) || load != op_.ReadsMemory() ||
        protocol.order != op_.memory.order || protocol.exclusive != op_.memory.exclusive ||
        protocol.exclusive_pair != (pair && protocol.exclusive) ||
        bits != op_.memory.bits || pair != op_.memory.pair || (!load && next_ != Count())) {
      valid_ = false;
      return;
    }
    issued_ = true;
    // Count() describes register occurrences. Request shape follows the
    // emitted primitive, independently checked against the lifted effects.
    const bool combined = protocol.exclusive_pair && !load;
    const auto witness = native::VerifyMemoryRequest(op_, load, combined ? 1 : Count(),
                                                     (bits / 8) * (combined ? 2 : 1), protocol);
    if (witness == native::MemoryWitness::kMismatch) valid_ = false;
    ordered_ = witness == native::MemoryWitness::kOrdered;
    SkipDiscarded();
  }
  // TransferStructure borrows the raw register bank. On normal completion
  // it publishes the entire group. On a fault it publishes no loads and
  // exactly the preceding store prefix, independent of register wrapping.
  void Structure(bool load, native::StructureLayout layout, unsigned bits, unsigned element,
                 unsigned registers, unsigned first, unsigned lane) {
    if (!PlainStructure(op_) || issued_ || next_ || !pc_ || load != op_.ReadsMemory() ||
        layout != op_.memory.layout || bits != op_.bits || element != op_.memory.bits ||
        registers != op_.register_count || first != op_.dst ||
        lane != (load ? op_.destination_lane : op_.source_lane)) {
      valid_ = false;
      return;
    }
    const auto sequence = native::StructureSequence(layout, bits, element, registers);
    const auto witness = native::VerifyMemoryRequest(op_, load, sequence.count, sequence.step_bytes);
    if (witness == native::MemoryWitness::kMismatch) valid_ = false;
    ordered_ = witness == native::MemoryWitness::kOrdered;
    issued_ = true;
    next_ = sequence.count;
  }
  void Publish(unsigned half, unsigned id) {
    if (!issued_ || updated_ || !op_.ReadsMemory() || next_ >= Count() ||
        half != next_ || Register(next_) != id) {
      valid_ = false;
      return;
    }
    ++next_;
    SkipDiscarded();
  }
  void PublishStatus(unsigned id) {
    if (!issued_ || status_ || !op_.ConditionalStore() || id != op_.memory.status ||
        id == kRegisters.zero) valid_ = false;
    status_ = true;
  }
  void Writeback(unsigned base) {
    if (!issued_ || updated_ || next_ != Count() || base != op_.left) valid_ = false;
    updated_ = true;
  }
  bool Complete(const native::Operation& op) const {
    return &op == &op_ && valid_ && issued_ && next_ == Count() && updated_ == op_.memory.Writeback() &&
           status_ == (op_.ConditionalStore() && op_.memory.status != kRegisters.zero);
  }
  bool Ordered() const { return ordered_ && Complete(op_); }

 private:
  unsigned Count() const {
    return op_.memory.layout == native::StructureLayout::kNone
        ? (op_.memory.pair ? 2 : 1) : op_.TransferSequence().count;
  }
  unsigned Register(unsigned half) const { return half ? op_.memory.second : op_.dst; }
  void SkipDiscarded() {
    // V31 is writable. Only an integer load into ZR discards a result.
    if (op_.GeneralData() && op_.ReadsMemory())
      while (next_ < Count() && Register(next_) == kRegisters.zero) ++next_;
  }
  const native::Operation& op_;
  std::optional<std::uint64_t> pc_;
  unsigned next_ = 0;
  bool valid_ = true, issued_ = false, updated_ = false, ordered_ = false, status_ = false;
};

// Borrow one immutable graph for the entire emission. The only way to mark
// a request is to bind it and validate the original instruction here.
class OpenStateChecks {
 public:
  OpenStateChecks(artifact::Bytes bytes, std::span<const native::Point> graph,
                  std::optional<std::uint64_t> base = {},
                  std::span<const native::LayoutRange> ranges = {},
                  std::optional<std::size_t> image_function = {}, bool range_exit = false,
                  std::size_t fragmented = 0, std::size_t taken = 0)
      : bytes_(bytes), graph_(graph), base_(base), image_function_(image_function), order_(graph, ranges),
        fragmented_(fragmented), taken_(taken), range_(range_exit) {
    const auto words = bytes.size() / 4;
    if (taken || range_exit) {
      if (fragmented || bytes.size() % 4 || taken > graph.size() ||
          graph.size() - taken != words + range_exit) return;
      steps_.resize(words);
    } else if (words >= graph.size() && (!fragmented || !(bytes.size() % 4))) {
      steps_.resize(graph.size());
    }
  }
  // A synthetic taken target carries the physical source offset, never
  // its own PC. Bind the emitted edge to the predicate, even in reordered blocks.
  std::optional<std::uint64_t> TakenExit(std::size_t site) {
    if (!taken_ || site < steps_.size() + range_ || site >= graph_.size() ||
        !graph_[site].operation) return {};
    const auto& exit = *graph_[site].operation;
    const auto source = exit.value / 4;
    if (exit.op != native::Op::kRegionExit || !exit.immediate || exit.register_target ||
        exit.value % 4 || !UnseenInstruction(source) || graph_[source].target != site ||
        !native::Branch(graph_[source].operation->op) ||
        exit.displacement != graph_[source].operation->displacement || !order_.Consume(site)) return {};
    steps_[source].state = native::OpenStep::kMatched;
    return Pc(source);
  }
  bool ConsumeRangeExit(std::size_t site, bool fallthrough = false) {
    if (!range_ || !base_ || !site || site != steps_.size() || site >= graph_.size() ||
        !graph_[site].operation || graph_[site].operation->op != native::Op::kRegionExit ||
        graph_[site].operation->immediate || graph_[site].operation->register_target ||
        graph_[site].Word(site) != site || handoff_ || !graph_[site - 1].operation) return false;
    const auto op = graph_[site - 1].operation->op;
    if (fallthrough ? (op == native::Op::kCall || op == native::Op::kSupervisorCall ||
                       !ir::HasNext(native::LocalPath(op)) || site > (UINT64_MAX - *base_) / 4)
                    : !steps_[site - 1].CanHandOff(op)) return false;
    if (!order_.Consume(site)) return false;
    fallthrough_ = fallthrough;
    handoff_ = true;
    return true;
  }
  template<class Emit>
  bool Request(std::size_t site, const artifact::ReadingCall& call, Emit&& emit) {
    if (!UnseenInstruction(site)) return false;
    const auto event = native::BindOpenTransfer(graph_, site, call, *base_, kRegisters, image_function_.has_value());
    const auto scope = range_ && site + 1 == steps_.size()
                           ? ResumeScope::kRangeEnd : ResumeScope::kLocal;
    if (!event || !VerifyOpenRequest(bytes_, *base_, call.offset, *event, scope)) return false;
    OpenRequestEmission witness(*event, image_function_.has_value(), scope);
    emit(*event, witness);
    if (!witness.Complete()) {
      // Once an incorrect request has been emitted, a later retry cannot
      // erase its observable effects or recover the original prefix.
      steps_.clear();
      evidence_ = {};
      return false;
    }
    if (order_.Consume(site)) {
      MarkLocal(site, true);
      steps_[site].boundary = event->resume ? native::OpenStep::Boundary::kInvoke
                                            : native::OpenStep::Boundary::kTail;
    }
    return true;
  }
  // Access permission precedes both bit transfers and floating arithmetic.
  // The latter additionally needs the floating status and trap contract.
  static bool NeedsVectorAccess(const native::Operation& op) {
    return op.op == native::Op::kBitMove || op.op == native::Op::kBroadcast ||
           PackedIntegerStep(op) || FloatingStep(op) ||
           (!op.GeneralData() && OpenMemoryOrder::Supports(op));
  }
  void Record(std::size_t site, const OpenMemoryOrder* memory = nullptr,
              std::optional<std::uint64_t> vector_check = {}) {
    if (steps_.empty()) return;
    if (!order_.Consume(site)) return;
    const auto& point = graph_[site];
    if (!ValidWord(site) || !point.operation) return;
    const auto& op = *point.operation;
    if (memory ? !memory->Complete(op) : op.AccessesMemory()) return;
    if (native::Branch(op.op) || op.op == native::Op::kCall || op.op == native::Op::kTailCall) return;
    const auto pc = base_ && point.Word(site) <= (UINT64_MAX - *base_) / 4
                        ? std::optional{Pc(site)} : std::nullopt;
    if (memory && (!pc || !memory->At(*pc))) return;
    if (vector_check && (vector_check != pc || !NeedsVectorAccess(op))) return;
    if (!vector_check && ((memory && NeedsVectorAccess(op)) || PackedIntegerStep(op) ||
                         FloatingStep(op))) return;
    if (MatchesStateStep(Word(site), op, pc, image_function_)) {
      MarkLocal(site, false, vector_check.has_value(), memory && memory->Ordered());
      steps_[site].floating_checked = vector_check && FloatingStep(op);
    }
  }
  // A pointer transform is a local machine event, never a call. Match the
  // operand roles independently of the decoder before recording its effect.
  static bool MatchesPointer(std::uint32_t word, const native::Operation& op) {
    using enum native::PointerAction;
    constexpr auto zero = kRegisters.zero;
    if (op.op != native::Op::kPointerTransform || op.TransformsLink() ||
        op.bits != 64 || op.flags || op.register_target || op.left_stack ||
        op.destination_stack || op.left > zero || op.right > zero || op.dst > zero)
      return false;
    const auto action = op.pointer_action;
    const bool scratch = op.dst == 17 && op.left == 17 && op.right == 16 && !op.right_stack;
    if (scratch && (word & 0xffffff3fu) == 0xd503211fu) {
      constexpr native::PointerAction actions[]{
          kSignCodeA, kSignCodeB, kAuthenticateCodeA, kAuthenticateCodeB};
      return action == actions[(word >> 6) & 3] &&
             op.extra == (op.conditional_second_modifier ? 15 : zero);
    }
    if (op.conditional_second_modifier) return false;
    if (op.extra != zero) {
      if (!scratch || op.extra != 15) return false;
      switch (action) {
        case kSignCodeA: return word == 0xdac18bfeu;
        case kSignCodeB: return word == 0xdac18ffeu;
        case kAuthenticateCodeA: return word == 0xdac1bbfeu;
        case kAuthenticateCodeB: return word == 0xdac1bffeu;
        default: return false;
      }
    }
    if (action == kGenericCode)
      return op.right_stack == (op.right == zero) &&
             word == (0x9ac03000u | (op.right << 16) | (op.left << 5) | op.dst);
    if (op.left != op.dst || (op.right_stack && op.right != zero)) return false;
    if (action == kStripCode || action == kStripData) {
      if (op.right_stack || op.right != zero) return false;
      if (word == 0xd50320ffu) return action == kStripCode && op.dst == 30;
      return word == ((action == kStripCode ? 0xdac143e0u : 0xdac147e0u) | op.dst);
    }
    constexpr native::PointerAction actions[]{
        kSignCodeA, kSignCodeB, kSignDataA, kSignDataB,
        kAuthenticateCodeA, kAuthenticateCodeB, kAuthenticateDataA, kAuthenticateDataB};
    const auto code = (word >> 10) & 7u;
    const auto no_modifier = op.right == zero && !op.right_stack;
    return action == actions[code] &&
           word == (0xdac10000u | (no_modifier ? 0x2000u : 0u) |
                    (code << 10) | (op.right << 5) | op.dst);
  }
  struct PointerEvent { std::uint64_t pc; std::uint32_t word; };
  std::optional<PointerEvent> Pointer(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto word = Word(site);
    if (!MatchesPointer(word, *graph_[site].operation) || !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kPointer;
    return PointerEvent{Pc(site), word};
  }
  // Stack link operations are opaque machine primitives. Match their
  // original encoding before exposing a request. A combined return never
  // commits a new link register and never resumes at the next word.
  struct LinkEvent { std::uint64_t pc; std::uint32_t word; bool returns; };
  std::optional<LinkEvent> StackLink(std::size_t site) {
    using enum native::PointerAction;
    if (!UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    const bool returns = op.op == native::Op::kReturn;
    const bool sign = op.pointer_action == kSignCodeA || op.pointer_action == kSignCodeB;
    const bool key_b = op.pointer_action == kSignCodeB || op.pointer_action == kAuthenticateCodeB;
    if (op.link_modifier != native::LinkModifier::kStack || !op.right_stack ||
        op.left_stack || op.destination_stack || op.flags || op.register_target ||
        op.bits != 64 || op.left != kRegisters.link || op.right != kRegisters.zero ||
        op.dst != (returns ? kRegisters.zero : kRegisters.link) ||
        (!returns && op.op != native::Op::kPointerTransform) || (returns && sign) ||
        (!sign && op.pointer_action != kAuthenticateCodeA && op.pointer_action != kAuthenticateCodeB))
      return {};
    const auto expected = returns ? (key_b ? 0xd65f0fffu : 0xd65f0bffu)
                                  : (sign ? 0xd503233fu : 0xd50323bfu) | (key_b ? 64u : 0u);
    if (Word(site) != expected || !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kLink;
    return LinkEvent{Pc(site), expected, returns};
  }
  struct SystemEvent { std::uint64_t pc; std::uint32_t word; };
  std::optional<SystemEvent> SystemRegisterAccess(std::size_t site);

  std::optional<SystemEvent> ScalableVector(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto word = Word(site);
    const auto& op = *graph_[site].operation;
    if (!MatchesScalableVector(word, op) || !order_.Consume(site)) return {};
    MarkLocal(site, false, false, op.ScalableVectorMemory());
    steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
    return SystemEvent{Pc(site), word};
  }

  std::optional<SystemEvent> ScalableCount(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto word = Word(site);
    if (!MatchesScalableCount(word, *graph_[site].operation) || !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
    return SystemEvent{Pc(site), word};
  }

  // The host may block or trap. Only a normal wakeup reaches the successor.
  std::optional<SystemEvent> Wait(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    if (op.bits != 64 || op.flags || op.immediate || op.value || op.symbolic_pc ||
        op.left_stack || op.right_stack || op.destination_stack || op.register_target ||
        !op.GeneralData() || op.left_view != native::RegisterView::kGeneral ||
        op.dst != kRegisters.zero || op.left > kRegisters.zero) return {};
    std::uint32_t expected;
    switch (op.op) {
      case native::Op::kWaitEvent: expected = 0xd503205fu; break;
      case native::Op::kWaitInterrupt: expected = 0xd503207fu; break;
      case native::Op::kWaitEventTimed: expected = 0xd5031000u | op.left; break;
      case native::Op::kWaitInterruptTimed: expected = 0xd5031020u | op.left; break;
      default: return {};
    }
    if (Word(site) != expected || !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
    return SystemEvent{Pc(site), expected};
  }

  // Bind the landing policy to the physical PC. Its outcome depends on
  // the incoming branch state and the mapping on this particular visit.
  std::optional<std::uint64_t> Landing(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    if (op.op != native::Op::kBranchTargetIdentification || op.value > 3 ||
        Word(site) != (0xd503241fu | (op.value << 6)) || !order_.Consume(site))
      return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kLanding;
    return Pc(site);
  }
  // A fetched instruction, never a debugger-injected operation. The
  // host receives the exact word, including architecturally ignored bits.
  struct TrapEvent { std::uint64_t pc; std::uint32_t word; };
  std::optional<TrapEvent> Trap(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    const auto word = Word(site);
    if (!native::SynchronousTrap(op.op) || op.value > 0xffff) return {};
    switch (op.op) {
      case native::Op::kUndefinedInstruction:
        if (word != op.value) return {};
        break;
      case native::Op::kSoftwareBreakpoint:
        if (word != (0xd4200000u | (op.value << 5))) return {};
        break;
      case native::Op::kDebugChangeState:
        if (!op.destination_level || op.destination_level > 3 ||
            word != (0xd4a00000u | (op.value << 5) | op.destination_level)) return {};
        break;
      case native::Op::kDebugRestore:
        if (word != 0xd6bf03e0u) return {};
        break;
      default: return {};
    }
    if (!order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kTerminal;
    return TrapEvent{Pc(site), word};
  }
  // A physical cut observes the PC only. Never read the unknown
  // instruction or extend the verified entry words through it.
  std::optional<std::uint64_t> InstructionExit(std::size_t site) {
    if (!site || !UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    if (op.op != native::Op::kRegionExit || op.register_target || op.immediate ||
        !order_.Consume(site)) return {};
    steps_[site] = {native::OpenStep::kMatched};
    steps_[site].boundary = native::OpenStep::Boundary::kTerminal;
    return Pc(site);
  }
  // Stop before transferring control. A BR has no link write or ABI
  // contract. No alignment or destination check is moved before the cut.
  std::optional<std::uint64_t> RegisterExit(std::size_t site) {
    if (!UnseenInstruction(site)) return {};
    const auto& op = *graph_[site].operation;
    if (op.op != native::Op::kRegionExit || !op.register_target || op.immediate ||
        op.left >= kRegisters.zero || Word(site) != (0xd61f0000u | (op.left << 5)) ||
        !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
    evidence_.terminal |= evidence_.words == site + 1;
    return Pc(site);
  }
  struct SupervisorEvent { std::uint64_t pc; unsigned immediate; bool local_successor; };
  std::optional<SupervisorEvent> Supervisor(std::size_t site) {
    if (!UnseenInstruction(site) || site >= (UINT64_MAX - *base_) / 4) return {};
    const auto& op = *graph_[site].operation;
    const bool last = site + 1 == graph_.size();
    if (op.register_target || op.op != (last ? native::Op::kRegionExit : native::Op::kSupervisorCall) ||
        op.value > 0xffff || Word(site) != (0xd4000001u | (op.value << 5)) ||
        (!last && (!graph_[site + 1].operation || graph_[site + 1].Word(site + 1) != site + 1)) ||
        !order_.Consume(site)) return {};
    MarkLocal(site, false);
    steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
    // The synthetic range marker is never a local resume destination.
    return SupervisorEvent{Pc(site), static_cast<unsigned>(op.value), site + 1 < steps_.size()};
  }
  artifact::OpenEntryEvidence Evidence() const {
    return order_.Valid() ? evidence_ : artifact::OpenEntryEvidence{};
  }
  artifact::OpenPathEvidence Finish() && {
    if (steps_.empty() || !order_.Finish()) return {};
    if (range_ != handoff_) return {};
    const auto physical = graph_.first(steps_.size());
    std::size_t explicit_returns = 0;
    auto paths = native::VerifyOpenPaths(physical, steps_, [&](std::size_t site, const native::Point& point) {
      if (point.operation->PlainReturn() && point.operation->left != kRegisters.link) {
        if (steps_[site].state != native::OpenStep::kMatched) return false;
        ++explicit_returns;
      }
      return MatchesControlStep(Word(site), point.Word(site), point, physical,
                                taken_ && point.target >= physical.size());
    }, handoff_, fragmented_, bytes_.size() / 4, taken_, fallthrough_);
    if (paths.matched == paths.reachable && explicit_returns <= paths.returns)
      paths.explicit_returns = explicit_returns;
    return paths;
  }

 private:
  bool ValidWord(std::size_t site) const {
    const auto word = graph_[site].Word(site);
    return fragmented_ ? word < bytes_.size() / 4 : word == site;
  }
  std::uint64_t Pc(std::size_t site) const { return *base_ + graph_[site].Word(site) * 4; }
  bool UnseenInstruction(std::size_t site) const {
    return base_ && !(*base_ & 3) && site < steps_.size() &&
           graph_[site].Word(site) <= (UINT64_MAX - *base_) / 4 && graph_[site].operation &&
           ValidWord(site) && steps_[site].state == native::OpenStep::kMissing;
  }
  void MarkLocal(std::size_t site, bool call, bool checked = false, bool ordered = false) {
    steps_[site] = {native::OpenStep::kMatched, checked, ordered};
    if (site != evidence_.words || evidence_.terminal) return;
    if (call) ++evidence_.requests;
    const auto& op = *graph_[site].operation;
    evidence_.terminal = op.op == native::Op::kReturn || op.op == native::Op::kTailCall ||
                         native::SynchronousTrap(op.op);
    ++evidence_.words;
  }
  std::uint32_t Word(std::size_t site) const {
    std::uint32_t word = 0;
    for (unsigned i = 0; i != 4; ++i) word |= std::uint32_t{bytes_[4 * graph_[site].Word(site) + i]} << (8 * i);
    return word;
  }
  artifact::Bytes bytes_;
  std::span<const native::Point> graph_;
  std::optional<std::uint64_t> base_;
  std::optional<std::size_t> image_function_;
  native::OpenEmissionOrder order_;
  std::vector<native::OpenStep> steps_;
  std::size_t fragmented_;
  std::size_t taken_;
  bool range_, fallthrough_ = false;
  artifact::OpenEntryEvidence evidence_;
  bool handoff_ = false;
};
}  // namespace abcd::arm64
