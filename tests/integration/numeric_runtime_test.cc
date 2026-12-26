// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_js_fixture.h"

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace generated_js;

std::uint64_t Bits(const Json& value) {
  const auto& text = value.get_ref<const string&>();
  std::uint64_t bits = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, bits, 16);
  Require(result.ec == std::errc{} && result.ptr == end, "invalid double bits: " + text);
  return bits;
}

// Keep the JS type and all binary64 bits, including the sign of zero.
constexpr auto observe = R"js(
  const {default: functions} = await import('./input.mjs');
  const view = new DataView(new ArrayBuffer(8));
  function number(value) {
    view.setFloat64(0, value);
    return {type:typeof value, bits:view.getBigUint64(0).toString(16)};
  }
)js";

void CheckNumber(const Json& actual, double expected, std::size_t index) {
  Require(!std::isnan(expected) && actual.at("type") == "number" &&
              Bits(actual.at("bits")) == std::bit_cast<std::uint64_t>(expected),
          "unexpected numeric result at " + std::to_string(index) + ": " + actual.dump());
}

void Quotients(const Fixture& fixture) {
  fixture.Emit("--source", "input.mjs");
  const auto source = cli_fixture::Read("input.mjs");
  Require(source.find("INCOMPLETE") == string::npos && source.find('/') != string::npos,
          "missing complete division expression");
  const auto results = fixture.Observe(string(observe) + R"js(
    console.log(JSON.stringify(functions.map((fn, i) => number(functions[i]()))));
  )js");
  constexpr auto infinity = std::numeric_limits<double>::infinity();
  // 1 / -0 is negative infinity. The least subnormal divided by two rounds to +0.
  constexpr std::array expected{64.0 / 2.5, -7.0 / 2, -0.0, -infinity, 0.0, -infinity, 0.0};
  Require(results.size() == expected.size(), "wrong quotient count");
  for (std::size_t i = 0; i < expected.size(); ++i) CheckNumber(results.at(i), expected[i], i);
  std::cout << "Verified " << results.size()
            << " complete generated quotients, including signed zero, infinity and underflow.\n";
}

void Additive(const Fixture& fixture, const string& binary) {
  std::size_t scenarios = 0;
  for (bool floating : {false, true}) {
    cli_fixture::RunTo({floating ? binary : fixture.generator, "--source"}, "input.mjs");
    const auto results = fixture.Observe(string(observe) + R"js(
      console.log(JSON.stringify(functions.map(({seed, step, left, right, subtract, fn}) =>
        ({seed, step, left, right, subtract, result:number(fn())}))));
    )js");
    Require(!results.empty(), "no additive expressions");
    for (const auto& row : results) {
      const bool subtract = row.at("subtract").get<bool>();
      double expected;
      if (floating) {
        const auto a = std::bit_cast<double>(Bits(row.at("left")));
        const auto b = std::bit_cast<double>(Bits(row.at("right")));
        expected = subtract ? a - b : a + b;
      } else {
        expected = row.at("seed").get<double>();
        const auto step = row.at("step").get<double>();
        for (int i = 0; i < 2; ++i) expected = subtract ? expected - step : expected + step;
      }
      CheckNumber(row.at("result"), expected, scenarios++);
    }
  }
  std::cout << "Proved additive expressions: " << scenarios
            << " native integer/float/signed-zero/overflow scenarios passed\n";
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4 || argc == 5,
                       "usage: numeric_runtime_test quotient|additive generator node [value_generator]");
  const std::string_view mode = argv[1];
  cli_fixture::Require((mode == "quotient" && argc == 4) || (mode == "additive" && argc == 5),
                       "invalid numeric mode or generator count");
  const auto binary = argc == 5 ? std::filesystem::absolute(argv[4]).string() : std::string{};
  const generated_js::Fixture fixture(argv[2], argv[3]);
  if (mode == "quotient") Quotients(fixture);
  else Additive(fixture, binary);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
