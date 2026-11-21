#ifndef ABCD_SOURCE_CLASS_KEY_OPERANDS_H_
#define ABCD_SOURCE_CLASS_KEY_OPERANDS_H_

#include "evaluation_plan.h"
#include "tree_checks.h"

namespace abcd::source {
// A source operand candidate for each class key, in installation order. The
// expression scheduler still proves the entire preceding effect interval.
class ClassKeyOperands {
 public:
  ClassKeyOperands(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
  std::span<const ClassKeyEvaluation> ForClass(analysis::OpId id) const {
    if (ranges_.empty()) return {};
    const auto range = ranges_[id.value];
    return keys_.subspan(range.first, range.count);
  }
  const ClassKeyEvaluation* Conversion(analysis::OpId id) const {
    return conversions_.empty() ? nullptr : conversions_[id.value];
  }
  bool Definition(analysis::OpId id) const {
    return !definitions_.empty() && definitions_[id.value];
  }
 private:
  struct Range { std::size_t first = 0, count = 0; };
  std::span<const ClassKeyEvaluation> keys_;
  std::vector<Range> ranges_;
  std::vector<const ClassKeyEvaluation*> conversions_;
  std::vector<std::uint8_t> definitions_;
};
}

#endif
