// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>

#include "abcd/ir/integer_use.h"
#include "abcd/native/operation.h"
#include "abcd/native/product.h"
#include "abcd/native/register_access.h"
#include "condition_values.h"

namespace abcd::native::detail {
// The access uses the old base. Only successful completion publishes
// the updated pointer, independently of the transferred register.
inline bool ScalarPostIndex(const Operation& op) {
  const auto& memory = op.memory;
  return !memory.stack && memory.mode == AddressMode::kPostIndex &&
         !memory.pair && !memory.Indexed() && !memory.register_post_index &&
         !memory.discard_result && op.left != op.dst;
}

// The writer summary and its byte ranges must agree on address updates.
// Vector data cannot alias the general base, even for equal slot numbers.
// The original transfer owns writeback after its last successful element.
inline bool PlainWriterUpdate(const Operation& op) {
  const auto& memory = op.memory;
  if (memory.stack || !memory.Writeback() || memory.Indexed() || memory.discard_result) return false;
  if (op.PlainVectorTransfer()) return true;
  // An integer base must be distinct from both data slots. Keep this
  // address proof independent of scalar helper signature eligibility.
  return (op.PlainFieldTransfer() || op.PlainFieldPair()) &&
         op.left != op.dst && (!memory.pair || op.left != memory.second);
}

// A physical load result is selected by its original destination. Two
// halves of the same instruction are distinct even through later copies.
inline std::optional<artifact::LoadPart> PointerResult(const Operation& op, unsigned reg,
                                                       const RegisterRoles& roles) {
  using enum artifact::LoadPart;
  if (op.op != Op::kLoad || !op.PlainIntegerTransfer() || op.memory.discard_result ||
      op.memory.register_post_index || op.memory.bits != 64 || op.bits != 64 ||
      reg >= roles.size || reg == roles.zero ||
      (!op.memory.stack && (op.left >= roles.size || op.left == roles.zero))) return {};
  if (op.memory.Indexed() && (op.memory.pair || op.subtract_offset ||
      (op.distance != 0 && op.distance != 3) || op.right >= roles.size ||
      (op.right_extension.width != 32 && op.right_extension.width != 64))) return {};
  if (op.memory.pair && reg == op.memory.second) return kSecond;
  if (reg != op.dst) return {};
  return op.memory.pair ? kFirst : kSingle;
}

// Table projection requires one result and a stable non-stack base.
// Physical pointer chains use PointerResult independently of this gate.
inline bool PlainPointerRead(const Operation& op, const RegisterRoles& roles) {
  return !op.memory.stack && (op.memory.mode == AddressMode::kOffset ||
         op.memory.mode == AddressMode::kRegisterOffset) &&
         PointerResult(op, op.dst, roles) == artifact::LoadPart::kSingle;
}

inline std::optional<artifact::ReadingCall::BaseSource> DirectBaseSource(
    const Operation& op, std::size_t offset) {
  using Source = artifact::ReadingCall::BaseSource;
  // Preserve the historical SP, not the entry SP or the SP at the load.
  if (op.DerivesFrameAddress() && op.immediate && !op.StackRegisterOffset() &&
      !op.AdjustsStack() && op.GeneralData())
    return Source{offset, Source::Kind::kStackPointer, 0, 0,
                  static_cast<std::uint64_t>(op.displacement)};
  if (op.op == Op::kRelativeAddress && op.symbolic_pc && op.bits == 64 && op.distance < 64)
    return Source{offset, Source::Kind::kPcRelative, 0, static_cast<std::uint8_t>(op.distance),
                  static_cast<std::uint64_t>(op.displacement)};
  if (op.op == Op::kConstant && !op.symbolic_pc && op.GeneralData() &&
      (op.bits == 32 || op.bits == 64))
    return Source{offset, Source::Kind::kConstant, 0, 0,
                  op.bits == 32 ? op.value & UINT32_MAX : op.value};
  return {};
}

inline bool ImmediateAddressStep(const Operation& op) {
  return (op.op == Op::kAdd || op.op == Op::kSub) && op.bits == 64 &&
         op.immediate && !op.flags && !op.left_stack && !op.destination_stack &&
         op.GeneralData();
}

// General-register writes on the successful edge of an ordinary transfer.
// The data bank selects the load destinations, never the address bank.
// A writeback replaces the base but does not supply a loaded value.
enum class TransferWrite { kLoad, kWriteback };
template<class Visit>
void VisitTransferWrites(const Operation& op, Visit visit) {
  if (op.GeneralData() && op.op == Op::kLoad && !op.memory.discard_result) {
    visit(op.dst, TransferWrite::kLoad);
    if (op.HasPairedResult()) visit(op.SecondResult(), TransferWrite::kLoad);
  }
  if (op.memory.Writeback() && !op.memory.stack)
    visit(op.left, TransferWrite::kWriteback);
}

// Operands are read before any destination write. The same description
// drives slice selection, SSA uses and concrete address propagation.
struct ScalarTransfer {
  static constexpr unsigned max_inputs = 3;
  std::array<unsigned, max_inputs> inputs{};
  unsigned count = 0;

  // Only the right operand of these operations has an encoded shift.
  // Keep a sign mask distinct from a shifted signed value.
  static bool ArithmeticRightOperand(const Operation& op) {
    if (!op.distance || op.shift != Shift::kArithmetic || op.immediate ||
        (op.bits != 32 && op.bits != 64) || op.distance >= op.bits - 1 ||
        op.left_extension.width || op.right_extension.width) return false;
    switch (op.op) {
      case Op::kAdd:
      case Op::kSub:
      case Op::kAnd:
      case Op::kAndNot:
      case Op::kOr:
      case Op::kOrNot:
      case Op::kXor:
      case Op::kXorNot:
        return true;
      default: return false;
    }
  }

