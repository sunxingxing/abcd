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

// Count and emission already agree on the actual operation set. Bound just
// the owned names, using the remaining allowance with output resident.
inline std::optional<HostOperationRequirements> RecordHostRequirements(
    HostOperationSet used, const GlobalScope& scope, std::size_t bytes) {
  if (used.Empty()) return {};
  HostOperationRequirements requirements;
  const auto copy = [&](HostOperation operation, std::string& target) {
    if (!used.Contains(operation)) return;
    const auto name = ResolveHostOperation(&scope, operation);
    if (!name) throw TreePrintFailure{TreePrintError::kUnsupportedContext};
    if (name->size() >= bytes) throw TreePrintFailure{TreePrintError::kResourceLimit};
    target.assign(name->begin(), name->end());
    if (target.capacity() >= bytes) throw TreePrintFailure{TreePrintError::kResourceLimit};
    bytes -= target.capacity() + 1;
  };
  copy(HostOperation::kAcquireIterator, requirements.acquire_iterator);
  copy(HostOperation::kCheckObject, requirements.check_object);
  copy(HostOperation::kCallReceiver, requirements.call_receiver);
  copy(HostOperation::kConstructApply, requirements.construct_apply);
  return requirements;
}
}  // namespace abcd::source
#endif
