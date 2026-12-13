// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_OPERATION_INTERNAL_H_
#define ABCD_ANALYSIS_VALUE_OPERATION_INTERNAL_H_

#include <variant>

#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
// For this large variant, Clang -O1 with libstdc++ can leave the type
// search in holds_alternative at runtime. get_if<T> resolves the index
// as a template argument and still returns null for a valueless variant.
template <class T>
[[nodiscard]] constexpr bool IsValueOperation(const ValueOperation& operation) noexcept {
  return std::get_if<T>(&operation) != nullptr;
}
} // namespace abcd::analysis
#endif
