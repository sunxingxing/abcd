// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
enum class ReturnLayout { kFixed, kArray, kIncompatible, kIncomplete };

struct ReturnUseSite {
  std::size_t caller, definition;
  unsigned result_register;
  bool forwarded = false, tail = false;
  bool operator==(const ReturnUseSite&) const = default;
};

// Root is 0. Children are numbered from 1 in breadth-first order.
// The offset names a pointer slot in the parent, never a flattened field.
struct ReturnPointee {
  std::size_t parent;
  std::int64_t offset;
  AddressMembers members;
  // Selects the parent's coordinate space. Remaining fields describe
  // the target of the load, independently of the parent's dimensions.
  bool in_header = false;
  std::uint64_t stride = 0;
  std::int64_t displacement = 0;
  AddressMembers prefix{};
  std::vector<std::uint64_t> slice_strides{};
  bool operator==(const ReturnPointee&) const = default;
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
  // Outermost first. The final element step is stored separately in stride.
  // These describe address arithmetic only, never bounds or row sizes.
  std::vector<std::uint64_t> slice_strides{};
  std::vector<ReturnPointee> pointees;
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
    std::size_t node = 0;
    ReturnUseSummary summary;
    using Runs = std::vector<ParameterLayout>;
    Runs runs, prefixes, single;
    std::uint64_t single_stride = 0;
    bool fixed_origin = false, incomplete = false, conflict = false;
    bool forward_words = true, single_forward_words = true, sealed = false;
    void ArrayCoordinates(std::uint64_t stride, std::int64_t displacement, bool forward,
                          std::span<const AddressIndex> leading, std::span<const std::uint64_t> remaining = {});
    Runs& Coordinates(std::uint64_t stride, std::int64_t displacement, bool forward,
                      AddressIndex outer);
    Runs& ObserveIndex(AddressIndex index, AddressIndex outer = {});
    void Forward(const LocalAddressUse& use);
    void Include(const Group& source, std::span<const AddressIndex> selections = {});
    void FinishLayout();
  };
  // Allocate paths only for results followed through a loaded pointer.
  struct Paths {
    // Indexed slots precede fixed ones. Final layout decides whether a
    // single selector identifies an array element or a slice header.
    struct Slot {
      std::size_t indices;
      bool operator<(Slot other) const { return indices > other.indices; }
    };
    std::map<std::tuple<std::size_t, Slot, std::int64_t>, Group> children;
    Group& Child(std::size_t target, std::size_t parent, Slot slot, std::int64_t offset);
    void Include(std::size_t target, Paths& source, std::size_t depth);
    void Publish(ReturnUseSummary& root);
  };
  std::unordered_map<std::size_t, Paths> paths_;
  std::unordered_map<std::size_t, Group> groups_;
  std::unordered_map<std::size_t, std::size_t> other_;
  struct Forward {
    ForwardedResult edge;
    bool direct, counted;
  };
  // One logical edge per caller, one observation per physical site.
  struct ReturnPath {
    std::vector<Forward> sites;
    std::vector<AddressIndex> selections;
  };
  std::unordered_map<std::size_t, ReturnPath> forwards_;
  void PropagateReturns();
};
}  // namespace abcd::artifact
