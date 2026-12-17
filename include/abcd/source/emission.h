// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EMISSION_H_
#define ABCD_SOURCE_EMISSION_H_

#include <cstddef>

namespace abcd::source {
enum class EmitError {
  kOutputLimit,
  kWrite,
  kInvalidBinding,
  kInvalidExpression,
  kNaNPayload
};
}  // namespace abcd::source
#endif
