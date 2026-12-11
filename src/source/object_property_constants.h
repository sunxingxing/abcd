// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_PROPERTY_CONSTANTS_H_
#define ABCD_SOURCE_OBJECT_PROPERTY_CONSTANTS_H_
#include "expression_constants.h"
#include "tree_checks.h"
#include "tree_flow.h"
#include "tree_semantics.h"
namespace abcd::source {
// Check actual property operands against the verified descriptor event plan.
// Placement owns function/capture identity; this owns keys, buffered ordinals
// and literal values. Neither proof authorizes effect/scope relocation.
void VerifyObjectPropertyConstants(const analysis::ValueProgram&,
                                   const EvaluationPlan&, const FunctionTree&,
                                   const TreeFlow&, ExpressionConstants,
                                   TreeCheckBudget&);
}  // namespace abcd::source
#endif
