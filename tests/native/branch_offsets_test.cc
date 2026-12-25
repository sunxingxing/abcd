// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <variant>

#include "abcd/arm64/decode.h"

namespace {

using abcd::native::Failure;
using abcd::native::Operation;

constexpr std::uint32_t kBOpcode = 0x14000000u;      // B imm26
constexpr std::uint32_t kBCondOpcode = 0x54000000u;  // B.cond imm19
constexpr std::uint32_t kCbzOpcode = 0x34000000u;    // CBZ Wt, imm19
constexpr std::uint32_t kTbzOpcode = 0x36000000u;    // TBZ Wt, #0, imm14

std::uint32_t EncodeB(std::int32_t imm26) {
  return kBOpcode | (static_cast<std::uint32_t>(imm26) & 0x03FFFFFFu);
}
std::uint32_t EncodeBCond(std::uint32_t cond, std::int32_t imm19) {
  return kBCondOpcode |
         ((static_cast<std::uint32_t>(imm19) & 0x0007FFFFu) << 5) |
         (cond & 0x0000000Fu);
}
std::uint32_t EncodeCbz(std::int32_t imm19) {
  return kCbzOpcode | ((static_cast<std::uint32_t>(imm19) & 0x0007FFFFu) << 5);
}
std::uint32_t EncodeTbz(std::int32_t imm14) {
  return kTbzOpcode | ((static_cast<std::uint32_t>(imm14) & 0x00003FFFu) << 5);
}

bool DecodesTo(std::uint32_t word, std::int64_t expected) {
  const auto decoded = abcd::arm64::Baseline(word, 0);
  const auto* operation = std::get_if<Operation>(&decoded);
  return operation != nullptr && operation->displacement == expected;
}

bool Rejects(std::uint32_t word, std::size_t byte_offset) {
  return std::holds_alternative<Failure>(
      abcd::arm64::Baseline(word, byte_offset));
}

}  // namespace

