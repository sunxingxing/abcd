// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_COMPLETION_VALUES_H_
#define ABCD_ANALYSIS_COMPLETION_VALUES_H_
#include "abcd/analysis/completion_relation.h"
#include <algorithm>
#include <bit>
#include <map>
#include "../phase_arena.h"

namespace abcd::analysis::detail {
enum class CompletionConstant : std::uint8_t { kUnknown, kHole, kUndefined, kNull, kFalse, kTrue, kInteger };
struct CompletionValue {
  CompletionPayload payload;
  CompletionConstant constant = CompletionConstant::kUnknown;
  std::int32_t integer = 0;
  auto operator<=>(const CompletionValue&) const = default;
};
template<class T> struct CompletionLess {
  RawEventArena* arena;
  bool operator()(const T& a, const T& b) const { return a < b; }
};
// Persistent fixed-width SSA map over keys [0, key_limit). The trie depth is
// bit_width(key_limit - 1) (at least 1, at most 32), so an update copies at
// most depth + 1 nodes; keys outside the limit are rejected, never aliased.
// interning canonicalizes equal environments, including loop fixed points.
// Node interning is hashed (expected O(1) per node; ids follow insertion
// order, so results do not depend on the index); values stay ordered. The 32 levels come from SsaValueId's specified width, not graph shape.
// Only the relation owns this scratch. Index slots hold stable node IDs,
// never copies or addresses into a reallocating vector.
template<class Value = CompletionValue>
class BasicCompletionValues {
  struct Node {
    std::uint32_t left = 0, right = 0, atom = 0;
    auto operator<=>(const Node&) const = default;
  };
  struct NodeHash {
    std::size_t operator()(const Node& n) const noexcept {
      // splitmix64 finalizer over the packed fields.
      std::uint64_t h = (std::uint64_t(n.left) << 32 | n.right) ^ (std::uint64_t(n.atom) * 0x9E3779B97F4A7C15ULL);
      h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
      h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
      return static_cast<std::size_t>(h ^ (h >> 31));
    }
  };
 public:
  BasicCompletionValues(RawEventArena& arena, PhaseArena& scratch, std::uint64_t key_limit)
      : bits_(static_cast<unsigned>(std::max<int>(1, std::bit_width(std::max<std::uint64_t>(key_limit, 1) - 1)))),
        key_limit_(key_limit), nodes_(&scratch), values_(&scratch),
        nodes_index_(&scratch),
        values_index_(CompletionLess<Value>{&arena},&scratch) {
    nodes_.push_back({}); values_.push_back({});
  }
  // Root IDs are private to one entry. Retain vector/bucket capacity for
  // the next entry, but release every old dynamic environment.
  void Clear() {
    // A large entry may be followed by many tiny ones. Clear in proportion
    // to the preceding entry and retain capacity for subsequent growth.
    if (nodes_.size() < nodes_index_.size() / 8) nodes_index_.clear();
    else std::fill(nodes_index_.begin(), nodes_index_.end(), 0);
    values_index_.clear();
    nodes_.resize(1);
    values_.resize(1);
  }
  std::optional<Value> Get(std::uint32_t root, SsaValueId key) const {
    Key(key);
    for (unsigned bit = bits_; root && bit; --bit) {
      const auto n = nodes_[root];
      root = (key.value >> (bit - 1)) & 1 ? n.right : n.left;
    }
    if (!root) return {};
    return values_[nodes_[root].atom];
  }
  std::uint32_t Set(std::uint32_t root, SsaValueId key, const Value& value) {
    Key(key);
    // Keep the path when reading the old value. A changed value copies that
    // same path, including zero roots for previously absent branches.
    std::array<std::uint32_t,kBits> path{};
    auto cursor=root;
    for (unsigned bit=bits_;cursor && bit;--bit) {
      path[bits_-bit]=cursor;
      cursor=(key.value>>(bit-1))&1 ? nodes_[cursor].right : nodes_[cursor].left;
    }
    if (cursor && values_[nodes_[cursor].atom] == value) return root;
    auto at=values_index_.find(value);
    std::uint32_t atom;
    if (at!=values_index_.end()) atom=at->second;
    else {
      Size(values_.size()); atom=static_cast<std::uint32_t>(values_.size());
      values_.push_back(value); values_index_.emplace(value,atom);
    }
    cursor=Intern({0,0,atom});
    for (unsigned bit=0;bit<bits_;++bit) {
      auto n=nodes_[path[bits_-1-bit]];
      if ((key.value>>bit)&1) n.right=cursor; else n.left=cursor;
      cursor=Intern(n);
    }
    return cursor;
  }
 private:
  static constexpr unsigned kBits = std::numeric_limits<std::uint32_t>::digits;
  void Key(SsaValueId key) const {
    if (key.value >= key_limit_) throw CompletionRelationFailure{CompletionRelationError::kInput};
  }
  static void Size(std::size_t size) {
    if (size>=UINT32_MAX) throw CompletionRelationFailure{CompletionRelationError::kResourceLimit};
  }
  void GrowIndex() {
    if (nodes_index_.size() > nodes_index_.max_size() / 2)
      throw CompletionRelationFailure{CompletionRelationError::kResourceLimit};
    nodes_index_.assign(nodes_index_.empty() ? 16 : nodes_index_.size() * 2, 0);
    const auto mask = nodes_index_.size() - 1;
    for (std::uint32_t id = 1; id < nodes_.size(); ++id) {
      auto slot = NodeHash{}(nodes_[id]) & mask;
      while (nodes_index_[slot]) slot = (slot + 1) & mask;
      nodes_index_[slot] = id;
    }
  }
  std::uint32_t Intern(Node node) {
    // Zero is the absent root. No deletions occur within an entry, so
    // probing can stop at the first empty slot even after collisions.
    const auto hash = NodeHash{}(node);
    for (;;) {
      if (nodes_index_.empty()) GrowIndex();
      const auto mask = nodes_index_.size() - 1;
      auto slot = hash & mask;
      while (const auto id = nodes_index_[slot]) {
        if (nodes_[id] == node) return id;
        slot = (slot + 1) & mask;
      }
      Size(nodes_.size());
      if (nodes_.size() > nodes_index_.size() - nodes_index_.size() / 4) {
        GrowIndex();
        continue;
      }
      const auto id = static_cast<std::uint32_t>(nodes_.size());
      nodes_.push_back(node);
      nodes_index_[slot] = id;
      return id;
    }
  }
  unsigned bits_;
  std::uint64_t key_limit_;
  std::pmr::vector<Node> nodes_;
  std::pmr::vector<Value> values_;
  std::pmr::vector<std::uint32_t> nodes_index_;
  std::pmr::map<Value,std::uint32_t,CompletionLess<Value>> values_index_;
};
using CompletionValues = BasicCompletionValues<>;
}  // namespace abcd::analysis::detail
#endif
