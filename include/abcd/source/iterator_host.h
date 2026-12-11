// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ITERATOR_HOST_H_
#define ABCD_SOURCE_ITERATOR_HOST_H_

#include <cstdint>
#include <string_view>

namespace abcd::source {
enum class IteratorHostOperation : std::uint8_t { kAcquire, kCheckObject };
enum class HostOperation : std::uint8_t { kAcquireIterator, kCheckObject, kCallReceiver, kConstructApply };
class HostOperationSet {
 public:
  void Add(HostOperation operation) { bits_ |= Bit(operation); }
  void Remove(HostOperation operation) { bits_ &= ~Bit(operation); }
  void Merge(HostOperationSet other) { bits_ |= other.bits_; }
  [[nodiscard]] bool Contains(HostOperation operation) const { return (bits_ & Bit(operation)) != 0; }
  [[nodiscard]] bool Empty() const { return bits_ == 0; }
  bool operator==(const HostOperationSet&) const = default;

 private:
  static constexpr unsigned Bit(HostOperation operation) {
    return 1U << static_cast<unsigned>(operation);
  }
  unsigned bits_ = 0;
};

// Immutable lexical bindings in the original ABC realm. Each binding must
// supply the corresponding pinned OpenHarmony-v7.0-Release instruction,
// including its abrupt completion. Empty names mean capability unavailable.
// Acquire gets the intrinsic @@iterator property once, returns it unchanged
// when non-callable and otherwise calls it with the original receiver.
// CheckObject performs throw.ifnotobject, including the pinned TypeError.
struct HostIteratorBindings {
  std::u16string_view acquire;
  std::u16string_view check_object;
};
// Immutable lexical primitive in the original realm. It invokes the saved
// callee with the explicit receiver and the elements of a private, dense
// argument list. It does not expose or retain the list, consult mutable
// builtins, or look a property up on the receiver. Preserve the invocation's
// normal result and abrupt completion under the ordinary call source contract.
struct HostReceiverCallBinding { std::u16string_view name; };
// Immutable lexical primitive in the original realm. It takes the saved
// constructor and private argument array and performs pinned NEWOBJAPPLY,
// including index reads, Proxy dispatch, new.target and abrupt completion.
// The primitive must not expose the array or consult its iterator.
struct HostConstructApplyBinding { std::u16string_view name; };
// Supplied by the embedding for the destination of a record export.
struct HostOperationBindings {
  HostIteratorBindings iterator{};
  HostReceiverCallBinding receiver_call{};
  HostConstructApplyBinding construct_apply{};
};
}  // namespace abcd::source
#endif
