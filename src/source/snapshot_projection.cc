// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "snapshot_projection.h"
#include "declaration_retirement.h"
#include "tree_checks.h"
#include <stdexcept>
namespace abcd::source {
BindingPlanView SnapshotProjection::View(BindingPlanView parent) const {
  if (!statements.empty()) parent.statements = statements;
  if (!omitted.empty()) parent.omitted = omitted;
  if (!values.empty()) parent.declaration_values = values;
  if (!completions.empty()) parent.declaration_completions = completions;
  if (!replacements.empty()) parent.replacements = replacements;
  if (!forwarded_values.empty()) parent.forwarded_values = forwarded_values;
  if (!transports.empty()) parent.transports = transports;
  return parent;
}
std::variant<SnapshotProjection,TreeStructureError> PlanSnapshotProjection(
    BindingPlanView current,std::span<const SnapshotMove> moves,
    std::span<const SnapshotSelection> selections,PrimitiveId undefined) {
  try {
    SnapshotProjection result;
    const auto statements=current.statements.size(),expressions=current.replacements.size();
    RequireTree(selections.size()==moves.size()&&current.omitted.size()==statements&&
        current.forwarded_values.size()==statements&&current.declaration_values.size()==statements&&
        current.declaration_completions.size()==statements&&current.transports.size()==expressions&&
        undefined.value<current.primitives.size(),TreeStructureError::kOwnership);
    const auto retire = [&](StmtId statement) {
      const auto i = statement.value;
      auto omitted = current.omitted[i];
      auto value = current.declaration_values[i];
      auto completion = current.declaration_completions[i];
      RetireDeclaration(omitted, value, completion);
      WriteTrialRow(current.omitted, result.omitted, i, omitted);
      WriteTrialRow(current.declaration_values, result.values, i, value);
      WriteTrialRow(current.declaration_completions, result.completions, i, completion);
    };
    for(std::size_t i=0;i<moves.size();++i) {
      const auto& move=moves[i];
      RequireTree(move.binding.value<current.aliases.size()&&move.declaration.value<statements&&
          move.statement.value<statements&&move.read.value<expressions&&move.value.value<expressions&&
          (!move.expression||move.expression->value<expressions)&&
          (!move.initialization||move.initialization->value<statements),TreeStructureError::kOwnership);
      switch(selections[i]) {
        case SnapshotSelection::kRetain:continue;
        case SnapshotSelection::kForward:break;
        default:throw TreeStructureError::kOwnership;
      }
      const auto site = move.statement.value;
      WriteTrialRow(current.replacements, result.replacements, move.read.value, move.value);
      if (result.transported_reads.empty()) result.transported_reads.resize(expressions);
      result.transported_reads[move.read.value] = move.binding;
      if (move.expression)
        WriteTrialRow(current.transports, result.transports, move.expression->value,
                      ExpressionTransport{move.value, undefined});
      else
        WriteTrialRow(current.forwarded_values, result.forwarded_values, site, move.value);
      retire(move.declaration);
      if (move.initialization && *move.initialization != move.statement &&
          current.declaration_completions[move.initialization->value])
        retire(*move.initialization);
      if (!move.expression) WriteTrialRow(current.omitted, result.omitted, site, std::uint8_t{1});
      // A nested store can share another binding's initializer occurrence.
      // Identity owns completion retirement, not the enclosing syntax shape.
      if (current.statements[site] && current.statements[site]->symbol == move.binding)
        WriteTrialRow(current.statements, result.statements, site, std::nullopt);
      if (current.declaration_completions[site] &&
          current.declaration_completions[site]->binding == move.binding)
        WriteTrialRow(current.declaration_completions, result.completions, site, std::nullopt);
    }
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}
