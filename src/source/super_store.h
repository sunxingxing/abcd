// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SUPER_STORE_H_
#define ABCD_SOURCE_SUPER_STORE_H_
#include "abcd/source/source_tree.h"
#include "tree_checks.h"
namespace abcd::source {
// Ark resolves GetSuperBase/ToPropertyKey at PutValue, after the RHS. Native
// JS acquires the Reference first. Rule out intrinsically effectful RHSs
// during tree verification. Ordinary binding reads still require the shared
// initialization and effects proof at their actual projected occurrences.
[[nodiscard]] std::vector<std::uint8_t> SuperStoreRhsCandidates(
    const FunctionTree&, TreeCheckBudget&);
}
#endif
