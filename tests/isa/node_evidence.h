// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

namespace isa_oracle {
// Paths are resolved before entering the isolated test workspace. Only call
// Record after all assertions for the single complete record have succeeded.
struct NodeEvidence {
  std::filesystem::path destination, writer, producer, engine, probe, node, compiler, disassembler;
  void Record(const std::filesystem::path& abc, const std::filesystem::path& exported,
              const std::filesystem::path& original, std::size_t cases,
              const std::vector<std::string>& exclusions = {},
              std::initializer_list<std::filesystem::path> dependencies = {}) const;
};
// Frozen, single-record modules with a root-relative manifest. The caller
// owns scenario selection and assertions. A failed comparison emits no receipt.
using CompareModule = std::size_t (*)(const std::filesystem::path& node,
                                      const std::filesystem::path& original,
                                      const std::filesystem::path& emitted);
int RunFrozenModules(int argc, char** argv, const std::filesystem::path& producer,
                     const std::filesystem::path& directory,
                     std::initializer_list<const char*> files, CompareModule compare);
}  // namespace isa_oracle
