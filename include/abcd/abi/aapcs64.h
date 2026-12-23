// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/native/operation.h"
namespace abcd::abi {
// Arm 64-bit Procedure Call Standard. Only proven leaf returns are accepted.
std::string_view ValidateLeaf(const native::Operation& operation,
                              const native::RegisterRoles& roles);
}  // namespace abcd::abi