  // Classify logical reads before mapping them to possibly overlapping slots.
  static ir::IntegerUses IntegerUsesFor(const Operation& op, unsigned operand) {
    using Interpretation = ir::IntegerInterpretation;
    if (operand >= 2 || (operand == 1 && op.immediate) || !op.GeneralData() ||
        op.left_view != RegisterView::kGeneral ||
        op.left_stack || op.right_stack)
      return {};
    ir::IntegerUses uses;
    if (operand == 1 && ArithmeticRightOperand(op)) {
      uses.Observe(op.bits, Interpretation::kSigned);
      return uses;
    }
    if (op.op == Op::kAdd || op.op == Op::kSub) {
      const auto ext = op.right_extension;
      if (operand == 1 && !op.left_extension.width && ext.sign &&
          (op.bits == 32 || op.bits == 64) && ext.width + op.distance < op.bits)
        uses.Observe(ext.width, Interpretation::kSigned);
      return uses;
    }
    if (op.distance) return {};
    if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) {
      const auto a = op.left_extension, b = op.right_extension;
      if (!op.immediate && op.bits == 64 && a.width == 32 && b.width == 32 &&
          a.sign == b.sign)
        uses.Observe(32, a.sign ? Interpretation::kSigned : Interpretation::kUnsigned);
      return uses;
    }
    if (op.left_extension.width || op.right_extension.width) return {};
    if (op.op == Op::kCompareBranch) {
      if (op.relation == ir::IntegerRelation::kGreater ||
          op.relation == ir::IntegerRelation::kGreaterEqual ||
          op.relation == ir::IntegerRelation::kLess)
        uses.Observe(op.bits, op.unsigned_integer ? Interpretation::kUnsigned
                                                 : Interpretation::kSigned);
      return uses;
    }
    if (op.bits != 32 && op.bits != 64) return {};
    switch (op.op) {
      case Op::kSignedField:
        // An arithmetic right shift reads the original sign bit, unlike
        // extraction of an interior signed field. A one-bit remainder
        // is a sign mask and does not establish an arithmetic use.
        if (!operand && !op.immediate && op.ArithmeticRightImmediate() && op.field.width > 1)
          uses.Observe(op.bits, Interpretation::kSigned);
        // Only a low prefix can carry the entry's integer identity.
        // A shifted insertion may still sign-fill above the placed field.
        if (!operand && !op.immediate && !op.field.source &&
            op.field.width + op.field.destination < op.bits)
          uses.Observe(op.field.width, Interpretation::kSigned);
        break;
      case Op::kSignedMultiplyHigh:
        if (op.bits != 64 || op.immediate) return {};
        [[fallthrough]];
      case Op::kSDiv:
      case Op::kMinSigned:
      case Op::kMaxSigned:
        uses.Observe(op.bits, Interpretation::kSigned);
        break;
      case Op::kUnsignedMultiplyHigh:
        if (op.bits != 64 || op.immediate) return {};
        [[fallthrough]];
      case Op::kUDiv:
      case Op::kMinUnsigned:
      case Op::kMaxUnsigned:
        uses.Observe(op.bits, Interpretation::kUnsigned);
        break;
      default: break;
    }
    return uses;
  }

  static bool BitFieldTransfer(Op op) {
    return op == Op::kUnsignedField || op == Op::kSignedField ||
           op == Op::kMergeField;
  }
  static bool ReadsOldField(const Operation& op) {
    return op.op == Op::kMergeField && op.field.width != op.bits;
  }
  static bool ValidInsert(const Operation& op) {
    return (op.bits == 32 || op.bits == 64) && op.distance <= op.bits - 16 &&
           !(op.value & ~(std::uint64_t{0xffff} << op.distance));
  }

  static std::optional<ScalarTransfer> Describe(const Operation& op,
                                                const RegisterRoles& roles) {
    if (op.left_stack || op.right_stack || !op.GeneralData() ||
        op.left_view != RegisterView::kGeneral ||
        (op.bits != 32 && op.bits != 64) || op.symbolic_pc ||
        op.right_extension.width > op.bits || op.distance >= op.bits)
      return {};
    if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub ||
        op.op == Op::kSignedMultiplyHigh ||
        op.op == Op::kUnsignedMultiplyHigh) {
      if (op.immediate || op.distance || op.left >= roles.size ||
          op.right >= roles.size)
        return {};
      const auto a = op.left_extension, b = op.right_extension;
      if (op.op == Op::kSignedMultiplyHigh ||
          op.op == Op::kUnsignedMultiplyHigh) {
        if (op.bits != 64 || a.width || b.width) return {};
        return ScalarTransfer{{op.left, op.right}, 2};
      }
      if (op.extra >= roles.size || a.width != b.width ||
          (a.width && (op.bits != 64 || a.width != 32 || a.sign != b.sign)))
        return {};
      return ScalarTransfer{{op.left, op.right, op.extra},
                            op.extra == roles.zero ? 2u : 3u};
    }

