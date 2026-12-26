// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/control_layout.h"

namespace abcd::native::detail {
// An entry-based addition or a named post-index writeback. The
// projection indexes argument_layouts. Only the value can be reused.
struct ArgumentDefinition {
  std::size_t projection, site;
};

void PlanSubobjects(ControlLayout& layout, std::span<const artifact::AddressArgument> arguments,
                    std::span<const ArgumentDefinition> definitions);
}  // namespace abcd::native::detail
