// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/control_layout.h"

namespace abcd::native::detail {
// The projection indexes argument_layouts. A reload can establish the
// path while still requiring the actual value read from the frame.
struct ArgumentDefinition {
  enum class Origin { kEntry, kReload, kWriteback };
  std::size_t projection, site;
  Origin origin;
};

using ElementWindows = std::shared_ptr<const artifact::ElementSubobjects>;
ElementWindows IntersectElementWindows(const ElementWindows& windows,
                                       const artifact::AddressMembers& original,
                                       const artifact::ElementLayout& next);
ElementWindows RebaseElementWindows(const ElementWindows& windows,
                                    const artifact::AddressMembers& original,
                                    const artifact::AddressMembers& merged);

void PlanSubobjects(ControlLayout& layout, std::span<const artifact::AddressArgument> arguments,
                    std::span<const ArgumentDefinition> definitions);
}  // namespace abcd::native::detail