    if (op.left_extension.width &&
        (op.op != Op::kSub || op.immediate || op.distance ||
         op.left_extension.width > op.bits))
      return {};
    if (BitFieldTransfer(op.op)) {
      const auto [source, destination, width] = op.field;
      if (!width || source + width > op.bits || destination + width > op.bits ||
          op.left >= roles.size || op.dst >= roles.size)
        return {};
      return ScalarTransfer{{op.left, op.dst}, ReadsOldField(op) ? 2u : 1u};
    }
    switch (op.op) {
      case Op::kConstant:
        return ScalarTransfer{};
      case Op::kSetIndexedBit:
        if (op.left >= roles.size || op.right >= roles.size || op.immediate ||
            op.distance || op.right_extension.width || op.field.destination ||
            !op.field.width || op.field.width > (op.bits == 64 ? 6 : 5) ||
            op.field.source + op.field.width > op.bits)
          return {};
        return ScalarTransfer{{op.left, op.right}, 2};
      case Op::kCrc32:
      case Op::kCrc32Castagnoli:
        if (op.bits != 32 || op.left >= roles.size || op.right >= roles.size ||
            op.immediate || op.distance || op.right_extension.width ||
            (op.source_bits != 8 && op.source_bits != 16 &&
             op.source_bits != 32 && op.source_bits != 64))
          return {};
        return ScalarTransfer{{op.left, op.right}, 2};
      case Op::kInsert:
        if (op.dst >= roles.size || !ValidInsert(op)) return {};
        return ScalarTransfer{{op.dst}, 1};
      case Op::kClz:
      case Op::kCtz:
      case Op::kCountLeadingSign:
      case Op::kPopcount:
      case Op::kAbs:
      case Op::kRev:
      case Op::kReverse16:
      case Op::kReverse32:
      case Op::kRbit:
        if (op.left >= roles.size) return {};
        return ScalarTransfer{{op.left}, 1};
      case Op::kExtractPair:
        if (op.value >= op.bits || op.right >= roles.size) return {};
        // Extracting at bit zero reads only the low register.
        if (!op.value) return ScalarTransfer{{op.right}, 1};
        [[fallthrough]];
      case Op::kLsl:
      case Op::kLsr:
      case Op::kAsr:
      case Op::kRor:
      case Op::kUDiv:
      case Op::kSDiv:
      case Op::kMaxSigned:
      case Op::kMaxUnsigned:
      case Op::kMinSigned:
      case Op::kMinUnsigned:
      case Op::kAdd:
      case Op::kSub:
      case Op::kOr:
      case Op::kXor:
      case Op::kAnd:
      case Op::kAndNot:
      case Op::kOrNot:
      case Op::kXorNot:
        if (op.left >= roles.size || (!op.immediate && op.right >= roles.size))
          return {};
        return ScalarTransfer{{op.left, op.right}, op.immediate ? 1u : 2u};
      default:
        return {};
    }
  }

  struct LowCopy {
    unsigned reg, bits;
    bool preserves_zero;
  };

  // A consumer of the bottom N bits sees the original value only if
  // every bit in that prefix survives. This is stronger than dependence.
  static LowCopy PreservedPrefix(const Operation& op) {
    if (op.left_stack || op.right_stack || op.symbolic_pc ||
        op.left_extension.width || op.right_extension.width ||
        op.left_view != RegisterView::kGeneral || !op.GeneralData() ||
        (op.bits != 32 && op.bits != 64)) return {};
    unsigned source = op.left;
    unsigned width = 0;
    bool preserves_zero = true;
    if (op.op == Op::kInsert) {
      if (!ValidInsert(op)) return {};
      source = op.dst;
      width = op.distance;
      preserves_zero = !op.value;
    } else if (op.distance) {
      // The shifted register contributes zero below the shift distance.
      // No carry or borrow can enter this prefix from above. BIC also
      // preserves a complete zero regardless of the other register.
      if (op.immediate || op.shift != Shift::kLeft || op.distance >= op.bits ||
          !op.PreservesLeftPrefix())
        return {};
      width = op.distance;
      preserves_zero = op.op == Op::kAndNot || op.left == op.right;
    } else if (BitFieldTransfer(op.op)) {
      const auto field = op.field;
      if (op.immediate || !field.width || field.source + field.width > op.bits ||
          field.destination + field.width > op.bits) return {};
      if (op.op == Op::kMergeField && op.dst == op.left && field.source == field.destination) {
        width = op.bits;
      } else if (field.destination) {
        if (op.op != Op::kMergeField) return {};
        source = op.dst;
        width = field.destination;
        preserves_zero = op.dst == op.left;
      } else {
        if (field.source) return {};
        width = field.width;
        preserves_zero = !ReadsOldField(op) || op.dst == op.left;
      }
    } else if (op.immediate) {
      if (op.op == Op::kAnd) {
        width = std::countr_one(op.value);
      } else if (op.op == Op::kOr || op.op == Op::kXor ||
                 op.op == Op::kAdd || op.op == Op::kSub) {
        width = std::countr_zero(op.value);
        preserves_zero = width >= op.bits;
      }
      if (width > op.bits) width = op.bits;
    }
    return width >= 8 ? LowCopy{source, std::bit_floor(width), preserves_zero} : LowCopy{};
  }

  // Extensions can still distinguish the two reads of the same register.
  static bool PlainRegisterPair(const Operation& op) {
    return !op.immediate && !op.distance && !op.left_stack && !op.right_stack;
  }
  static bool SameRegisterInputs(const Operation& op) {
    return op.left == op.right && PlainRegisterPair(op);
  }

  // Only the two data operands cancel. Carry and conditional fallback
  // still belong to the flag transfer. Without a separate value proof
  // only reads of the same register establish equality.
  static bool CancelsInputs(const Operation& op) {
    return op.left == op.right && CancelsEqualInputs(op);
  }

  static bool CancelsEqualInputs(const Operation& op) {
    if (!PlainRegisterPair(op)) return false;
    switch (op.op) {
      case Op::kSub: {
        const auto a = op.left_extension, b = op.right_extension;
        if ((!a.width || a.width == op.bits) && (!b.width || b.width == op.bits))
          return true;
        return a.width == b.width && a.sign == b.sign;
      }
      // Cancelling the dependencies does not imply a zero result.
      // ORN and EON produce all ones in the operation's width.
      case Op::kXor:
      case Op::kOrNot:
      case Op::kXorNot:
        if (op.bits != 32 && op.bits != 64) return false;
        [[fallthrough]];
      case Op::kCompareSub:
      case Op::kSubCarry:
      case Op::kAndNot:
        return !op.left_extension.width && !op.right_extension.width;
      default: return false;
    }
  }

  // Inverse data dependencies for a demanded subset of the result.
  // Unknown transforms conservatively require every bit in the operand.
  static std::uint64_t RequiredBits(const Operation& op, unsigned index,
                                    std::uint64_t demand) {
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    demand &= mask;
    if (!demand || CancelsInputs(op)) return 0;
    if (BitFieldTransfer(op.op)) {
      const auto [source, destination, width] = op.field;
      const auto field = UINT64_MAX >> (64 - width);
      if (index) return demand & ~(field << destination);
      auto bits = demand >> destination;
      if (op.op == Op::kSignedField && (bits & ~field))
        bits |= std::uint64_t{1} << (width - 1);
      return (bits & field) << source;
    }
    switch (op.op) {
      case Op::kUDiv:
      case Op::kSDiv:
        // Division by zero yields zero. Identical operands therefore
        // produce only zero or one, but parity needs the entire input.
        if (!op.immediate && op.left == op.right && !op.distance &&
            !op.right_extension.width && !(demand & 1)) return 0;
        return mask;
      case Op::kSetIndexedBit:
        if (index) return demand;
        // Only positions representable by the index can observe it.
        if (std::countr_zero(demand) >= (1 << op.field.width)) return 0;
        return ((std::uint64_t{1} << op.field.width) - 1) << op.field.source;
      case Op::kCountLeadingSign:
        // The sign bit itself is not counted.
        return (demand & (op.bits - 1)) ? mask : 0;
      case Op::kClz:
      case Op::kCtz:
      case Op::kPopcount:
        // The endpoint (all zero or all one) needs one extra result bit.
        return (demand & (2 * op.bits - 1)) ? mask : 0;
      case Op::kMinUnsigned: {
        // A bound is not a bit mask. The lowest demanded bit determines
        // the smallest unsigned result observable through that mask.
        const auto lowest = demand & (std::uint64_t{0} - demand);
        return op.immediate && lowest > op.value ? 0 : mask;
      }
      case Op::kAbs:
        // Modular negation preserves parity. Other bits also need the sign.
        if (demand == 1) return 1;
        return (UINT64_MAX >> std::countl_zero(demand)) |
               (std::uint64_t{1} << (op.bits - 1));
      case Op::kInsert:
        return demand & ~(std::uint64_t{0xffff} << op.distance);
      case Op::kExtractPair:
        if (!op.value) return demand;
        return index ? (demand << op.value) & mask
                     : demand >> (op.bits - op.value);
      case Op::kCrc32:
      case Op::kCrc32Castagnoli:
        return index ? UINT64_MAX >> (64 - op.source_bits) : UINT32_MAX;
      case Op::kRbit:
      case Op::kRev:
      case Op::kReverse16:
      case Op::kReverse32:
        // The permutation is its own inverse.
        return op.bits == 32 ? WordOperation<std::uint32_t>(op, demand, 0)
                             : WordOperation<std::uint64_t>(op, demand, 0);
      case Op::kLsl:
      case Op::kLsr:
      case Op::kAsr:
      case Op::kRor:
        if (op.op == Op::kRor && op.immediate) {
          if (index) return 0;
          const auto distance = static_cast<int>(op.value & (op.bits - 1));
          return op.bits == 32 ? std::rotl(static_cast<std::uint32_t>(demand), distance)
                               : std::rotl(demand, distance);
        }
        // Every arithmetic right shift copies the original sign to the
        // top bit. Any other observed bit can distinguish two counts.
        if (index) {
          if (op.op == Op::kAsr && demand == (std::uint64_t{1} << (op.bits - 1))) return 0;
          // The count is masked after the right operand is transformed.
          // Map those bits back through the same shift or extension below.
          demand = op.bits - 1;
          break;
        }
        if (op.op == Op::kRor) return mask;
        // Right shifts can only draw from the lowest observed position
        // upwards, including the sign bit for arithmetic fill.
        if (op.op != Op::kLsl)
          return mask & (UINT64_MAX << std::countr_zero(demand));
        demand = UINT64_MAX >> std::countl_zero(demand);
        break;
      case Op::kMultiplyAdd:
      case Op::kMultiplySub:
        // x +/- x*x is even, including when the factors are extended
        // from the low word of the accumulator.
        if (demand == 1 && op.left == op.right && op.left == op.extra) return 0;
        // The two factors have identical extension. Changing x by 2^n
        // leaves x*x unchanged modulo 2^(n+1) for n >= 1. The accumulator
        // still needs its own carry chain, even if it aliases a factor.
        demand = UINT64_MAX >> std::countl_zero(demand);
        if (index < 2 && op.left == op.right && demand > 1) demand >>= 1;
        break;
      case Op::kAdd:
      case Op::kSub:
        // Within the common unshifted low field, x+x is a shift and
        // x-x vanishes. Above it an extension can change either operand.
        if (!op.immediate && !op.distance && op.left == op.right &&
            (!op.left_extension.width || op.left_extension.width >= std::bit_width(demand)) &&
            (!op.right_extension.width || op.right_extension.width >= std::bit_width(demand)))
          return op.op == Op::kAdd ? demand >> 1 : 0;
        demand = UINT64_MAX >> std::countl_zero(demand);
        break;
      case Op::kOr:
        if (op.immediate) return demand & ~op.value;
        break;
      case Op::kAnd:
        if (op.immediate) return demand & op.value;
        break;
      case Op::kOrNot:
      case Op::kAndNot:
      case Op::kXor:
      case Op::kXorNot:
        break;
      default:
        return mask;
    }
    if (index == 2) return demand;
    const auto extension = index ? op.right_extension : op.left_extension;
    if (extension.width) {
      demand >>= op.distance;
      const auto field = UINT64_MAX >> (64 - extension.width);
      if (extension.sign && (demand & ~field))
        demand |= std::uint64_t{1} << (extension.width - 1);
      return demand & field;
    }
    if (!index || !op.distance) return demand;
    switch (op.shift) {
      case Shift::kLeft:
        return demand >> op.distance;
      case Shift::kArithmetic:
        if (demand >> (op.bits - op.distance))
          demand |= std::uint64_t{1} << (op.bits - op.distance - 1);
        [[fallthrough]];
      case Shift::kRight:
        return (demand << op.distance) & mask;
      case Shift::kRotate:
        return ((demand << op.distance) & mask) | (demand >> (op.bits - op.distance));
    }
    return mask;
  }

  static bool Copy(const Operation& op, const RegisterRoles& roles) {
    return op.bits == 64 && op.RegisterMove(roles.zero);
  }

  // For a validated binary transfer, prove f(x, c) == x or f(c, x) == x
  // for every word x. Only the constant may be shifted or extended.
  static bool PreservesOperand(const Operation& op, unsigned index, std::uint64_t constant) {
    if (op.bits != 64 || op.immediate || op.left_extension.width || op.distance >= 64 ||
        op.right_extension.width > 64 ||
        (index && (op.distance || op.right_extension.width))) return false;
    const auto other = index ? constant : RightOperand(op, constant);
    switch (op.op) {
      case Op::kOr:
      case Op::kXor:
      case Op::kMaxUnsigned: return !other;
      case Op::kAnd:
      case Op::kMinUnsigned: return other == UINT64_MAX;
      case Op::kMaxSigned: return other == (std::uint64_t{1} << 63);
      case Op::kMinSigned: return other == (UINT64_MAX >> 1);
      case Op::kAndNot: return !index && !other;
      case Op::kOrNot:
      case Op::kXorNot: return !index && other == UINT64_MAX;
      case Op::kUDiv:
      case Op::kSDiv: return !index && other == 1;
      case Op::kLsl:
      case Op::kLsr:
      case Op::kAsr:
      case Op::kRor: return !index && !(other & 63);
      default: return false;
    }
  }

  // All relative operands have the same unknown translation B. Only
  // coefficients 0 and 1 are representable after modular word arithmetic.
  // Extension and scaling may transform the integer, never the base.
  enum class Translation { kInteger, kRelative, kUnknown };
  static Translation RegisterArithmetic(const Operation& op, unsigned bases, unsigned missing,
                                        const std::array<std::uint64_t, max_inputs>& operands) {
    if (op.bits != 64 || op.immediate) return Translation::kUnknown;
    const bool left_base = bases & 1u, right_base = bases & 2u;
    if (!missing && ((bases == 1 && PreservesOperand(op, 0, operands[1])) ||
                     (bases == 2 && PreservesOperand(op, 1, operands[0]))))
      return Translation::kRelative;
    // Identical offsets denote the same word at every load bias, even
    // when signed order would change after relocation.
    if (!missing && left_base && right_base && operands[0] == operands[1] &&
        PreservesEqualWords(op))
      return Translation::kRelative;
    if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) {
      // A zero factor eliminates the other factor even if unavailable or
      // truncated. Never test the link-time bits of a translated operand.
      const auto unknown = bases | missing;
      if (!(missing & 4u) &&
          ((!(unknown & 1u) && !RightOperand(op, operands[0])) ||
           (!(unknown & 2u) && !RightOperand(op, operands[1]))))
        return bases & 4u ? Translation::kRelative : Translation::kInteger;
      // Two translated factors introduce B squared. Long forms truncate
      // the factors before extension, but leave the accumulator intact.
      if (missing || (left_base && right_base) ||
          ((left_base || right_base) && (op.left_extension.width || op.right_extension.width)))
        return Translation::kUnknown;
      const auto factor = left_base ? operands[1] : right_base ? operands[0] : 0;
      const std::uint64_t accumulator = (bases & 4u) != 0;
      const auto coefficient = op.op == Op::kMultiplyAdd ? accumulator + factor : accumulator - factor;
      return coefficient == 1 ? Translation::kRelative :
             coefficient == 0 ? Translation::kInteger : Translation::kUnknown;
    }
    if (missing || (op.op != Op::kAdd && op.op != Op::kSub) ||
        (left_base && op.left_extension.width && op.left_extension.width != 64) ||
        (right_base && (op.distance || (op.right_extension.width && op.right_extension.width != 64))))
      return Translation::kUnknown;
    const int coefficient = int(left_base) + (op.op == Op::kAdd ? int(right_base) : -int(right_base));
    return coefficient == 1 ? Translation::kRelative :
           coefficient == 0 ? Translation::kInteger : Translation::kUnknown;
  }

  // Single-source forms that preserve a relative address.
  static bool PreservesBase(const Operation& op, const RegisterRoles& roles) {
    return (Copy(op, roles) && op.right != roles.zero) ||
           (op.op == Op::kExtractPair && op.bits == 64 && !op.value && op.right != roles.zero) ||
           (op.bits == 64 && op.immediate &&
            (op.op == Op::kAdd || op.op == Op::kSub) && op.left != roles.zero);
  }

  static std::uint64_t Extend(std::uint64_t x, unsigned width, bool sign) {
    const auto high = std::uint64_t{1} << (width - 1);
    x &= high | (high - 1);
    return sign ? (x ^ high) - high : x;
  }

  static std::uint64_t LeftOperand(const Operation& op, std::uint64_t left) {
    const auto ext = op.left_extension;
    return ext.width ? Extend(left, ext.width, ext.sign) : left;
  }

  static std::uint64_t RightOperand(const Operation& op, std::uint64_t right) {
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    const auto shift = op.distance;
    if (op.immediate)
      right = op.value;
    else if (const auto ext = op.right_extension; ext.width)
      right = Extend(right, ext.width, ext.sign) << shift;
    else if (shift) {
      right &= mask;
      switch (op.shift) {
        case Shift::kLeft:
          right <<= shift;
          break;
        case Shift::kRight:
          right >>= shift;
          break;
        case Shift::kArithmetic:
          right = Extend(right >> shift, op.bits - shift, true);
          break;
        case Shift::kRotate:
          right = (right >> shift) | (right << (op.bits - shift));
          break;
      }
    }
    return right;
  }

  // Truncate both inputs before interpreting sign or reducing the shift.
  // Keep wrapping arithmetic unsigned, including abs(INT_MIN).
  template <class Word>
  static Word WordOperation(const Operation& op, Word a, Word b) {
    using Signed = std::make_signed_t<Word>;
    constexpr unsigned bits = std::numeric_limits<Word>::digits;
    const auto x = std::bit_cast<Signed>(a), y = std::bit_cast<Signed>(b);
    const unsigned shift = b & (bits - 1);
    switch (op.op) {
      case Op::kLsl:
        return a << shift;
      case Op::kLsr:
        return a >> shift;
      case Op::kAsr:
        return static_cast<Word>(x >> shift);
      case Op::kRor:
        return std::rotr(a, static_cast<int>(shift));
      case Op::kExtractPair:
        return op.value ? (a << (bits - op.value)) | (b >> op.value) : a;
      case Op::kUDiv:
        return b ? a / b : 0;
      case Op::kSDiv:
        if (!y) return 0;
        if (y == -1) return Word{0} - a;
        return static_cast<Word>(x / y);
      case Op::kMaxSigned:
        return x > y ? a : b;
      case Op::kMaxUnsigned:
        return a > b ? a : b;
      case Op::kMinSigned:
        return x < y ? a : b;
      case Op::kMinUnsigned:
        return a < b ? a : b;
      case Op::kClz:
        return std::countl_zero(a);
      case Op::kCtz:
        return std::countr_zero(a);
      case Op::kCountLeadingSign:
        return (x < 0 ? std::countl_one(a) : std::countl_zero(a)) - 1;
      case Op::kPopcount:
        return std::popcount(a);
      case Op::kAbs:
        return x < 0 ? Word{0} - a : a;
      case Op::kRbit:
      case Op::kReverse16:
      case Op::kReverse32:
      case Op::kRev: {
        const unsigned group = op.op == Op::kReverse16   ? 16
                               : op.op == Op::kReverse32 ? 32
                                                         : bits;
        // Swap progressively larger adjacent fields up to the group width.
        for (unsigned half = op.op == Op::kRbit ? 1u : 8u; half < group;
             half *= 2) {
          const Word low =
              std::numeric_limits<Word>::max() / ((Word{1} << half) + 1);
          a = ((a & low) << half) | ((a >> half) & low);
        }
        return a;
      }
      default:
        throw std::logic_error("invalid scalar transfer");
    }
  }

  // Raw reflected CRC state, with no implicit initial or final complement.
  // Each nibble is taken from the register, independent of memory byte order.
  template <std::uint32_t polynomial>
  static std::uint32_t UpdateChecksum(std::uint32_t state, std::uint64_t data,
                                      unsigned width) {
    static constexpr auto feedback = [] {
      std::array<std::uint32_t, 16> table{};
      for (unsigned i = 0; i < table.size(); ++i) {
        auto value = static_cast<std::uint32_t>(i);
        for (unsigned j = 0; j < 4; ++j)
          value = (value >> 1) ^ ((value & 1) ? polynomial : 0);
        table[i] = value;
      }
      return table;
    }();
    for (unsigned bit = 0; bit < width; bit += 4) {
      state = (state >> 4) ^ feedback[(state ^ data) & 15];
      data >>= 4;
    }
    return state;
  }

  // Only full-width immediate addition and subtraction commute with an
  // unknown base or index. Other single-input transfers need the entire
  // word, including the bits preserved by an insertion.
  static bool ApplyUnaryStep(const Operation& op, std::uint64_t& value, bool exact) {
    if (!exact && !ImmediateAddressStep(op)) return false;
    value = Evaluate(op, value, 0);
    return true;
  }

  static std::uint64_t Evaluate(const Operation& op, std::uint64_t left,
                                std::uint64_t right,
                                std::uint64_t accumulator = 0) {
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    if (op.op == Op::kConstant) return op.value & mask;
    if (op.op == Op::kInsert)
      return ((left & ~(std::uint64_t{0xffff} << op.distance)) | op.value) &
             mask;
    if (BitFieldTransfer(op.op)) {
      const auto [source, destination, width] = op.field;
      const auto field_mask = UINT64_MAX >> (64 - width);
      auto field = (left >> source) & field_mask;
      if (op.op == Op::kSignedField) {
        const auto sign = std::uint64_t{1} << (width - 1);
        field = (field ^ sign) - sign;
      }
      const auto kept =
          ReadsOldField(op) ? right & ~(field_mask << destination) : 0;
      return ((field << destination) | kept) & mask;
    }
    if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) {
      // Long products extend both factors identically, never the accumulator.
      const auto product = RightOperand(op, left) * RightOperand(op, right);
      return (op.op == Op::kMultiplyAdd ? accumulator + product
                                        : accumulator - product) &
             mask;
    }
    if (op.op == Op::kSignedMultiplyHigh || op.op == Op::kUnsignedMultiplyHigh)
      return ProductHigh(left, right, op.op == Op::kSignedMultiplyHigh);
    if (op.op == Op::kSetIndexedBit) {
      const auto field = (std::uint64_t{1} << op.field.width) - 1;
      const auto bit = (left >> op.field.source) & field;
      return (right | (std::uint64_t{1} << bit)) & mask;
    }
    // CRC32X and CRC32CX consume all 64 data bits despite writing Wd.
    if (op.op == Op::kCrc32)
      return UpdateChecksum<0xedb88320u>(static_cast<std::uint32_t>(left),
                                         right, op.source_bits);
    if (op.op == Op::kCrc32Castagnoli)
      return UpdateChecksum<0x82f63b78u>(static_cast<std::uint32_t>(left),
                                         right, op.source_bits);
    right = RightOperand(op, right);
    switch (op.op) {
      case Op::kAdd:
        return (left + right) & mask;
      case Op::kSub:
        return (LeftOperand(op, left) - right) & mask;
      case Op::kOr:
        return (left | right) & mask;
      case Op::kAnd:
        return (left & right) & mask;
      case Op::kXor:
        return (left ^ right) & mask;
      case Op::kOrNot:
        return (left | ~right) & mask;
      case Op::kAndNot:
        return (left & ~right) & mask;
      case Op::kXorNot:
        return (left ^ ~right) & mask;
      default:
        return op.bits == 32 ? WordOperation<std::uint32_t>(
                                   op, static_cast<std::uint32_t>(left),
                                   static_cast<std::uint32_t>(right))
                             : WordOperation(op, left, right);
    }
  }
};

