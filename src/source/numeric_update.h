#ifndef ABCD_SOURCE_NUMERIC_UPDATE_H_
#define ABCD_SOURCE_NUMERIC_UPDATE_H_
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
struct EvaluationPlan;
class TreeCheckBudget;
// A conversion/update relation preserves both original events. It proves only
// numeric identity and successful must-reach order, not source placement,
// old/new-value availability at other uses, or exception snapshot equivalence.
void BuildNumericUpdates(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&);
void VerifyNumericUpdates(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
}
#endif
