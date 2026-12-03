#ifndef ABCD_SOURCE_ORIGINAL_INPUTS_H_
#define ABCD_SOURCE_ORIGINAL_INPUTS_H_

#include "original_flow.h"
#include "recovery_scratch.h"

#include <deque>

namespace abcd::source {

// Operand verification emits occurrences in proof order. Stage them without
// relocating the prefix, then publish one compact, stable expression index.
class OriginalInputBuilder {
 public:
  OriginalInputBuilder(OriginalFlow& flow, TreeCheckBudget& budget)
      : flow_(flow), budget_(budget), scratch_(budget), first_(&scratch_) {}
  OriginalInputBuilder(const OriginalInputBuilder&) = delete;
  OriginalInputBuilder& operator=(const OriginalInputBuilder&) = delete;

  void Record(const analysis::ValueOperand& operand, const analysis::ValueOperand& resolved,
      ExprId expression, std::optional<analysis::UseId> occurrence);
  void Finish();

 private:
  OriginalFlow& flow_;
  TreeCheckBudget& budget_;
  RecoveryScratch scratch_;
  std::pmr::vector<OriginalInput> first_;
  std::optional<std::pmr::deque<OriginalInput>> following_;
};

}  // namespace abcd::source

#endif
