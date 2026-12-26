// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <source_location>

#include "member_composition.h"

namespace {
using abcd::artifact::AddressMember;
using abcd::artifact::AddressMembers;
using abcd::artifact::ParameterLayout;
using abcd::native::detail::MergeAddressMembers;

void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

ParameterLayout Local(std::initializer_list<AddressMember> members) {
  return {3, 0, {}, std::make_shared<const AddressMembers>(members), false};
}

ParameterLayout Forwarded(std::int64_t anchor, std::initializer_list<AddressMember> members) {
  auto layout = Local(members);
  layout.displacement = anchor;
  layout.through_call = true;
  return layout;
}

void CheckUnion() {
  const auto local = Local({{1, 32, true, false}, {8, 64, false, true}, {20, 8, true, false}});
  const auto forwarded = Forwarded(5, {{0, 16, true, false}, {3, 64, true, false},
                                       {11, 32, false, true}, {16, 16, true, true}});
  const auto before = *local.members, downstream = *forwarded.members;
  const auto result = MergeAddressMembers(local, forwarded);
  Check(result && *result == AddressMembers{{1, 32, true, false}, {5, 16, true, false},
                                            {8, 64, true, true}, {16, 32, false, true},
                                            {20, 8, true, false}, {21, 16, true, true}});
  Check(*local.members == before && *forwarded.members == downstream);

  const auto single = Local({{0, 32, true, false}});
  const auto combined = MergeAddressMembers(single, Forwarded(-8, {{8, 32, false, true}}));
  Check(combined && *combined == AddressMembers{{0, 32, true, true}});
  Check(MergeAddressMembers(single, Forwarded(8, {{-8, 32, true, false}})) == single.members);
  const auto larger = Forwarded(0, {{0, 32, true, true}, {8, 64, false, true}});
  Check(MergeAddressMembers(single, larger) == larger.members);
  // The first result borrows the forwarded prefix. A later local-only
  // field forces materialization after the two inputs have diverged.
  const auto tail = Local({{0, 32, true, false}, {16, 32, true, false}});
  const auto extended = MergeAddressMembers(tail, larger);
  Check(extended && *extended == AddressMembers{{0, 32, true, true}, {8, 64, false, true},
                                                {16, 32, true, false}});
}

void CheckIntervals() {
  // Compare all relative positions against an independent byte overlap test.
  for (unsigned a : {1, 2, 4, 8}) {
    const auto local = Local({{8, a * 8, true, false}});
    for (unsigned b : {1, 2, 4, 8}) {
      for (unsigned start = 0; start <= 16; ++start) {
        bool overlap = false;
        for (unsigned i = 0; i < a; ++i)
          for (unsigned j = 0; j < b; ++j) overlap |= 8 + i == start + j;
        const bool equal = start == 8 && a == b;
        const auto other = Forwarded(start, {{0, b * 8, false, true}});
        const auto result = MergeAddressMembers(local, other);
        Check(bool(result) == (!overlap || equal));
        if (equal) Check(*result == AddressMembers{{8, a * 8, true, true}});
        if (!overlap) {
          Check(result->size() == 2);
          Check(result->front().displacement < result->back().displacement);
        }
      }
    }
  }
}

void CheckBounds() {
  using Limits = std::numeric_limits<std::int64_t>;
  const auto local = Local({{0, 8, true, false}});
  auto valid = [&](std::int64_t anchor, std::int64_t offset) {
    return bool(MergeAddressMembers(local, Forwarded(anchor, {{offset, 8, true, false}})));
  };
  Check(valid(Limits::max(), -1));
  Check(!valid(Limits::max(), 0));
  Check(!valid(Limits::max(), 1));
  Check(!valid(Limits::min(), -1));
  Check(!valid(-2, 1));
  Check(!valid(1, -2));

  auto indexed = local;
  auto other = Forwarded(4, {{0, 32, false, true}});
  indexed.index = other.index = {1, 32, true, std::uint64_t{0} - 8};
  Check(MergeAddressMembers(indexed, other) != nullptr);
  other.displacement = 5;
  Check(!MergeAddressMembers(indexed, other));
  other.displacement = 4;
  other.index.coefficient = 8;
  Check(!MergeAddressMembers(indexed, other));
  other.index = indexed.index;
  other.index.sign = false;
  Check(!MergeAddressMembers(indexed, other));
  other.index = indexed.index;
  other.index.width = 64;
  Check(!MergeAddressMembers(indexed, other));
  other.index = indexed.index;
  other.index.input = 2;
  Check(!MergeAddressMembers(indexed, other));
  Check(!MergeAddressMembers(local, other));
  indexed.index = other.index = {1, 64, false, 0};
  Check(!MergeAddressMembers(indexed, other));
}

void CheckInvalid() {
  auto local = Local({{8, 8, true, false}});
  auto other = Forwarded(0, {{0, 8, true, false}});
  auto missing = local;
  missing.members.reset();
  Check(!MergeAddressMembers(missing, other));
  other.members.reset();
  Check(!MergeAddressMembers(local, other));
  other = Forwarded(0, {{0, 8, true, false}});
  Check(!MergeAddressMembers(Local({}), other));
  Check(!MergeAddressMembers(local, Forwarded(0, {})));
  Check(!MergeAddressMembers(local, Forwarded(0, {{0, 0, true, false}})));
  Check(!MergeAddressMembers(local, Forwarded(0, {{0, 9, true, false}})));
  Check(!MergeAddressMembers(local, Forwarded(0, {{8, 8, false, false}})));
  Check(!MergeAddressMembers(local, Forwarded(0, {{4, 8, true, false}, {0, 8, true, false}})));
  Check(!MergeAddressMembers(Local({{2, 32, true, false}, {3, 8, false, true}}), other));
  Check(!MergeAddressMembers(Local({{-1, 8, true, false}}), other));
  local.displacement = 1;
  Check(!MergeAddressMembers(local, other));
  local.displacement = 0;
  other.base = 4;
  Check(!MergeAddressMembers(local, other));
}
}  // namespace

int main() {
  CheckUnion();
  CheckIntervals();
  CheckBounds();
  CheckInvalid();
}
