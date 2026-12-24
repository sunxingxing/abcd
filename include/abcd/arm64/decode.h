// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/native/operation.h"
namespace abcd::arm64 {
inline constexpr native::RegisterRoles kRegisters{30, 18, 19, 29, 31, 32, 29};
static_assert(kRegisters.Valid());
native::Result Render(std::span<const native::Point> graph, std::size_t count,
                      artifact::ByteOrder order);
struct Features {
  bool cssc = false;
  bool flagm = false;
  bool flagm2 = false;
  bool lor = false;
  bool rcpc = false;
  bool rcpc2 = false;
  bool lse = false;
  bool speculation_barrier = false;
  bool fp16 = false;
  bool frintts = false;
  bool hbc = false;
  bool crc = false;
  bool dot_product = false;
  bool integer_matrix = false;
  bool rounding_double_multiply = false;
};
std::optional<native::Decoder> SelectDecoder(std::string_view profile);
native::Decoded Decode(std::uint32_t word, std::size_t offset,
                       Features features);
native::Decoded Baseline(std::uint32_t word, std::size_t offset);
}  // namespace abcd::arm64
