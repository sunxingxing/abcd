// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
enum class ReturnLayout { kFixed, kArray, kIncompatible, kIncomplete };

struct ReturnUseSite {
  std::size_t caller, definition;
  unsigned result_register;
  bool operator==(const ReturnUseSite&) const = default;
};

struct ReturnUseSummary {
  std::size_t target = 0;
  std::vector<ReturnUseSite> sites;
  std::size_t unclassified = 0;
  ReturnLayout layout = ReturnLayout::kIncomplete;
  std::uint64_t stride = 0;
  AddressMembers members;
};

// One closed module projection. Submit each successfully recovered caller
// once, in any order. No references into its temporary Source survive.
// Observed layouts are not ABI declarations or callable dependencies.
class ReturnUseIndex {
 public:
  void Observe(std::size_t caller, const Source& source);
  std::vector<ReturnUseSummary> Finish() &&;

 private:
  struct Group {
    ReturnUseSummary summary;
    std::vector<ParameterLayout> runs;
    bool coordinates = false, incomplete = false, conflict = false;
    void UseStride(std::uint64_t stride);
    void FinishLayout();
  };
  std::unordered_map<std::size_t, Group> groups_;
  std::unordered_map<std::size_t, std::size_t> other_;
};
}  // namespace abcd::artifact