struct TranslatedWord {
  std::uint64_t value;
  bool relative;
};

// ADC adds C and SBC subtracts 1-C. A definite incoming carry changes
// the offset only. Subtracting two image coordinates cancels the bias
// even before a narrow write, but narrowing a single address loses it.
inline std::optional<TranslatedWord> CarryWord(const Operation& op, FlagSet prior,
                                               std::optional<std::uint64_t> left,
                                               std::optional<std::uint64_t> right,
                                               bool left_relative, bool right_relative) {
  if (!UsesCarry(op.op) || !op.GeneralData() || op.left_view != RegisterView::kGeneral ||
      (op.bits != 32 && op.bits != 64) || !ScalarTransfer::PlainRegisterPair(op) ||
      op.left_extension.width || op.right_extension.width) return {};
  const bool carry = prior & conditions[2];
  if (carry == bool(prior & ~conditions[2])) return {};
  if (ScalarTransfer::CancelsInputs(op)) left = right = 0;
  if (!left || !right) return {};
  const bool subtract = op.op == Op::kSubCarry;
  const int coefficient = int(left_relative) + (subtract ? -int(right_relative) : int(right_relative));
  if (coefficient != 0 && (coefficient != 1 || op.bits != 64)) return {};
  return TranslatedWord{AddWithFlags(op.bits, *left, subtract ? ~*right : *right, carry).result,
                        coefficient == 1};
}

