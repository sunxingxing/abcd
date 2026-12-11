// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_PROPERTY_ORDER_H_
#define ABCD_SOURCE_OBJECT_PROPERTY_ORDER_H_
#include "object_descriptors.h"
namespace abcd::source {
struct ObjectDescriptorEventId {
  std::uint32_t value;
  auto operator<=>(const ObjectDescriptorEventId&) const = default;
};
struct ObjectPropertyOrder {
  // Each concrete event appears once. Empty accessor seeds have no source RHS;
  // their first-key slot is occupied by the first concrete event of that key.
  std::vector<ObjectDescriptorEventId> events;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Descriptor/key-order correspondence only. Moving a method to a seed's slot
// still needs graph effect, capture, scope and exception correspondence. This
// result cannot authorize publication or fabricate a getter/setter body.
[[nodiscard]] std::variant<ObjectPropertyOrder, ObjectDescriptorError>
OrderObjectProperties(const ObjectDescriptorState&,
                      analysis::SemanticBudget = {});
// Independent replay: all concrete occurrences exactly once, unchanged per-key
// event order, first-key order and final descriptors. Accepts equivalent orders
// across private keys, rather than enforcing the builder's specific layout.
struct ObjectPropertyOrderCheck {
  std::size_t allocated_bytes;
  std::uint64_t work;
};
[[nodiscard]] std::variant<ObjectPropertyOrderCheck, ObjectDescriptorError>
VerifyObjectPropertyOrder(const ObjectDescriptorState&,
                          std::span<const ObjectDescriptorEventId>,
                          analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
