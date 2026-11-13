#ifndef ABCD_SOURCE_EXCEPTION_RESULT_STAGES_H_
#define ABCD_SOURCE_EXCEPTION_RESULT_STAGES_H_
#include "exception_snapshot_index.h"

namespace abcd::source {
struct ExceptionResultStage {
  CatchSlotId slot;
  analysis::ValueId value;
  analysis::OpId producer;
  analysis::WorkBlockId commit;
};
enum class ExceptionResultStageStatus : std::uint8_t { kNoDemand, kUnproven, kProven };
struct ExceptionResultStages {
  std::vector<ExceptionResultStageStatus> slots;
  std::vector<ExceptionResultStage> writes;
};
// Requires validated phased SSA, copies, aliases, and the actual invocation
// entry. Candidate private writes occur at original normal result commits.
// Shared sparse liveness/reaching definitions must prove the exact operand at
// EVERY demanding throw; no per-slot CFG walk. Unsupported operand placement
// or competing/missing state leaves that slot unproven, never silently staged.
// This proves the raw state schedule only. Native expression ownership, result
// availability at other uses and source execution counts need their own proof.
ExceptionResultStages BuildExceptionResultStages(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::WorkBlockId entry, TreeCheckBudget&);
}  // namespace abcd::source
#endif
