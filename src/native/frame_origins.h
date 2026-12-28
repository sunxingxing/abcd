// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <map>
#include <memory>
#include <utility>

#include "abcd/native/control_layout.h"
#include "parameter_origin.h"

namespace abcd::native::detail {
// Borrow the disjoint exact footprints proved by PlanFrameSlots. An address
// identifies storage within one SP lifetime, never the value at another site.
// Missing rows are unknown, including after joining a path without a store.
template <class Value>
class FrameValues {
  using Offset = ir::MemoryRange::Offset;
  using Key = std::pair<Offset, Offset>;
  struct Slot {
    Value origin;
    bool caller_owned;
    bool operator==(const Slot&) const = default;
  };
  using Slots = std::map<Key, Slot>;
  struct Storage {
    Slots values;
    // Conservative until the next private call. No scan for owned-only frames.
    bool may_expose = false;
  };

 public:
  void Forget() { slots_.reset(); }

  Value Load(const FrameAccess& access) const {
    if (!slots_) return {};
    const auto found = slots_->values.find({access.range.begin, access.range.end});
    return found == slots_->values.end() ? Value{} : found->second.origin;
  }

  // Entry-relative storage is not necessarily above the current SP.
  // The transfer must forget this witness on every stack adjustment.
  void Store(const FrameAccess& access, Value value, const Operation* store = nullptr) {
    const Key key{access.range.begin, access.range.end};
    const Slot slot{value, store && store->memory.stack &&
                           store->memory.mode == AddressMode::kOffset &&
                           !store->memory.Indexed() && store->AccessDisplacement() >= 0};
    if (slots_) {
      const auto it = slots_->values.find(key);
      if (it == slots_->values.end() ? !value.Known() : it->second == slot) return;
    }
    if (value.Known()) {
      Edit().insert_or_assign(key, slot);
      slots_->may_expose |= !slot.caller_owned;
    } else if (!slots_ || slots_->values.size() == 1) {
      Forget();
    } else {
      Edit().erase(key);
    }
  }

  bool Empty() const { return !slots_; }

  void UntrackedStore(const FramePlan& plan, std::size_t site) {
    if (!Empty() && !std::ranges::binary_search(plan.isolated_stores, site)) Forget();
  }

  void AfterCall(bool private_frame, const FramePlan& plan, std::size_t site) {
    if (!Empty()) AfterCall(private_frame || std::ranges::binary_search(plan.isolated_stores, site));
  }

  // Normal continuation only. Even a bounded callee may still write
  // below its entry SP. Detach shared storage only on a real withdrawal.
  void AfterCall(bool preserves_tracked_slots) {
    if (!slots_) return;
    if (!preserves_tracked_slots) return Forget();
    if (!slots_->may_expose) return;
    auto& slots = Edit();
    std::erase_if(slots, [](const auto& item) { return !item.second.caller_owned; });
    slots_->may_expose = false;
    if (slots.empty()) Forget();
  }

  // Merge in key order, detaching only at the first actual withdrawal.
  // Queue scheduling depends on changed facts, never on pointer identity.
  bool Merge(const FrameValues& other) {
    return Merge(other, [](Value& prior, const Value& next) { prior.Merge(next); });
  }
  template <class Join>
  bool Merge(const FrameValues& other, Join join) {
    if (!slots_ || slots_ == other.slots_) return false;
    if (!other.slots_) {
      Forget();
      return true;
    }
    bool changed = false;
    auto next = other.slots_->values.begin();
    for (auto here = slots_->values.begin(); here != slots_->values.end();) {
      while (next != other.slots_->values.end() && next->first < here->first) ++next;
      auto merged = here->second;
      if (next == other.slots_->values.end() || next->first != here->first) merged = {};
      else {
        join(merged.origin, next->second.origin);
        merged.caller_owned &= next->second.caller_owned;
      }
      if (merged == here->second) {
        ++here;
        continue;
      }
      if (!changed && slots_.use_count() != 1) {
        const auto key = here->first;
        here = Edit().find(key);
      }
      changed = true;
      if (merged.origin.Known()) {
        here->second = merged;
        slots_->may_expose |= !merged.caller_owned;
        ++here;
      } else {
        here = slots_->values.erase(here);
      }
    }
    if (slots_->values.empty()) Forget();
    return changed;
  }

 private:
  Slots& Edit() {
    if (!slots_) slots_ = std::make_shared<Storage>();
    else if (slots_.use_count() != 1) slots_ = std::make_shared<Storage>(*slots_);
    return slots_->values;
  }
  std::shared_ptr<Storage> slots_;
};
using FrameOrigins = FrameValues<ParameterOrigin>;
}  // namespace abcd::native::detail