// An unknown operand may be immaterial even when backward bit demand
// alone cannot prove it. The other operands, including any accumulator,
// must be exact. Apply the encoded width and extension before testing them.
inline bool IndependentOfOperand(const Operation& op, unsigned index,
                                const std::array<std::uint64_t, ScalarTransfer::max_inputs>& values) {
  if (index > 1) return false;
  const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
  const auto other = (index ? values[0] : ScalarTransfer::RightOperand(op, values[1])) & mask;
  switch (op.op) {
    case Op::kMinUnsigned: return !other;
    case Op::kMaxUnsigned: return other == mask;
    case Op::kMinSigned: return other == (mask ^ (mask >> 1));
    case Op::kMaxSigned: return other == (mask >> 1);
    case Op::kAnd: return !other;
    case Op::kOr: return other == mask;
    case Op::kAndNot: return other == (index ? 0 : mask);
    case Op::kOrNot: return other == (index ? mask : 0);
    case Op::kSDiv:
    case Op::kUDiv:
    case Op::kSignedMultiplyHigh:
    case Op::kUnsignedMultiplyHigh:
      return !other;
    case Op::kMultiplyAdd:
    case Op::kMultiplySub:
      return !(ScalarTransfer::RightOperand(op, values[1 - index]) & mask);
    case Op::kLsl:
    case Op::kLsr:
      return index && !other;
    case Op::kAsr:
    case Op::kRor:
      return index && (!other || other == mask);
    default: return false;
  }
}

