// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_TREE_H_
#define ABCD_SOURCE_RECORD_TREE_H_
#include "record_context.h"
#include <functional>
namespace abcd::source {
// A failed explicit receiver layout can require statement destinations.
[[nodiscard]] bool RetryReceiverFlow(const FailureCauseChain&, std::optional<abc::EntityOffset>,
                                     std::span<const std::uint32_t> scheduled);
[[nodiscard]] bool RetryArraySelection(const EvaluationEvidence&);
[[nodiscard]] std::optional<std::pair<std::uint32_t, std::uint32_t>> GuardedStoreRetry(
    std::optional<abc::EntityOffset>, const std::optional<TreeFailureEvidence>&);
using ReceiverReplay = std::function<RecordSourceResult(const std::vector<std::uint32_t>&)>;
[[nodiscard]] RecordSourceResult RetryIndependentReceivers(RecordSourceResult native,
    std::optional<abc::EntityOffset> refused, std::span<const std::uint32_t> iterators,
    const ReceiverReplay& replay);
// Caller has checked the merged record flags and unique func_main_0 entry.
RecordSourceResult BuildRecordTree(const RecordContext&, abc::MethodPosition, RouteInputIdentity,
    const analysis::MethodRoleIndex&, const analysis::FunctionCreationSites*, const analysis::ClassMethodSites*, const HostOperationBindings* = nullptr,
    RecordSourceMode = RecordSourceMode::kVerified, RecordPositionOutput = RecordPositionOutput::kInclude);
}
#endif
