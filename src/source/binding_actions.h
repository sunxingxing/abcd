// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_BINDING_ACTIONS_H_
#define ABCD_SOURCE_BINDING_ACTIONS_H_
#include "../phase_arena.h"
#include "recovery_flow.h"
#include <algorithm>
#include <optional>
#include <span>
namespace abcd::source {
// Only point/binding pairs survive effect refinement. Edges, callbacks and
// reachability are deliberately absent. The owning projection fixes the IDs.
class BindingActions {
 public:
  // Until a point has distinct bindings, each slot holds its sole ID.
  // In the multi-binding layout slots become offsets into packed IDs.
  struct Storage {
    std::vector<std::uint32_t> slots, packed;
  };
  void Retire(Storage& spare) && {
    if (slots.capacity() > spare.slots.capacity()) spare.slots.swap(slots);
    if (packed.capacity() > spare.packed.capacity()) spare.packed.swap(packed);
    spare.slots.clear();
    spare.packed.clear();
  }
  // Only the current write census may omit a covered prefix. Keep its
  // tail tied to the same graph, never to a caller-selected reference span.
  class WriteTail {
    friend class BindingActions;
    friend class FlowWrites;
    WriteTail(const RecoveryFlow& owner, std::size_t begin) : flow(owner), first(begin) {}
    const RecoveryFlow& flow;
    std::size_t first;
  };
  explicit BindingActions(const RecoveryFlow& flow, Storage* spare = nullptr)
      : BindingActions(WriteTail{flow, 0}, spare, [](const FlowDefinition&) {}, nullptr) {}
  template<class Definition>
  BindingActions(WriteTail tail, Storage* spare, Definition visit, std::pmr::memory_resource* scratch) {
    const auto& flow = tail.flow;
    if (spare) {
      slots.swap(spare->slots);
      packed.swap(spare->packed);
      slots.clear();
      packed.clear();
    }
    using Error = TreeStructureError;
    struct Extra {
      std::uint32_t point, binding;
      auto operator<=>(const Extra&) const = default;
    };
    // Definitions commonly arrive in emission order. Use the last site
    // as a capacity hint only. Validate every point on insertion.
    if (!flow.definitions.empty()) {
      const auto last = flow.definitions.back().point.value;
      RequireTree(last < flow.events.size(), Error::kOwnership);
      slots.reserve(static_cast<std::size_t>(last) + 1);
    }
    std::optional<PhaseArena> memory;
    std::optional<std::pmr::vector<Extra>> extra;
    const auto add = [&](FlowPoint point, SymbolId binding) {
      RequireTree(point.value < flow.events.size(), Error::kOwnership);
      if (point.value >= slots.size()) slots.resize(static_cast<std::size_t>(point.value) + 1, kEmpty);
      auto& first = slots[point.value];
      // Preserve even a malformed sentinel ID for the consuming validator.
      if (binding.value != kEmpty) {
        if (first == binding.value) return;
        if (first == kEmpty) {
          RequireTree(size_ < UINT32_MAX, Error::kResourceLimit);
          first = binding.value;
          ++size_;
          return;
        }
      }
      if (!extra) extra.emplace(scratch ? scratch : &memory.emplace());
      extra->push_back({point.value, binding.value});
    };
    for (const auto& definition : flow.definitions) {
      visit(definition);
      add(definition.point, definition.binding);
    }
    for (const auto& reference : std::span<const FlowReference>{flow.references}.subspan(tail.first))
      if (reference.kind == FlowReferenceKind::kWrite) add(reference.point, reference.binding);
    for (std::size_t i = 0; i < flow.bindings.size(); ++i) {
      const auto& binding = flow.bindings[i];
      if (binding.allocation) add(*binding.allocation, SymbolId{static_cast<std::uint32_t>(i)});
      if (binding.exposure == FlowBindingExposure::kObservable &&
          binding.kind != BindingKind::kCompilerTemporary) observable = true;
    }
    if (!extra) return;
    // Sort only collisions. Merge the first ID into each sorted row as
    // the direct table is converted to CSR, without a second graph walk.
    if (!std::is_sorted(extra->begin(), extra->end())) std::sort(extra->begin(), extra->end());
    auto next = extra->begin();
    const auto end = std::unique(next, extra->end());
    const auto additional = static_cast<std::size_t>(end - next);
    RequireTree(additional <= UINT32_MAX - size_, Error::kResourceLimit);
    size_ += additional;
    packed.reserve(size_);
    for (std::size_t i = 0; i < slots.size(); ++i) {
      const auto first = slots[i];
      slots[i] = static_cast<std::uint32_t>(packed.size());
      while (next != end && next->point == i && next->binding < first)
        packed.push_back((next++)->binding);
      if (first != kEmpty) packed.push_back(first);
      while (next != end && next->point == i) packed.push_back((next++)->binding);
    }
  }
  std::span<const std::uint32_t> ActionsAt(FlowPoint point) const {
    const auto i = static_cast<std::size_t>(point.value);
    if (i >= slots.size()) return {};
    if (packed.empty()) {
      if (slots[i] == kEmpty) return {};
      return {slots.data() + i, 1};
    }
    // The last end is implicit so conversion never grows the slot array.
    const auto end = i + 1 < slots.size() ? slots[i + 1] : packed.size();
    return std::span<const std::uint32_t>{packed}.subspan(slots[i], end - slots[i]);
  }
  std::size_t Size() const { return size_; }
  bool HasObservableBinding() const { return observable; }
 private:
  bool observable=false;
  static constexpr std::uint32_t kEmpty = UINT32_MAX;
  std::vector<std::uint32_t> slots, packed;
  std::size_t size_ = 0;
};
// Short flows propagate directly and never need a retained action table.
inline constexpr std::size_t kDirectBindingFlowSize = 128;
}
#endif
