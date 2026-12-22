// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SWITCH_REGION_H_
#define ABCD_SOURCE_SWITCH_REGION_H_
#include "control_skeleton.h"

#include <limits>
#include <utility>
namespace abcd::source {
struct SwitchTest {
  analysis::WorkBlockId block;
  analysis::OpId branch, comparison;
  analysis::ValueId discriminant;
  analysis::EdgeId match, miss;
  bool discriminant_on_left = true;
  bool operator==(const SwitchTest&) const = default;
};
struct SwitchClause {
  std::optional<SwitchTest> test;
  // Empty adjacent labels do not claim their shared body's entry twice.
  std::optional<analysis::WorkBlockId> body;
  // A matching edge may continue directly after the switch. Its case owns
  // only the edge program and break, leaving the continuation with its owner.
  std::optional<SwitchPort> entry_break;
  bool operator==(const SwitchClause&) const = default;
};
// Keep physical targets for edge/phi checks. Syntax and scope walks enter
// a body starting at a child loop through its verified loop wrapper.
ControlId SwitchBodyEntry(const ControlPlan&, analysis::WorkBlockId);
inline std::optional<ControlId> SwitchClauseEntry(const ControlPlan& plan, const SwitchClause& clause,
                                                  std::size_t original_nodes) {
  if (clause.entry_break) return ControlId{static_cast<std::uint32_t>(original_nodes + clause.entry_break->port)};
  if (clause.body) return SwitchBodyEntry(plan,*clause.body);
  return std::nullopt;
}
struct SwitchRegion {
  analysis::WorkBlockId entry;
  std::optional<analysis::WorkBlockId> follow;
  analysis::ValueId discriminant;
  std::uint32_t first_clause, clause_count;
  bool shared_follow = false;
  // In forward order. The first tail is reached by a native break.
  // Later tails and finally follow are reached by leaving a lexical block.
  std::vector<analysis::WorkBlockId> tails{};
  std::uint32_t first_wrapper = 0;
  std::optional<SwitchPort> miss_break{};
  // A shared break out of the containing loop is never the normal
  // switch continuation. Loop control retains its original edges.
  std::optional<analysis::WorkBlockId> enclosing_exit{};
  bool operator==(const SwitchRegion&) const = default;
};
inline std::optional<ControlId> SwitchContinuation(const ControlPlan& plan,
                                                     const SwitchRegion& region) {
  if (region.shared_follow) return plan.nodes[region.entry.value].next;
  if (region.follow) return SwitchBodyEntry(plan,*region.follow);
  return std::nullopt;
}
enum class SwitchPortKind : std::uint8_t {
  kMatch,
  kMiss,
  kMatchBreak,
  // Multiple adjacent tests reach this break. Edge copies belong to
  // the individual match predicates, including the last one.
  kGroupBreak,
  kMissBreak,
  kBreak,
  kFallThrough
};
struct SwitchPortEvidence {
  // A shared tail belongs to the dispatch, never to an arbitrary case.
  // Its exact owner is indexed by the original edge source.
  static constexpr auto kNoClause = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t region, clause;
  analysis::EdgeId edge;
  SwitchPortKind kind;
  bool operator==(const SwitchPortEvidence&) const = default;
};
struct SwitchBlockOwner {
  std::uint32_t region;
  std::optional<std::uint32_t> clause;
  std::optional<std::uint32_t> tail{};
  bool Dispatch() const { return !clause && !tail; }
  bool operator==(const SwitchBlockOwner&) const = default;
};
struct SwitchRegions {
  ControlFailure seed;
  std::uint32_t wrapper_count = 0;
  std::vector<SwitchRegion> regions;
  std::vector<SwitchClause> clauses;
  std::vector<SwitchPortEvidence> ports;
  std::vector<std::optional<SwitchBlockOwner>> blocks;
  std::vector<ScopedControlEntry> entries;
  // Only independent entries outside their natural scope, by header ID.
  std::vector<std::pair<analysis::WorkBlockId,LoopId>> loop_entries;
  std::size_t WrapperSlot(std::uint32_t index, std::size_t tail) const {
    return regions.size() + regions[index].first_wrapper + tail;
  }
  // Landing order is available before wrapper IDs are assigned.
  std::optional<std::size_t> LandingOrdinal(std::uint32_t index, analysis::WorkBlockId target) const {
    if (index >= regions.size() || target.value >= blocks.size()) return {};
    const auto& region = regions[index];
    auto ordinal = region.tails.size();
    if (region.follow != target) {
      const auto& owner = blocks[target.value];
      if (!owner || owner->region != index || !owner->tail || *owner->tail >= ordinal ||
          region.tails[*owner->tail] != target) return {};
      ordinal = *owner->tail;
    }
    return ordinal;
  }
  std::optional<std::size_t> BreakSlot(std::uint32_t index, analysis::WorkBlockId target) const {
    const auto ordinal = LandingOrdinal(index,target);
    if (!ordinal) return {};
    return *ordinal ? WrapperSlot(index,*ordinal-1) : index;
  }
};
[[nodiscard]] ControlPlan BuildSwitchControl(const analysis::ValueProgram&,
                                             const ControlFailure&);
void VerifySwitchControl(const analysis::ValueProgram&, const ControlPlan&);
}  // namespace abcd::source
#endif
