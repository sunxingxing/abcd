// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SEMANTIC_OPERATION_INTERNAL_H_
#define ABCD_ANALYSIS_SEMANTIC_OPERATION_INTERNAL_H_

#include <variant>

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis {
// As with IsValueOperation, resolve the large variant's index at compile time.
template <class T>
[[nodiscard]] constexpr bool IsSemanticOperation(const SemanticOperation& operation) noexcept {
  return std::get_if<T>(&operation) != nullptr;
}

[[nodiscard]] inline bool CapturesEnvironment(const SemanticOperation& operation) noexcept {
  return IsSemanticOperation<FunctionCreation>(operation) ||
         IsSemanticOperation<ClassCreation>(operation) ||
         IsSemanticOperation<BufferedObjectCreation>(operation) ||
         IsSemanticOperation<BufferedArrayCreation>(operation);
}
} // namespace abcd::analysis
#endif
