// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONCURRENT_ASYNC_H_
#define ABCD_SOURCE_CONCURRENT_ASYNC_H_

#include "abcd/source/async_completion.h"
#include "abcd/source/concurrent_failure.h"

namespace abcd::source {
struct OriginalFlow;
enum class ConcurrentAsyncOperation : std::uint8_t { kOther, kReturn, kNotification };
inline ConcurrentAsyncOperation ConcurrentAsyncKind(const analysis::ValueOperation& operation) {
  if (std::holds_alternative<analysis::ValueReturn>(operation)) return ConcurrentAsyncOperation::kReturn;
  if (std::holds_alternative<analysis::ValueConcurrentNotification>(operation))
    return ConcurrentAsyncOperation::kNotification;
  return ConcurrentAsyncOperation::kOther;
}
struct AsyncNotificationPort {
  analysis::InstructionId settlement, notification, returned;
  analysis::AsyncSettlement kind;
  bool operator==(const AsyncNotificationPort&) const = default;
};
// Raw completion ports, not normalized resolution-value returns. The pinned
// interpreter commits the promise to acc only on successful settlement.
struct AsyncNotifications {
  std::vector<AsyncNotificationPort> ports;
  std::vector<std::optional<std::uint32_t>> members;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] std::variant<AsyncNotifications, ConcurrentFailure> ProveAsyncNotifications(
    const abc::MethodBody&, const abc::FrameLayout&, abc::ProfileId,
    analysis::SemanticBudget = {});
[[nodiscard]] std::variant<std::uint64_t, ConcurrentFailure> VerifyAsyncNotifications(
    const abc::MethodBody&, const abc::FrameLayout&, abc::ProfileId,
    const AsyncNotifications&, analysis::SemanticBudget = {});
struct ConcurrentAsyncBody {
  abc::MethodBody body;
  std::vector<abc::CodeOffset> origins;
  std::vector<analysis::AwaitSite> awaits;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// First prove the raw promise/notification/return ports, then remove only their
// closed, nonthrowing suffixes. The existing async owner still proves private
// state, resume, implicit rejection, user handlers and parameter prelude.
using ConcurrentAsyncResult = std::variant<ConcurrentAsyncBody, ConcurrentFailure, AsyncCompletionFailure>;
[[nodiscard]] ConcurrentAsyncResult NormalizeConcurrentAsync(
    const abc::MethodBody&, const abc::FrameLayout&, abc::ProfileId,
    analysis::SemanticBudget = {});
struct ConcurrentAsyncSite {
  abc::CodeOffset pc;
  std::optional<abc::CodeOffset> original;
  bool returned;
};
struct ConcurrentAsyncEvidence {
  // A file with its sealed normalization retains only the expected sites
  // needed after dropping the original flow. Other callers own the raw input.
  std::variant<abc::MethodBody, std::vector<ConcurrentAsyncSite>> input;
  abc::FrameLayout frame;
  abc::ProfileId profile;
  std::size_t allocated_bytes = 0;
};
// Validate every working/original origin and native success return against
// the async normalization owner. A raw caller proves the protocol first.
[[nodiscard]] std::variant<std::uint64_t, ConcurrentFailure> VerifyConcurrentAsync(
    const abc::MethodBody&, const abc::FrameLayout&, abc::ProfileId,
    const analysis::ValueProgram&, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<std::uint64_t, ConcurrentFailure> VerifyConcurrentAsync(
    const ConcurrentAsyncEvidence&, const analysis::ValueProgram&,
    analysis::SemanticBudget = {});
[[nodiscard]] std::variant<std::uint64_t, ConcurrentFailure> VerifyConcurrentAsync(
    const ConcurrentAsyncEvidence&, const OriginalFlow&, analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
