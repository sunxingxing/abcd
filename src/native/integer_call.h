// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>

#include "abcd/artifact/frontend.h"
#include "abcd/ir/integer_use.h"
#include "parameter_origin.h"

namespace abcd::native::detail {
struct IntegerCallFacts {
  std::array<ir::IntegerUses, artifact::ScalarInterface::detailed_slots> uses{};
  std::optional<artifact::HighProductResult> product{};
};

inline const artifact::ScalarInterface& IntegerInterface(const artifact::Source& source) {
  if (source.scalar.result_bits) return source.scalar;
  return source.computation.result_bits ? source.computation : source.stateful;
}

// Dense multi-output ABI records may round 17 live bits to a 32-bit
// carrier. Filter on the original demand before that loss of precision.
// Keep a bounded union, even for chains of forwarding functions.
inline std::optional<IntegerCallFacts> CollectIntegerCallFacts(const artifact::Source& source) {
  std::optional<IntegerCallFacts> result;
  const auto& signature = IntegerInterface(source);
  auto covers = [&](unsigned slot, unsigned bits) {
    return slot < signature.detailed_slots && (signature.inputs & (1u << slot)) &&
           signature.DemandWidth(slot) >= bits;
  };
  auto include = [&](const auto& uses) {
    for (const auto& use : uses) {
      if (!covers(use.slot, use.bits)) continue;
      if (!result) result.emplace();
      auto& slot = result->uses[use.slot];
      if (use.signed_use) slot.Observe(use.bits, ir::IntegerInterpretation::kSigned);
      if (use.unsigned_use) slot.Observe(use.bits, ir::IntegerInterpretation::kUnsigned);
    }
  };
  include(source.integer_parameter_uses);
  include(source.forwarded_integer_uses);
  if (const auto& product = source.high_product_result;
      product && signature.result_bits == 64 && covers(product->first, 64) && covers(product->second, 64)) {
    if (!result) result.emplace();
    result->product = product;
  }
  return result;
}

// Read the caller's pre-call values. A result may replace either argument,
// and multiple formals may refer to the same original caller input.
template <class Read>
IntegerCallFacts MapIntegerCall(const artifact::ScalarInterface& signature,
                                const IntegerCallFacts& callee, Read read) {
  IntegerCallFacts mapped;
  const auto& product = callee.product;
  const bool check_product = product && signature.result_bits == 64 &&
                             product->first < mapped.uses.size() &&
                             product->second < mapped.uses.size();
  std::optional<std::uint8_t> first, second;
  for (unsigned slot = 0; slot < callee.uses.size(); ++slot) {
    if (!(signature.inputs & (std::uint32_t{1} << slot))) continue;
    const bool factor = check_product && (slot == product->first || slot == product->second);
    if (!factor && callee.uses[slot].Empty()) continue;
    const ParameterOrigin origin = read(slot);
    if (!origin.Known() || origin.IsZero()) continue;
    // Storage width rounds up. Evidence requires every bit of an
    // interpretation, so round the common demand down instead.
    const unsigned bits = std::bit_floor(std::min(signature.DemandWidth(slot), origin.Bits()));
    const auto input = static_cast<std::uint8_t>(origin.Slot());
    mapped.uses[input].Include(callee.uses[slot].LowBits(bits));
    if (factor && bits == 64) {
      if (slot == product->first) first = input;
      if (slot == product->second) second = input;
    }
  }
  if (first && second)
    mapped.product = artifact::HighProductResult{
        std::min(*first, *second), std::max(*first, *second), product->is_signed};
  return mapped;
}
}  // namespace abcd::native::detail
