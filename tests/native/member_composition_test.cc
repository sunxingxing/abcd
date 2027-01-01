// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <source_location>

#include "member_composition.h"
#include "subobject_layout.h"

namespace {
using abcd::artifact::AddressMember;
using abcd::artifact::AddressMembers;
using abcd::artifact::ParameterLayout;
using abcd::native::detail::MemberRange;
using abcd::native::detail::MergeAddressMembers;
using abcd::native::detail::MergeCallMembers;
using abcd::native::detail::MergeElementMembers;
using abcd::native::detail::ValidUses;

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

void CheckAdjustedReadingPair() {
  using namespace abcd::native;
  using Limit = std::numeric_limits<std::int64_t>;
  Operation op{};
  op.op = Op::kLoad;
  op.bits = op.memory.bits = 64;
  op.memory.pair = true;
  op.displacement = 8;
  AddressMembers fields;
  auto visit = [&](std::int64_t delta) {
    return detail::VisitReadingMembers(op, {false, true},
        [&](const auto& field) { fields.push_back(field); }, delta);
  };
  Check(!visit(Limit::max()) && fields.empty());
  Check(!visit(Limit::max() - 23) && fields.empty());
  Check(visit(Limit::max() - 24) && fields.size() == 2);
  Check(fields[0].displacement == Limit::max() - 16 && !fields[0].uses.address);
  Check(fields[1].displacement == Limit::max() - 8 && fields[1].uses.address);
  fields.clear();
  op.displacement = -8;
  Check(!visit(Limit::min()) && fields.empty());
  Check(visit(Limit::min() + 8) && fields.front().displacement == Limit::min());
}

void CheckShiftedViews() {
  using namespace abcd::native;
  auto project = [](std::int64_t anchor, std::int64_t argument, std::size_t first = 0) {
    ControlLayout layout;
    layout.parameter_layouts.push_back(Forwarded(anchor, {{0, 64, true, false},
        {8, 32, true, false}, {16, 64, true, false}}));
    layout.argument_layouts.push_back({0, 0, 0, first, 2, 2, false});
    const std::array arguments{abcd::artifact::AddressArgument{0, 0, 3, argument, {}, true, false, false}};
    detail::PlanSubobjects(layout, arguments, {});
    return layout.subobjects;
  };
  const auto nested = project(24, 16);
  Check(nested.size() == 1 && nested.front().displacement == 16 && !nested.front().rendered);
  Check(project(24, 25).empty());
  Check(project(24, 31, 1).empty());
  Check(project(24, 32, 1).size() == 1);
  Check(project(std::numeric_limits<std::int64_t>::max() - 6, 16).empty());
  Check(project(std::numeric_limits<std::int64_t>::max() - 10, 16).empty());
}

void CheckNestedConflicts() {
  using namespace abcd::native;
  using Definition = detail::ArgumentDefinition;
  struct Span { unsigned begin, end; };
  auto fields = std::make_shared<AddressMembers>();
  std::vector<Span> spans;
  for (unsigned i = 0; i < 6; ++i) {
    fields->push_back({8 + 8 * i, 64, true, false});
    for (unsigned end = i + 2; end <= 6; ++end) spans.push_back({i, end});
  }
  // Independent oracle: reject every crossing pair and every descendant
  // of either endpoint. Enumerate all subsets in reverse call order.
  for (unsigned mask = 0; mask < (1u << spans.size()); ++mask) {
    ControlLayout layout;
    layout.element_layouts.push_back({3, 64, fields});
    std::vector<abcd::artifact::AddressArgument> arguments;
    std::vector<Definition> definitions;
    unsigned conflicts = 0;
    for (auto i = spans.size(); i-- > 0;) {
      if (!(mask & (1u << i))) continue;
      const auto [begin, end] = spans[i];
      const auto index = arguments.size();
      arguments.push_back({4 * i, 0, 3, 8 + 8 * begin, {1, 32, false, 64}, true, false, true});
      layout.argument_layouts.push_back({index, 0, 0, begin, end - begin, end - begin, false});
      definitions.push_back({index, i, Definition::Origin::kEntry});
      for (std::size_t j = 0; j < i; ++j) {
        if ((mask & (1u << j)) && begin < spans[j].end && end > spans[j].end)
          conflicts |= (1u << i) | (1u << j);
      }
    }
    detail::PlanSubobjects(layout, arguments, definitions);
    const auto& forest = layout.element_layouts.front().subobjects;
    std::size_t count = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
      if (!(mask & (1u << i))) continue;
      const auto [begin, end] = spans[i];
      bool rejected = false;
      for (std::size_t j = 0; j < spans.size(); ++j)
        if ((conflicts & (1u << j)) && spans[j].begin <= begin && end <= spans[j].end)
          rejected = true;
      if (rejected) continue;
      Check(count < layout.subobjects.size() && count < layout.subobject_uses.size() &&
            forest && count < forest->size());
      std::optional<std::size_t> parent;
      for (std::size_t j = 0; j < count; ++j) {
        const auto& prior = layout.subobjects[j];
        if (prior.first_member + prior.member_count >= end) parent = j;
      }
      const auto& view = layout.subobjects[count];
      Check(view.first_member == begin && view.member_count == end - begin && view.parent == parent);
      Check(layout.subobject_uses[count] == SubobjectUse{i, count, SubobjectUse::Kind::kLocal});
      Check((*forest)[count].first_member == begin && (*forest)[count].parent == parent);
      ++count;
    }
    Check(layout.subobjects.size() == count && layout.subobject_uses.size() == count &&
          (forest ? forest->size() : 0) == count);
  }
}

