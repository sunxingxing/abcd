// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "abcd/artifact/frontend.h"
#include "abcd/ir/memory_range.h"

namespace abcd::native::detail {
// Both layouts refer to the caller's entry values. Only the forwarded
// members still need translation from their subobject's anchor.
inline std::shared_ptr<const artifact::AddressMembers> MergeAddressMembers(
    const artifact::ParameterLayout& local, const artifact::ParameterLayout& forwarded) {
  using artifact::AddressMember;
  using artifact::AddressMembers;
  using ir::MemoryRange;
  if (local.base != forwarded.base || local.index != forwarded.index ||
      local.displacement != 0 || !local.members || !forwarded.members ||
      local.members->empty() || forwarded.members->empty())
    return {};

  std::span<const AddressMember> left = *local.members, right = *forwarded.members;
  std::int64_t end = 0;
  bool same_local = true, same_forwarded = forwarded.displacement == 0;
  std::shared_ptr<AddressMembers> merged;
  while (!left.empty() || !right.empty()) {
    AddressMember translated{};
    if (!right.empty()) {
      translated = right.front();
      const auto offset = MemoryRange::Shift(forwarded.displacement, translated.displacement);
      if (!offset || (!translated.read && !translated.write)) return {};
      translated.displacement = *offset;
    }
    const bool take_left = right.empty() ||
        (!left.empty() && left.front().displacement <= translated.displacement);
    const bool take_right = left.empty() ||
        (!right.empty() && translated.displacement <= left.front().displacement);
    if (take_left && !left.front().read && !left.front().write) return {};
    auto member = take_left ? left.front() : translated;
    if (take_left && take_right) {
      if (member.bits != translated.bits) return {};
      member.read |= translated.read;
      member.write |= translated.write;
    }
    // The running end rejects negative offsets, overlaps and out-of-order
    // members in either input. Adjacent and unaligned intervals are valid.
    if (member.displacement < end || member.bits % 8) return {};
    const auto range = MemoryRange::Project(member.displacement, {1, member.bits / 8});
    if (!range || (local.index.width && std::uint64_t(range->end) > local.index.Stride()))
      return {};
    end = range->end;

    // Borrow the matching prefix until neither immutable list can represent
    // the union. A redundant observation then needs no allocation or copy.
    if (!merged) {
      const bool borrow_local = same_local;
      same_local = same_local && take_left && member == left.front();
      same_forwarded = same_forwarded && take_right && member == translated;
      if (!same_local && !same_forwarded) {
        const std::span<const AddressMember> source =
            borrow_local ? *local.members : *forwarded.members;
        const auto remaining = borrow_local ? left.size() : right.size();
        const auto prefix = source.first(source.size() - remaining);
        merged = std::make_shared<AddressMembers>();
        merged->reserve(prefix.size() + left.size() + right.size());
        merged->insert(merged->end(), prefix.begin(), prefix.end());
      }
    }
    if (merged) merged->push_back(member);
    if (take_left) left = left.subspan(1);
    if (take_right) right = right.subspan(1);
  }
  if (merged) return merged;
  return same_local ? local.members : forwarded.members;
}
}  // namespace abcd::native::detail
