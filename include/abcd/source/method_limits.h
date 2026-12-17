// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_LIMITS_H_
#define ABCD_SOURCE_METHOD_LIMITS_H_

#include <chrono>

#include "abcd/abc/metadata_index.h"

namespace abcd::source {
inline constexpr auto kSlowMethodTime = std::chrono::seconds{1};
inline constexpr auto kMethodTimeBaseline = std::chrono::seconds{2};
using SlowMethodObserver = void (*)(abc::EntityOffset, std::chrono::milliseconds);
}  // namespace abcd::source
#endif
