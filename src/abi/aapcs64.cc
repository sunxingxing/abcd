// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abi/aapcs64.h"
namespace abcd::abi {
std::string_view ValidateLeaf(const native::Operation& operation,
                              const native::RegisterRoles& roles) {
  using native::Op;
  if (operation.op == Op::kReturn)
    return operation.bits == 64 && operation.left == roles.link
               ? ""
               : "nonstandard_return";
  if (operation.op == Op::kNop || native::Branch(operation.op) ||
      operation.dst == roles.zero)
    return {};
  if (operation.dst == roles.link) return "link_register_modified";
  if (operation.dst == roles.platform) return "platform_register_modified";
  if (operation.dst >= roles.first_preserved &&
      operation.dst <= roles.last_preserved)
    return "preserved_register_modified";
  return {};
}
}  // namespace abcd::abi
