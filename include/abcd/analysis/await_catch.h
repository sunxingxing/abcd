// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_AWAIT_CATCH_H_
#define ABCD_ANALYSIS_AWAIT_CATCH_H_

#include "abcd/analysis/semantic_ir.h"
#include "abcd/analysis/yield_region.h"
#include "abcd/analysis/await_catch_flow.h"

namespace abcd::analysis {
enum class AwaitCatchError { kRegion, kObservedRegister, kResourceLimit };
enum class CatchInputPrefix : std::uint8_t { kUnprovedPaths, kRead };
struct AwaitCatchObservation {
  abc::CodeOffset handler;
  abc::RegisterId slot;
  CatchInputPrefix prefix;
  bool suffix_known, suffix_confined;
  bool operator==(const AwaitCatchObservation&) const = default;
};
struct AwaitCatchFailure {
  AwaitCatchError kind;
  std::optional<abc::CodeOffset> pc;
  std::optional<AwaitCatchObservation> observation;
};
struct AwaitCatchProof {
  std::uint64_t work_units = 0;
};
// Requires unchanged decoded input, FindAwaitRegions certificates, and a proven
// final compiler completion handler. Result/mode registers must be overwritten
// before a handler can read them, or remain unobserved until exit. A straight
// prefix proves overwrite/exit; a suffix containing all its branch/exception
// targets proves deadness when it has no reads of the slot at all. Unknown
// effects and targets escaping that suffix cannot authorize this second case.
// Exact certified await protocol sites contribute their typed coroutine reads;
// arbitrary raw coroutine instructions remain unknown, not exits or no-ops.
// Protocol-local result/mode reads observe new definitions. A continuation with
// an external branch/handler entry is not local and still observes its input.
// Shared compressed range-assignment index: O((I+A+H) log(A+1) + I log(R+1))
// after dispatch construction, R dispatch spans, H handlers; O(A) extra storage excluding
// dispatch. No per-await walk through the handler body.
// Optional settlement includes a proved async-generator completion and its
// outer rejection wrapper. Neither observes incoming local temporaries.
[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveAwaitCatchInputs(const abc::MethodBody& body,
                     std::span<const AwaitRegion> regions,
                     abc::ProfileId profile, std::uint64_t frame_size,
                     abc::CodeOffset completion_handler,
                     SemanticBudget budget = {},
                     std::optional<abc::CodeOffset> settlement = std::nullopt);
// Rechecks the raw-flow certificate, then supplements ONLY fast-proof unknown
// queries. Actual fast reads remain refusals. Generator/yield callers never use it.
[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveAwaitCatchInputsWithFlow(const abc::MethodBody&, std::span<const AwaitRegion>,
    abc::ProfileId, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const AwaitCatchFlowProof&, SemanticBudget = {});
// Same catch-input analysis for exact single-entry synchronous/async yields.
// Native yield throws before committing result/mode, whereas the VM's THROW
// route commits both. Admit that projection only when a selected user handler
// cannot observe either incoming temporary; keep its other frame values intact.
// Optional settlement starts the owner's proved async-generator VM tail. Its
// recycled temporaries are private. Evaluation of a source return operand
// precedes this boundary and still contributes its actual reads.
// Shared awaits are original single-entry certificates checked by that owner;
// their private reads do not observe earlier yield temporaries.
[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveYieldCatchInputs(const abc::MethodBody& body,
                     std::span<const YieldSite> regions,
                     abc::ProfileId profile, std::uint64_t frame_size,
                     abc::CodeOffset completion_handler,
                     SemanticBudget budget = {},
                     std::optional<abc::CodeOffset> settlement = std::nullopt,
                     std::span<const AwaitRegion> awaits = {});
}  // namespace abcd::analysis
#endif
