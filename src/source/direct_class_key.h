// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include "evaluation_plan.h"

namespace abcd::source {
// Some class methods consume an entry value directly at the naming store.
// No separate key conversion exists in this case. Only a stable entry
// binding can be read at class creation without moving a producing effect.
inline bool DirectClassKey(const analysis::ValueProgram& graph, const MemberDefinitionSite& site) {
  using namespace analysis;
  const auto* key = std::get_if<ComputedMemberKey>(&site.key);
  if (!key || !site.prototype || !std::holds_alternative<MethodDefinition>(site.members) ||
      key->use.value >= graph.uses.size() || site.definition.value >= graph.ops.size()) return false;
  const auto& use = graph.uses[key->use.value];
  const auto* value = std::get_if<ValueId>(&use.operand);
  const auto* store = std::get_if<ValueComputedOwnWrite>(&graph.ops[site.definition.value].operation);
  if (!store || store->name_setting != PropertyNameSetting::kPropertyKey ||
      use.owner != decltype(use.owner){site.definition} || use.role != OperandRole::kKey ||
      !value || value->value >= graph.values.size()) return false;
  const auto& input = graph.values[value->value];
  const auto* entry = std::get_if<EntryDefinition>(&input.origin);
  return entry && input.domain.IsLanguage() && std::holds_alternative<CallableEntry>(*entry);
}
inline bool DirectClassDefinition(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
                                  analysis::OpId id) {
  if (!std::holds_alternative<analysis::ValueComputedOwnWrite>(graph.ops[id.value].operation)) return false;
  const auto& sites = plan.class_definitions;
  const auto site = std::lower_bound(sites.begin(), sites.end(), id,
      [](const auto& candidate, auto wanted) { return candidate.definition < wanted; });
  return site != sites.end() && site->definition == id && DirectClassKey(graph, *site);
}
}
