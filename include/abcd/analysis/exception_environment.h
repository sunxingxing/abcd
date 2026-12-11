// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_ENVIRONMENT_H_
#define ABCD_ANALYSIS_EXCEPTION_ENVIRONMENT_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
enum class ExceptionEnvironmentUse : std::uint8_t { kSource, kExact };
// Requires unchanged BuildExceptionFlow output. Result indices refer to phase
// nodes, not original instructions: allocations occur at Commit, accesses at
// Before. Catch preserves the throwing frame's environment identity. This is
// topology/binding proof only, not lexical cell values or source admission.
// Owner-normalized AwaitValue retains the saved environment identity across
// normal/rejected resumption. Other suspension effects are still refused.
// O(N+E+(P+L)log D) time and bounded storage including the site/graph adapter.
// The source view can omit unobservable identity at a join after proving
// that any remaining pops consume local frames or frames certified at the
// actual creation edge. Consumers that identify allocations need the exact view.
[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow,
                             EnvironmentBudget budget = {},
                             ExceptionEnvironmentUse use = ExceptionEnvironmentUse::kSource,
                             EntryFrameCount entry_frames = {});
// On an unresolved source join, hand off the already computed demand on the
// original phased graph. This proves no particular arrival has enough frames.
[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow&, EnvironmentBudget, EntryFrameCount,
                             std::shared_ptr<const EnvironmentDemand>& unresolved_demand);
}  // namespace abcd::analysis
#endif
