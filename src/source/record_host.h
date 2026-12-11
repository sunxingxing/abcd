// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_HOST_H_
#define ABCD_SOURCE_RECORD_HOST_H_

#include "abcd/source/global_reference.h"
#include "abcd/source/printed_source.h"
#include "abcd/source/tree_print_failure.h"

namespace abcd::source {
inline GlobalScope RecordHostScope(const HostOperationBindings* host) {
  GlobalScope scope{};
  if (host) {
    scope.iterator_bindings = &host->iterator;
    scope.receiver_call_binding = &host->receiver_call;
    scope.construct_apply_binding = &host->construct_apply;
  }
  return scope;
}

inline std::optional<HostOperationRequirements> RecordHostRequirements(
    HostOperationSet used, const GlobalScope& scope) {
  if (used.Empty()) return {};
  HostOperationRequirements requirements;
  const auto copy = [&](HostOperation operation, std::string& target) {
    if (!used.Contains(operation)) return;
    const auto name = ResolveHostOperation(&scope, operation);
    if (!name) throw TreePrintFailure{TreePrintError::kUnsupportedContext};
    target.assign(name->begin(), name->end());
  };
  copy(HostOperation::kAcquireIterator, requirements.acquire_iterator);
  copy(HostOperation::kCheckObject, requirements.check_object);
  copy(HostOperation::kCallReceiver, requirements.call_receiver);
  copy(HostOperation::kConstructApply, requirements.construct_apply);
  return requirements;
}
}  // namespace abcd::source
#endif
