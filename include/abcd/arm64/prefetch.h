// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>

#include "abcd/arm64/fields.h"

namespace abcd::arm64 {

// A range hint describes potential future accesses. Do not expand the
// range into loads or infer a readable span from the metadata.
struct PrefetchRange {
  std::int32_t length;
  std::int32_t stride;
  std::uint32_t count;
  std::optional<std::uint32_t> reuse;
};

constexpr PrefetchRange DecodePrefetchRange(std::uint64_t metadata) {
  constexpr unsigned mask = (1u << 22) - 1;
  const auto signed_part = [](unsigned field) {
    return static_cast<std::int32_t>(SignedField(field & mask, 22));
  };
  const auto reuse = static_cast<unsigned>(metadata >> 60);
  return {signed_part(static_cast<unsigned>(metadata)),
          signed_part(static_cast<unsigned>(metadata >> 38)),
          static_cast<std::uint32_t>((metadata >> 22) & 0xffff) + 1,
          reuse ? std::optional{32768u << (15 - reuse)} : std::nullopt};
}

}  // namespace abcd::arm64
