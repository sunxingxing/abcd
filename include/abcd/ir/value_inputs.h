// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <vector>

namespace abcd::ir {
// Entry is a distinct origin, not edge zero. Use identifies the actual
// operand occurrence, even if two edges carry the same definition.
template <class Value, class Edge, class Use>
struct PhiInput {
  Value phi;
  std::optional<Edge> edge;
  Use use;
};

// Intrusive adjacency over a borrowed, dense use table. Each link is the
// original use ordinal. No copies of operands, edge keys or effect records.
// Index by consumer for inputs or by definition for dependent uses.
class UseChains {
 public:
  static constexpr std::uint32_t end = UINT32_MAX;
  explicit UseChains(std::pmr::memory_resource& memory)
      : heads_(&memory), next_(&memory) {}
  void Reset(std::size_t values, std::size_t uses) {
    if (values > end || uses > end)
      throw std::length_error("value index overflow");
    heads_.assign(values, end);
    next_.assign(uses, end);
  }
  // The owner links each live occurrence at most once per projection.
  void Link(std::uint32_t value, std::uint32_t use) {
    next_[use] = heads_[value];
    heads_[value] = use;
  }
  std::size_t Size() const { return heads_.size(); }
  std::size_t UseCount() const { return next_.size(); }
  struct Row {
    struct Cursor {
      const std::uint32_t* links;
      std::uint32_t id;
      std::uint32_t operator*() const { return id; }
      Cursor& operator++() {
        id = links[id];
        return *this;
      }
      bool operator==(const Cursor&) const = default;
    };
    const std::uint32_t* links;
    std::uint32_t head;
    Cursor begin() const { return {links, head}; }
    Cursor end() const { return {links, UseChains::end}; }
  };
  Row Occurrences(std::size_t value) const {
    return {next_.data(), heads_.empty() ? end : heads_[value]};
  }
  std::uint32_t First(std::uint32_t value) const { return heads_[value]; }
  std::uint32_t Next(std::uint32_t use) const { return next_[use]; }

 private:
  std::pmr::vector<std::uint32_t> heads_, next_;
};
}  // namespace abcd::ir