void CheckElementWindows() {
  using abcd::artifact::ElementLayout;
  using Forest = abcd::artifact::ElementSubobjects;
  using abcd::native::detail::IntersectElementWindows;
  using abcd::native::detail::RebaseElementWindows;
  const auto fields = Local({{8, 32, true, false}, {16, 32, true, false},
                             {24, 32, true, false}, {32, 32, true, false}});
  ElementLayout first{1, 64, fields.members};
  first.subobjects = std::make_shared<const Forest>(Forest{{8, 0, 4}, {16, 1, 3, 0}});
  auto other = first;
  other.members = Local({{0, 32, true, false}, {8, 32, true, false},
                         {16, 32, true, false}, {24, 32, false, true}, {32, 32, true, false}}).members;
  other.subobjects = std::make_shared<const Forest>(Forest{{8, 1, 4}, {16, 2, 3, 0}});
  const auto intersect = [](const ElementLayout& a, const ElementLayout& b) {
    return IntersectElementWindows(a.subobjects, *a.members, b);
  };
  const auto rebase = [](const ElementLayout& a, const AddressMembers& members) {
    return RebaseElementWindows(a.subobjects, *a.members, members);
  };
  Check(intersect(first, other) == first.subobjects && intersect(other, first) == other.subobjects);
  const auto merged = MergeAddressMembers(fields, {3, 0, {}, other.members, true});
  Check(merged && merged->at(3).read && merged->at(3).write);
  const auto children = rebase(first, *merged);
  Check(children && *children == *other.subobjects && first.subobjects->front().first_member == 0);
  Check(rebase(other, *merged) == other.subobjects);

  // Identical endpoints and counts can hide different interior fields.
  other = first;
  other.members = Local({{8, 32, true, false}, {16, 32, true, false},
                         {20, 32, true, false}, {32, 32, true, false}}).members;
  const auto divergent = MergeAddressMembers(fields, {3, 0, {}, other.members, true});
  Check(divergent && intersect(first, other) == first.subobjects);
  Check(!rebase(first, *divergent) && !rebase(other, *divergent));
  other.subobjects = std::make_shared<const Forest>(Forest{{8, 0, 4}, {16, 1, 3}});
  const auto common = intersect(first, other);
  Check(common && *common == Forest{{8, 0, 4}} && !RebaseElementWindows(common, *first.members, *divergent));

  // An extra leading sibling changes both field and parent indices.
  other.members = Local({{0, 32, true, false}, {4, 32, true, false}, {8, 32, true, false},
                         {16, 32, true, false}, {24, 32, true, false}, {32, 32, true, false}}).members;
  other.subobjects = std::make_shared<const Forest>(Forest{{0, 0, 2}, {8, 2, 4}, {16, 3, 3, 1}});
  const auto shared = intersect(other, first);
  Check(shared && *shared == Forest{{8, 2, 4}, {16, 3, 3, 0}});
  const auto rebased = rebase(first, *other.members);
  Check(intersect(first, other) == first.subobjects && rebased &&
        *rebased == *shared && other.subobjects->size() == 3);
  Check(IntersectElementWindows(shared, *other.members, first) == shared);
  // Even if the third source has the private sibling, it cannot reappear.
  Check(IntersectElementWindows(shared, *other.members, other) == shared);
  other.subobjects.reset();
  Check(!IntersectElementWindows(shared, *other.members, other));

  // An added field can straddle the start of a sparse view without
  // touching either observed member. Keep the disjoint sibling.
  first.subobjects = std::make_shared<const Forest>(Forest{{6, 0, 2}, {24, 2, 2}});
  const auto extended = Local({{4, 32, true, false}, {8, 32, true, false},
                               {16, 32, true, false}, {24, 32, true, false}, {32, 32, true, false}});
  const auto safe = rebase(first, *extended.members);
  Check(safe && *safe == Forest{{24, 3, 2}});
  first.subobjects = std::make_shared<const Forest>(Forest{{6, 0, 4}, {24, 2, 2, 0}});
  Check(!rebase(first, *extended.members));
  first.subobjects = std::make_shared<const Forest>(Forest{{8, 0, 4}, {24, 2, 2, 0}});
  Check(!rebase(first, *divergent));
  first.subobjects = std::make_shared<const Forest>(Forest{{8, 0, 2}, {24, 2, 2}});
  const auto gap = rebase(first, *divergent);
  Check(gap && *gap == Forest{{8, 0, 2}, {24, 3, 2}});
}

