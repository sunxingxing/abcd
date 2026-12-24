// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_PROPAGATION_H_
#define ABCD_ANALYSIS_VALUE_PROPAGATION_H_

#include <algorithm>
#include <memory_resource>
#include <span>
#include "abcd/analysis/register_value_flow.h"
#include "abcd/graph/value_flow.h"
#include "register_value_rule.h"

namespace abcd::analysis::detail {
struct ValueNodeId {
  std::uint32_t value = 0;
};
struct ValueDependency {
  ValueNodeId source;
  ValueNodeId target;
  bool exclude_hole = false;
};
struct ValueNode {
  ValueRuleKind kind = detail::ValueRuleKind::kFixed;
  std::array<SsaValueId, kScalarInputs> inputs{};
  std::uint8_t input_count = 0;
  ValueKinds normal_result = ValueKinds::Language();
  ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime;
};

// Shared finite-height solver. Callers validate node/edge indices and build
// typed transfer rules; this routine never reinterprets bytecode or source.
inline void PropagateValues(std::span<const ValueNode> nodes,
                     std::span<const ValueDependency> edges,
                     std::span<ValueKinds> facts, std::span<std::uint8_t> marked,
                     std::pmr::memory_resource& memory, ValueFlowWork& work) {
  using Kind = ValueRuleKind;
  work.dependencies = edges.size();
  if (edges.empty()) {
    // Seeds are already final. In particular, an argument snapshot can
    // have many independent entry values and no propagation graph.
    for (const auto fact : facts) work.changes += !fact.IsEmpty();
    return;
  }
  const auto count = nodes.size();
  // Prefix sums initially name row ends. Fill backwards to recover row
  // starts in the same storage, preserving each source's edge order.
  std::pmr::vector<std::size_t> begin(count + 1, 0, &memory);
  for (const auto edge : edges) ++begin[edge.source.value];
  for (std::size_t i = 1; i <= count; ++i) begin[i] += begin[i - 1];
  struct Target { ValueNodeId value; bool exclude_hole; };
  std::pmr::vector<Target> targets(edges.size(), {}, &memory);
  for (auto it = edges.rbegin(); it != edges.rend(); ++it)
    targets[--begin[it->source.value]] = {it->target, it->exclude_hole};
  std::pmr::vector<ValueNodeId> pending{&memory};
  pending.reserve(std::min(count, edges.size()));
  auto seed = [&](const auto& schedule, const auto&) {
    for (std::size_t i = 0; i < count; ++i) {
      const bool seeded = !facts[i].IsEmpty();
      work.changes += seeded;
      marked[i] = 0;
      if (seeded && begin[i] != begin[i + 1])
        schedule(ValueNodeId{static_cast<std::uint32_t>(i)});
    }
  };
  auto merge = [&](ValueNodeId id, ValueKinds propagated) {
    const auto target = id.value;
    const auto joined = facts[target].Join(propagated);
    if (joined == facts[target]) return false;
    facts[target] = joined;
    ++work.changes;
    return begin[target] != begin[std::size_t(target) + 1];
  };
  // Incremental join propagation is essential: rescanning all inputs of a
  // high-fan-in Phi after each changed source would be quadratic. A fact
  // gains a bounded set of VM atoms and weakens along the fixed-height scalar
  // lattice. Boolean/null and String normal results are conditional, never
  // seeds for an unproved input cycle. Integrality/tag exclusion each weaken
  // once independently; no per-variable CFG scan or interval iteration.
  // Operation nodes have at most two fixed inputs.
  auto expand = [&](ValueNodeId id, const auto& offer) {
    ++work.queue_visits;
    const auto source = id.value;
    const auto incoming = facts[source];
    for (std::size_t edge = begin[source];
         edge < begin[std::size_t(source) + 1]; ++edge) {
      ++work.edge_visits;
      const auto target = targets[edge].value.value;
      const auto edge_incoming = targets[edge].exclude_hole ? incoming.WithoutHole() : incoming;
      ValueKinds propagated = nodes[target].kind == Kind::kArrayCursor
          ? edge_incoming.Join(ValueKinds::Number()) : edge_incoming;
      if (nodes[target].kind == Kind::kLanguageOperation ||
          nodes[target].kind == Kind::kEquality ||
          nodes[target].kind == Kind::kAdd ||
          nodes[target].kind == Kind::kSubtract ||
          nodes[target].kind == Kind::kNumericUpdate || nodes[target].kind == Kind::kBitNot ||
          nodes[target].kind == Kind::kBitwise || nodes[target].kind == Kind::kUnsignedShift ||
          nodes[target].kind == Kind::kNegate || nodes[target].kind == Kind::kLegacyNegate ||
          nodes[target].kind == Kind::kToNumeric || nodes[target].kind == Kind::kToNumber ||
          nodes[target].kind == Kind::kToPropertyKey ||
          nodes[target].kind == Kind::kNonNaNMultiply ||
          nodes[target].kind == Kind::kNonNaNDivide || nodes[target].kind == Kind::kIntegralExponent) {
        bool ready = true, language = true, equality_inputs = true;
        for (std::size_t i = 0; i < nodes[target].input_count; ++i) {
          const auto input = facts[nodes[target].inputs[i].value];
          ready &= !input.IsEmpty();
          language &= input.IsLanguage();
          equality_inputs &= !input.Contains(VmValueKind::kEnvironment) &&
                             !input.Contains(VmValueKind::kOtherInternal) &&
                             !input.Contains(VmValueKind::kPropertyEnumerator) && !input.Contains(VmValueKind::kPatternRecord);
        }
        if (!ready) {
          propagated = {};
        } else if (nodes[target].kind == Kind::kEquality && equality_inputs) {
          propagated = nodes[target].normal_result;
        } else if (!language) {
          propagated = ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kAdd || nodes[target].kind == Kind::kSubtract) {
          propagated = nodes[target].input_count == kScalarInputs
              ? (nodes[target].kind == Kind::kAdd ? AddValues : SubtractNumbers)(
                    facts[nodes[target].inputs[0].value], facts[nodes[target].inputs[1].value])
              : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kNegate || nodes[target].kind == Kind::kLegacyNegate) {
          propagated = nodes[target].input_count == 1 ?
              (nodes[target].kind == Kind::kNegate ? NegatedNumber : LegacyNegatedNumber)(
                  facts[nodes[target].inputs[0].value]) : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kToNumber) {
          propagated = nodes[target].input_count == 1 ? ConvertedNumber(facts[nodes[target].inputs[0].value]) : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kToNumeric) {
          propagated = nodes[target].input_count == 1 ? ConvertedNumericValue(facts[nodes[target].inputs[0].value]) : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kToPropertyKey) {
          // Definitions use the same input-conditioned rule in normal and
          // exception SSA. Never grant a language result to a private marker.
          if (nodes[target].input_count != 1) {
            propagated = ValueKinds::Unknown();
          } else {
            const auto input = facts[nodes[target].inputs[0].value];
            propagated = input.IsNumber() || input.IsString() ? input :
                input.IsZeroOrOnePrimitive() ? ValueKinds::String() : ValueKinds::Defined();
          }
        } else if (nodes[target].kind == Kind::kBitNot) {
          propagated = nodes[target].input_count == 1
              ? BitNotValue(facts[nodes[target].inputs[0].value]) : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kNumericUpdate) {
          propagated = nodes[target].input_count == 1
              ? UpdatedNumber(facts[nodes[target].inputs[0].value]) : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kNonNaNMultiply) {
          propagated = nodes[target].input_count == kScalarInputs
              ? MultiplyNumbers(facts[nodes[target].inputs[0].value],
                                facts[nodes[target].inputs[1].value])
              : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kBitwise || nodes[target].kind == Kind::kUnsignedShift) {
          propagated = nodes[target].input_count == kScalarInputs
              ? (nodes[target].kind == Kind::kBitwise ? BitwiseValues : UnsignedShiftValues)(
                  facts[nodes[target].inputs[0].value], facts[nodes[target].inputs[1].value])
              : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kIntegralExponent) {
          propagated = nodes[target].input_count == kScalarInputs
              ? ExponentNumbers(facts[nodes[target].inputs[0].value], facts[nodes[target].inputs[1].value])
              : ValueKinds::Unknown();
        } else if (nodes[target].kind == Kind::kNonNaNDivide) {
          propagated = nodes[target].input_count == kScalarInputs
              ? DivideNumbers(facts[nodes[target].inputs[0].value],
                              facts[nodes[target].inputs[1].value])
              : ValueKinds::Unknown();
        } else {
          propagated = nodes[target].normal_result;
        }
      }
      if (LanguageBinaryArithmetic(nodes[target].arithmetic) &&
          nodes[target].input_count == kScalarInputs) {
        const auto left = facts[nodes[target].inputs[0].value];
        const auto right = facts[nodes[target].inputs[1].value];
        // Bottom inputs must wait; a source-language premise cannot seed an
        // unproved cycle or upgrade internal markers to language values.
        if (!left.IsEmpty() && !right.IsEmpty())
          propagated = SourceBinaryValue(nodes[target].kind, left, right, propagated);
      }
      if (nodes[target].arithmetic == ArithmeticSemantics::kSourceNumeric &&
          nodes[target].input_count == 1 &&
          (nodes[target].kind == Kind::kNegate || nodes[target].kind == Kind::kLegacyNegate ||
           nodes[target].kind == Kind::kNumericUpdate)) {
        const auto input = facts[nodes[target].inputs[0].value];
        if (!input.IsEmpty()) propagated = SourceUnaryValue(input, propagated);
      }
      offer(targets[edge].value, propagated);
    }
  };
  graph::PropagateValues<graph::PropagationOrder::kFirstInFirstOut>(
      pending, merge, seed, expand,
      [&](ValueNodeId id) -> auto& { return marked[id.value]; });
}
}  // namespace abcd::analysis::detail
#endif