// Missing bits identify logical operand positions, not registers. An
// unknown accumulator is never cancelled by a zero multiplicand.
inline std::optional<std::uint64_t> ExactScalarValue(
    const Operation& op, const ScalarTransfer& inputs,
    const std::array<std::uint64_t, ScalarTransfer::max_inputs>& values, unsigned missing) {
  if (inputs.count == 2 && ScalarTransfer::CancelsInputs(op))
    return ScalarTransfer::Evaluate(op, 0, 0);
  if (missing && (!std::has_single_bit(missing) ||
                  !IndependentOfOperand(op, std::countr_zero(missing), values)))
    return {};
  return ScalarTransfer::Evaluate(op, values[0], values[1], values[2]);
}

// Extension and shifting map a free word to consecutive multiples of
// 2^scale on the unsigned ring. Signed ranges start below zero. For
// subtraction, complementing the right operand reverses this progression.
enum class VariableAddend { kLeft, kRight, kInvertedRight };
inline FlagSet TransformedSumFlags(const Operation& op, std::uint64_t known,
                                  VariableAddend addend, bool carry) {
  const bool variable_right = addend != VariableAddend::kLeft;
  const auto ext = variable_right ? op.right_extension : op.left_extension;
  const unsigned distance = variable_right ? op.distance : 0;
  if ((!ext.width && (!distance || op.shift == Shift::kRotate)) || op.immediate || distance >= op.bits)
    return VariableSumFlags(op.bits, known, carry);
  const unsigned scale = ext.width || op.shift == Shift::kLeft ? distance : 0;
  unsigned bits = op.bits - distance;
  if (ext.width && ext.width < bits) bits = ext.width;
  const bool sign = ext.width ? ext.sign : op.shift == Shift::kArithmetic;
  const auto mask = UINT64_MAX >> (64 - op.bits);
  const auto span = (UINT64_MAX >> (64 - bits)) << scale;
  const auto low = (std::uint64_t{1} << scale) - 1;
  std::uint64_t first = sign ? 0 - (std::uint64_t{1} << (bits - 1 + scale)) : 0;
  if (addend == VariableAddend::kInvertedRight) first = ~(first + span);

  // Within a flag interval all tuples agree. Sample the first reachable
  // word at or after each boundary, plus the start of the progression.
  auto result = AddWithFlags(op.bits, first, known, carry).flags;
  for (auto boundary : VariableSumStarts(op.bits, known, carry)) {
    const auto delta = (boundary - first) & mask;
    if (delta <= span) {
      const auto aligned = (delta + low) & ~low;
      result |= AddWithFlags(op.bits, first + aligned, known, carry).flags;
    }
  }
  return result;
}

