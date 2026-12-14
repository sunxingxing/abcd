// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_CAPTURE_FLOW_H_
#define ABCD_SOURCE_CLASS_CAPTURE_FLOW_H_

#include "tree_flow.h"

namespace abcd::source {
// A provisional creator is reverified after filling the class bodies.
// With no lexical cells, renewal or parameter creation, the capture anchor
// and sendable declaration checks need only the checked creation map and
// revisions. Never publish this reduced view as a completed tree proof.
inline void RetainClassCaptureFlow(TreeFlow& flow) {
  const auto& original = flow.original;
  if (!original || original->cells || !flow.cells.empty() ||
      !flow.cell_bindings.empty() || original->environment_renewal ||
      !original->carried_slots.empty() || !original->guarded_local_slots.empty() ||
      original->phased_defaults || original->parameter_defaults || original->parameter_expressions) return;
  TreeFlow capture;
  capture.value_revision = flow.value_revision;
  capture.cfg_revision = flow.cfg_revision;
  capture.expressions = std::move(flow.expressions);
  flow = std::move(capture);
}
}  // namespace abcd::source
#endif
