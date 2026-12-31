// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DYNAMIC_ASYNC_OWNER_H_
#define ABCD_ANALYSIS_DYNAMIC_ASYNC_OWNER_H_

#include <variant>
#include <vector>

#include "abcd/abc/frame_layout.h"
#include "resume_transfer.h"

namespace abcd::analysis {
// A single static enter may execute many times. All coroutine operations
// consume the latest instance on that activation, including after resume.
// This says nothing about escapes, repeated settlement or return values.
struct DynamicAsyncOwner {
  abc::CodeOffset enter, state_store;
  abc::RegisterId state;
  std::vector<ResumeTransfer> transfers;
  std::vector<abc::CodeOffset>
      prelude;  // First normal execution, excluding enter.
};
enum class DynamicAsyncError {
  kFrame,
  kDispatch,
  kTransfer,
  kLift,
  kEnter,
  kStore,
  kState,
  kPrelude,
  kPreludeCatch,
  kPredicate,
  kCycle,
  kResourceLimit
};
struct DynamicAsyncFailure {
  DynamicAsyncError kind;
  abc::CodeOffset pc;
};
using DynamicAsyncResult = std::variant<DynamicAsyncOwner, DynamicAsyncFailure>;

// Requires the original decoded body, its actual frame and an independently
// established ordinary async callable owner. Prelude effects can escape
// synchronously. A successful proof never licenses deleting these effects.
[[nodiscard]] DynamicAsyncResult ProveDynamicAsyncOwner(
    const abc::MethodBody&, abc::ProfileId, const abc::FrameLayout&);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_DYNAMIC_ASYNC_OWNER_H_
