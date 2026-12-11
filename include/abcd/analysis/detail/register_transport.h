// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DETAIL_REGISTER_TRANSPORT_H_
#define ABCD_ANALYSIS_DETAIL_REGISTER_TRANSPORT_H_

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis::detail {
inline bool RegisterTransport(const SemanticOperation& operation) {
  const auto* copy = std::get_if<ScalarAssignment>(&operation);
  if (!copy || copy->completion != CompletionEffect::kNormal) return false;
  const auto* value = std::get_if<ScalarValue>(&copy->expression);
  return value && (std::holds_alternative<Accumulator>(*value) ||
                   std::holds_alternative<abc::RegisterId>(*value));
}
}  // namespace abcd::analysis::detail
#endif