inline std::optional<FlagSet> ArithmeticFlagSet(const Operation& op,
                                                std::optional<std::uint64_t> left,
                                                std::optional<std::uint64_t> right,
                                                bool yes, bool no,
                                                std::optional<std::uint64_t> difference = {}) {
  const bool lhs_known = left.has_value();
  const bool rhs_known = right.has_value();
  const bool sub = op.op == Op::kSub || op.op == Op::kCompareSub || op.op == Op::kSubCarry;
  const bool uses_carry = UsesCarry(op.op);
  if (!sub && op.op != Op::kAdd && op.op != Op::kCompareAdd && !uses_carry)
    return {};
  const auto lhs = ScalarTransfer::LeftOperand(op, left.value_or(0));
  const auto source = ScalarTransfer::RightOperand(op, right.value_or(0));
  const auto rhs = sub ? ~source : source;
  const auto flags = [&](bool carry) {
    if (sub && difference && ScalarTransfer::PlainRegisterPair(op) &&
        (!op.left_extension.width || op.left_extension.width == op.bits) &&
        (!op.right_extension.width || op.right_extension.width == op.bits))
      return DifferenceFlags(op.bits, *difference, carry);
    if (!lhs_known && !rhs_known) {
      const auto possible = UnconstrainedSumFlags(carry);
      if (sub || !ScalarTransfer::SameRegisterInputs(op) ||
          op.left_extension.width || op.right_extension.width)
        return possible;
      // For x + x + carry, C is the input sign and V says that the
      // result sign changed. Thus C == (N != V). Carry-in still
      // determines whether zero is possible. Apply before fallback.
      constexpr auto& test = conditions;
      constexpr FlagSet doubled =
          (test[2] & test[11]) | (test[3] & test[10]);  // CS & LT, CC & GE
      return static_cast<FlagSet>(possible & doubled);
    }
    if (lhs_known && rhs_known)
      return AddWithFlags(op.bits, lhs, rhs, carry).flags;
    const auto variable = !lhs_known ? VariableAddend::kLeft
                          : sub ? VariableAddend::kInvertedRight : VariableAddend::kRight;
    return TransformedSumFlags(op, lhs_known ? lhs : rhs, variable, carry);
  };
  auto result = flags(uses_carry ? yes : sub);
  if (uses_carry && yes && no) result |= flags(false);
  if (!uses_carry && no) result |= Tuple(op.fallback_flags);
  return result;
}

// Control reads participate in the same definition webs as arithmetic.
// A predicate consumes the original values even after layout reordering.
inline ScalarTransfer PredicateInputs(const Operation& op) {
  switch (op.op) {
    case Op::kCompareBranch:
      if (!op.immediate) return {{op.left, op.right}, 2};
      [[fallthrough]];
    case Op::kZero:
    case Op::kNonzero:
    case Op::kBitClear:
    case Op::kBitSet:
      return {{op.left}, 1};
    default:
      return {};
  }
}
}  // namespace abcd::native::detail
