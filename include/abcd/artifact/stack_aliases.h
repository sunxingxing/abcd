// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// Stream half-open input-minus-SP intervals in write order. Missing
// intervals supply no disjointness proof. The write index is site-local.
using StackConflictVisitor = std::function<void(std::size_t, std::int64_t, std::int64_t)>;
void VisitStackConflicts(const CheckedWrite& site, const StackConflictVisitor& visit);
}  // namespace abcd::artifact
