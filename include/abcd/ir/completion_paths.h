// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/effects.h"

namespace abcd::ir {
// Static successors in the projected execution domain. A possible normal
// edge is not a termination guarantee. The absence of a handler is not a
// no-throw proof. Unknown includes both exceptional domains.
struct CompletionPaths {
  bool normal, language_throw, machine_fault;
};

constexpr CompletionPaths PathsFor(Completion completion) {
  switch (completion) {
    case Completion::kImpossible: return {true, false, false};
    case Completion::kMayThrow: return {true, true, false};
    case Completion::kAlwaysThrow: return {false, true, false};
    case Completion::kMayFault: return {true, false, true};
    case Completion::kAlwaysFault: return {false, false, true};
    case Completion::kUnknown: break;
  }
  return {true, true, true};
}
}  // namespace abcd::ir
