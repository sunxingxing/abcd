// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_JOINT_SELECTION_USE_H_
#define ABCD_SOURCE_JOINT_SELECTION_USE_H_
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
class TreeCheckBudget;
struct EvaluationPlan;
struct ControlPlan;
struct SelectionRegion;
struct JointReferenceOwner { analysis::OpId call; bool operator==(const JointReferenceOwner&) const = default; };
struct JointLiteralOwner { analysis::OpId allocation; bool operator==(const JointLiteralOwner&) const = default; };
// Published by an independently verified interval ending at the local
// consumer. No enclosing call or construction supplies this ownership.
struct JointLocalOwner { bool operator==(const JointLocalOwner&) const = default; };
// One evaluated phi, its pure decision occurrences, and its unchanged keep
// edge. Discovery is a proposal; region truth and the consuming interval seal it.
struct JointSelectionUse {
  analysis::ValueId value;
  analysis::UseId keep;
  std::variant<JointReferenceOwner, JointLiteralOwner, JointLocalOwner> owner;
  std::vector<analysis::UseId> predicates;
  // No keep edge: the first eager source use saves the selection. `keep`
  // names that occurrence; subsequent reads use the saved value. An empty
  // predicate list uses the independently checked eager evaluation interval.
  bool snapshot = false;
  bool operator==(const JointSelectionUse&) const = default;
};
std::vector<JointSelectionUse> FindJointSelectionUses(const analysis::ValueProgram&,
    const EvaluationPlan&, const ControlPlan&, TreeCheckBudget&,
    std::span<const SelectionRegion> discovered = {});
// Replays the original observations. Logical interval verification separately
// reconstructs the published owner; discovery anchors do not enter replay.
void VerifyJointSelectionUses(const analysis::ValueProgram&, const EvaluationPlan&,
    std::span<const JointSelectionUse>, TreeCheckBudget&);
}
#endif
