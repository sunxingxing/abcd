// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdio>
#include <vector>

#include "abcd/graph/predicate_graph.h"

namespace {
using namespace abcd::graph;
struct Site {
  std::size_t test_end = 0;
  Junction junction = Junction::kLeaf;
  std::ptrdiff_t grouping = 0;
  bool negated = false;
  Junction after = Junction::kLeaf;
};
constexpr unsigned width = 7;
using Targets = std::array<unsigned, width>;
using Plan = std::array<Site, width>;

// Independent interpreter for the parenthesized output. Track which
// leaves were actually read as well as the jump taken. Mixed operators
// require explicit grouping so no precedence assumption is needed.
struct Frame {
  bool enabled = true;
  bool value = false;
  Junction op = Junction::kLeaf;
  bool NeedsOperand() const {
    return enabled &&
           (op == Junction::kLeaf || value == (op == Junction::kAnd));
  }
};
bool Compare(const Targets& targets, const Plan& plan, unsigned begin,
             unsigned end, bool invert, unsigned input) {
  std::array<Frame, width> stack{};
  unsigned depth = 0, reads = 0;
  for (auto i = begin; i <= end; ++i) {
    const auto& term = plan[i];
    for (auto opens = term.grouping; opens > 0; --opens) {
      if (depth + 1 >= width) return false;
      stack[depth + 1] = {stack[depth].NeedsOperand()};
      ++depth;
    }
    if (stack[depth].NeedsOperand()) {
      reads |= 1u << i;
      stack[depth].value = bool(input & (1u << i)) != term.negated;
    }
    for (auto closes = term.grouping; closes < 0; ++closes) {
      if (!depth) return false;
      const auto nested = stack[depth--];
      if (nested.enabled) stack[depth].value = nested.value;
    }
    auto& op = stack[depth].op;
    if ((i == end) != (term.after == Junction::kLeaf)) return false;
    if (i != end && op != Junction::kLeaf && op != term.after) return false;
    op = term.after;
  }
  auto pc = begin;
  unsigned expected = 0;
  while (pc <= end) {
    expected |= 1u << pc;
    pc = (input & (1u << pc)) ? targets[pc] : pc + 1;
  }
  return !depth && expected == reads &&
         pc == (stack[0].value != invert ? targets[end] : end + 1);
}

bool Check(unsigned code, unsigned entry) {
  Targets targets{};
  for (unsigned i = 0; i < width; ++i) {
    targets[i] = i + 2 + code % (width - i);
    code /= width - i;
  }
  Plan plan{};
  const auto row = [&](auto i) -> Site& { return plan[i]; };
  ReduceOrderedPredicates(
      width, [&](auto i) -> std::optional<std::size_t> { return targets[i]; },
      [&](auto first, auto split) {
        if (split == entry) return false;
        for (unsigned i = 0; i < first; ++i)
          if (targets[i] == split) return false;
        return true;
      },
      row, row);
  for (unsigned first = 0; first < width;) {
    const unsigned last = plan[first].test_end;
    if (last < first || last >= width || (first < entry && entry <= last))
      return false;
    for (unsigned i = 0; i < first; ++i)
      if (targets[i] > first && targets[i] <= last) return false;
    for (bool invert : {false, true}) {
      auto oriented = plan;
      OrientPredicate(first, last, invert,
                      [&](auto i) -> Site& { return oriented[i]; });
      std::vector<PredicateFrame> stack;
      auto valid = [&] {
        return VerifyOrderedPredicate(
            first, last, [&](auto i) -> const Site& { return oriented[i]; },
            [&](std::size_t i) {
              return PredicateGraph<std::size_t>::Outcomes{targets[i], i + 1};
            },
            stack);
      };
      if (!valid()) return false;
      if (first != last) {
        oriented[first].negated ^= true;
        if (valid()) return false;
        oriented[first].negated ^= true;
        ++oriented[first].grouping;
        if (valid()) return false;
        --oriented[first].grouping;
      }
      for (unsigned bits = 0; bits < (1u << (last - first + 1)); ++bits)
        if (!Compare(targets, oriented, first, last, invert, bits << first))
          return false;
    }
    first = last + 1;
  }
  return true;
}

bool LongChain() {
  constexpr std::size_t length = 100000;
  std::vector<Site> plan(length);
  auto row = [&](auto i) -> Site& { return plan[i]; };
  ReduceOrderedPredicates(
      length,
      [](auto i) -> std::optional<std::size_t> { return length + (i & 1); },
      [](auto, auto) { return true; }, row, row);
  OrientPredicate(0, length - 1, false, row);
  std::vector<PredicateFrame> stack;
  if (!VerifyOrderedPredicate(
          0, length - 1, row,
          [](std::size_t i) {
            return PredicateGraph<std::size_t>::Outcomes{length + (i & 1),
                                                         i + 1};
          },
          stack))
    return false;
  return plan.front().test_end == length - 1 && !plan.back().negated &&
         plan.back().grouping == -static_cast<std::ptrdiff_t>(length - 2);
}
}  // namespace

int main() {
  using Graph = PredicateGraph<unsigned>;
  for (bool taken : {false, true}) {
    for (unsigned shared : {1u, 2u}) {
      const auto r = Graph::Reduce(shared, taken, {1, 2});
      if (!r || r->evaluate_on_taken != taken || r->fallback != 3 - shared ||
          r->shared_on_taken != (shared == 1) ||
          !r->Extends(3 - shared, shared == 2) || r->Extends(shared, taken) ||
          r->Extends(3 - shared, shared == 1))
        return 1;
    }
    if (Graph::Reduce(1, taken, {1, 1}) || Graph::Reduce(3, taken, {1, 2}))
      return 2;
  }
  for (unsigned code = 0; code < 5040; ++code)
    for (unsigned entry = 0; entry < width; ++entry)
      if (!Check(code, entry)) {
        std::fprintf(stderr, "predicate mismatch: graph %u entry %u\n", code,
                     entry);
        return 3;
      }
  return LongChain() ? 0 : 4;
}
