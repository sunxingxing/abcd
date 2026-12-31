// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_RESUME_TRANSFER_H_
#define ABCD_ANALYSIS_RESUME_TRANSFER_H_

#include "abcd/analysis/await_region.h"

namespace abcd::analysis {
// A single-entry register transfer, not an AwaitRegion. Both resumed modes
// continue at next with their original payload and numeric mode. There is
// no implied throw, settlement, catch removal or private-state ownership.
struct ResumeTransfer {
  abc::CodeOffset await, suspend, resume, result_store, mode, mode_store, next;
  abc::RegisterId state, result, resume_mode;
  bool operator==(const ResumeTransfer&) const = default;
};
using ResumeTransfers = std::variant<std::vector<ResumeTransfer>, AwaitRegionFailure>;

// Requires a validated original body and matching frame. Every await must
// pair with its own suspension and reads. Other coroutine operations remain
// the owner's responsibility. Does not authorize native await substitution.
[[nodiscard]] ResumeTransfers FindResumeTransfers(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame_size);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_RESUME_TRANSFER_H_
