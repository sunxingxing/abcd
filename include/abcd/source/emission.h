// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EMISSION_H_
#define ABCD_SOURCE_EMISSION_H_

#include "abcd/memory_limit.h"
#include <cstddef>

namespace abcd::source {
enum class EmitError {
  kOutputLimit,
  kWrite,
  kInvalidBinding,
  kInvalidExpression,
  kNaNPayload
};
struct EmitBudget {
  std::size_t bytes = kProcessMemoryBytes;
};
}  // namespace abcd::source
#endif
