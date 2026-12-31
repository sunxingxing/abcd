// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_HOST_H_
#define ABCD_SOURCE_RECORD_HOST_H_

#include <algorithm>
#include "abcd/source/call_reference.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/printed_source.h"
#include "abcd/source/tree_print_failure.h"

namespace abcd::source {
// Explicit receiver storage changes operand use counts. During a scoped
// retry, keep every other method, including the record entry, on its
// original schedule. A host without a method filter remains record-wide.
inline HostOperationSet MethodHostOperations(const GlobalScope* scope, abc::EntityOffset method) {
  auto available = AvailableHostOperations(scope);
  if (scope && !scope->saved_receiver_methods.empty() &&
      !std::ranges::binary_search(scope->saved_receiver_methods, method.value))
    available.Remove(HostOperation::kCallReceiver);
  return available;
}

// Keep the saved-callee admission and the language fallback identical for
// loader wrappers and modules. Explicit hosts supply their own binding.
inline constexpr HostReceiverCallBinding kProjectedReceiver{u"invokeWithReceiver"};
inline constexpr std::string_view kReceiverDeclaration =
    "// APPROXIMATE: saved receiver calls require the original Reflect.apply.\n"
    "function invokeWithReceiver(fn, receiver, args) { return Reflect.apply(fn, receiver, args); }\n";

// Keep the raw Ark acquisition separate from the result check. A
// non-callable iterator property is returned unchanged by GETITERATOR.
inline constexpr HostIteratorBindings kProjectedIterator{u"acquireRawIterator", u"checkIteratorObject"};
inline constexpr std::string_view kAcquireDeclaration =
    "// APPROXIMATE: raw iterator access assumes the original Symbol.iterator and Reflect.apply.\n"
    "function acquireRawIterator(value) {\n"
    "  const method = value[Symbol.iterator];\n"
    "  return typeof method === \"function\" ? Reflect.apply(method, value, []) : method;\n"
    "}\n";
inline constexpr std::string_view kCheckDeclaration =
    "// APPROXIMATE: iterator checks assume the original TypeError and may differ in error text.\n"
    "function checkIteratorObject(value) {\n"
    "  if (value === null || (typeof value !== \"object\" && typeof value !== \"function\"))\n"
    "    throw new TypeError(\"Iterator result is not an object\");\n"
    "}\n";

inline bool NeedsSavedReceiver(const CallReferenceEvidence& reference) {
  // An explicit receiver whose callee is not a property result cannot
  // recover a native Reference. CanHost still verifies the saved inputs.
  if (reference.kind == CallReferenceError::kNotPropertyResult && !reference.property) return true;
  return reference.kind == CallReferenceError::kReceiverIdentity ||
      reference.kind == CallReferenceError::kSavedAcrossEffect ||
      reference.kind == CallReferenceError::kSharedCallee ||
      // A branch may split a property read from its call without an
      // intervening effect. The saved callee still loses its Reference.
      // CanHost independently checks the receiver snapshot on replay.
      (reference.kind == CallReferenceError::kNotInline && reference.property &&
       reference.placement == EvaluationKind::kRoot &&
       reference.temporary == TemporaryReason::kCrossRegionValue) ||
      reference.temporary == TemporaryReason::kMultipleUses;
}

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
