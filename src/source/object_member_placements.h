// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_MEMBER_PLACEMENTS_H_
#define ABCD_SOURCE_OBJECT_MEMBER_PLACEMENTS_H_
#include "tree_checks.h"
#include "tree_flow.h"
namespace abcd::source {
// Called after control placements and lexical cells are checked. Reconstruct
// native member identities from actual property/function origins and bindings,
// while retaining original PC anchors. No constants, event permutation or
// builder initializer map is trusted. Throws TreeFlowError / budget errors;
// callers discard the partially populated flow on failure. This does not prove
// source effect order, descriptor keys/values or capture scope relocation.
std::size_t IndexObjectMemberPlacements(const analysis::ValueProgram&,
                                        const EvaluationPlan&,
                                        const FunctionTree&, TreeFlow&,
                                        std::vector<std::uint8_t>& allocations,
                                        TreeCheckBudget&);
}  // namespace abcd::source
#endif
