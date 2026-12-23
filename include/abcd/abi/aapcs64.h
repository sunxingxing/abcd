// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <memory>

#include "abcd/native/operation.h"
namespace abcd::abi {
// Arm 64-bit Procedure Call Standard. Only proven leaf returns are accepted.
struct Aapcs64Leaf {
  struct State {
    std::int64_t offset = 0;

   private:
    friend struct Aapcs64Leaf;
    struct Saves;
    std::shared_ptr<Saves> slots;
    std::uint32_t dirty = 0;
    Saves& Edit();
    void Invalidate(std::int64_t start, std::int64_t end);
    bool Matches(std::int64_t start, unsigned id) const;
  };
  static State Entry() { return {}; }
  static native::JoinResult Join(State& previous, const State& incoming);
  static std::string_view Transfer(const native::Operation& operation,
                                   const native::RegisterRoles& roles,
                                   State& state);
};
}  // namespace abcd::abi
