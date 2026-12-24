// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>

namespace abcd::graph {
// The owner advances its cursor, skipping absent or already closed targets.
// A child has just been entered. For an active target pass its discovery
// number, never its low link. Slot IDs need only be stable until closure.
template <class Id>
struct ComponentStep {
  enum Kind { kChild, kActive, kEnd, kReject };
  Kind kind;
  Id value{};
};

// Iterative Tarjan traversal of one already entered root. Owners retain
// their dense or sparse stacks and can discover edges lazily. finish sets
// the parent slot for non-roots and retires members only on closure.
// On rejection leave the remaining frames intact for owner diagnostics.
template <class Id, class Next, class Number, class Low, class Finish>
[[nodiscard]] bool VisitComponentTree(Id root, Next next, Number number,
                                      Low low, Finish finish) {
  using Step = ComponentStep<Id>;
  Id current = root;
  for (;;) {
    const auto step = next(current);
    switch (step.kind) {
      case Step::kChild:
        current = step.value;
        break;
      case Step::kActive:
        low(current) = std::min(low(current), step.value);
        break;
      case Step::kReject:
        return false;
      case Step::kEnd: {
        // Neither a frame reference nor its low link survives retirement.
        const Id link = low(current);
        const bool closes = link == number(current);
        Id parent{};
        if (!finish(current, closes, parent)) return false;
        if (current == root) return true;
        // A closed child cannot lower the parent's link.
        if (!closes) low(parent) = std::min(low(parent), link);
        current = parent;
        break;
      }
    }
  }
}
}  // namespace abcd::graph
