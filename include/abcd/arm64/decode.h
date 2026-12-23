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
};
native::Decoded Decode(std::uint32_t word, std::size_t offset,
                       Features features);
native::Decoded Baseline(std::uint32_t word, std::size_t offset);
}  // namespace abcd::arm64
