// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_POST_CLOSE_CONTROL_H_
#define ABCD_SOURCE_POST_CLOSE_CONTROL_H_

#include "exception_topology.h"

namespace abcd::source {
// Move independently proved terminal tails out of an inherited iterator scope.
// The result marks overrides, including overrides to a scope with no loop.
std::vector<std::uint8_t> ReanchorClosedTails(ExceptionTopology&, const analysis::ValueProgram&,
    std::span<std::optional<LoopId>> inherited, ControlQuota&);

}  // namespace abcd::source
#endif  // ABCD_SOURCE_POST_CLOSE_CONTROL_H_
