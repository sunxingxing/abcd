// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_RETURN_FLOW_H_
#define ABCD_SOURCE_GENERATOR_RETURN_FLOW_H_

#include "../analysis/yield_catch_graph.h"
#include "abcd/abc/frame_layout.h"
#include "abcd/analysis/exception_ssa.h"

namespace abcd::source {
// Discover disjoint source return intervals in the original capture graph.
// The caller selects instructions not already owned by another protocol.
// The resolver must settle the original generator with undefined and done,
// and every normal path from the retained entry must return that resolution.
[[nodiscard]] std::vector<analysis::CompletedAsyncExit> ProveBareAsyncReturnFlows(
    const abc::MethodBody&, const abc::FrameLayout&, const analysis::ExceptionFlow&, const analysis::ExceptionSsa&,
    std::size_t creation, std::span<const std::uint8_t> selected, std::size_t bytes);
}  // namespace abcd::source
#endif
