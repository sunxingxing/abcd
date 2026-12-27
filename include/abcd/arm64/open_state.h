// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/decode.h"

namespace abcd::arm64 {
// Check the operands of the direct machine-state lowering against the
// original word. Unsupported forms end the evidence, never the rendering.
// Memory callbacks must implement the same ordered, successful accesses.
inline bool MatchesPlainAccess(std::uint32_t word, const native::Operation& op) {
  using native::AddressMode;
  const auto& access = op.memory;
  if (!op.PlainIntegerTransfer() || access.Indexed() || access.sign || access.discard_result ||
      access.stack != (op.left == kRegisters.zero) || op.bits != (access.bits == 64 ? 64u : 32u) ||
      op.left != ((word >> 5) & 31) || op.dst != (word & 31) ||
      (op.op == native::Op::kLoad) != bool(word & (1u << 22))) return false;
  const bool load = op.op == native::Op::kLoad;
  const unsigned size = word >> 30;
  auto mode = AddressMode::kOffset;
  std::int64_t displacement;
  if (access.pair) {
    if ((word & 0x7e000000u) != 0x28000000u || access.bits != (size ? 64 : 32) ||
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
    if (access.bits != (8u << size)) return false;
    if ((word & 0x3f800000u) == 0x39000000u) {
      displacement = ((word >> 10) & 4095) << size;
    } else {
      if ((word & 0x3fa00000u) != 0x38000000u) return false;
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
  if (mode != AddressMode::kOffset && !access.stack &&
      (op.left == op.dst || (access.pair && op.left == access.second))) return false;
  return access.mode == mode && op.displacement == displacement;
}

inline bool MatchesStateStep(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if (op.flags || op.TransformsLink() || op.symbolic_pc || op.left_extension.width ||
      op.right_extension.width || op.left_stack || op.right_stack || op.destination_stack)
    return false;
  if (op.PlainReturn()) return word == 0xd65f03c0u && op.left == kRegisters.link;
  if (op.AccessesMemory()) return MatchesPlainAccess(word, op);
  if (op.bits != ((word >> 31) ? 64u : 32u) || op.dst != (word & 31) ||
      (op.dst == kRegisters.zero && !op.AdjustsStack()) || !op.GeneralData()) return false;
  // Shifted operands name ZR, not SP. Do not accept an immediate, a
  // normalized copy from another encoding or a narrowed shift count.
  if (!op.immediate && (word & 0x1f200000u) == 0x0a000000u) {
    constexpr Op logical[]{Op::kAnd, Op::kOr, Op::kXor};
    const auto kind = (word >> 29) & 3;
    return kind < 3 && op.op == logical[kind] && op.left == ((word >> 5) & 31) &&
           op.right == ((word >> 16) & 31) && op.distance == ((word >> 10) & 63) &&
           op.distance < op.bits && unsigned(op.shift) == ((word >> 22) & 3);
  }
  if (!op.immediate && (word & 0x3f200000u) == 0x0b000000u)
    return op.op == ((word & (1u << 30)) ? Op::kSub : Op::kAdd) &&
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
  if (!op.immediate || (word & 0x3f800000u) != 0x11000000u ||
      op.left != ((word >> 5) & 31)) return false;
  const bool subtract = word & (1u << 30);
  const auto amount = ((word >> 10) & 4095) << ((word & (1u << 22)) ? 12 : 0);
  if (op.value != amount) return false;
  if (op.left != kRegisters.zero && op.dst != kRegisters.zero)
    return op.op == (subtract ? Op::kSub : Op::kAdd);
  const auto kind = op.dst != kRegisters.zero ? Op::kStackAddress :
                    op.left == kRegisters.zero ? Op::kAdjustStack : Op::kSetStack;
  return op.bits == 64 && op.op == kind && op.subtract_offset == subtract &&
         op.displacement == (subtract ? -std::int64_t(amount) : std::int64_t(amount));
}

// Consume only steps actually emitted. A missing, folded or rearranged step
// breaks the induction. Calls have already passed VerifyOpenRequest.
class OpenStatePrefix {
 public:
  explicit OpenStatePrefix(artifact::Bytes bytes) : bytes_(bytes) {}
  void Record(std::size_t site, const native::Point& point) {
    if (bytes_.empty() || evidence_.terminal) return;
    if (site != evidence_.words || point.Word(site) != site || bytes_.size() < 4 ||
        !point.operation) return Stop();
    const auto& op = *point.operation;
    if (op.op == native::Op::kCall || op.op == native::Op::kTailCall) {
      ++evidence_.requests;
    } else {
      std::uint32_t word = 0;
      for (unsigned i = 0; i != 4; ++i) word |= std::uint32_t{bytes_[i]} << (8 * i);
      if (!MatchesStateStep(word, op)) return Stop();
    }
    evidence_.terminal = op.PlainReturn() || op.op == native::Op::kTailCall;
    ++evidence_.words;
    bytes_ = bytes_.subspan(4);
  }
  void Stop() { bytes_ = {}; }
  artifact::OpenEntryEvidence Evidence() const { return evidence_; }

 private:
  artifact::Bytes bytes_;
  artifact::OpenEntryEvidence evidence_;
};
}  // namespace abcd::arm64
