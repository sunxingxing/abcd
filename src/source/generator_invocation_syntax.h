// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_INVOCATION_SYNTAX_H_
#define ABCD_SOURCE_GENERATOR_INVOCATION_SYNTAX_H_

#include "original_flow.h"

namespace abcd::source {

using GeneratorSyntaxOwner = std::variant<ExprId, StmtId, PropertyId>;

// Operand verification assigned this operation to a native formal. Its
// expression may be a later use in the body, never an eager statement.
inline bool GeneratorFormalBinding(const OriginalOperation& op) {
  return op.completion == OriginalCompletionBoundary::kInvocationBinding &&
      op.evidence.Read().invocation_parameter.has_value();
}

// Use the checked source owner of each original effect or control event.
// Root membership is syntax ownership, independent of the CFG layout.
template <class Visit>
void VisitGeneratorEvents(const FunctionTree& tree, const OriginalFlow& original,
    Visit visit) {
  for (const auto& op : original.operations) {
    if (op.life != analysis::ValueLife::kLive) continue;
    const bool effect = op.normal != analysis::LanguageEffect::kNone ||
        op.before_throw != analysis::LanguageEffect::kNone ||
        op.exceptional != analysis::ExceptionalCompletion::kImpossible;
    if (!effect && !op.control && !op.statement_kind) continue;
    const auto& origin = original.origins[op.origin.value];
    const bool invocation = origin.original.value_or(origin.pc) < *tree.generator_invocation_end;
    if (invocation && GeneratorFormalBinding(op)) continue;
    std::optional<GeneratorSyntaxOwner> node;
    if (op.evidence.Read().intrinsic_property) node = *op.evidence.Read().intrinsic_property;
    else if (op.intrinsic_expression) node = *op.intrinsic_expression;
    else if (op.control) node = op.control->expression;
    else if (op.statement) node = *op.statement;
    else if (op.expression) node = *op.expression;
    visit(invocation, effect, node);
  }
}

struct GeneratorInvocationSyntax {
  std::uint32_t prefix = 0;
  std::vector<std::uint32_t> statement_roots;
  std::vector<ExprId> formal_reads;

  bool Contains(StmtId statement) const {
    return prefix && statement_roots[statement.value] < prefix;
  }
};

// A checked Get and its declaration become one native object binding
// property. The immutable original tree still owns the effect and its PC.
struct GeneratorFormalProperty {
  std::size_t parameter;
  std::uint32_t root_index;
  StmtId statement;
  ExprId read;
  SymbolId binding;
};

}  // namespace abcd::source
#endif
