// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/native/operation.h"
namespace abcd::abi {
// Arm 64-bit Procedure Call Standard. Only proven leaf returns are accepted.
struct Aapcs64Leaf {
  using State = std::int64_t;
  static constexpr State Entry() { return 0; }
  static constexpr std::string_view Join(State previous, State incoming) {
    return previous == incoming ? "" : "inconsistent_stack_join";
  }
  static std::string_view Transfer(const native::Operation& operation,
                                   const native::RegisterRoles& roles,
                                   std::int64_t& stack);
};
}  // namespace abcd::abi
