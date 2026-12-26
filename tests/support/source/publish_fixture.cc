// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_fixture.h"

#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
unsigned Number(std::string_view text) {
  unsigned value = 0;
  const auto end = text.data() + text.size();
  const auto [last, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc{} || last != end) throw std::invalid_argument("invalid fixture option");
  return value;
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc < 5)
    throw std::invalid_argument("usage: source_fixture_publisher output max_bytes timeout_ms executable [args...]");
  const auto output = std::filesystem::absolute(argv[1]);
  const auto generator = std::filesystem::absolute(argv[4]);
  source_fixture::Publish(output, Number(argv[2]), std::chrono::milliseconds(Number(argv[3])),
                          generator, {argv + 5, argv + argc});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
