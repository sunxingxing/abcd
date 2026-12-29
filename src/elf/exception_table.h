// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <bit>
#include <iterator>
#include <map>
#include <optional>

#include "abcd/artifact/image.h"

namespace abcd::elf::detail {
inline std::optional<std::uint64_t> TakeUnsigned(artifact::Bytes& bytes) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64 && !bytes.empty(); shift += 7) {
    const auto byte = bytes.front();
    bytes = bytes.subspan(1);
    if (shift == 63 && byte > 1) return {};
    value |= std::uint64_t(byte & 127) << shift;
    if (!(byte & 128)) return value;
  }
  return {};
}

inline std::optional<std::int64_t> TakeSigned(artifact::Bytes& bytes) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64 && !bytes.empty(); shift += 7) {
    const auto byte = bytes.front();
    bytes = bytes.subspan(1);
    if (shift == 63 && byte != 0 && byte != 127) return {};
    value |= std::uint64_t(byte & 127) << shift;
    if (byte & 128) continue;
    if ((byte & 64) && shift < 63) value |= UINT64_MAX << (shift + 7);
    return std::bit_cast<std::int64_t>(value);
  }
  return {};
}

// Offset links can point backwards and many calls can share a suffix.
// Resolve each reachable record once. Disjoint byte ranges prevent links
// into the middle of a signed operand, independent of discovery order.
class ActionIndex {
 public:
  explicit ActionIndex(artifact::Bytes bytes, unsigned width)
      : bytes_(bytes), limit_(bytes.size()), width_(width) {}

  std::optional<std::size_t> Resolve(
      std::uint64_t action, std::vector<artifact::ExceptionAction>& nodes) {
    if (!action) return 0;
    if (action > limit_) return {};
    std::size_t at = action - 1;
    std::size_t head = 0;
    path_.clear();
    for (;;) {
      if (at >= limit_) return {};
      const auto next = records_.lower_bound(at);
      if (next != records_.end() && next->first == at) {
        if (!next->second.head) return {};  // Cycle on this path.
        head = next->second.head;
        break;
      }
      if (next != records_.begin() && std::prev(next)->second.end > at)
        return {};
      auto tail = bytes_.subspan(at, limit_ - at);
      const auto filter = TakeSigned(tail);
      const auto link = limit_ - tail.size();
      const auto delta = TakeSigned(tail);
      const auto end = limit_ - tail.size();
      if (!filter || *filter < 0 || !delta ||
          (next != records_.end() && end > next->first))
        return {};
      if (*filter) {
        // Fixed-width type slots grow backwards from the type base.
        // Validate extent only. Runtime type identity is not inferred.
        const auto slot = static_cast<std::uint64_t>(*filter);
        if (!width_ || slot > bytes_.size() / width_) return {};
        limit_ = std::min(
            limit_, bytes_.size() - static_cast<std::size_t>(slot) * width_);
        if (end > limit_ ||
            (!records_.empty() && records_.rbegin()->second.end > limit_))
          return {};
      }
      auto record = records_.emplace_hint(
          next, at, Record{end, static_cast<std::uint64_t>(*filter), 0});
      path_.push_back(&record->second);
      if (!*delta) break;
      if (*delta < 0) {
        const auto back = 0 - static_cast<std::uint64_t>(*delta);
        if (back > link) return {};
        at = link - back;
      } else {
        if (static_cast<std::uint64_t>(*delta) >= limit_ - link) return {};
        at = link + *delta;
      }
    }
    while (!path_.empty()) {
      auto& record = *path_.back();
      path_.pop_back();
      const bool matching =
          record.selector || (head && nodes[head - 1].requires_matching);
      nodes.push_back({record.selector, head, artifact::HandlerKind::kCleanup,
                       0, matching});
      record.head = head = nodes.size();
    }
    return head;
  }

 private:
  struct Record {
    std::size_t end;
    std::uint64_t selector;
    std::size_t head;
  };
  artifact::Bytes bytes_;
  std::size_t limit_;
  unsigned width_;
  std::map<std::size_t, Record> records_;
  std::vector<Record*> path_;
};

// Itanium LSDA with implicit landing base and ULEB128 call sites.
// Publish only after every referenced action chain is validated.
template <class ReadType>
artifact::ExceptionTable CallSiteTable(artifact::Bytes bytes,
                                       std::uint64_t size, ReadType read_type) {
  const auto* start = bytes.data();
  if (bytes.size() < 3 || bytes[0] != 255) return {};
  const auto encoding = bytes[1];
  bytes = bytes.subspan(2);
  unsigned width = 0;
  if (encoding != 255) {
    if (encoding == 0 || encoding == 0x1c || encoding == 0x9c)
      width = 8;
    else if (encoding == 0x1b || encoding == 0x9b)
      width = 4;
    else
      return {};
    const auto type_base = TakeUnsigned(bytes);
    if (!type_base || *type_base > bytes.size()) return {};
    bytes = bytes.first(static_cast<std::size_t>(*type_base));
  }
  if (bytes.empty() || bytes.front() != 1) return {};
  bytes = bytes.subspan(1);
  const auto length = TakeUnsigned(bytes);
  if (!length || *length > bytes.size()) return {};
  const auto type_end =
      static_cast<std::size_t>(bytes.data() - start) + bytes.size();
  ActionIndex actions(bytes.subspan(static_cast<std::size_t>(*length)), width);
  bytes = bytes.first(static_cast<std::size_t>(*length));
  artifact::ExceptionTable table;
  std::uint64_t end = 0;
  while (!bytes.empty()) {
    const auto begin = TakeUnsigned(bytes), span = TakeUnsigned(bytes),
               landing = TakeUnsigned(bytes), action = TakeUnsigned(bytes);
    if (!begin || !span || !landing || !action || (*action && !*landing) ||
        !*span || *begin < end || *begin >= size || *span > size - *begin ||
        *landing >= size || ((*begin | *span | *landing) & 3))
      return {};
    end = *begin + *span;
    const auto head = actions.Resolve(*action, table.actions);
    if (!head) return {};
    table.routes.push_back({*begin, end, *landing, *head});
  }
  // Decode each shared action once, after validating the entire extent.
  for (auto& item : table.actions) {
    if (!item.selector) continue;
    const auto offset = type_end - item.selector * width;
    if (!read_type(item, offset, encoding)) return {};
  }
  table.verified = true;
  return table;
}
}  // namespace abcd::elf::detail
