// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONDITION_PREFIX_H_
#define ABCD_SOURCE_CONDITION_PREFIX_H_
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
// A retained snapshot evaluated only when its scalar condition is reached.
// The branch is an execution domain, not the enclosing selection's header.
struct ConditionPrefix {
  analysis::OpId operation, branch;
  bool operator==(const ConditionPrefix&) const = default;
};
}
#endif
