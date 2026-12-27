// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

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
  using Slots = std::map<Key, Value>;

 public:
  void Forget() { slots_.reset(); }

  Value Load(const FrameAccess& access) const {
    if (!slots_) return {};
    const auto found = slots_->find({access.range.begin, access.range.end});
    return found == slots_->end() ? Value{} : found->second;
  }

  void Store(const FrameAccess& access, Value value) {
    if (Load(access) == value) return;
    const Key key{access.range.begin, access.range.end};
    if (value.Known()) {
      Edit().insert_or_assign(key, value);
    } else if (!slots_ || slots_->size() == 1) {
      Forget();
    } else {
      Edit().erase(key);
    }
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
    auto next = other.slots_->begin();
    for (auto here = slots_->begin(); here != slots_->end();) {
      while (next != other.slots_->end() && next->first < here->first) ++next;
      auto origin = here->second;
      if (next == other.slots_->end() || next->first != here->first) origin = {};
      else join(origin, next->second);
      if (origin == here->second) {
        ++here;
        continue;
      }
      if (!changed && slots_.use_count() != 1) {
        const auto key = here->first;
        here = Edit().find(key);
      }
      changed = true;
      if (origin.Known()) {
        here->second = origin;
        ++here;
      } else {
        here = slots_->erase(here);
      }
    }
    if (slots_->empty()) Forget();
    return changed;
  }

 private:
  Slots& Edit() {
    if (!slots_) slots_ = std::make_shared<Slots>();
    else if (slots_.use_count() != 1) slots_ = std::make_shared<Slots>(*slots_);
    return *slots_;
  }
  std::shared_ptr<Slots> slots_;
};
using FrameOrigins = FrameValues<ParameterOrigin>;
}  // namespace abcd::native::detail
