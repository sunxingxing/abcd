// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_HEAD_H_
#define ABCD_SOURCE_MODULE_HEAD_H_

#include "phased_function_file.h"

namespace abcd::source {
// The original Before state must already name the same installed head on
// every path. Allocation alone does not establish slot initialization.
inline bool SharesModuleHead(const FilePhasedFunction& entry, std::optional<analysis::OpId> head, analysis::OpId site) {
  const auto& topology = entry.Phases().SendableEnvironments();
  return topology && topology->flow.allocations.size() == 1 &&
      (!head || topology->flow.allocations.front().instruction == head->value) &&
      site.value < topology->flow.before.size() &&
      topology->flow.before[site.value] == analysis::EnvironmentRef{topology->flow.allocations.front().environment};
}
}  // namespace abcd::source
#endif
