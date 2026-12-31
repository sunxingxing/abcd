// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_KEY_FAILURE_H_
#define ABCD_SOURCE_CLASS_KEY_FAILURE_H_

#include "abcd/analysis/value_ir.h"

namespace abcd::source {
enum class ClassKeyPlacementError : std::uint8_t {
  kHeritageOrder, kStaticInstallationOrder, kSharedAccessorConversion
};

// Reuse the per-operation definition byte for known class-key refusals.
struct ClassKeyPlacement {
  bool definition : 1 = false;
  bool heritage_order : 1 = false;
  bool static_installation_order : 1 = false;
  bool shared_accessor_conversion : 1 = false;
  bool ark_timing : 1 = false;
  bool save_heritage : 1 = false;

  [[nodiscard]] bool Refused() const {
    return heritage_order || static_installation_order || shared_accessor_conversion;
  }
};
static_assert(sizeof(ClassKeyPlacement) == 1);

struct ClassKeyPlacementFailure {
  analysis::OpId operation;
  ClassKeyPlacement placement;
};
}  // namespace abcd::source

#endif
