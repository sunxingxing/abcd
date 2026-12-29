// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_RANGE_H_
#define ABCD_ANALYSIS_REGISTER_RANGE_H_

#include "abcd/analysis/register_effect.h"

namespace abcd::analysis {
// A compact suffix must fit both the register ID space and the occurrence
// count including fixed reads. Frame membership belongs to the SSA importer.
[[nodiscard]] constexpr bool FitsReadRange(RegisterRange range, std::uint32_t prefix) {
  return range.count <= UINT32_MAX - prefix &&
         (!range.count || range.count - 1 <= UINT32_MAX - range.first.value);
}
}  // namespace abcd::analysis
#endif
