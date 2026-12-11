// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_key_operands.h"

#include <algorithm>

namespace abcd::source {
ClassKeyOperands::ClassKeyOperands(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    TreeCheckBudget& budget, ClassKeyDiagnostics diagnostics) {
  using namespace analysis;
  keys_ = plan.class_projection.key_evaluations;
  if (keys_.empty() || plan.flow != EvaluationFlow::kNormal) return;
  budget.Array(ranges_, graph.ops.size());
  budget.Array(conversions_, graph.ops.size());
  budget.Array(placements_, graph.ops.size());
  const auto check_install = [&](const ClassKeyEvaluation& key, ClassKeyPlacement& placement) {
    const auto& sites = plan.class_definitions;
    const auto site = std::lower_bound(sites.begin(), sites.end(), key.definition,
        [&](const auto& entry, OpId wanted) { budget.Step(); return entry.definition < wanted; });
    RequireTree(site != sites.end() && site->definition == key.definition, TreeStructureError::kOwnership);
    // A pair installed by one instruction has one key evaluation. Native
    // get/set syntax needs an additional stable key binding to emit that pair.
    if (const auto* accessor = std::get_if<AccessorDefinition>(&site->members);
        accessor && accessor->getter && accessor->setter) {
      placement.shared_accessor_conversion = true;
      return;
    }
    if (site->prototype) return;
    // An unproven static key can be "prototype". Ark precomputes *all* keys
    // before that installation throws, so source may not interleave the two.
    const auto& input = graph.uses[key.input.value].operand;
    if (const auto* value = std::get_if<ValueId>(&input)) {
      const auto domain = graph.values[value->value].domain;
      placement.static_installation_order |= !(domain.IsNumber() || domain.IsZeroOrOnePrimitive());
    }
    // Literal operands here are numbers or primitive tags.
  };
  for (std::size_t begin = 0; begin < keys_.size();) {
    budget.Step();
    const auto creation = keys_[begin].creation;
    const auto& op = graph.ops[creation.value];
    const auto& heritage = graph.uses[op.first_use.value].operand;
    const auto* base = std::get_if<ValueId>(&heritage);
    // Validate heritage before native computed keys only when that step is
    // unobservable. Unknown superclass validation and proxy reads can throw.
    const bool safe_heritage = base ? graph.values[base->value].domain == ValueKinds::Hole() :
        (std::get_if<SpecialValue>(&heritage) && std::get<SpecialValue>(heritage) == SpecialValue::kNull);
    ClassKeyPlacement placement{.heritage_order = !safe_heritage};
    auto end = begin;
    do {
      budget.Step(); check_install(keys_[end++], placement);
    } while (end < keys_.size() && keys_[end].creation == creation);
    // The pinned ordinary class compiler evaluates the extends operand, then
    // converts all computed keys, then validates the base and installs the
    // members. Recompilation can preserve this order even when JS engines
    // differ. Each written member still needs its own proved conversion.
    const auto* class_creation = std::get_if<ValueClassCreation>(&op.operation);
    const bool ark_timing = placement.Refused() && !placement.shared_accessor_conversion && class_creation &&
        class_creation->kind == abc::ClassKind::kOrdinary;
    if (diagnostics == ClassKeyDiagnostics::kRetain) placements_[creation.value] = placement;
    if (!placement.Refused() || ark_timing) {
      ranges_[creation.value] = {begin, end - begin};
      placements_[creation.value].ark_timing = ark_timing;
      for (auto i = begin; i < end; ++i) {
        budget.Step();
        const auto& key = keys_[i];
        conversions_[key.conversion.value] = &key;
        placements_[key.definition.value].definition = true;
      }
    }
    begin = end;
  }
}

const ClassKeyPlacement* ClassKeyOperands::Refusal(analysis::OpId operation,
    FamilySourceDestination destination, std::uint64_t work) const {
  if (placements_.empty()) return nullptr;
  // Only a failed expression uses this bounded lookup. Borrow the existing
  // proofs; no second index or admission work is needed on the normal path.
  const auto searched = keys_.first(std::min<std::uint64_t>(keys_.size(), work));
  for (const auto& key : searched) {
    if (key.conversion != operation && key.definition != operation) continue;
    const auto& placement = placements_[key.creation.value];
    const bool can_recompile = placement.ark_timing && CanEmitClassKeyTiming(ClassKeyTiming::kArk, destination);
    return placement.Refused() && !can_recompile ? &placement : nullptr;
  }
  return nullptr;
}
}  // namespace abcd::source
