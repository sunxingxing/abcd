// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LITERAL_FIELD_TYPES_H_
#define ABCD_SOURCE_LITERAL_FIELD_TYPES_H_
#include <array>
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
struct LiteralFieldRange {
  std::size_t first = 0, count = 0;
  bool operator==(const LiteralFieldRange&) const = default;
};
struct LiteralFieldObject {
  analysis::OpId allocation, last, call, callee;
  analysis::UseId argument;
  bool operator==(const LiteralFieldObject&) const = default;
};
// Conditional evaluation with no selected result. The original entry and
// exit of each arm remain distinct, even when that arm is an empty edge.
struct DiscardedSelectionArm {
  analysis::EdgeId entry, exit;
  std::vector<analysis::OpId> roots;
  bool operator==(const DiscardedSelectionArm&) const = default;
};
struct DiscardedSelection {
  analysis::OpId branch;
  analysis::WorkBlockId join;
  std::array<DiscardedSelectionArm, 2> arms;
  bool operator==(const DiscardedSelection&) const = default;
};
struct LiteralFieldSelection {
  analysis::OpId field;
  std::size_t ordinal;
  DiscardedSelection selection;
  bool operator==(const LiteralFieldSelection&) const = default;
};
// Prefix roots retain their original SSA snapshots. The native property value
// sequences them at their original point, not before the saved member lookup.
struct LiteralFields {
  std::vector<LiteralFieldObject> objects;
  std::vector<LiteralFieldSelection> selections;
  std::vector<std::size_t> branches;
  std::vector<analysis::OpId> selection_roots;
  std::vector<LiteralFieldRange> fields;
  std::vector<analysis::OpId> prefixes, nested;
  std::vector<std::optional<analysis::OpId>> prefix_fields, members;
  // Normal construction replay retains the original final field, which is
  // also the point at which all prefix and RHS syntax is available to emit.
  std::vector<std::optional<analysis::OpId>> commits;
  bool operator==(const LiteralFields&) const = default;
};
}  // namespace abcd::source
#endif
