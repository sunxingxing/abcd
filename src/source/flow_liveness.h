// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_LIVENESS_H_
#define ABCD_SOURCE_FLOW_LIVENESS_H_
#include "recovery_flow.h"
#include <algorithm>
#include <bit>
#include <functional>
#include <iterator>
namespace abcd::source {
class FlowDefinitionIndex;
class TreeCheckBudget;
struct LiveBinding {
  FlowPoint point;
  SymbolId binding;
  auto operator<=>(const LiveBinding&) const = default;
  // The same lexicographic order without nested comparison-category objects
  // in the shared sparse indexes; never use subtraction on strong-ID values.
  [[nodiscard]] bool operator<(const LiveBinding& other) const {
    return point.value<other.point.value||
        (point.value==other.point.value&&binding.value<other.binding.value);
  }
};
struct LiveBindingRow {
  FlowPoint point;
  std::uint32_t first;
};

// Every representation has the same point-major order. Large populated
// tables can store a point once per row, with direct access to binding IDs.
class LiveBindingView {
 public:
  static constexpr std::size_t kFactsPerSample = 64;

  LiveBindingView(std::span<const LiveBinding> facts) : wide_(facts) {}
  LiveBindingView(std::span<const std::uint32_t> facts, unsigned shift, std::uint32_t mask)
      : packed_(facts), shift_(shift), mask_(mask) {}
  LiveBindingView(std::span<const std::uint16_t> bindings, std::span<const LiveBindingRow> rows,
                  std::span<const std::uint32_t> samples)
      : bindings_(bindings), rows_(rows), samples_(samples) {}
  std::size_t size() const { return wide_.size() + packed_.size() + bindings_.size(); }
  bool empty() const { return size() == 0; }
  LiveBinding operator[](std::size_t index) const {
    if (!bindings_.empty()) {
      const auto sample = index / kFactsPerSample;
      std::size_t first = samples_[sample];
      std::size_t last = sample + 1 < samples_.size() ? samples_[sample + 1] : rows_.size() - 1;
      while (first < last) {
        const auto middle = first + (last - first + 1) / 2;
        if (rows_[middle].first <= index) first = middle;
        else last = middle - 1;
      }
      return {rows_[first].point, {bindings_[index]}};
    }
    if (packed_.empty()) return wide_[index];
    const auto fact = packed_[index];
    return {{static_cast<std::uint32_t>(std::uint64_t{fact} >> shift_)}, {fact & mask_}};
  }
  template <class Less>
  std::optional<std::size_t> Find(LiveBinding fact, Less less) const {
    if (!rows_.empty()) {
      const auto row = std::lower_bound(rows_.begin(), rows_.end(), fact.point,
          [&](LiveBindingRow entry, FlowPoint point) { return less({entry.point, {}}, {point, {}}); });
      if (row == rows_.end() || row->point != fact.point) return {};
      const auto next = row + 1;
      const auto end = next == rows_.end() ? bindings_.end() : bindings_.begin() + next->first;
      const auto member = std::lower_bound(bindings_.begin() + row->first, end, fact.binding,
          [&](std::uint16_t binding, SymbolId key) { return less({fact.point, {binding}}, {fact.point, key}); });
      if (member == end || *member != fact.binding.value) return {};
      return static_cast<std::size_t>(member - bindings_.begin());
    }
    std::size_t first = 0, last = size();
    while (first < last) {
      const auto middle = first + (last - first) / 2;
      if (less((*this)[middle], fact)) first = middle + 1;
      else last = middle;
    }
    if (first == size() || (*this)[first] != fact) return {};
    return first;
  }
 private:
  std::span<const LiveBinding> wide_;
  std::span<const std::uint32_t> packed_;
  std::span<const std::uint16_t> bindings_;
  std::span<const LiveBindingRow> rows_;
  std::span<const std::uint32_t> samples_;
  unsigned shift_ = 0;
  std::uint32_t mask_ = 0;
};

class LiveBindingFacts {
 public:
  struct Iterator {
    using value_type = LiveBinding;
    using difference_type = std::ptrdiff_t;
    using reference = LiveBinding;
    using pointer = void;
    using iterator_category = std::forward_iterator_tag;
    const LiveBindingFacts* owner = nullptr;
    std::size_t index = 0;
    std::size_t row = 0;
    LiveBinding operator*() const {
      if (const auto* rows = std::get_if<Rows>(&owner->facts_))
        return {rows->rows[row].point, {rows->bindings[index]}};
      return (*owner)[index];
    }
    Iterator& operator++() {
      ++index;
      if (const auto* rows = std::get_if<Rows>(&owner->facts_);
          rows && row + 1 < rows->rows.size() && rows->rows[row + 1].first == index) ++row;
      return *this;
    }
    Iterator operator++(int) { auto previous = *this; ++*this; return previous; }
    bool operator==(const Iterator& other) const { return owner == other.owner && index == other.index; }
  };
  Iterator begin() const { return {this, 0}; }
  Iterator end() const { return {this, size()}; }
  LiveBindingView View() const {
    if (const auto* rows = std::get_if<Rows>(&facts_)) return {rows->bindings, rows->rows, rows->samples};
    if (const auto* packed = std::get_if<Packed>(&facts_)) return {packed->words, packed->shift, packed->mask};
    return {std::get<std::vector<LiveBinding>>(facts_)};
  }
  std::size_t size() const { return View().size(); }
  bool empty() const { return View().empty(); }
  LiveBinding operator[](std::size_t i) const { return View()[i]; }
  template <class Less = std::less<LiveBinding>>
  bool Contains(LiveBinding fact, Less less = {}) const {
    return View().Find(fact, less).has_value();
  }
  // A fresh result chooses its layout once before its already sorted facts
  // are written. The unpacked layout also supports open binding domains.
  void Prepare(std::size_t count, std::size_t points, std::optional<std::size_t> bindings,
               TreeCheckBudget&);
  void push_back(LiveBinding fact) {
    if (auto* rows = std::get_if<Rows>(&facts_)) {
      const auto first = static_cast<std::uint32_t>(rows->bindings.size());
      if (rows->rows.empty() || rows->rows.back().point != fact.point)
        rows->rows.push_back({fact.point, first});
      if (first % LiveBindingView::kFactsPerSample == 0)
        rows->samples.push_back(static_cast<std::uint32_t>(rows->rows.size() - 1));
      rows->bindings.push_back(static_cast<std::uint16_t>(fact.binding.value));
    } else if (auto* packed = std::get_if<Packed>(&facts_)) {
      const auto encoded = (std::uint64_t{fact.point.value} << packed->shift) | fact.binding.value;
      packed->words.push_back(static_cast<std::uint32_t>(encoded));
    } else std::get<std::vector<LiveBinding>>(facts_).push_back(fact);
  }
  void clear() { std::visit([](auto& facts) { facts.clear(); }, facts_); }
  std::size_t StorageBytes() const {
    if (const auto* rows = std::get_if<Rows>(&facts_))
      return rows->bindings.capacity() * sizeof(std::uint16_t) +
          rows->rows.capacity() * sizeof(LiveBindingRow) + rows->samples.capacity() * sizeof(std::uint32_t);
    if (const auto* packed = std::get_if<Packed>(&facts_))
      return packed->words.capacity() * sizeof(std::uint32_t);
    return std::get<std::vector<LiveBinding>>(facts_).capacity() * sizeof(LiveBinding);
  }
 private:
  struct Packed {
    std::vector<std::uint32_t> words;
    unsigned shift;
    std::uint32_t mask;
    void clear() { words.clear(); }
  };
  struct Rows {
    std::vector<std::uint16_t> bindings;
    std::vector<LiveBindingRow> rows;
    std::vector<std::uint32_t> samples;
    void clear() { bindings.clear(); rows.clear(); samples.clear(); }
  };
  std::variant<std::vector<LiveBinding>, Packed, Rows> facts_;
};

struct FlowLiveness {
  // Sorted incoming facts for retained reads and normal-copy value queries.
  // Both refer to state before a definition at the same point; a proof query
  // is not an observable read and never seeds FlowDemand.
  LiveBindingFacts live_in;
  // A demanded incoming state crosses a definite exit or unknown lifetime.
  // Unknown transfer still retains definitions; absence never proves a value.
  LiveBindingFacts unavailable;
  std::vector<std::uint8_t> live_definitions;
  // Invocation reachability includes every completion edge. Liveness remains
  // conservative for retained syntax; contextual values consume this separately.
  std::vector<std::uint8_t> reachable;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return live_in.StorageBytes() + unavailable.StorageBytes() +
        live_definitions.capacity() + reachable.capacity();
  }
};
// Demand uses a different result type: its selected roots must not be mistaken
// for all-read liveness by storage interference or reaching-definition clients.
struct FlowDemand {
  std::vector<std::uint8_t> definitions, retained;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  const RecoveryFlow* owner = nullptr;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return definitions.capacity() + retained.capacity();
  }
};
[[nodiscard]] std::variant<FlowDemand,TreeStructureError> AnalyzeFlowDemand(
    const RecoveryFlow&,analysis::SemanticBudget = {});
// One shared sparse worklist; no per-binding graph reconstruction. A live
// definition is not permission to move storage, and a dead definition is not
// permission to remove its RHS effects or its lexical initialization.
// Extra incoming-value queries are proof roots, never observable demand.
[[nodiscard]] std::variant<FlowLiveness,TreeStructureError> AnalyzeFlowLiveness(
    const RecoveryFlow&,analysis::SemanticBudget = {}, std::span<const LiveBinding> queries = {});
// Explicit batch mode; the index belongs to this exact unchanged flow.
[[nodiscard]] std::variant<FlowLiveness,TreeStructureError> AnalyzeFlowLiveness(
    const RecoveryFlow&, const FlowDefinitionIndex&, analysis::SemanticBudget = {},
    std::span<const LiveBinding> queries = {});
}
#endif
