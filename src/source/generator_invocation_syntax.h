#ifndef ABCD_SOURCE_GENERATOR_INVOCATION_SYNTAX_H_
#define ABCD_SOURCE_GENERATOR_INVOCATION_SYNTAX_H_

#include "original_flow.h"

namespace abcd::source {

using GeneratorSyntaxOwner = std::variant<ExprId, StmtId, PropertyId>;

// Use the checked source owner of each original effect or control event.
// Root membership is syntax ownership, independent of the CFG layout.
template <class Visit>
void VisitGeneratorEvents(const FunctionTree& tree, const OriginalFlow& original,
    auto step, Visit visit) {
  for (const auto& op : original.operations) {
    step();
    if (op.life != analysis::ValueLife::kLive) continue;
    const bool effect = op.normal != analysis::LanguageEffect::kNone ||
        op.before_throw != analysis::LanguageEffect::kNone ||
        op.exceptional != analysis::ExceptionalCompletion::kImpossible;
    if (!effect && !op.control && !op.statement_kind) continue;
    const auto& origin = original.origins[op.origin.value];
    const bool invocation = origin.original.value_or(origin.pc) < *tree.generator_method_entry;
    std::optional<GeneratorSyntaxOwner> node;
    if (op.intrinsic_property) node = *op.intrinsic_property;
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

  bool Contains(StmtId statement) const {
    return prefix && statement_roots[statement.value] < prefix;
  }
};

}  // namespace abcd::source
#endif