void CheckElementCoordinates() {
  using abcd::native::detail::ElementCoordinatesFit;
  const auto prefix = Local({{0, 64, true, false}}).members;
  const auto fields = Local({{8, 64, true, false}}).members;
  abcd::artifact::ElementLayout shape{1, 16, fields, 8, prefix, true};
  Check(ElementCoordinatesFit(shape));
  shape.displacement = 7;
  Check(!ElementCoordinatesFit(shape));
  constexpr auto end = std::numeric_limits<std::int64_t>::max();
  shape.displacement = end - 16 - 16ll * UINT32_MAX;
  Check(ElementCoordinatesFit(shape));
  ++shape.displacement;
  Check(!ElementCoordinatesFit(shape));
  shape.displacement = 8;
  shape.forward_word_indices = false;
  Check(!ElementCoordinatesFit(shape));
  shape.prefix.reset();
  Check(ElementCoordinatesFit(shape));
  shape.displacement = end - 16;
  Check(ElementCoordinatesFit(shape));
  ++shape.displacement;
  Check(!ElementCoordinatesFit(shape));
  shape.displacement = 0;
  shape.stride = 15;
  Check(!ElementCoordinatesFit(shape));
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

void CheckBorrowedRuns() {
  using abcd::native::detail::MemberUnion;
  // Compare the borrowed k-way path with the independent two-list
  // implementation. Include holes, unaligned offsets, writes, overlap,
  // out-of-stride endpoints, and translations in both directions.
  const auto make = [](unsigned mask, bool write) {
    AddressMembers members;
    for (unsigned i = 0; i < 5; ++i)
      if (mask & (1u << i)) members.push_back({i * 3, i % 2 ? 16u : 8u, !write, write});
    return std::make_shared<const AddressMembers>(std::move(members));
  };
  for (unsigned left = 1; left < 32; ++left) {
    ParameterLayout local{0, 0, {1, 64, false, 16}, make(left, false), false};
    for (unsigned right = 1; right < 32; ++right) {
      ParameterLayout call{0, 0, local.index, make(right, true), true};
      for (int shift = -4; shift <= 4; ++shift) {
        call.displacement = shift;
        const auto expected = MergeAddressMembers(local, call);
        MemberUnion runs(local.index, 2);
        Check(runs.Add(*local.members, 0));
        const auto merged = runs.Add(*call.members, shift) ? runs.Finish() : AddressMembers{};
        Check(expected ? merged == *expected : merged.empty());
      }
    }
  }
}

void CheckUseBounds() {
  // A second observation cannot supply a missing read or write to make an
  // invalid use valid. Check both inputs before combining their directions.
  constexpr AddressMember invalid[]{
      {0, 8, true, false, {.address = true}},
      {0, 16, true, false, {.address = true}},
      {0, 32, true, true, {.address = true}},
      {0, 64, false, true, {.address = true}},
      {0, 128, true, false, {.address = true}},
      {0, 8, false, true, {.sign_to_32 = true}},
      {0, 16, false, true, {.zero_to_64 = true}},
      {0, 16, true, false, {.update = true}},
      {0, 16, false, true, {.update = true}},
      {0, 32, true, false, {.sign_to_32 = true}},
      {0, 32, true, false, {.zero_to_32 = true}},
      {0, 64, true, false, {.sign_to_32 = true}},
      {0, 64, true, false, {.zero_to_32 = true}},
      {0, 64, true, false, {.sign_to_64 = true}},
      {0, 64, true, false, {.zero_to_64 = true}},
  };
  for (const auto& member : invalid) {
    Check(!ValidUses(member));
    Check(!MemberRange(member, 0, {}));
    auto bad = Forwarded(0, {member});
    auto valid = Local({{0, member.bits, true, true}});
    Check(!MergeAddressMembers(valid, bad));
    Check(!MergeAddressMembers(bad, valid));
    Check(!MergeCallMembers(std::array{valid, valid, bad}, 0));
    bad.index = {1, 32, false, 8};
    valid.index = {2, 32, false, 8};
    Check(!MergeElementMembers(std::array{valid, bad}));
  }
  Check(MemberRange({0, 8, true, false}, 0, {}).has_value());
  Check(MemberRange({0, 32, true, true, {.sign_to_64 = true, .zero_to_64 = true,
                                        .update = true}}, 0, {}).has_value());
}

void CheckAddressUse() {
  const auto plain = Local({{0, 64, true, false}});
  auto pointer = Forwarded(0, {{0, 64, true, false, {.address = true}}});
  auto update = Forwarded(0, {{0, 64, true, true, {.update = true}}});
  const auto original = *pointer.members, arithmetic = *update.members;
  Check(ValidUses(original.front()) && MemberRange(original.front(), 0, {}).has_value());
  Check(MergeAddressMembers(plain, pointer) == pointer.members);
  Check(MergeCallMembers(std::array{plain, pointer}, 0) == pointer.members);

  // Only the union carries both independent uses. Neither borrowed table
  // may acquire the other observation, even after a failed merge.
  const AddressMembers both{{0, 64, true, true, {.update = true, .address = true}}};
  const auto joined = MergeAddressMembers(update, pointer);
  Check(joined && *joined == both && joined != pointer.members && joined != update.members);
  const auto calls = MergeCallMembers(std::array{pointer, plain, update}, 0);
  Check(calls && *calls == both);
  pointer.index = {1, 32, false, 16};
  update.index = {2, 32, false, 16};
  const auto elements = MergeElementMembers(std::array{pointer, update});
  Check(elements && *elements == both);
  auto conflict = Forwarded(0, {{4, 32, true, false}});
  conflict.index = update.index;
  Check(!MergeElementMembers(std::array{pointer, update, conflict}));
  Check(*pointer.members == original && *update.members == arithmetic);
  Check(!plain.members->front().uses.address && *joined == both);
}

void CheckUseUnion() {
  // Both lists have identical intervals and directions. Only the second
  // member forces a copy after the first borrowed the forwarded prefix.
  const auto local = Local({{0, 8, true, false}, {8, 16, true, true, {.sign_to_32 = true}}});
  const auto other = Forwarded(0, {{0, 8, true, false, {.zero_to_32 = true}},
                                   {8, 16, true, true, {.sign_to_64 = true, .update = true}}});
  const auto before = *local.members, downstream = *other.members;
  const auto merged = MergeAddressMembers(local, other);
  Check(merged && merged != local.members && merged != other.members);
  Check(*merged == AddressMembers{{0, 8, true, false, {.zero_to_32 = true}},
                                  {8, 16, true, true, {.sign_to_32 = true, .sign_to_64 = true,
                                                       .update = true}}});
  const ParameterLayout complete{3, 0, {}, merged, true};
  Check(MergeAddressMembers(local, complete) == merged);
  Check(MergeAddressMembers(complete, other) == merged);
  Check(MergeCallMembers(std::array{other, local, complete}, 0) == merged);
  Check(*local.members == before && *other.members == downstream);

  // A matching write alone contributes direction, never an update proof.
  auto a = Forwarded(0, {{4, 16, true, false, {.sign_to_32 = true}}});
  auto b = Forwarded(4, {{0, 16, false, true}});
  auto c = Forwarded(2, {{2, 16, true, false, {.zero_to_32 = true, .zero_to_64 = true}}});
  auto d = Forwarded(0, {{4, 16, true, true, {.sign_to_64 = true, .update = true}}});
  const auto pair = MergeAddressMembers(a, b);
  Check(pair && *pair == AddressMembers{{4, 16, true, true, {.sign_to_32 = true}}});
  const AddressMembers separate{{4, 16, true, true, {.sign_to_32 = true, .zero_to_32 = true,
                                                     .zero_to_64 = true}}};
  const AddressMembers updated{{4, 16, true, true, {.sign_to_32 = true, .sign_to_64 = true,
                                                    .zero_to_32 = true, .zero_to_64 = true,
                                                    .update = true}}};
  const auto original = *d.members;
  std::array order{0, 1, 2};
  const std::array sources{a, b, c};
  do {
    const auto& x = sources[order[0]];
    const auto& y = sources[order[1]];
    const auto& z = sources[order[2]];
    const auto plain = MergeCallMembers(std::array{x, y, z}, 0);
    const auto inherited = MergeCallMembers(std::array{x, y, z, d}, 0);
    Check(plain && *plain == separate);
    Check(inherited && *inherited == updated && inherited != d.members);
  } while (std::next_permutation(order.begin(), order.end()));

  a.index = {1, 32, false, 8};
  b.index = {2, 64, false, 8};
  c.index = {4, 32, true, 8};
  d.index = a.index;
  const auto elements = MergeElementMembers(std::array{c, a, b});
  Check(elements && *elements == separate);
  const auto inherited = MergeElementMembers(std::array{a, b, c, d});
  Check(inherited && *inherited == updated && inherited != d.members);
  auto complete_element = d;
  complete_element.members = inherited;
  Check(MergeElementMembers(std::array{a, b, c, complete_element}) == inherited);
  auto conflict = Forwarded(4, {{0, 8, true, false, {.sign_to_32 = true}}});
  conflict.index = a.index;
  Check(!MergeAddressMembers(a, conflict));
  Check(!MergeCallMembers(std::array{a, d, conflict}, 0));
  Check(!MergeElementMembers(std::array{a, b, c, d, conflict}));
  Check(*inherited == updated && *elements == separate && *pair != separate && *d.members == original);
  Check(*a.members == AddressMembers{{4, 16, true, false, {.sign_to_32 = true}}});
  Check(*b.members == AddressMembers{{0, 16, false, true}});
}

void CheckCalls() {
  const auto first = Forwarded(8, {{0, 32, true, false}, {8, 64, true, false}});
  const auto second = Forwarded(8, {{0, 32, false, true}, {4, 16, true, false}});
  const auto third = Forwarded(14, {{0, 16, false, true}});
  const auto before = *first.members;
  const std::array relative{first, second, first};
  const auto shared = MergeCallMembers(relative, 8);
  Check(shared && *shared == AddressMembers{{0, 32, true, true}, {4, 16, true, false},
                                           {8, 64, true, false}});
  const std::array sources{first, second, third};
  Check(!MergeCallMembers(sources, 8));
  std::array order{0, 1, 2};
  do {
    const std::array calls{sources[order[0]], sources[order[1]], sources[order[2]], first};
    const auto result = MergeCallMembers(calls, 0);
    Check(result && *result == AddressMembers{{8, 32, true, true}, {12, 16, true, false},
                                             {14, 16, false, true}, {16, 64, true, false}});
    auto conflict = calls;
    conflict.back() = Forwarded(15, {{0, 16, true, false}});
    Check(!MergeCallMembers(conflict, 0));
  } while (std::next_permutation(order.begin(), order.end()));
  Check(*first.members == before && !second.members->front().read);

  // Different subobject anchors can still describe one identical interval.
  const auto same = Forwarded(-4, {{12, 32, false, true}});
  const auto result = MergeCallMembers(std::array{first, same}, 0);
  Check(result && *result == AddressMembers{{8, 32, true, true}, {16, 64, true, false}});
  Check(!MergeCallMembers(std::array{first, second, Forwarded(8, {{0, 16, true, false}})}, 8));
}

void CheckCallBounds() {
  Check(!MergeCallMembers({}, 0));
  auto a = Forwarded(0, {{0, 32, true, false}});
  auto b = Forwarded(8, {{0, 64, true, false}});
  auto valid = [&] { return bool(MergeCallMembers(std::array{a, b}, 0)); };
  Check(valid());
  b.base = 4;
  Check(!valid());
  b.base = a.base;
  a.index = b.index = {1, 32, true, 16};
  Check(valid());
  b.displacement = 9;
  Check(!valid());
  b.displacement = 8;
  constexpr abcd::artifact::AddressIndex mismatches[]{
      {2, 32, true, 16}, {1, 32, false, 16}, {1, 64, true, 16},
      {1, 32, true, 32}, {1, 32, true, std::uint64_t{0} - 16}};
  for (const auto different : mismatches) {
    b.index = different;
    Check(!valid());
  }
  a.index = {};
  b = Forwarded(-1, {{0, 8, true, false}});
  Check(!valid());
  b = Forwarded(4, {{0, 8, false, false}});
  Check(!valid());
  const auto limit = std::numeric_limits<std::int64_t>::max();
  b = Forwarded(limit - 1, {{0, 8, true, false}});
  Check(valid());
  b.displacement = limit;
  Check(!valid());
  b = Forwarded(limit, {{1, 8, true, false}});
  Check(!valid());
}

void CheckElements() {
  // Independent subscripts share a byte layout, never a concrete position.
  auto a = Forwarded(4, {{0, 32, true, false}, {8, 32, true, false}});
  auto b = Forwarded(0, {{0, 16, true, false}, {4, 32, false, true}});
  auto c = Forwarded(8, {{0, 32, false, true}});
  a.index = {1, 32, false, 16};
  b.index = {2, 32, true, std::uint64_t{0} - 16};
  c.index = {4, 64, false, 16};
  const auto original = *a.members;
  const std::array sources{a, b, c};
  const AddressMembers expected{{0, 16, true, false}, {4, 32, true, true},
                                {8, 32, false, true}, {12, 32, true, false}};
  std::array order{0, 1, 2};
  do {
    const std::array calls{sources[order[0]], sources[order[1]], sources[order[2]], a};
    const auto result = MergeElementMembers(calls);
    Check(result && *result == expected);
    Check(!MergeCallMembers(calls, 0));
  } while (std::next_permutation(order.begin(), order.end()));
  Check(*a.members == original && !b.members->back().read);
  Check(!MergeElementMembers({}));
  Check(!MergeElementMembers(std::array{a}));
  Check(!MergeElementMembers(std::array{a, a}));
  auto other = a;
  other.index = b.index;
  Check(MergeElementMembers(std::array{a, other}) != nullptr);
  other.index.input = a.index.input;
  Check(!MergeElementMembers(std::array{a, other}));

  // A late invalid observation revokes even a complete compatible prefix.
  auto valid = [&](const ParameterLayout& last) {
    return bool(MergeElementMembers(std::array{a, b, last}));
  };
  auto bad = c;
  bad.base = 5;
  Check(!valid(bad));
  bad = c;
  bad.index = {};
  Check(!valid(bad));
  bad.index = {4, 64, false, 32};
  Check(!valid(bad));
  bad.index.coefficient = 0;
  Check(!valid(bad));
  auto zero = a;
  zero.index.coefficient = 0;
  Check(!MergeElementMembers(std::array{zero, bad}));
  bad = c;
  bad.displacement = 9;  // Overlaps [12,16) by one byte.
  Check(!valid(bad));
  bad.displacement = -1;
  Check(!valid(bad));
  bad = Forwarded(std::numeric_limits<std::int64_t>::max(), {{1, 8, true, false}});
  bad.index = c.index;
  Check(!valid(bad));
  bad = Forwarded(4, {{0, 16, true, false}});
  bad.index = c.index;
  Check(!valid(bad));  // Same start, different width.
  bad = Forwarded(8, {{0, 32, false, false}});
  bad.index = c.index;
  Check(!valid(bad));

  // Independent byte oracle for the end of a stride and a nonzero anchor.
  auto first = Forwarded(0, {{0, 32, true, false}});
  first.index = a.index;
  for (unsigned bytes : {1, 2, 4, 8}) {
    for (int offset = -1; offset <= 16; ++offset) {
      auto last = Forwarded(offset - 2, {{2, bytes * 8, false, true}});
      last.index = b.index;
      const auto result = MergeElementMembers(std::array{first, last});
      const bool identical = offset == 0 && bytes == 4;
      const bool separate = offset >= 4 && offset + static_cast<int>(bytes) <= 16;
      Check(bool(result) == (identical || separate));
      if (identical) Check(*result == AddressMembers{{0, 32, true, true}});
      if (separate) Check(*result == AddressMembers{{0, 32, true, false},
                                                   {offset, bytes * 8, false, true}});
    }
  }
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
  const auto interior = Local({{-8, 16, true, false}});
  const auto alias = MergeAddressMembers(interior, Forwarded(-10, {{2, 16, false, true}}));
  Check(alias && *alias == AddressMembers{{-8, 16, true, true}});
  std::array aliases{interior, Forwarded(-10, {{2, 16, false, true}}),
                     Forwarded(-8, {{0, 16, true, false}})};
  std::array permutation{0, 1, 2};
  do {
    const auto merged = MergeCallMembers(std::array{aliases[permutation[0]], aliases[permutation[1]],
                                                    aliases[permutation[2]]}, 0);
    Check(merged && *merged == *alias);
  } while (std::next_permutation(permutation.begin(), permutation.end()));
  aliases.back().displacement = -7;
  Check(!MergeCallMembers(aliases, 0));
  Check(!MergeAddressMembers(interior, Forwarded(-8, {{0, 8, false, true}})));
  Check(!MergeAddressMembers(interior, Forwarded(-9, {{0, 16, false, true}})));
  Check(!MergeAddressMembers(interior, Forwarded(-8, {{0, 16, false, true}, {8, 16, true, false}})));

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
  CheckAdjustedReadingPair();
  CheckUnion();
  CheckBorrowedRuns();
  CheckUseBounds();
  CheckUseUnion();
  CheckAddressUse();
  CheckElementWindows();
  CheckNestedConflicts();
  CheckShiftedViews();
  CheckElementCoordinates();
  CheckCalls();
  CheckCallBounds();
  CheckElements();
  CheckIntervals();
  CheckBounds();
  CheckInvalid();
}
