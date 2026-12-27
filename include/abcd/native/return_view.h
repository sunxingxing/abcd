// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <span>

#include "abcd/artifact/return_uses.h"

namespace abcd::native {
// Validate the geometry of an already selected return projection. Evidence
// about the original index direction belongs to the module's use analysis.
bool ValidReturnView(std::uint64_t stride, const artifact::AddressMembers& members,
                     std::int64_t displacement, const artifact::AddressMembers& prefix,
                     std::span<const std::uint64_t> slice_strides);
bool ValidReturnPointees(const artifact::AddressMembers& root,
                         const artifact::AddressMembers& prefix,
                         std::span<const artifact::ReturnPointee> pointees);
}  // namespace abcd::native
