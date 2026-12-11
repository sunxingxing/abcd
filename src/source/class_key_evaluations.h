// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_KEY_EVALUATIONS_H_
#define ABCD_SOURCE_CLASS_KEY_EVALUATIONS_H_

#include "effect_order.h"
#include "member_definitions.h"

namespace abcd::source {
// Uses the installation projection's validated graph and existing identity and
// availability indexes. A class without a proved sequence contributes no key
// evaluations. Nothing here claims, moves, or removes the conversion events.
[[nodiscard]] std::variant<std::vector<ClassKeyEvaluation>, MemberDefinitionError>
ProveClassKeyEvaluations(const analysis::ValueProgram&, std::span<const MemberDefinitionSite>,
    std::span<const analysis::ValueId> canonical, const EffectOrder&, analysis::SemanticBudget&);
}

#endif
