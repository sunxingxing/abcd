// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/artifact/frontend.h"

namespace abcd::native {
// Validate the geometry of an already selected return projection. Evidence
// about the original index direction belongs to the module's use analysis.
bool ValidReturnView(std::uint64_t stride, const artifact::AddressMembers& members,
                     std::int64_t displacement, const artifact::AddressMembers& prefix,
                     std::uint64_t outer_stride);
}  // namespace abcd::native
