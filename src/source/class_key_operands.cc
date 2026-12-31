// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_key_operands.h"
#include "../analysis/value_edits.h"
#include "../analysis/copy_observations.h"
#include "../analysis/value_operation.h"

#include <algorithm>

namespace abcd::source {
bool IsSavedClassKey(const analysis::ValueProgram& graph, analysis::OpId id) {
  using namespace analysis;
  const auto& op = graph.ops[id.value];
  if (!op.result || op.exceptional != ExceptionalCompletion::kMayThrow) return false;
  bool saved = false, invalid = false;
  const auto result = VisitCopyObservations(graph, *op.result, [&](UseId, const OperandUse& use) {
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (saved || !owner || use.role != OperandRole::kStoredValue ||
        !IsValueOperation<ValueLexicalStore>(graph.ops[owner->value].operation)) invalid = true;
    else saved = true;
  });
  if (std::holds_alternative<ValueSimplifyError>(result)) throw std::bad_alloc{};
  return saved && !invalid;
}

ClassKeyOperands::ClassKeyOperands(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    ClassKeyDiagnostics diagnostics) {
  using namespace analysis;
  keys_ = plan.class_projection.key_evaluations;
  if (keys_.empty()) return;
  ranges_.resize(graph.ops.size());
  conversions_.resize(graph.ops.size());
  placements_.resize(graph.ops.size());
  // A literal string already is its property key. Neither loading the
  // constant nor converting it can invoke user code or throw, even if
  // validating the superclass would itself call a proxy or throw.
  const auto literal_key = [&](const ClassKeyEvaluation& key) {
    const auto* value = std::get_if<ValueId>(&graph.uses[key.input.value].operand);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!result) return false;
    const auto& op = graph.ops[result->op.value];
    const auto* text = std::get_if<ValueString>(&op.operation);
    return text && text->kind == PoolTextKind::kString && CanErasePureOp(op);
  };
  const auto check_install = [&](const ClassKeyEvaluation& key, ClassKeyPlacement& placement) {
    const auto& sites = plan.class_definitions;
    const auto site = std::lower_bound(sites.begin(), sites.end(), key.definition,
        [&](const auto& entry, OpId wanted) { return entry.definition < wanted; });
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
    const auto creation = keys_[begin].creation;
    const auto& op = graph.ops[creation.value];
    const auto& heritage = graph.uses[op.first_use.value].operand;
    const auto* base = std::get_if<ValueId>(&heritage);
    // Validate heritage before native computed keys only when that step is
    // unobservable. Unknown superclass validation and proxy reads can throw.
    const bool safe_heritage = base ? graph.values[base->value].domain == ValueKinds::Hole() :
        (std::get_if<SpecialValue>(&heritage) && std::get<SpecialValue>(heritage) == SpecialValue::kNull);
    ClassKeyPlacement placement{};
    auto end = begin;
    do {
      if (!safe_heritage && !placement.heritage_order) placement.heritage_order = !literal_key(keys_[end]);
      check_install(keys_[end++], placement);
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
      placements_[creation.value].save_heritage = ark_timing && placement.heritage_order &&
          !placement.static_installation_order && plan.call_spread_contract == SourceContract::kLanguageSourceV10;
      for (auto i = begin; i < end; ++i) {
        const auto& key = keys_[i];
        conversions_[key.conversion.value] = &key;
        placements_[key.definition.value].definition = true;
      }
    }
    begin = end;
  }
}

const ClassKeyPlacement* ClassKeyOperands::Refusal(analysis::OpId operation,
    FamilySourceDestination destination) const {
  if (placements_.empty()) return nullptr;
  for (const auto& key : keys_) {
    if (key.conversion != operation && key.definition != operation) continue;
    const auto& placement = placements_[key.creation.value];
    const bool can_recompile = placement.ark_timing && CanEmitClassKeyTiming(Timing(key.creation, destination), destination);
    return placement.Refused() && !can_recompile ? &placement : nullptr;
  }
  return nullptr;
}
}  // namespace abcd::source
