// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace isa_oracle {
// Paths are resolved before entering the isolated test workspace. Only call
// Record after all assertions for the single complete record have succeeded.
struct NodeEvidence {
  std::filesystem::path destination, writer, producer, engine, probe, node, compiler, disassembler;
  void Record(const std::filesystem::path& abc, const std::filesystem::path& exported,
              const std::filesystem::path& original, std::size_t cases,
              const std::vector<std::string>& exclusions = {}) const;
};
}  // namespace isa_oracle
