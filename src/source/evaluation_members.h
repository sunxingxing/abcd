// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_MEMBERS_H_
#define ABCD_SOURCE_EVALUATION_MEMBERS_H_
#include "member_definitions.h"
#include "../analysis/guarded_reads.h"

namespace abcd::source {
// Class owners must come from this graph's freshly checked ProjectClassMembers.
// Object ownership is independently rederived here. Merge disjoint domains only;
// neither domain grants the other's private-cell/prototype exceptions. Empty
// object inventories preserve the class-only representation and allocation cost.
[[nodiscard]] inline std::variant<MemberDefinitionProjection, MemberDefinitionError>
ProjectEvaluationMembers(const analysis::ValueProgram& graph,
    std::span<const std::optional<analysis::OpId>> classes,
    std::span<const MemberDefinitionSite> objects, analysis::SemanticBudget budget,
    std::span<const analysis::GuardedRead> guarded) {
  using Error = MemberDefinitionError;
  if (objects.empty()) return MemberDefinitionProjection{};
  if (!classes.empty() && classes.size() != graph.ops.size()) return Error::kInput;
  auto projected = ProjectObjectDefinitions(graph, objects, budget, guarded);
  auto* result = std::get_if<MemberDefinitionProjection>(&projected);
  if (!result) return projected;
  if (result->work > budget.work) return Error::kWorkLimit;
  if (!result->prototypes.empty() || result->owners.size() != graph.ops.size()) return Error::kInput;
  for (std::size_t i = 0; i < classes.size(); ++i) {
    if (result->work == budget.work) return Error::kWorkLimit;
    ++result->work;
    if (!classes[i]) continue;
    if (result->owners[i]) return Error::kInput;
    result->owners[i] = classes[i];
  }
  return projected;
}
}  // namespace abcd::source
#endif
