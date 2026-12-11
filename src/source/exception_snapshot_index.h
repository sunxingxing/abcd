// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_SNAPSHOT_INDEX_H_
#define ABCD_SOURCE_EXCEPTION_SNAPSHOT_INDEX_H_

#include "exception_copy_emission.h"

namespace abcd::source {
struct ExceptionSnapshotId {
  std::uint32_t value;
  auto operator<=>(const ExceptionSnapshotId&) const = default;
};
struct ExceptionSnapshotRange { std::uint32_t first, count; };
// Canonical, slot-sorted contents remain available to stage planning. Equal
// IDs mean exact operands, not merely a common handler or result producer.
// No entry for a nonthrowing operation; an empty snapshot has a real ID.
// This is an index of original obligations, not permission to move a save.
struct ExceptionSnapshotIndex {
  std::vector<std::optional<ExceptionSnapshotId>> operations;
  std::vector<ExceptionSnapshotRange> snapshots;
  std::vector<StageAssignment> cells;
};
struct ExceptionResultStages;
// Prefix obligations only. Equality is NOT equality of full catch state: the
// excluded slots retain the separately verified normal-result write schedule.
struct ExceptionPrefixSnapshots { ExceptionSnapshotIndex remaining; };
ExceptionPrefixSnapshots BuildExceptionPrefixSnapshots(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::WorkBlockId entry, const ExceptionResultStages&,
    TreeCheckBudget&);
// Requires the same validated copies/aliases as IndexExceptionSnapshots.
// O((P+B) log(B+1) + sum(P_b log(P_b+1)) + I) work, O(P+B+I) space,
// for P phi copies, B bundles, I operations and P_b staged cells per bundle.
// Scratch and results are
// both charged; canonical storage contains each distinct snapshot once.
ExceptionSnapshotIndex BuildExceptionSnapshotIndex(
    const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
}  // namespace abcd::source
#endif
