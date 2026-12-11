// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CAPTURE_EFFECT_H_
#define ABCD_ANALYSIS_CAPTURE_EFFECT_H_

#include "abcd/abc/method_body.h"
#include "abcd/analysis/environment_index.h"

namespace abcd::analysis {
// Same immutable body/profile/file evidence. The list bounds every write by
// this creation and its descendants to the creation's ordinary environment
// chain. No certificate at a creation means unknown writes. An empty list
// proves read-only capture. This conveys no initialization or value fact.
struct CapturePreservation {
  abc::CodeOffset pc;
  std::vector<CapturedSlot> writes;
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_CAPTURE_EFFECT_H_
