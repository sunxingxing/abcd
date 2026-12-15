// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONCURRENT_BOUNDARY_H_
#define ABCD_SOURCE_CONCURRENT_BOUNDARY_H_
#include "cell_plan.h"
#include "abcd/source/concurrent_directive.h"
namespace abcd::source {
class DefaultBody;
class PhasedParameterDefaults;
// Consume the already verified, descendant-inclusive storage summary. A pure
// forwarded demand is a boundary capture even without a body lexical access.
std::variant<std::optional<ConcurrentParameterCapture>, ConcurrentFailure> VerifyConcurrentBoundary(
    const analysis::ValueProgram&, const CellPlan*, const DefaultBody* = nullptr,
    const analysis::ValueEnvironments* = nullptr, const PhasedParameterDefaults* = nullptr);
}
#endif
