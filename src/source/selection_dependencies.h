// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_DEPENDENCIES_H_
#define ABCD_SOURCE_SELECTION_DEPENDENCIES_H_
#include "logical_regions.h"
#include "../phase_arena.h"
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

namespace abcd::source {
// One exact region census. Both reference forms and evaluation scheduling
// read the same ordinals. Published domains and owner choices are not inputs.
class SelectionForest {
 public:
  struct View {
    std::span<const SelectionRegion> regions;
    std::span<const std::optional<std::size_t>> branches;
    std::span<const std::size_t> order;
    bool has_prefix = false;
  };
  SelectionForest(const analysis::ValueProgram&, std::span<const SelectionRegion>, PhaseArena&);
  SelectionForest(const SelectionForest&) = delete;
  SelectionForest& operator=(const SelectionForest&) = delete;
  View Traversal() const & { return {regions_, branches_, order_, has_prefix_}; }
  View Traversal() const && = delete;
 private:
  friend class SelectionDependencies;
  struct Interval { std::size_t begin, end; };
  std::span<const SelectionRegion> regions_;
  std::pmr::vector<std::optional<std::size_t>> branches_;
  std::pmr::vector<std::size_t> order_;
  std::pmr::vector<Interval> intervals_;
  bool has_prefix_ = false;
};

// Prefix domains are separate obligations. Only this solve can suspend or
// publish them, even if another consumer has exactly the same structural order.
class SelectionDependencies {
 public:
  SelectionDependencies(const analysis::ValueProgram&, std::span<const SelectionRegion>);
  SelectionDependencies(const SelectionDependencies&) = delete;
  SelectionDependencies& operator=(const SelectionDependencies&) = delete;
  SelectionForest::View Traversal() const & { return forest_.Traversal(); }
  SelectionForest::View Traversal() const && = delete;
  bool Ready(std::span<const SelectionRegion* const>);
  bool PrefixesReady(analysis::OpId parent) const;
  void Publish(const SelectionRegion&);
 private:
  std::size_t At(analysis::OpId) const;
  void Set(std::size_t, bool);
  std::size_t Sum(std::size_t) const;
  PhaseArena scratch_;
  SelectionForest forest_;
  std::pmr::vector<std::size_t> sums_{&scratch_}, changed_{&scratch_};
  std::pmr::vector<std::uint8_t> pending_{&scratch_};
};
}  // namespace abcd::source
#endif
