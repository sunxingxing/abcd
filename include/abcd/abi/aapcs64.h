// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <memory>

#include "abcd/native/operation.h"
namespace abcd::abi {
// Arm 64-bit Procedure Call Standard. Normal returns and proven callees.
struct Aapcs64 {
  struct State {
    std::int64_t offset = 0;

   private:
    friend struct Aapcs64;
    struct Saves;
    struct Indices;
    std::uint32_t tracked = 0, known = 0;
    std::shared_ptr<Indices> indices;
    bool JoinIndices(const State& incoming);
    void UpdateIndices(const native::Operation& op,
                       const native::RegisterRoles& roles);
    bool IndexOffset(const native::Operation& op,
                     const native::RegisterRoles& roles,
                     std::int64_t& delta) const;
    std::shared_ptr<Saves> slots;
    std::uint32_t dirty = 0;
    Saves& Edit();
    void Invalidate(std::int64_t start, std::int64_t end);
    bool Matches(std::int64_t start, unsigned id) const;
  };
  static State Entry(std::uint32_t tracked = 0) {
    State state;
    state.tracked = tracked;
    return state;
  }
  static native::JoinResult Join(State& previous, const State& incoming);
  static std::string_view Transfer(const native::Operation& operation,
                                   const native::RegisterRoles& roles,
                                   State& state,
                                   bool* private_writes = nullptr);
};
}  // namespace abcd::abi
