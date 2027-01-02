// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "abcd/artifact/frontend.h"
#include "abcd/ir/memory_range.h"
#include "abcd/native/operation.h"

namespace abcd::native::detail {
// Callers validate individual intervals before insertion. Only reading
// views may describe offsets relative to an interior address.
enum class MemberAnchor { kObjectStart, kInterior };
// Two uses can share a field only when the complete byte intervals agree.
inline bool CoalesceDirect(artifact::AddressMembers& fields,
                           MemberAnchor anchor = MemberAnchor::kObjectStart) {
  if (fields.size() < 2) return true;
  std::ranges::sort(fields, {}, &artifact::AddressMember::displacement);
  std::size_t count = 0;
  std::int64_t end = 0;
  for (const auto& field : fields) {
    if (count && fields[count - 1].displacement == field.displacement &&
        fields[count - 1].bits == field.bits) {
      fields[count - 1].Include(field);
      continue;
    }
    if ((count || anchor == MemberAnchor::kObjectStart) && field.displacement < end) return false;
    end = field.displacement + field.bits / 8;
    fields[count++] = field;
  }
  fields.resize(count);
  return true;
}

inline bool ValidUses(const artifact::AddressMember& member) {
  const auto& uses = member.uses;
  return (member.read || member.write) &&
         (!uses.address || (member.read && member.bits == 64)) &&
         (!uses.update || (member.read && member.write)) &&
         (!(uses.sign_to_32 || uses.zero_to_32) || (member.read && member.bits < 32)) &&
         (!(uses.sign_to_64 || uses.zero_to_64) || (member.read && member.bits < 64));
}

// Describe the loaded datum, independently of the address index. The
// result width belongs to the instruction, not the storage or its users.
inline artifact::AddressMember ReadingMember(const Operation& op) {
  const bool read = op.op == Op::kLoad;
  artifact::AddressMember field{op.AccessDisplacement(), op.memory.bits, read, !read};
  if (read && op.GeneralData())
    field.uses = artifact::MemberUses::Read(op.memory.bits, op.bits, op.memory.sign);
  return field;
}

// Both lanes come from the same original memory event. Validate the
// complete footprint before publishing either interval.
template<class Visit>
bool VisitReadingMembers(const Operation& op, std::array<bool, 2> addresses, Visit visit,
                         std::int64_t base_delta = 0) {
  auto field = ReadingMember(op);
  const auto displacement = ir::MemoryRange::Shift(field.displacement, base_delta);
  if (!displacement) return false;
  field.displacement = *displacement;
  field.uses.address = addresses[0] || addresses[1];
  if (!ValidUses(field) || !ir::MemoryRange::Project(field.displacement, op.TransferSequence()))
    return false;
  // Both fields have identical width and direction. Validate the union
  // of their uses before publishing either field, then label separately.
  field.uses.address = addresses[0];
  visit(field);
  if (op.memory.pair) {
    field.displacement += op.memory.bits / 8;
    field.uses.address = addresses[1];
    visit(field);
  }
  return true;
}

inline bool AppendReadingMembers(artifact::AddressMembers& members, const Operation& op, bool address,
                                 std::int64_t base_delta = 0) {
  return VisitReadingMembers(op, {address && !op.memory.pair, false},
                             [&](const auto& field) { members.push_back(field); }, base_delta);
}

inline std::optional<ir::MemoryRange> MemberRange(const artifact::AddressMember& member,
                                                  std::int64_t anchor, artifact::AddressIndex index) {
  if (!ValidUses(member) || member.bits % 8) return {};
  const auto offset = ir::MemoryRange::Shift(anchor, member.displacement);
  if (!offset || *offset < 0) return {};
  const auto range = ir::MemoryRange::Project(*offset, {1, member.bits / 8});
  if (!range || (index.width && std::uint64_t(range->end) > index.Stride())) return {};
  return range;
}

// The runs have already been checked for overlap and sorted. Validate
// the translated endpoints without scanning either member list again.
inline bool ElementCoordinatesFit(std::uint64_t stride, const artifact::AddressMembers& members,
                                  std::int64_t displacement, const artifact::AddressMembers* prefix) {
  if (members.empty() || !stride || displacement < 0) return false;
  const auto last = MemberRange(members.back(), displacement, {});
  if (!last || std::uint64_t(last->end - displacement) > stride) return false;
  if (!prefix) return true;
  if (prefix->empty()) return false;
  const auto field = MemberRange(prefix->back(), 0, {});
  if (!field || field->end > displacement) return false;
  // The largest unsigned word must not wrap into the fixed prefix.
  constexpr auto limit = std::numeric_limits<std::int64_t>::max();
  return stride <= std::uint64_t(limit - last->end) / UINT32_MAX;
}

inline bool ElementCoordinatesFit(const artifact::ElementLayout& layout) {
  return layout.members && (!layout.prefix || layout.forward_word_indices) &&
         ElementCoordinatesFit(layout.stride, *layout.members, layout.displacement, layout.prefix.get());
}

// A pointer may be inside an object. A scalar before that pointer is
// meaningful only if every observation describes exactly the same bytes.
// Keep the original anchor when all callers agree on it.
inline std::shared_ptr<const artifact::AddressMembers> MergeScalarAliases(
    const artifact::ParameterLayout& first, std::span<const artifact::ParameterLayout> rest,
    std::int64_t anchor) {
  using ir::MemoryRange;
  if (first.index.width || !first.members || first.members->size() != 1 ||
      (anchor && first.displacement != anchor)) return {};
  auto member = first.members->front();
  const auto start = MemoryRange::Shift(first.displacement, member.displacement);
  if (!start || !ValidUses(member) || member.bits % 8 ||
      !MemoryRange::Project(*start, {1, member.bits / 8})) return {};
  for (const auto& input : rest) {
    if (input.base != first.base || input.index != first.index ||
        (anchor && input.displacement != anchor) || !input.members || input.members->size() != 1)
      return {};
    const auto& next = input.members->front();
    if (next.bits != member.bits || !ValidUses(next) ||
        MemoryRange::Shift(input.displacement, next.displacement) != start) return {};
    member.Include(next);
  }
  if (!anchor) member.displacement = *start;
  if (member == first.members->front()) return first.members;
  for (const auto& input : rest)
    if (member == input.members->front()) return input.members;
  return std::make_shared<const artifact::AddressMembers>(1, member);
}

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
  if (left.front().displacement < 0) return MergeScalarAliases(local, {&forwarded, 1}, 0);
  std::int64_t end = 0;
  bool same_local = true, same_forwarded = forwarded.displacement == 0;
  std::shared_ptr<AddressMembers> merged;
  while (!left.empty() || !right.empty()) {
    AddressMember translated{};
    if (!right.empty()) {
      translated = right.front();
      const auto offset = MemoryRange::Shift(forwarded.displacement, translated.displacement);
      if (!offset) return {};
      translated.displacement = *offset;
    }
    const bool take_left = right.empty() ||
        (!left.empty() && left.front().displacement <= translated.displacement);
    const bool take_right = left.empty() ||
        (!right.empty() && translated.displacement <= left.front().displacement);
    auto member = take_left ? left.front() : translated;
    if (take_left && take_right) {
      // An observation from the other side must never make invalid
      // evidence appear valid by filling in its missing direction.
      if (member.bits != translated.bits || !ValidUses(member) || !ValidUses(translated)) return {};
      member.Include(translated);
    }
    const auto range = MemberRange(member, 0, local.index);
    if (!range || range->begin < end) return {};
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

// The caller keeps the input tables alive until Finish. Each cursor borrows
// an immutable sorted run, including per-definition layouts owned by value.
class MemberUnion {
  struct Cursor {
    std::span<const artifact::AddressMember> remaining;
    std::int64_t displacement;
    ir::MemoryRange range;
  };
  artifact::AddressIndex index_;
  std::vector<Cursor> heap_;
  std::size_t largest_ = 0;

 public:
  MemberUnion(artifact::AddressIndex index, std::size_t count) : index_(index) {
    heap_.reserve(count);
  }

  bool Add(std::span<const artifact::AddressMember> fields, std::int64_t displacement) {
    if (fields.empty()) return false;
    const auto range = MemberRange(fields.front(), displacement, index_);
    if (!range) return false;
    heap_.push_back({fields, displacement, *range});
    largest_ = std::max(largest_, fields.size());
    return true;
  }

  artifact::AddressMembers Finish(std::int64_t anchor = 0) {
    const auto later = [](const Cursor& a, const Cursor& b) { return a.range.begin > b.range.begin; };
    std::ranges::make_heap(heap_, later);
    artifact::AddressMembers members;
    members.reserve(largest_);
    ir::MemoryRange prior{};
    while (!heap_.empty()) {
      std::ranges::pop_heap(heap_, later);
      auto& next = heap_.back();
      auto member = next.remaining.front();
      if (next.range.begin < prior.end) {
        if (next.range.begin != prior.begin || next.range.end != prior.end) return {};
        members.back().Include(member);
      } else {
        if (!anchor) member.displacement = next.range.begin;
        members.push_back(member);
        prior = next.range;
      }
      next.remaining = next.remaining.subspan(1);
      if (next.remaining.empty()) {
        heap_.pop_back();
      } else {
        const auto range = MemberRange(next.remaining.front(), next.displacement, index_);
        if (!range || range->begin < next.range.end) return {};
        next.range = *range;
        std::ranges::push_heap(heap_, later);
      }
    }
    return members;
  }
};

enum class MemberCoordinates { kSingleAddress, kIndependentElements };

// The caller proves which anchors can coexist. Check intervals in entry
// coordinates even when the resulting layout keeps a common child anchor.
// Merge sorted runs once instead of copying a growing union at every call.
inline std::shared_ptr<const artifact::AddressMembers> MergeMemberRuns(
    std::span<const artifact::ParameterLayout> calls, std::int64_t anchor,
    MemberCoordinates coordinates) {
  using artifact::AddressMembers;
  if (calls.empty()) return {};
  const bool elements = coordinates == MemberCoordinates::kIndependentElements;
  if (!elements && calls.size() == 2 && !anchor) {
    if (!calls[0].displacement) return MergeAddressMembers(calls[0], calls[1]);
    if (!calls[1].displacement) return MergeAddressMembers(calls[1], calls[0]);
  }
  const auto index = calls.front().index;
  bool distinct_inputs = false;
  MemberUnion runs(index, calls.size());
  for (const auto& call : calls) {
    if (call.base != calls.front().base ||
        (anchor && anchor != call.displacement) || !call.members || call.members->empty()) return {};
    if (elements) {
      // Extension and direction affect the selected element, never the
      // coordinates inside it. A different extension alone is not proof
      // of two independently supplied indices.
      if ((call.index.width != 32 && call.index.width != 64) || !call.index.Stride() ||
          call.index.Stride() != index.Stride() || call.index.input >= 32) return {};
      distinct_inputs |= call.index.input != index.input;
    } else if (call.index != index) {
      return {};
    }
    if (!runs.Add(*call.members, call.displacement)) return {};
  }
  if (elements && !distinct_inputs) return {};
  auto members = runs.Finish(anchor);
  if (members.empty()) return {};
  for (const auto& call : calls)
    if (call.displacement == anchor && *call.members == members) return call.members;
  return std::make_shared<const AddressMembers>(std::move(members));
}

inline std::shared_ptr<const artifact::AddressMembers> MergeCallMembers(
    std::span<const artifact::ParameterLayout> calls, std::int64_t anchor) {
  if (calls.size() > 1) {
    const auto& first = calls.front();
    if (!first.index.width && first.members && first.members->size() == 1 &&
        (first.displacement < 0 || first.members->front().displacement < 0)) {
      const auto start = ir::MemoryRange::Shift(first.displacement, first.members->front().displacement);
      if (start && *start < 0) return MergeScalarAliases(first, calls.subspan(1), anchor);
    }
  }
  return MergeMemberRuns(calls, anchor, MemberCoordinates::kSingleAddress);
}

inline std::shared_ptr<const artifact::AddressMembers> MergeElementMembers(
    std::span<const artifact::ParameterLayout> calls) {
  return MergeMemberRuns(calls, 0, MemberCoordinates::kIndependentElements);
}
}  // namespace abcd::native::detail
