// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abi/aapcs64.h"

#include <limits>
namespace abcd::abi {
std::string_view Aapcs64Leaf::Transfer(const native::Operation& operation,
                                       const native::RegisterRoles& roles,
                                       std::int64_t& stack) {
  using native::Op;
  if (operation.op == Op::kReturn && stack != 0) return "unbalanced_stack";
  const auto& access = operation.memory;
  if (access.stack || operation.op == Op::kAdjustStack) {
    using Bounds = std::numeric_limits<std::int64_t>;
    if (stack % 16) return "unaligned_stack_access";
    const auto delta = operation.displacement;
    if ((delta < 0 && stack < Bounds::min() - delta) ||
        (delta > 0 && stack > Bounds::max() - delta))
      return "stack_offset_overflow";
    const auto adjusted = stack + delta;
    if (access.Writeback() || operation.op == Op::kAdjustStack) {
      if (adjusted > 0) return "stack_above_entry";
      if (adjusted % 16) return "unaligned_stack_adjustment";
    }
    if (access.stack) {
      if ((operation.op != Op::kLoad && operation.op != Op::kStore) ||
          (access.bits != 8 && access.bits != 16 && access.bits != 32 &&
           access.bits != 64))
        return "unsupported_stack_access";
      const auto span = (access.bits / 8) * (access.pair ? 2 : 1);
      const auto start =
          access.mode == native::AddressMode::kPostIndex ? stack : adjusted;
      const auto active =
          access.mode == native::AddressMode::kPreIndex ? adjusted : stack;
      if (start < active) return "below_stack_pointer";
      if (start > Bounds::max() - span) return "stack_range_overflow";
    }
    if (access.Writeback() || operation.op == Op::kAdjustStack)
      stack = adjusted;
  }
  if (operation.op == Op::kReturn)
    return operation.bits == 64 && operation.left == roles.link
               ? ""
               : "nonstandard_return";
  if (operation.op == Op::kNop || operation.op == Op::kAdjustStack ||
      native::Branch(operation.op))
    return {};
  auto write = [&](unsigned id) -> std::string_view {
    if (id == roles.link) return "link_register_modified";
    if (id == roles.platform) return "platform_register_modified";
    if (id >= roles.first_preserved && id <= roles.last_preserved)
      return "preserved_register_modified";
    return {};
  };
  if (operation.memory.Writeback() && !operation.memory.stack) {
    if (auto reason = write(operation.left); !reason.empty()) return reason;
  }
  if (operation.op == Op::kLoad && operation.memory.pair) {
    if (auto reason = write(operation.right); !reason.empty()) return reason;
  }
  if (operation.op == Op::kStore || operation.dst == roles.zero) return {};
  return write(operation.dst);
}
}  // namespace abcd::abi
