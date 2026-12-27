// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "abcd/ir/phi_row.h"
#include "abcd/native/recover.h"

namespace abcd::native {
// Site numbers belong to one sealed register projection. A direct origin
// names its physical store. A join indexes a row of the very same operands
// used for the slot's SSA value, including parallel edges and backedges.
struct RegisterFacts::FrameSources {
  struct Origin {
    std::uint32_t store = UINT32_MAX;
    std::uint32_t join = UINT32_MAX;
  };
  struct Reload {
    std::uint32_t site;
    Origin origin;
    // The physical origin can outlive any knowledge of the stored bits.
    std::optional<ArgumentExpression> expression;
  };
  std::vector<Reload> reloads;
  std::vector<ir::PhiRow> joins;
  std::vector<Origin> inputs;
};
}  // namespace abcd::native
