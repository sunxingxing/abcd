// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "check_architecture.h"

#include <iostream>

int main(int argc, char** argv) try {
  if (argc != 2) {
    std::cerr << "Usage: check_architecture <source-root>\n";
    return 2;
  }
  const auto issues = abcd::architecture::Check(argv[1]);
  for (const auto& issue : issues) std::cerr << issue << '\n';
  std::cout << "Architecture: " << issues.size() << " violations\n";
  return !issues.empty();
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 2;
}
