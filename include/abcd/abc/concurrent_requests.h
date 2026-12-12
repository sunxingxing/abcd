// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_CONCURRENT_REQUESTS_H_
#define ABCD_ABC_CONCURRENT_REQUESTS_H_
#include "abcd/abc/module_info.h"
#include <span>
namespace abcd::abc {
enum class ConcurrentRequestError : std::uint8_t {
  kOwner, kAnnotation, kElementName, kElementType, kRequest, kRead, kResourceLimit, kWorkLimit
};
struct ConcurrentRequestFailure {
  ConcurrentRequestError kind;
  EntityOffset method{}, record{};
  std::optional<EntityOffset> annotation;
  std::optional<std::uint32_t> element, request;
  std::optional<MetadataError> metadata;
};
struct ConcurrentRequest {
  EntityOffset annotation;
  std::uint32_t element;
  ModuleRequestId request;
  EntityOffset specifier;
};
struct ConcurrentRequests {
  bool present = false;
  std::vector<ConcurrentRequest> entries;
  std::optional<EntityOffset> first_annotation;
};
// Validated same-file method and record module table. No string/name planner.
// Two streaming passes, O(annotation tags + expanded elements + log regions per
// annotation); ordered duplicates are retained, absent is distinct from empty.
[[nodiscard]] std::variant<ConcurrentRequests, ConcurrentRequestFailure> ReadConcurrentRequests(
    const corpus::AbcFile&, const Header&, const MetadataIndex&, const MethodInfo&,
    EntityOffset record, std::span<const EntityOffset> requests);
}
#endif
