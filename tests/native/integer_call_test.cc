// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <source_location>

#include "integer_call.h"

namespace {
using abcd::artifact::HighProductResult;
using abcd::artifact::ScalarInterface;
using abcd::ir::IntegerInterpretation;
using abcd::native::detail::IntegerCallFacts;
using abcd::native::detail::MapIntegerCall;
using abcd::native::detail::ParameterOrigin;
using enum IntegerInterpretation;

void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

constexpr std::array<unsigned, 4> widths{8, 16, 32, 64};

void CheckPublication() {
  abcd::artifact::Source source{};
  for (auto width : widths) {
    const auto bits = static_cast<std::uint8_t>(width);
    source.integer_parameter_uses.push_back({0, bits, true, false});
    source.forwarded_integer_uses.push_back({0, bits, false, true});
  }
  source.high_product_result = HighProductResult{0, 1, false};
  source.forwarded_product_inputs = {1, 1};
  for (unsigned demand = 1; demand <= 64; ++demand) {
    source.computation = {7, demand > 32 ? 3u : 2u, 0, 64};
    source.computation.input_widths[0] = static_cast<std::uint8_t>(demand);
    const auto facts = abcd::native::detail::CollectIntegerCallFacts(source);
    Check(facts.has_value() == (demand >= 8));
    if (!facts) continue;
    for (auto width : widths) {
      Check(facts->uses[0].Has(width, kSigned) == (width <= demand));
      Check(facts->uses[0].Has(width, kUnsigned) == (width <= demand));
    }
    Check(facts->product.has_value() == (demand == 64));
    Check(facts->factors.signed_inputs == (demand == 64) &&
          facts->factors.unsigned_inputs == (demand == 64));
  }
}

void CheckWidths() {
  IntegerCallFacts callee;
  for (auto width : widths) {
    callee.uses[7].Observe(width, kSigned);
    callee.uses[7].Observe(width, kUnsigned);
  }
  callee.product = HighProductResult{7, 7, true};
  for (unsigned demand = 1; demand <= 64; ++demand) {
    ScalarInterface signature{1u << 7, demand > 32 ? 1u << 7 : 0u, 0, 64};
    signature.input_widths[7] = static_cast<std::uint8_t>(demand);
    for (auto retained : widths) {
      unsigned reads = 0;
      const auto mapped = MapIntegerCall(signature, callee, [&](unsigned slot) {
        Check(slot == 7);
        ++reads;
        return ParameterOrigin::Entry(0).LowBits(retained);
      });
      Check(reads == 1);
      for (auto width : widths) {
        const bool full = width <= retained && width <= demand;
        Check(mapped.uses[0].Has(width, kSigned) == full);
        Check(mapped.uses[0].Has(width, kUnsigned) == full);
      }
      for (unsigned slot = 1; slot < mapped.uses.size(); ++slot)
        Check(mapped.uses[slot].Empty());
      Check(mapped.product.has_value() == (demand == 64 && retained == 64));
      if (mapped.product) Check(*mapped.product == HighProductResult{0, 0, true});
    }
  }
}

void CheckAliases() {
  // Slot 0 also receives the return value. Read its old origin before
  // combining the repeated argument, without widening either use.
  ScalarInterface signature{0b1111, 0b1110, 0, 64};
  IntegerCallFacts callee;
  callee.uses[0].Observe(32, kSigned);
  callee.uses[0].Observe(64, kSigned);
  callee.uses[1].Observe(32, kUnsigned);
  callee.uses[1].Observe(64, kUnsigned);
  callee.uses[2].Observe(8, kSigned);
  callee.uses[3].Observe(16, kUnsigned);
  callee.uses[4].Observe(8, kUnsigned);
  callee.product = HighProductResult{0, 1, false};
  const std::array arguments{ParameterOrigin::Entry(7), ParameterOrigin::Entry(7),
                             ParameterOrigin::Zero(), ParameterOrigin{}};
  const auto mapped = MapIntegerCall(signature, callee, [&](unsigned slot) {
    Check(slot < arguments.size());
    return arguments[slot];
  });
  IntegerCallFacts expected;
  expected.uses[7].Observe(32, kSigned);
  expected.uses[7].Observe(32, kUnsigned);
  expected.uses[7].Observe(64, kUnsigned);
  Check(mapped.uses == expected.uses && !mapped.product);

  // Forward through a second boundary. An earlier truncation stays lost.
  const auto again = MapIntegerCall({1u << 7, 1u << 7, 0, 64}, mapped, [](unsigned slot) {
    Check(slot == 7);
    return ParameterOrigin::Entry(2);
  });
  Check(again.uses[2] == expected.uses[7] && again.uses[7].Empty());
  Check(!again.product);
}

void CheckProduct() {
  ScalarInterface signature{5, 5, 0, 64};
  IntegerCallFacts callee;
  // A corrected signed result can have unsigned machine uses, or no
  // published uses at all. Neither determines the result's interpretation.
  callee.product = HighProductResult{0, 2, true};
  auto second = ParameterOrigin::Entry(0);
  auto map = [&] {
    return MapIntegerCall(signature, callee, [&](unsigned slot) {
      Check(slot == 0 || slot == 2);
      return slot == 0 ? ParameterOrigin::Entry(6) : second;
    });
  };
  Check(map().product == HighProductResult{0, 6, true});
  callee.uses[0].Observe(64, kUnsigned);
  callee.uses[2].Observe(64, kUnsigned);
  const auto signed_result = map();
  Check(signed_result.factors.signed_inputs == 65 && !signed_result.factors.unsigned_inputs);
  Check(signed_result.product == HighProductResult{0, 6, true});
  Check(signed_result.uses[0].Has(64, kUnsigned) && !signed_result.uses[0].Has(64, kSigned));
  callee.product->is_signed = false;
  second = ParameterOrigin::Entry(6);
  Check(map().product == HighProductResult{6, 6, false});
  for (auto missing : {ParameterOrigin{}, ParameterOrigin::Zero(),
                       ParameterOrigin::Entry(0).LowBits(32)}) {
    second = missing;
    const auto partial = map();
    Check(!partial.product && partial.uses[6].Has(64, kUnsigned));
    Check(partial.factors.unsigned_inputs == 64 && !partial.factors.signed_inputs);
    Check(partial.uses[0].Empty());
  }
  second = ParameterOrigin::Entry(0);
  signature.result_bits = 32;
  Check(!map().product && map().uses == signed_result.uses);
  signature = {1, 1, 0, 64};
  Check(!map().product && map().uses[0].Empty());
  signature = {5, 5, 0, 64};
  callee.product = HighProductResult{0, 255, false};
  Check(!map().product && map().uses == signed_result.uses);
  Check(!map().factors.Slots());
  callee = {};
  callee.factors = {1, 4};
  second = ParameterOrigin::Entry(6);
  const auto both = map();
  Check(both.factors.signed_inputs == 64 && both.factors.unsigned_inputs == 64 && !both.product);
  second = second.LowBits(32);
  Check(map().factors.signed_inputs == 64 && !map().factors.unsigned_inputs);
}
}  // namespace

int main() {
  CheckPublication();
  CheckWidths();
  CheckAliases();
  CheckProduct();
}
