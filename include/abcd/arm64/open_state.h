// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/decode.h"
#include "abcd/native/open_paths.h"

namespace abcd::arm64 {
// Check the operands of the direct machine-state lowering against the
// original word. Unsupported forms end the evidence, never the rendering.
// Memory callbacks must implement the same ordered, successful accesses.
inline bool MatchesPlainAccess(std::uint32_t word, const native::Operation& op) {
  using native::AddressMode;
  const auto& access = op.memory;
  const bool vector = word & (1u << 26);
  if (vector) {
    const auto view = access.bits == 128 ? native::RegisterView::kVectorFull
                                         : native::RegisterView::kVectorLow;
    if (!op.PlainDataTransfer() || op.data_view != view || op.bits != access.bits) return false;
  } else if (!op.PlainIntegerTransfer() || op.bits != (access.bits == 64 ? 64u : 32u)) return false;
  if (access.Indexed() || access.sign || access.discard_result ||
      access.stack != (op.left == kRegisters.zero) ||
      op.left != ((word >> 5) & 31) || op.dst != (word & 31) ||
      (op.op == native::Op::kLoad) != bool(word & (1u << 22))) return false;
  const bool load = op.op == native::Op::kLoad;
  const unsigned size = word >> 30;
  auto mode = AddressMode::kOffset;
  std::int64_t displacement;
  if (access.pair) {
    if ((word & 0x3a000000u) != 0x28000000u || size == 3 || (!vector && size == 1) ||
        access.bits != (vector ? 32u << size : size ? 64u : 32u) ||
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
    const bool quad = word & (1u << 23);
    if (quad && (!vector || size != 0)) return false;
    const auto scale = quad ? 4u : size;
    if (access.bits != (8u << scale)) return false;
    if ((word & 0x3b000000u) == 0x39000000u) {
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

inline bool MatchesStateStep(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if (op.TransformsLink() || op.symbolic_pc || op.left_extension.width ||
      op.right_extension.width || op.left_stack || op.right_stack || op.destination_stack)
    return false;
  if (op.flags && op.op != Op::kAdd && op.op != Op::kSub) return false;
  if (op.PlainReturn()) return word == 0xd65f03c0u && op.left == kRegisters.link;
  if (op.AccessesMemory()) return MatchesPlainAccess(word, op);
  if (op.bits != ((word >> 31) ? 64u : 32u) || op.dst != (word & 31) ||
      (op.dst == kRegisters.zero && !op.AdjustsStack() && !op.flags) || !op.GeneralData()) return false;
  // ORR of two zero registers is normalized to a literal before lifting.
  if (op.op == Op::kConstant && !op.value && (word & 0x7fffffe0u) == 0x2a1f03e0u)
    return true;
  // Shifted operands name ZR, not SP. Do not accept an immediate, a
  // normalized copy from another encoding or a narrowed shift count.
  if (!op.immediate && (word & 0x1f200000u) == 0x0a000000u) {
    constexpr Op logical[]{Op::kAnd, Op::kOr, Op::kXor};
    const auto kind = (word >> 29) & 3;
    return kind < 3 && op.op == logical[kind] && op.left == ((word >> 5) & 31) &&
           op.right == ((word >> 16) & 31) && op.distance == ((word >> 10) & 63) &&
           op.distance < op.bits && unsigned(op.shift) == ((word >> 22) & 3);
  }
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
  if (!op.immediate || (word & 0x1f800000u) != 0x11000000u ||
      op.flags != bool(word & (1u << 29)) ||
      op.left != ((word >> 5) & 31)) return false;
  const bool subtract = word & (1u << 30);
  const auto amount = ((word >> 10) & 4095) << ((word & (1u << 22)) ? 12 : 0);
  if (op.value != amount) return false;
  if (op.left != kRegisters.zero && (op.dst != kRegisters.zero || op.flags))
    return op.op == (subtract ? Op::kSub : Op::kAdd);
  const auto kind = op.dst != kRegisters.zero ? Op::kStackAddress :
                    op.left == kRegisters.zero ? Op::kAdjustStack : Op::kSetStack;
  return op.bits == 64 && op.op == kind && op.subtract_offset == subtract &&
         op.displacement == (subtract ? -std::int64_t(amount) : std::int64_t(amount));
}

// Validate the original predicate and its physical edge, independently of
// structured polarity, lexical order and short-circuit grouping.
inline bool MatchesControlStep(std::uint32_t word, std::size_t site, const native::Point& point) {
  using native::Op;
  if (!point.operation) return false;
  const auto& op = *point.operation;
  if (op.op == Op::kNop) return word == 0xd503201fu;
  if (op.PlainReturn()) return MatchesStateStep(word, op);
  if (op.register_target || op.TransformsLink() || op.flags) return false;
  const auto edge = [&](unsigned bits, unsigned shift) {
    const auto sign = std::int64_t{1} << (bits - 1);
    const auto encoded = (word >> shift) & (2 * sign - 1);
    const auto delta = (encoded ^ sign) - sign;
    if (op.displacement != 4 * delta) return false;
    return delta < 0 ? point.target <= site && site - point.target == std::size_t(-delta)
                     : point.target >= site && point.target - site == std::size_t(delta);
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

// One operand check feeds both sequential and all-path evidence. Calls
// have already passed VerifyOpenRequest. The layout verifier independently
// checks that the same physical evaluation points occur in the right order.
class OpenStateChecks {
 public:
  OpenStateChecks(artifact::Bytes bytes, std::size_t points)
      : bytes_(bytes), steps_(bytes.size() / 4 >= points ? points : 0) {}
  void Record(std::size_t site, const native::Point& point) {
    if (site >= steps_.size() || point.Word(site) != site || !point.operation) return;
    const auto& op = *point.operation;
    const bool call = op.op == native::Op::kCall || op.op == native::Op::kTailCall;
    if (!call && !MatchesStateStep(Word(site), op)) return;
    steps_[site] = native::OpenStep::kMatched;
    if (site != evidence_.words || evidence_.terminal) return;
    if (call) ++evidence_.requests;
    evidence_.terminal = op.PlainReturn() || op.op == native::Op::kTailCall;
    ++evidence_.words;
  }
  artifact::OpenEntryEvidence Evidence() const { return evidence_; }
  artifact::OpenPathEvidence Finish(std::span<const native::Point> graph) && {
    return native::VerifyOpenPaths(graph, steps_, [&](std::size_t site, const native::Point& point) {
      return MatchesControlStep(Word(site), site, point);
    });
  }

 private:
  std::uint32_t Word(std::size_t site) const {
    std::uint32_t word = 0;
    for (unsigned i = 0; i != 4; ++i) word |= std::uint32_t{bytes_[4 * site + i]} << (8 * i);
    return word;
  }
  artifact::Bytes bytes_;
  std::vector<native::OpenStep> steps_;
  artifact::OpenEntryEvidence evidence_;
};
}  // namespace abcd::arm64
