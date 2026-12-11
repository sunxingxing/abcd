// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_DEPENDENCIES_H_
#define ABCD_SOURCE_SELECTION_DEPENDENCIES_H_
#include "logical_regions.h"
#include <memory>
namespace abcd::source {
// Prefix domains are separate obligations, not implicitly owned expressions.
// A route may seal its own members together; other contained prefixes must
// already have independent domain proofs. Publication never follows a marker
// alone. Per-method, single-builder state; original selection identities stay.
class SelectionDependencies {
 public:
  SelectionDependencies(const analysis::ValueProgram&, std::span<const SelectionRegion>, TreeCheckBudget&);
  ~SelectionDependencies();
  SelectionDependencies(const SelectionDependencies&) = delete;
  SelectionDependencies& operator=(const SelectionDependencies&) = delete;
  bool Ready(std::span<const SelectionRegion* const>);
  // A statement-owned parent can receive a child value without being
  // inlined itself, but all its nested prefixes must already be expressions.
  bool PrefixesReady(analysis::OpId parent) const;
  void Publish(const SelectionRegion&);
 private:
  struct Index;
  std::unique_ptr<Index> index_;
  TreeCheckBudget& budget_;
  std::size_t bytes_ = 0;
};
}
#endif