int main() {
  int failures = 0;
  const auto decoder = abcd::arm64::SelectDecoder("arm64+cmpbr");
  if (!decoder || abcd::arm64::SelectDecoder("arm64+cmpbr+cmpbr"))
    return EXIT_FAILURE;
  for (unsigned offset = 0; offset < 512; ++offset) {
    const int displacement =
        (static_cast<int>(offset) - (offset >= 256 ? 512 : 0)) * 4;
    for (unsigned opcode : {0x74010000u, 0xf4010000u, 0x74018000u, 0x7401c000u,
                            0x751f8000u, 0xf51f8000u}) {
      const auto word = opcode | (offset << 5) | 31;
      const auto decoded = (*decoder)(word, 4);
      const auto* branch = std::get_if<Operation>(&decoded);
      if (!branch || branch->op != abcd::native::Op::kCompareBranch ||
          branch->displacement != displacement || branch->flags ||
          branch->left != 31 || !abcd::native::Branch(branch->op) ||
          (branch->immediate ? branch->value != 63 : branch->right != 1))
        ++failures;
    }
  }
  for (auto word : {0x74004000u, 0xf4008000u, 0xf400c000u, 0x75004000u,
                    0x74800000u, 0x75a00000u}) {
    const auto decoded = (*decoder)(word, 4);
    const auto* error = std::get_if<Failure>(&decoded);
    if (!error || error->reason != "unknown_encoding") ++failures;
  }
  // ADR and ADRP split the low two immediate bits away from immhi.
  for (auto imm : {0u, 1u, 2u, 3u, 0xfffffu, 0x100000u, 0x1fffffu}) {
    const auto signed_imm =
        imm >= 0x100000 ? std::int64_t(imm) - 0x200000 : std::int64_t(imm);
    const auto fields = ((imm & 3) << 29) | ((imm >> 2) << 5);
    if (!DecodesTo(0x10000000u | fields, signed_imm)) ++failures;
    if (!DecodesTo(0x90000000u | fields, signed_imm * 4096)) ++failures;
  }
  for (auto literal : {0x18000000u, 0x58000000u, 0x98000000u}) {
    if (!DecodesTo(literal | (0x3ffffu << 5), 1048572)) ++failures;
    if (!DecodesTo(literal | (0x40000u << 5), -1048576)) ++failures;
  }
  for (auto literal : {0x1c000000u, 0x5c000000u, 0x9c000000u}) {
    const auto bits = 32u << (literal >> 30);
    for (auto imm : {0x3ffffu, 0x40000u}) {
      const auto decoded = abcd::arm64::Baseline(literal | (imm << 5) | 31, 0);
      auto* op = std::get_if<Operation>(&decoded);
      if (!op || op->op != abcd::native::Op::kRelativeLoad ||
          op->data_view != (bits == 128
                                ? abcd::native::RegisterView::kVectorFull
                                : abcd::native::RegisterView::kVectorLow) ||
          op->dst != 31 || op->bits != bits || op->memory.bits != bits ||
          op->memory.sign ||
          op->displacement != (imm == 0x3ffffu ? 1048572 : -1048576))
        ++failures;
    }
  }
  for (auto imm : {0x3ffffu, 0x40000u}) {
    const auto decoded = abcd::arm64::Baseline(0xd8000000u | (imm << 5), 0);
    const auto* op = std::get_if<Operation>(&decoded);
    if (!op || op->op != abcd::native::Op::kPrefetch ||
        op->displacement != (imm == 0x3ffffu ? 1048572 : -1048576))
      ++failures;
  }
  if (!Rejects(0xdc000000u, 0)) ++failures;
  // Signed 26-bit imm26 boundaries for B.
  if (!DecodesTo(EncodeB(0x01FFFFFF), 134217724)) ++failures;
  if (!DecodesTo(EncodeB(-0x02000000), -134217728)) ++failures;
  if (!DecodesTo(0x95ffffffu, 134217724)) ++failures;
  if (!DecodesTo(0x96000000u, -134217728)) ++failures;
  // Signed 19-bit imm19 boundaries for B.cond and CBZ.
  if (!DecodesTo(EncodeBCond(0x0u, 0x0003FFFF), 1048572)) ++failures;
  if (!DecodesTo(EncodeBCond(0x1u, -0x00040000), -1048576)) ++failures;
  if (!DecodesTo(EncodeCbz(0x0003FFFF), 1048572)) ++failures;
  if (!DecodesTo(EncodeCbz(-0x00040000), -1048576)) ++failures;
  const auto hinted = abcd::arm64::SelectDecoder("arm64+hbc");
  if (!hinted || abcd::arm64::SelectDecoder("arm64+hbc+hbc"))
    return EXIT_FAILURE;
  for (unsigned condition = 0; condition < 16; ++condition) {
    for (int delta : {-262144, -1, 0, 1, 262143}) {
      const auto plain = EncodeBCond(condition, delta);
      const auto consistent = plain | 16u;
      const auto off = abcd::arm64::Baseline(consistent, 12);
      const auto* failure = std::get_if<Failure>(&off);
      if (!failure || failure->reason != "requires_hbc" ||
          failure->offset != 12)
        ++failures;
      for (auto word : {plain, consistent}) {
        const auto decoded = (*hinted)(word, 12);
        const auto* op = std::get_if<Operation>(&decoded);
        const auto expected = condition >= 14 ? abcd::native::Op::kBranch
                                              : abcd::native::Op::kConditional;
        if (!op || op->op != expected || op->condition != condition ||
            op->displacement != 4 * delta)
          ++failures;
      }
    }
  }
  // Check nearby unassigned and exception encodings cannot alias branches.
  for (auto word : {0x55000010u, 0xd4000000u, 0xd65f0001u, 0xd503201eu})
    if (!std::holds_alternative<Failure>((*hinted)(word, 0))) ++failures;
  // Signed 14-bit imm14 boundaries for TBZ.
  if (!DecodesTo(EncodeTbz(0x00001FFF), 32764)) ++failures;
  if (!DecodesTo(EncodeTbz(-0x00002000), -32768)) ++failures;
  // BL is distinct from a branch. The image proves its target later.
  for (auto word : {0x94000000u, 0x97ffffffu}) {
    auto decoded = abcd::arm64::Baseline(word, 4096);
    auto* call = std::get_if<Operation>(&decoded);
    if (!call || call->op != abcd::native::Op::kCall ||
        call->displacement != (word == 0x94000000u ? 0 : -4))
      ++failures;
  }
  for (unsigned reg = 0; reg != 32; ++reg) {
    auto jump = abcd::arm64::Baseline(0xd61f0000u | (reg << 5), 0);
    auto* branch = std::get_if<Operation>(&jump);
    if (!branch || branch->op != abcd::native::Op::kBranch ||
        !branch->register_target || branch->left != reg || branch->bits != 64)
      ++failures;
    auto decoded = abcd::arm64::Baseline(0xd63f0000u | (reg << 5), 0);
    auto* call = std::get_if<Operation>(&decoded);
    if (!call || call->op != abcd::native::Op::kCall ||
        !call->register_target || call->left != reg || call->bits != 64)
      ++failures;
  }
  if (!Rejects(0xd63f0001u, 0)) ++failures;
  if (!Rejects(0x94000000u, 2)) ++failures;
  // Unaligned instruction addresses are rejected for every branch form.
  if (!Rejects(EncodeB(4), 2)) ++failures;
  if (!Rejects(EncodeBCond(0x0u, 8), 1)) ++failures;
  if (!Rejects(EncodeCbz(8), 3)) ++failures;
  if (!Rejects(EncodeTbz(8), 5)) ++failures;
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
