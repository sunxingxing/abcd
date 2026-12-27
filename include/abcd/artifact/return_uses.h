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
  // Unlike element-relative members, prefix offsets refer to the result.
  std::int64_t displacement = 0;
  AddressMembers prefix;
  // Nonzero when a caller selects a slice before forwarding its address.
  // This describes address arithmetic only, never a bound or row size.
  std::uint64_t outer_stride = 0;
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
    using Runs = std::vector<ParameterLayout>;
    Runs runs, prefixes, single;
    std::uint64_t single_stride = 0;
    bool fixed_origin = false, incomplete = false, conflict = false;
    bool forward_words = true;
    Runs& Coordinates(std::uint64_t stride, std::int64_t displacement, bool forward,
                      AddressIndex outer);
    Runs& ObserveIndex(AddressIndex index, AddressIndex outer = {});
    void Forward(const LocalAddressUse& use);
    void FinishLayout();
  };
  std::unordered_map<std::size_t, Group> groups_;
  std::unordered_map<std::size_t, std::size_t> other_;
};
}  // namespace abcd::artifact
