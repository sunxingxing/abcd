// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SWITCH_REGION_H_
#define ABCD_SOURCE_SWITCH_REGION_H_
#include "control_skeleton.h"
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
inline std::optional<ControlId> SwitchClauseEntry(const SwitchClause& clause, std::size_t original_nodes) {
  if (clause.entry_break) return ControlId{static_cast<std::uint32_t>(original_nodes + clause.entry_break->port)};
  if (clause.body) return ControlId{clause.body->value};
  return std::nullopt;
}
struct SwitchRegion {
  analysis::WorkBlockId entry;
  std::optional<analysis::WorkBlockId> follow;
  analysis::ValueId discriminant;
  std::uint32_t first_clause, clause_count;
  bool shared_follow = false;
  bool operator==(const SwitchRegion&) const = default;
};
inline std::optional<ControlId> SwitchContinuation(const ControlPlan& plan,
                                                     const SwitchRegion& region) {
  if (region.shared_follow) return plan.nodes[region.entry.value].next;
  if (region.follow) return ControlId{region.follow->value};
  return std::nullopt;
}
enum class SwitchPortKind : std::uint8_t {
  kMatch,
  kMiss,
  kMatchBreak,
  kBreak,
  kFallThrough
};
struct SwitchPortEvidence {
  std::uint32_t region, clause;
  analysis::EdgeId edge;
  SwitchPortKind kind;
  bool operator==(const SwitchPortEvidence&) const = default;
};
struct SwitchBlockOwner {
  std::uint32_t region;
  // Absence denotes test/discriminant evaluation, not a case body.
  std::optional<std::uint32_t> clause;
  bool operator==(const SwitchBlockOwner&) const = default;
};
struct SwitchRegions {
  ControlFailure seed;
  std::vector<SwitchRegion> regions;
  std::vector<SwitchClause> clauses;
  std::vector<SwitchPortEvidence> ports;
  std::vector<std::optional<SwitchBlockOwner>> blocks;
  std::vector<ScopedControlEntry> entries;
  std::size_t allocated_bytes = 0;
};
[[nodiscard]] ControlPlan BuildSwitchControl(const analysis::ValueProgram&,
                                             const ControlFailure&,
                                             ControlQuota&);
void VerifySwitchControl(const analysis::ValueProgram&, const ControlPlan&,
                         ControlQuota&);
}  // namespace abcd::source
#endif
