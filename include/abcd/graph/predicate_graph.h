// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace abcd::graph {
// One immutable control projection. IDs name evaluation points and physical
// destinations, never text or value equality. Outcome zero is the taken arc.
template <class Id>
struct PredicateGraph {
  struct Outcomes {
    Id taken;
    Id fallthrough;
  };
  struct Reduction {
    Id fallback;
    bool evaluate_on_taken;
    bool shared_on_taken;

    // A nested reduction inherits this exact shared edge only if it
    // continues on the opposite arc, including through evaluation prefixes.
    bool Extends(Id next, bool next_on_taken) const {
      return next == fallback && next_on_taken != shared_on_taken;
    }
  };

  // The caller proves entry ownership and any prefix effects. One branch
  // short-circuits to shared, the other evaluates the child. Preserve the
  // child's two ordered outcomes for subsequent reductions.
  static std::optional<Reduction> Reduce(Id shared, bool evaluate_on_taken,
                                         Outcomes child) {
    if (child.taken == child.fallthrough) return {};
    if (shared == child.taken)
      return Reduction{child.fallthrough, evaluate_on_taken, true};
    if (shared == child.fallthrough)
      return Reduction{child.taken, evaluate_on_taken, false};
    return {};
  }
};

// A contiguous, fallthrough-ordered projection of pure tests. Intermediate
// summaries and output terms live in the owner's existing per-site rows.
// Each merge removes one boundary. Failed attempts stop at that boundary
// until a new left operand arrives, giving O(n) total work, no recursion.
enum class Junction : unsigned char { kLeaf, kAnd, kOr };

template <class Test, class Owned, class Summary, class Term>
void ReduceOrderedPredicates(std::size_t count, Test test, Owned owned,
                             Summary summary, Term term) {
  for (auto first = count; first-- > 0;) {
    auto shared = test(first);
    if (!shared) continue;
    auto& left = summary(first);
    left.test_end = first;
    while (left.test_end + 1 < count) {
      const auto split = left.test_end + 1;
      const auto& right = summary(split);
      if (right.test_end < split || !owned(first, split)) break;
      const auto target = *test(right.test_end);
      const auto reduction = PredicateGraph<std::size_t>::Reduce(
          *shared, false, {target, right.test_end + 1});
      if (!reduction) break;

      // True denotes the last test's taken destination. The result is
      // L || R when L bypasses R on success, otherwise !L && R. Toggle
      // the whole left range using two endpoints, even for nested L.
      const bool invert = !reduction->shared_on_taken;
      const auto op = invert ? Junction::kAnd : Junction::kOr;
      if (invert) {
        term(first).negated ^= true;
        term(split).negated ^= true;
      }
      const auto group = [&](std::size_t begin, std::size_t end) {
        ++term(begin).grouping;
        --term(end).grouping;
      };
      // L joins by OR, or by AND after negation. In both cases only
      // an original conjunction on the left needs a new group.
      if (left.junction == Junction::kAnd) group(first, left.test_end);
      if (right.junction != Junction::kLeaf && right.junction != op)
        group(split, right.test_end);
      left.junction = op;
      left.test_end = right.test_end;
      shared = target;
    }
  }
}

// Normalize negations once, after the structure owner chooses the outcome
// to emit. The last test of each left child determines its connective.
template <class Term>
void OrientPredicate(std::size_t first, std::size_t last, bool negate,
                     Term term) {
  for (auto id = first; id <= last; ++id) {
    auto& row = term(id);
    negate ^= row.negated;
    row.negated = negate;
    if (id != last) row.after = negate ? Junction::kAnd : Junction::kOr;
  }
}
// Replay a grouped expression from its two continuations. Each level
// has a single connective. Mixed operators require explicit parentheses.
// The caller supplies the actual physical edges, independent of the reducer.
struct PredicateFrame {
  std::size_t yes, no;
  Junction op = Junction::kLeaf;
};
template <class Term, class Edges>
bool VerifyOrderedPredicate(std::size_t first, std::size_t last, Term term,
                            Edges edges, std::vector<PredicateFrame>& stack) {
  if (first > last) return false;
  stack.clear();
  const auto exits = edges(last);
  PredicateFrame current{exits.taken, exits.fallthrough};
  if (term(last).negated) std::swap(current.yes, current.no);
  for (auto i = last;; --i) {
    const auto& row = term(i);
    if ((row.after == Junction::kLeaf) != (i == last)) return false;
    if (i != last) {
      if (current.op != Junction::kLeaf && current.op != row.after)
        return false;
      current.op = row.after;
      if (row.after == Junction::kAnd)
        current.yes = i + 1;
      else if (row.after == Junction::kOr)
        current.no = i + 1;
      else
        return false;
    }
    for (auto n = row.grouping; n < 0; ++n) {
      if (stack.size() >= last - first) return false;
      stack.push_back(current);
      current.op = Junction::kLeaf;
    }
    const auto arcs = edges(i);
    if (arcs.taken != (row.negated ? current.no : current.yes) ||
        arcs.fallthrough != (row.negated ? current.yes : current.no))
      return false;
    for (auto n = row.grouping; n > 0; --n) {
      if (stack.empty()) return false;
      current = stack.back();
      stack.pop_back();
    }
    if (i == first) return stack.empty();
  }
}
}  // namespace abcd::graph
