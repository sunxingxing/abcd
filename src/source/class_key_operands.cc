#include "class_key_operands.h"

#include <algorithm>

namespace abcd::source {
ClassKeyOperands::ClassKeyOperands(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
                                   TreeCheckBudget& budget) {
  using namespace analysis;
  keys_ = plan.class_projection.key_evaluations;
  if (keys_.empty() || plan.flow != EvaluationFlow::kNormal) return;
  budget.Array(ranges_, graph.ops.size());
  budget.Array(conversions_, graph.ops.size());
  budget.Array(definitions_, graph.ops.size());
  const auto safe_install = [&](const ClassKeyEvaluation& key) {
    const auto& sites = plan.class_definitions;
    const auto site = std::lower_bound(sites.begin(), sites.end(), key.definition,
        [&](const auto& entry, OpId wanted) { budget.Step(); return entry.definition < wanted; });
    RequireTree(site != sites.end() && site->definition == key.definition, TreeStructureError::kOwnership);
    // A pair installed by one instruction has one key evaluation. Native
    // get/set syntax needs an additional stable key binding to emit that pair.
    if (const auto* accessor = std::get_if<AccessorDefinition>(&site->members);
        accessor && accessor->getter && accessor->setter) return false;
    if (site->prototype) return true;
    // An unproven static key can be "prototype". Ark precomputes *all* keys
    // before that installation throws, so source may not interleave the two.
    const auto& input = graph.uses[key.input.value].operand;
    if (const auto* value = std::get_if<ValueId>(&input)) {
      const auto domain = graph.values[value->value].domain;
      return domain.IsNumber() || domain.IsZeroOrOnePrimitive();
    }
    return true; // Literal operands here are numbers or primitive tags.
  };
  for (std::size_t begin = 0; begin < keys_.size();) {
    budget.Step();
    const auto creation = keys_[begin].creation;
    const auto& op = graph.ops[creation.value];
    const auto& heritage = graph.uses[op.first_use.value].operand;
    const auto* base = std::get_if<ValueId>(&heritage);
    // Validate heritage before native computed keys only when that step is
    // unobservable. Unknown superclass validation and proxy reads can throw.
    bool valid = base ? graph.values[base->value].domain == ValueKinds::Hole() :
        (std::get_if<SpecialValue>(&heritage) && std::get<SpecialValue>(heritage) == SpecialValue::kNull);
    auto end = begin;
    do {
      budget.Step(); valid &= safe_install(keys_[end++]);
    } while (end < keys_.size() && keys_[end].creation == creation);
    if (valid) {
      ranges_[creation.value] = {begin, end - begin};
      for (auto i = begin; i < end; ++i) {
        budget.Step();
        const auto& key = keys_[i];
        conversions_[key.conversion.value] = &key;
        definitions_[key.definition.value] = 1;
      }
    }
    begin = end;
  }
}
}  // namespace abcd::source
