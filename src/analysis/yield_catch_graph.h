#ifndef ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_
#define ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_

#include "abcd/analysis/await_catch.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
// Owned by synchronous yield normalization on this same original body.
// The masks distinguish ordinary retained writes from protocol instructions,
// including commits that native THROW can bypass.
struct OriginalYieldCatchGraph {
  const ExceptionFlow& flow;
  const ExceptionDispatch& dispatch;
  std::span<const std::uint8_t> retained, interior;
};

[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveYieldCatchInputsWithOriginalGraph(const abc::MethodBody&, std::span<const YieldSite>,
    abc::ProfileId, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const OriginalYieldCatchGraph&, SemanticBudget = {});
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_
