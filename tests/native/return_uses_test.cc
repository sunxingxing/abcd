// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <source_location>
#include <string>
#include <utility>
#include <variant>

#include "abcd/arm64/decode.h"
#include "abcd/artifact/frontend.h"
#include "abcd/artifact/return_uses.h"
#include "abcd/native/guest_field.h"

namespace {
using abcd::artifact::AddressIndex;
using abcd::artifact::AddressMember;
using abcd::artifact::AddressMembers;
using abcd::artifact::ElementLayout;
using abcd::artifact::ParameterLayout;
using abcd::artifact::ReturnLayout;
using abcd::artifact::ReturnUseIndex;
using abcd::artifact::ReturnUseSummary;
using abcd::artifact::Source;
using Steps = std::vector<std::uint64_t>;

void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

constexpr AddressMember word{0, 32, true, false};
constexpr AddressMember total{8, 64, true, false};
constexpr AddressIndex forward{4, 64, false, 16};
constexpr AddressIndex backward{5, 32, true, 0 - std::uint64_t{16}};

ParameterLayout Fields(std::int64_t displacement, std::initializer_list<AddressMember> members) {
  return {3, displacement, {}, std::make_shared<const AddressMembers>(members), true};
}

void Site(const ReturnUseSummary& row, std::size_t position, std::size_t caller,
          std::size_t definition, unsigned reg = 0,
          std::source_location where = std::source_location::current()) {
  const auto& site = row.sites.at(position);
  Check(site.caller == caller && site.definition == definition && site.result_register == reg, where);
}

void CheckFixed() {
  ReturnUseIndex index;
  Source unknown{};
  unknown.unclassified_returns = {{0, 7, 0}, {4, 9, 0}, {8, 7, 0}};
  index.Observe(18, unknown);

  Source later{};
  later.returned_addresses = {{0, 7, 0}, {16, 2, 0}, {28, 7, 0}};
  later.local_dereferences = {
      {0, 4, {4, 8, true, false, {.zero_to_32 = true}}},
      {0, 8, {4, 8, false, true}},
      {12, 20, {0, 64, true, false}},  // An unrelated pointer load.
      {16, 24, word},
      {28, 32, total}};
  later.local_address_uses = {
      {0, 36, 31, Fields(4, {{0, 8, true, false, {.sign_to_64 = true}},
                             {4, 64, true, false, {.address = true}}})},
      {12, 40, 32, Fields(0, {{0, 64, true, false}})}};
  index.Observe(13, later);

  Source earlier{};
  earlier.returned_addresses = {{0, 7, 0}};
  earlier.local_address_uses = {{0, 4, 33, Fields(0, {word})}};
  earlier.unclassified_returns = {{8, 7, 0}};
  index.Observe(3, earlier);

  const auto rows = std::move(index).Finish();
  Check(rows.size() == 2 && rows[0].target == 2 && rows[1].target == 7);
  const auto& single = rows[0];
  Check(single.layout == ReturnLayout::kFixed && single.stride == 0 &&
        single.members == AddressMembers{word} && single.sites.size() == 1 && !single.unclassified);
  Site(single, 0, 13, 16);
  const auto& record = rows[1];
  Check(record.layout == ReturnLayout::kFixed && record.stride == 0 &&
        record.sites.size() == 3 && record.unclassified == 3);
  Site(record, 0, 3, 0);
  Site(record, 1, 13, 0);
  Site(record, 2, 13, 28);
  // Independent reads and writes do not prove a read-modify-write.
  Check(record.members == AddressMembers{
      word, {4, 8, true, true, {.sign_to_64 = true, .zero_to_32 = true}},
      {8, 64, true, false, {.address = true}}});
}

void CheckArrays() {
  ReturnUseIndex index;
  {
    Source source{};
    source.returned_addresses = {{4, 6, 0}, {20, 1, 0}};
    source.local_dereferences = {{4, 12, total, forward, 8},
                                 {20, 24, word, {2, 32, false, 4}}};
    index.Observe(11, source);
  }
  {
    Source source{};
    source.returned_addresses = {{8, 6, 0}};
    // The element was selected by the caller, not by slot 3 of the consumer.
    source.local_address_uses = {{8, 16, 20, Fields(0, {word}), backward, 12}};
    index.Observe(4, source);
  }
  const auto rows = std::move(index).Finish();
  Check(rows.size() == 2);
  Check(rows[0].target == 1 && rows[0].layout == ReturnLayout::kArray &&
        rows[0].stride == 4 && rows[0].members == AddressMembers{word} && rows[0].sites.size() == 1);
  Site(rows[0], 0, 11, 20);
  Check(rows[1].target == 6 && rows[1].layout == ReturnLayout::kArray &&
        rows[1].stride == 16 && rows[1].members == AddressMembers{word, total} &&
        rows[1].sites.size() == 2);
  Site(rows[1], 0, 4, 8);
  Site(rows[1], 1, 11, 4);
}

Source Forwarded(std::variant<ParameterLayout, ElementLayout> shape, AddressIndex outer = {}) {
  Source source{};
  source.returned_addresses = {{0, 0, 0}};
  source.local_address_uses = {{0, 8, 9, std::move(shape), outer}};
  if (outer.width) source.local_address_uses.front().index_offset = 4;
  return source;
}

ReturnUseSummary Summarize(std::initializer_list<Source> callers) {
  ReturnUseIndex index;
  auto caller = callers.size();
  for (const auto& source : callers) index.Observe(caller--, source);
  auto rows = std::move(index).Finish();
  Check(rows.size() == 1 && rows.front().target == 0 && rows.front().sites.size() == callers.size());
  return std::move(rows.front());
}

std::string CompactView(std::string text, std::source_location where = std::source_location::current()) {
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  Check(text.find("operator[]") == std::string::npos &&
        text.find("structReturnArray") == std::string::npos &&
        text.find("structReturnSlices") == std::string::npos &&
        text.find(".elements") == std::string::npos && text.find(".slices") == std::string::npos, where);
  return text;
}

void CheckNestedResults() {
  using abcd::artifact::ReturnPointee;
  constexpr AddressMember left{0, 64, true, false, {.address = true}};
  constexpr AddressMember right{8, 64, true, false, {.address = true}};
  Source a{};
  a.returned_addresses = {{0, 0, 0}};
  // The deepest use is physically before the incoming definitions.
  a.local_dereferences = {{12, 4, word}, {0, 8, right}, {16, 12, left},
                          {0, 16, left}, {8, 20, total}};
  Source b{};
  b.returned_addresses = {{0, 0, 0}};
  b.local_dereferences = {{0, 8, left}, {8, 12, left}};
  b.local_address_uses = {{12, 16, 9, Fields(8, {word})}};
  const auto result = Summarize({a, b});
  const AddressMember next{8, 32, true, false};
  Check(result.members == AddressMembers{left, right});
  Check(result.pointees == std::vector<ReturnPointee>{
      {0, 0, {left}}, {0, 8, {total}}, {1, 0, {word, next}}});
  Check(Summarize({b, a}).pointees == result.pointees);
  auto render = [&](const auto& children) {
    return abcd::arm64::DefineReturnView(7, 0, 0, result.members, 0, {}, {}, children);
  };
  const auto text = CompactView(render(result.pointees));
  Check(text.find("GuestPointerField<ReturnView7Child3>field_0{address};") != std::string::npos &&
        text.find("GuestPointerField<ReturnView7Child2>field_8{address+8ull};") != std::string::npos &&
        text.find("structReturnView7Child3{") < text.find("structReturnView7Child1{") &&
        text.find("load_") == std::string::npos);
  auto broken = result.pointees;
  broken.back().parent = 3;
  Check(render(broken).empty());
  broken.back().parent = 2;  // The second child has no pointer at offset zero.
  Check(render(broken).empty());
  broken = result.pointees;
  broken[1].offset = 0;
  Check(render(broken).empty());
  // A conflicting interval cuts off just the first branch and its child.
  b.local_dereferences.push_back({8, 20, word});
  const auto partial = Summarize({a, b});
  Check(partial.members == result.members &&
        partial.pointees == std::vector<ReturnPointee>{{0, 8, {total}}});
  a.local_dereferences.push_back({32, 28, left});
  a.local_dereferences.push_back({28, 32, right});
  Check(Summarize({a}).pointees.size() == 3);
  a.local_dereferences.front().index = forward;
  const auto indexed = Summarize({a});
  Check(indexed.pointees.size() == 3 && indexed.pointees.back().stride == 16);
}

void CheckNestedArrays() {
  constexpr AddressMember slot{0, 64, true, false, {.address = true}};
  Source chain{};
  chain.returned_addresses = {{0, 0, 0}};
  chain.local_dereferences = {{12, 16, word, backward}, {0, 8, slot, forward, 4},
                              {8, 12, slot}};
  auto render = [](const ReturnUseSummary& row) {
    return CompactView(abcd::arm64::DefineReturnView(
        5, 0, row.stride, row.members, row.displacement, row.prefix, row.slice_strides, row.pointees));
  };
  auto row = Summarize({chain});
  Check(row.stride == 16 && row.pointees.size() == 2 && !row.pointees[0].in_header &&
        row.pointees[1].parent == 1 && row.pointees[1].stride == 16);
  Check(render(row).find("usingReturnView5Child2=abcd::native::RecordArray<16,ReturnView5Child2Element>;")
        != std::string::npos);
  row.pointees[0].in_header = true;
  Check(render(row).empty());
  row.pointees[0].in_header = false;
  row.pointees[1].stride = 2;
  Check(render(row).empty());

  // Header and element both contain a pointer at zero. Only the header
  // pointer's target is known, even if the slot was indexed by a slice.
  const ElementLayout table{1, 16, Fields(0, {slot}).members, 16, {}, true};
  Source head{};
  head.returned_addresses = {{0, 0, 0}};
  head.local_dereferences = {{0, 8, slot}, {8, 12, total}};
  row = Summarize({head, Forwarded(table)});
  Check(row.prefix == row.members && row.pointees.size() == 1 && row.pointees[0].in_header);
  const auto text = render(row);
  Check(text.find("structReturnHeader5{u64address;abcd::native::GuestPointerField<ReturnView5Child1>") !=
        std::string::npos && text.find("structReturnView5{u64address;abcd::native::GuestAddressField") !=
        std::string::npos);
  head.local_dereferences.front().index = forward;
  const auto slices = Summarize({Forwarded(table, forward), head});
  Check(slices.slice_strides == Steps{16} && slices.pointees == row.pointees && !render(slices).empty());
  // An identity relay and successive selections preserve the inner pointer.
  Source select{};
  select.forwarded_results = {{4, 1, 0, false}};
  select.return_selections = {{{2, 32, true, 0 - std::uint64_t{64}}, 8}};
  select.unclassified_returns = {{4, 1, 0}};
  Source identity{};
  identity.forwarded_results = {{4, 2, 0, false}};
  identity.unclassified_returns = {{4, 2, 0}};
  auto third = select;
  third.return_selections.front().index.coefficient = 1024;
  third.forwarded_results.front().target = 3;
  third.unclassified_returns.front().target = 3;
  for (bool reverse : {false, true}) {
    ReturnUseIndex index;
    if (reverse) index.Observe(4, chain);
    index.Observe(2, third);
    index.Observe(0, select);
    index.Observe(1, identity);
    if (!reverse) index.Observe(4, chain);
    const auto tables = std::move(index).Finish();
    Check(tables.size() == 4 && tables[0].target == 0 && tables[0].stride == 16 &&
          tables[0].slice_strides.empty() && tables[0].pointees.size() == 2);
    for (auto i : {1, 2}) {
      const auto& matrix = tables[i];
      Check(matrix.slice_strides == Steps{64} && matrix.stride == 16 &&
            matrix.pointees == tables[0].pointees && !render(matrix).empty());
    }
    const auto& cube = tables[3];
    Check(cube.slice_strides == Steps{1024, 64} && cube.stride == 16 && !cube.unclassified &&
          cube.pointees == tables[0].pointees && !render(cube).empty());
  }
  // Two chains agree on the outermost and innermost steps. A different
  // middle step invalidates only their common producer.
  for (const auto middle : {64u, 128u}) {
    ReturnUseIndex merged;
    auto alternate = chain;
    alternate.returned_addresses.front().target = 5;
    auto second = select;
    second.forwarded_results.front().target = 6;
    second.unclassified_returns.front().target = 6;
    second.return_selections.front().index.coefficient = middle;
    merged.Observe(4, chain);
    merged.Observe(0, select);
    merged.Observe(1, third);
    merged.Observe(7, alternate);
    merged.Observe(5, second);
    merged.Observe(6, third);
    const auto layouts = std::move(merged).Finish();
    Check(layouts.size() == 5 && layouts[2].target == 3 && layouts[2].sites.size() == 2);
    const auto& common = layouts[2];
    if (middle == 64)
      Check(common.slice_strides == Steps{1024, 64} && common.pointees.size() == 2 &&
            !render(common).empty());
    else
      Check(common.layout == ReturnLayout::kIncompatible && common.slice_strides.empty() &&
            common.pointees.empty() && layouts[4].slice_strides == Steps{128});
  }
  auto header = head;
  header.local_dereferences.front().index = {};
  ReturnUseIndex prefixed;
  prefixed.Observe(0, select);
  prefixed.Observe(1, identity);
  prefixed.Observe(2, third);
  prefixed.Observe(4, header);
  prefixed.Observe(5, Forwarded(table));
  const auto translated = std::move(prefixed).Finish();
  Check(translated.size() == 4 && translated[1].slice_strides == Steps{64} &&
        translated[1].prefix == translated[1].members && translated[1].displacement == 16 &&
        translated[1].pointees == row.pointees && !render(translated[1]).empty());
  Check(translated[3].slice_strides == Steps{1024, 64} && translated[3].pointees == row.pointees &&
        translated[3].prefix == translated[3].members && !render(translated[3]).empty());
  auto nested = Forwarded(table, forward);
  nested.local_address_uses.front().definition = 4;
  nested.local_address_uses.front().index_offset = 8;
  nested.local_address_uses.front().offset = 20;
  nested.local_dereferences = {{0, 4, slot}, {4, 12, slot, forward}, {12, 16, word}};
  row = Summarize({nested});
  Check(row.pointees.size() == 2 && row.pointees[0].slice_strides == Steps{16} && row.pointees[1].in_header);
  Check(render(row).find("usingReturnView5Child1=abcd::native::AddressArray<16,ReturnView5Child1Array>;")
        != std::string::npos);
  chain.local_dereferences.push_back({12, 24, word, {3, 64, false, 8}});
  Check(Summarize({chain}).pointees.size() == 1);
}

struct Memory {
  unsigned reads = 0;
  template <unsigned Bits>
  std::uint64_t load_le(std::uint64_t address, bool stack, bool tagged) {
    Check(Bits == 64 && address == 24 && !stack && tagged);
    ++reads;
    return 128;
  }
  template <unsigned Bits>
  std::uint64_t load_be(std::uint64_t address, bool stack, bool tagged) {
    Check(Bits == 64 && address == 24 && !stack && tagged);
    ++reads;
    return UINT64_MAX;
  }
};

void CheckJoinedReloads() {
  constexpr AddressMember slot{8, 64, true, false, {.address = true}};
  Source source{};
  source.returned_addresses = {{16, 7, 0}, {0, 7, 0}};
  const auto summarize = [&] {
    ReturnUseIndex index;
    index.Observe(3, source);
    auto rows = std::move(index).Finish();
    Check(rows.size() == 1 && rows.front().target == 7);
    return std::move(rows.front());
  };
  source.joined_pointees = {{{0, 16}, {{24, slot, {}}, {36, word, {}}}, {word, slot}}};
  source.local_dereferences = {{24, 28, word, forward}};
  const auto by_register = summarize();
  Check(by_register.sites.size() == 2 && by_register.members == AddressMembers{word, slot} &&
        by_register.pointees.size() == 1 && by_register.pointees[0].stride == 16);
  auto& view = source.joined_pointees.front();
  view.slices = {{{2, 32, true, 1024}, 8}, {{3, 64, false, 128}, 20}};
  for (auto& access : view.accesses) access.index = forward;
  const auto sliced = summarize();
  Check(sliced.slice_strides == Steps{1024, 128} && sliced.stride == 16 &&
        sliced.pointees == by_register.pointees && sliced.members == by_register.members);
  view.slices[0].index.coefficient = 0;
  Check(summarize().layout == ReturnLayout::kIncomplete);
  source.joined_pointees.clear();
  source.reloaded_results = {{20, 0}, {20, 16}, {36, 0}, {36, 16}};
  // Resolve the child first. Its parent is a reload, not either BL.
  source.local_dereferences = {{24, 28, word, forward}, {20, 24, slot}, {36, 40, word}};
  const auto row = summarize();
  Check(row.sites.size() == 2 && row.members == AddressMembers{word, slot} &&
        row.pointees.size() == 1 && row.pointees[0].stride == 16 &&
        row.pointees[0].members == AddressMembers{word});
  source.local_dereferences.clear();
  source.local_address_uses = {{20, 44, 9, Fields(0, {word})}};
  const auto forwarded = summarize();
  Check(forwarded.members == AddressMembers{word} && forwarded.sites.size() == 2);
  // Even a successfully resolved alias is not a physical call.
  auto alias = source;
  alias.reloaded_results.back().call = 20;
  alias.local_dereferences = {{20, 24, word}, {36, 40, total}};
  ReturnUseIndex aliases;
  aliases.Observe(3, alias);
  const auto alias_rows = std::move(aliases).Finish();
  Check(alias_rows.size() == 1 && alias_rows.front().members == AddressMembers{word});
  source.reloaded_results[1].call = 12;
  Check(summarize().layout == ReturnLayout::kIncomplete);
  source.reloaded_results[1].call = 16;
  source.returned_addresses[0].target = 8;
  ReturnUseIndex index;
  index.Observe(3, source);
  const auto mixed = std::move(index).Finish();
  Check(mixed.size() == 2 && mixed[0].layout == ReturnLayout::kIncomplete &&
        mixed[1].layout == ReturnLayout::kIncomplete);
}

void CheckForwardedResults() {
  auto relay = [](std::size_t target, bool tail = false) {
    Source source{};
    source.forwarded_results.push_back({4, target, 0, tail});
    if (!tail) source.unclassified_returns = {{4, target, 0}};
    return source;
  };
  constexpr AddressMember slot{8, 64, true, false, {.address = true}};
  Source consumer{};
  consumer.returned_addresses = {{4, 3, 0}};
  consumer.local_dereferences = {{4, 8, slot}, {8, 12, word, forward}};
  Source independent{};
  independent.returned_addresses = {{4, 1, 0}};
  independent.local_dereferences = {{4, 8, word}};
  // The wrapper itself dereferences the same result. Its one physical
  // site remains direct, while the downstream constraints still travel.
  auto direct = independent;
  direct.forwarded_results.push_back({4, 1, 0, false});
  // Three exits, one producer. Merge the nested pointer layout only once.
  auto exits = direct;
  exits.forwarded_results.push_back({20, 1, 0, true});
  exits.forwarded_results.push_back({12, 1, 0, false});
  exits.unclassified_returns = {{12, 1, 0}};
  auto through = [&](const Source& wrapper) {
    ReturnUseIndex index;
    index.Observe(3, wrapper);
    index.Observe(5, consumer);
    return std::move(index).Finish();
  };
  auto selected = relay(1);
  selected.return_selections = {{forward, 8}};
  const auto array = through(selected);
  Check(array.size() == 2 && array[0].target == 1 && array[0].stride == 16 &&
        array[0].members == AddressMembers{slot} && !array[0].unclassified &&
        array[0].pointees.size() == 1 && !array[0].pointees[0].in_header &&
        array[0].pointees[0].stride == 16 && !array[1].stride);
  auto multiple = selected;
  multiple.return_selections = {{{3, 32, false, 128}, 24}, {forward, 8}};
  const auto nested = through(multiple);
  Check(nested.size() == 2 && nested[0].slice_strides == Steps{128} &&
        nested[0].stride == 16 && nested[0].pointees == array[0].pointees);
  for (auto invalid : {0, 1, 2, 3, 4}) {
    auto broken = selected;
    if (invalid == 0) broken.return_selections.front().index.coefficient = 15;
    if (invalid == 1) broken.return_selections.front().offset = SIZE_MAX;
    if (invalid == 2) broken.forwarded_results.front().tail = true;
    if (invalid == 3) broken.return_selections.push_back({{}, 16});
    if (invalid == 4) broken.return_selections.push_back({{3, 32, false, 8}, 16});
    const auto rejected = through(broken);
    Check(rejected.size() == 1 && rejected.front().target == 3);
  }
  const auto combined = through(exits);
  Check(combined.size() == 2 && combined[0].target == 1 && combined[0].sites.size() == 3 &&
        !combined[0].unclassified && !combined[0].sites[0].forwarded &&
        combined[0].sites[1].definition == 12 && combined[0].sites[1].forwarded &&
        combined[0].sites[2].tail && combined[0].members == AddressMembers{word, slot} &&
        combined[0].pointees.size() == 1 && combined[0].pointees[0].stride == 16);
  for (auto invalid : {0, 1, 2, 3}) {
    auto broken = exits;
    if (invalid == 0) broken.forwarded_results.back().definition = 4;
    if (invalid == 1) broken.forwarded_results[1].target = 2;
    if (invalid == 2) broken.forwarded_results[1].result_register = 1;
    if (invalid == 3) broken.forwarded_results.back().definition = 24;
    const auto isolated = through(broken);
    Check(isolated.size() == 2 && isolated[0].members == AddressMembers{word} &&
          isolated[0].sites.size() == 1 && isolated[0].unclassified == 1);
  }
  for (bool reverse : {false, true}) {
    ReturnUseIndex index;
    if (reverse) index.Observe(5, consumer);
    index.Observe(3, relay(2));
    index.Observe(1, relay(0, true));
    index.Observe(2, direct);
    index.Observe(4, independent);
    if (!reverse) index.Observe(5, consumer);
    const auto rows = std::move(index).Finish();
    Check(rows.size() == 4);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows[i];
      Check(row.target == i && !row.unclassified && row.sites.size() == (i == 1 ? 2 : 1));
      Check(row.sites.front().forwarded == (i == 0 || i == 2) && row.sites.front().tail == (i == 0));
      Check(row.members == (i < 2 ? AddressMembers{word, slot} : AddressMembers{slot}));
      Check(row.pointees.size() == 1 && row.pointees[0].offset == 8 &&
            row.pointees[0].stride == 16 && row.pointees[0].members == AddressMembers{word});
    }
  }
  ReturnUseIndex cycle;
  cycle.Observe(0, consumer);
  cycle.Observe(3, relay(2));
  cycle.Observe(2, relay(3));
  const auto isolated = std::move(cycle).Finish();
  Check(isolated.size() == 1 && isolated.front().target == 3 &&
        isolated.front().unclassified == 1 && isolated.front().sites.size() == 1);

  // A displaced array and an unrelated header observation compose at
  // the producer, without changing the wrapper's own element layout.
  ReturnUseIndex merged;
  const ElementLayout table{1, 16, Fields(0, {total}).members, 16, {}, true};
  merged.Observe(3, Forwarded(table));
  merged.Observe(0, relay(1));
  merged.Observe(4, independent);
  const auto rows = std::move(merged).Finish();
  Check(rows.size() == 2 && rows[0].prefix.empty() && rows[1].prefix == AddressMembers{word} &&
        rows[1].members == AddressMembers{total} && rows[1].displacement == 16 && rows[1].stride == 16);

  ReturnUseIndex conflict;
  consumer.local_dereferences.push_back({4, 16, {8, 32, true, false}});
  conflict.Observe(5, consumer);
  conflict.Observe(3, relay(1));
  conflict.Observe(4, independent);
  const auto rejected = std::move(conflict).Finish();
  Check(rejected.size() == 2 && rejected[1].layout == ReturnLayout::kIncompatible &&
        rejected[0].members == AddressMembers{word} && rejected[0].unclassified == 1);
}

void CheckPointerField() {
  struct Child {
    std::uint64_t address;
    abcd::native::GuestField<32> field_4{address + 4};
  };
  Memory memory;
  const abcd::native::GuestPointerField<Child> slot{24};
  Check(memory.reads == 0);
  const auto a = slot.load_view_le(memory);
  Check(memory.reads == 1 && a.address == 128 && a.field_4.address == 132);
  const auto b = slot.load_view_be(memory);
  Check(memory.reads == 2 && b.address == UINT64_MAX && b.field_4.address == 3);
}

void CheckPrefixView(const ReturnUseSummary& summary) {
  const auto text = CompactView(abcd::arm64::DefineReturnView(
      summary.target, summary.sites.front().result_register, summary.stride, summary.members,
      summary.displacement, summary.prefix, summary.slice_strides));
  const auto view = text.find("structReturnView0{u64address;"
                              "abcd::native::GuestField<64>field_8{address+8ull};};");
  const auto header = text.find("structReturnHeader0{u64address;"
                                "abcd::native::GuestField<32>field_4{address+4ull};};");
  const auto array = text.find("usingReturnArray0=abcd::native::RecordArray<16,ReturnView0,16,ReturnHeader0>;");
  const std::string type = !summary.slice_strides.empty() ? "ReturnSlices0" : "ReturnArray0";
  const auto wrapper = text.find("[[nodiscard]]" + type +
                                 "function_0_view(RegisterState&s){function_0(s);return{s.x0};}");
  Check(view < header && header < array && array < wrapper && wrapper != std::string::npos);
  Check(text.find("function_0(s);") == text.rfind("function_0(s);"));
  if (!summary.slice_strides.empty()) {
    const auto slices = text.find("usingReturnSlices0=abcd::native::AddressArray<" +
                                  std::to_string(summary.slice_strides.front()) + ",ReturnArray0>;");
    Check(array < slices && slices < wrapper);
  } else {
    Check(text.find("ReturnSlices") == std::string::npos);
  }
}

void CheckForwardedArrays() {
  // An indexed parameter translates its fields within the element.
  // The same stride can be observed in a different register or direction.
  auto indexed = Fields(8, {{0, 64, true, false}});
  indexed.index = backward;
  Source direct{};
  direct.returned_addresses = {{0, 0, 0}};
  direct.local_dereferences = {{0, 8, word, forward, 4}};
  const ElementLayout elements{2, 16, Fields(0, {{0, 32, false, true}}).members};
  const auto row = Summarize({Forwarded(indexed), direct, Forwarded(elements)});
  Check(row.layout == ReturnLayout::kArray && row.stride == 16 && row.slice_strides.empty() && !row.displacement &&
        row.prefix.empty() && row.members == AddressMembers{{0, 32, true, true}, total});
  Site(row, 0, 1, 0);
  Site(row, 2, 3, 0);
  Check(indexed.members->front().displacement == 0 && !elements.members->front().read);

  auto rejected = [](const ReturnUseSummary& result, ReturnLayout kind,
                     std::source_location where = std::source_location::current()) {
    Check(result.layout == kind && result.members.empty() && result.prefix.empty() &&
          !result.stride && result.slice_strides.empty() && !result.displacement, where);
  };
  rejected(Summarize({direct, Forwarded(indexed, forward)}), ReturnLayout::kIncompatible);
  const auto equal = Summarize({Forwarded(elements, backward)});
  Check(equal.layout == ReturnLayout::kArray && equal.slice_strides == Steps{16} && equal.stride == 16 &&
        equal.members == *elements.members);
  rejected(Summarize({Forwarded(indexed), Forwarded(Fields(0, {word}))}), ReturnLayout::kIncompatible);
  ++indexed.displacement;  // The translated interval now ends one byte past the stride.
  rejected(Summarize({Forwarded(indexed)}), ReturnLayout::kIncompatible);

  // A positive element origin does not move the element's fields. An
  // unrestricted index is valid until a fixed prefix must be protected.
  ElementLayout shifted{1, 16, Fields(0, {total}).members, 16};
  const auto bare = Summarize({Forwarded(shifted)});
  Check(bare.layout == ReturnLayout::kArray && bare.displacement == 16 && bare.stride == 16 &&
        bare.prefix.empty() && bare.members == AddressMembers{total});
  rejected(Summarize({Forwarded(shifted), direct}), ReturnLayout::kIncompatible);
  auto other = shifted;
  other.displacement += 16;  // Even an exact stride changes the origin.
  rejected(Summarize({Forwarded(shifted), Forwarded(other)}), ReturnLayout::kIncompatible);
  other = shifted;
  other.stride = 32;
  rejected(Summarize({Forwarded(other), Forwarded(shifted)}), ReturnLayout::kIncompatible);

  const ElementLayout first{1, 16, Fields(0, {word}).members, 16, Fields(0, {word}).members, true};
  auto last = shifted;
  last.forward_word_indices = true;
  last.prefix = Fields(0, {{0, 32, false, true}, total}).members;
  const auto combined = Summarize({Forwarded(last), Forwarded(first)});
  Check(combined.layout == ReturnLayout::kArray && combined.stride == 16 && combined.displacement == 16);
  Check(combined.prefix == AddressMembers{{0, 32, true, true}, total});
  Check(combined.members == AddressMembers{word, total});
  Check(!first.prefix->front().write && !last.prefix->front().read);
  // An unbounded source without its own prefix must still veto the union.
  rejected(Summarize({Forwarded(shifted), Forwarded(first)}), ReturnLayout::kIncompatible);
  rejected(Summarize({Forwarded(first), Forwarded(shifted)}), ReturnLayout::kIncompatible);
  last.prefix = Fields(0, {{2, 32, true, false}}).members;
  rejected(Summarize({Forwarded(first), Forwarded(last)}), ReturnLayout::kIncompatible);
  last.prefix = Fields(0, {total}).members;
  auto rendered = last;
  rendered.prefix = Fields(0, {{4, 32, true, false}}).members;
  CheckPrefixView(Summarize({Forwarded(rendered)}));
  last.displacement = 15;
  rejected(Summarize({Forwarded(last)}), ReturnLayout::kIncompatible);

  // The last possible unsigned word subscript must still leave space
  // for the entire final member, including its exclusive end.
  last.displacement = INT64_MAX - 16 - 16LL * UINT32_MAX;
  const auto limit = Summarize({Forwarded(last)});
  Check(limit.layout == ReturnLayout::kArray && limit.displacement == last.displacement &&
        limit.prefix == AddressMembers{total} && limit.members == AddressMembers{total});
  ++last.displacement;
  rejected(Summarize({Forwarded(last)}), ReturnLayout::kIncompatible);
}

void CheckDistributedHeader() {
  Source header{};
  header.returned_addresses = {{0, 0, 0}};
  header.local_dereferences = {{0, 4, {4, 32, true, false}}};
  const auto writer = Forwarded(Fields(4, {{0, 32, false, true}}));
  ElementLayout data{1, 16, Fields(0, {total}).members, 16, {}, true};
  const auto array = Forwarded(data);
  for (const auto& result : {Summarize({header, writer, array}), Summarize({array, writer, header})}) {
    Check(result.layout == ReturnLayout::kArray && result.displacement == 16 &&
          result.stride == 16 && result.prefix == AddressMembers{{4, 32, true, true}} &&
          result.members == AddressMembers{total});
    CheckPrefixView(result);
  }
  auto same = array;
  same.local_dereferences = header.local_dereferences;
  CheckPrefixView(Summarize({same}));
  data.prefix = Fields(0, {word}).members;
  Check(Summarize({header, Forwarded(data)}).prefix == AddressMembers{word, {4, 32, true, false}});

  auto incompatible = [](const ReturnUseSummary& row) {
    Check(row.layout == ReturnLayout::kIncompatible && !row.stride && !row.displacement &&
          row.slice_strides.empty() && row.prefix.empty() && row.members.empty());
  };
  incompatible(Summarize({header, Forwarded(data, forward)}));
  incompatible(Summarize({array, Forwarded(Fields(14, {word}))}));
  incompatible(Summarize({header, array, Forwarded(Fields(6, {word}))}));
  data.forward_word_indices = false;
  data.prefix.reset();
  incompatible(Summarize({Forwarded(data), header}));
  data.forward_word_indices = true;
  data.displacement = INT64_MAX - 15 - 16LL * UINT32_MAX;
  incompatible(Summarize({writer, Forwarded(data)}));
}

void CheckSlices() {
  constexpr AddressIndex outer{1, 32, false, 8};
  constexpr AddressIndex reverse{2, 64, false, 0 - std::uint64_t{8}};
  auto indexed = Fields(8, {{0, 64, true, false}});
  indexed.index = backward;
  const ElementLayout elements{2, 16, Fields(0, {word}).members};
  const auto left = Forwarded(indexed, outer);
  const auto right = Forwarded(elements, reverse);

  // Outer positions can overlap. Only the inner stride bounds fields.
  for (const auto& row : {Summarize({left, right}), Summarize({right, left})}) {
    Check(row.layout == ReturnLayout::kArray && row.slice_strides == Steps{8} && row.stride == 16 &&
          !row.displacement && row.prefix.empty() && row.members == AddressMembers{word, total});
    Site(row, 0, 1, 0);
    Site(row, 1, 2, 0);
  }

  auto conflict = [](const Source& a, const Source& b,
                     std::source_location where = std::source_location::current()) {
    for (const auto& row : {Summarize({a, b}), Summarize({b, a})})
      Check(row.layout == ReturnLayout::kIncompatible && row.slice_strides.empty() && !row.stride &&
            !row.displacement && row.prefix.empty() && row.members.empty(), where);
  };
  conflict(left, Forwarded(indexed));           // Single inner index.
  conflict(left, Forwarded(indexed, forward));  // Outer stride alone differs.
  auto wider = elements;
  wider.stride = 32;
  conflict(right, Forwarded(wider, reverse));   // Inner stride alone differs.
  auto swapped = Fields(0, {word});
  swapped.index = outer;
  const auto transposed = Forwarded(swapped, forward);
  const auto row = Summarize({transposed});
  Check(row.layout == ReturnLayout::kArray && row.slice_strides == Steps{16} && row.stride == 8);
  conflict(left, transposed);

  // The prefix belongs to the selected slice. Only the inner index needs
  // a forward word bound to keep it out of the prefix.
  const ElementLayout prefixed{2, 16, Fields(0, {total}).members, 16,
                               Fields(0, {{4, 32, true, false}}).members, true};
  const auto slice = Forwarded(prefixed, reverse);
  const auto result = Summarize({slice});
  Check(result.layout == ReturnLayout::kArray && result.slice_strides == Steps{8} && result.stride == 16 &&
        result.displacement == 16 && result.prefix == *prefixed.prefix &&
        result.members == AddressMembers{total});
  CheckPrefixView(result);
  // Another caller observes only R + j * 8 + 4. The sign of j has no
  // bearing on the independently bounded inner selector.
  Source header{};
  header.returned_addresses = {{0, 0, 0}};
  header.local_dereferences = {{0, 8, {4, 32, true, false}, reverse, 4}};
  const auto writer = Forwarded(Fields(4, {{0, 32, false, true}}), outer);
  auto bare = prefixed;
  bare.prefix.reset();
  const auto data = Forwarded(bare, outer);
  for (const auto& merged : {Summarize({header, data, writer}), Summarize({writer, data, header}),
                             Summarize({slice, writer})}) {
    Check(merged.prefix == AddressMembers{{4, 32, true, true}} && merged.slice_strides == Steps{8} &&
          merged.stride == 16 && merged.members == AddressMembers{total});
    CheckPrefixView(merged);
  }
  conflict(data, Forwarded(Fields(8, {word}), outer));  // Past the original step.
  conflict(data, Forwarded(Fields(4, {word}), forward));  // Wrong slice stride.
  conflict(slice, Forwarded(Fields(2, {word}), outer));  // Overlapping header fields.
  conflict(data, Forwarded(Fields(0, {word})));  // Absolute, not slice-relative.
  auto short_header = bare;
  short_header.displacement = 6;
  conflict(Forwarded(short_header, outer), header);
  bare.forward_word_indices = false;
  conflict(Forwarded(bare, outer), header);
  auto shifted = prefixed;
  shifted.displacement += 16;
  conflict(slice, Forwarded(shifted, reverse));
  conflict(slice, Forwarded(prefixed));
  auto unbounded = prefixed;
  unbounded.prefix.reset();
  unbounded.forward_word_indices = false;
  conflict(slice, Forwarded(unbounded, outer));
  Source missing{};
  missing.returned_addresses = {{0, 0, 0}};
  const auto partial = Summarize({slice, missing});
  Check(partial.layout == ReturnLayout::kIncomplete && !partial.stride && partial.slice_strides.empty() &&
        !partial.displacement && partial.members.empty() && partial.prefix.empty());
}

void CheckConflicts() {
  ReturnUseIndex index;
  Source first{};
  first.returned_addresses = {{0, 1, 0}, {8, 2, 0}, {16, 3, 0}, {24, 4, 0}};
  first.local_dereferences = {{0, 4, word}, {8, 12, word, {2, 64, false, 4}},
                               {16, 20, word}, {24, 32, total, forward, 28}};
  index.Observe(10, first);
  Source last{};
  last.returned_addresses = {{0, 1, 0}, {12, 2, 0}, {24, 3, 1}, {36, 4, 0}};
  last.local_dereferences = {
      {0, 4, {2, 32, true, false}},  // Partial overlap.
      {24, 28, word}};              // Different result register.
  // The same word at a different stride. No field overlap conflict.
  last.local_address_uses.push_back({12, 20, 26, Fields(0, {word}), {2, 64, false, 8}, 16});
  // A disjoint member starts exactly at the next element after translation.
  last.local_address_uses.push_back({36, 44, 25, Fields(8, {total}), forward, 40});
  index.Observe(5, last);
  const auto rows = std::move(index).Finish();
  Check(rows.size() == 4);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    Check(row.target == i + 1 && row.layout == ReturnLayout::kIncompatible &&
          row.sites.size() == 2 && !row.unclassified);
    Site(row, 0, 5, i * 12, i == 2 ? 1 : 0);
    Site(row, 1, 10, i * 8);
  }
}

void CheckIncomplete() {
  ReturnUseIndex index;
  Source source{};
  source.unclassified_returns = {{0, 11, 0}};
  index.Observe(1, source);
  Check(std::move(index).Finish().empty());

  ReturnUseIndex partial;
  source.returned_addresses = {{4, 11, 0}, {12, 12, 0}, {20, 11, 0}};
  source.local_dereferences = {{4, 8, word}, {12, 16, word}};
  // The fixed read at 12 conflicts with a forwarded array on the same result.
  // The last call at 20 has no matching observation at all.
  source.local_address_uses = {{12, 24, 9, ElementLayout{3, 16,
      std::make_shared<const AddressMembers>(AddressMembers{word, total})}}};
  partial.Observe(2, source);
  const auto rows = std::move(partial).Finish();
  Check(rows.size() == 2 && rows[0].target == 11 && rows[1].target == 12);
  Check(rows[0].layout == ReturnLayout::kIncomplete && rows[0].sites.size() == 2 &&
        rows[0].unclassified == 1);
  Site(rows[0], 0, 2, 4);
  Site(rows[0], 1, 2, 20);
  Check(rows[1].layout == ReturnLayout::kIncompatible && rows[1].sites.size() == 1);
  Site(rows[1], 0, 2, 12);
}

void CheckReturnViews() {
  using abcd::arm64::DefineReturnView;
  Check(DefineReturnView(7, 0, 0, {}).empty());
  Check(DefineReturnView(7, 31, 0, {word}).empty());
  Check(DefineReturnView(7, 0, 0, {{-1, 32, true, false}}).empty());
  Check(DefineReturnView(7, 0, 0, {word, word}).empty());
  Check(DefineReturnView(7, 0, 0, {total, word}).empty());
  Check(DefineReturnView(7, 0, 0, {{0, 64, true, false}, {4, 32, false, true}}).empty());
  Check(DefineReturnView(7, 0, 8, {total}).empty());
  Check(DefineReturnView(7, 0, 16, {word}, 12, {total}).empty());
  Check(DefineReturnView(7, 0, 16, {word}, INT64_MAX).empty());
  Check(DefineReturnView(7, 0, 16, {word}, 24, {total, total}).empty());
  Check(DefineReturnView(7, 0, 16, {{0, 32, false, false}}).empty());
  Check(DefineReturnView(7, 0, 16, {word}, -1).empty());
  Check(DefineReturnView(7, 0, 0, {word}, 8).empty());
  Check(DefineReturnView(7, 0, 0, {word}, 0, {}, Steps{8}).empty());
  Check(DefineReturnView(7, 0, 8, {word}, 0, {}, Steps{16, 0, 32}).empty());
  Check(DefineReturnView(7, 0, 0, {word}, 0, {word}).empty());
  // A byte-aligned interval can still be invalid for GuestField<Bits>.
  Check(DefineReturnView(7, 0, 0, {word, {4, 24, true, false}}).empty());

  Check(DefineReturnView(7, 0, 16, {word}, 24, {{0, 24, true, false}}).empty());
  const auto fixed = CompactView(DefineReturnView(7, 12, 0, {word, total}));
  Check(fixed.find("ReturnArray") == std::string::npos && fixed.find("ReturnHeader") == std::string::npos);
  Check(fixed.find("structReturnView7{u64address;") != std::string::npos);
  Check(fixed.find("abcd::native::GuestField<32>field_0{address};") != std::string::npos);
  Check(fixed.find("abcd::native::GuestField<64>field_8{address+8ull};") != std::string::npos);
  Check(fixed.find("[[nodiscard]]ReturnView7function_7_view(RegisterState&s)") != std::string::npos);
  const auto call = fixed.find("function_7(s);");
  const auto result = fixed.find("s.x12");
  Check(call != std::string::npos && call == fixed.rfind("function_7(s);") &&
        result != std::string::npos && result > call && fixed.find("s.x0") == std::string::npos);

  // A displaced array does not imply an observed header. Keep the offset
  // on the array type, not on the fields or the wrapper's result register.
  const auto shifted = CompactView(DefineReturnView(8, 0, 16, {total}, 24));
  const auto alias = shifted.find("usingReturnArray8=abcd::native::RecordArray<16,ReturnView8,24>;");
  Check(shifted.find("GuestField<64>field_8{address+8ull};") < alias &&
        shifted.find("ReturnHeader") == std::string::npos && shifted.find("ReturnSlices") == std::string::npos);
  const auto wrapper = shifted.find("[[nodiscard]]ReturnArray8function_8_view(RegisterState&s)"
                                    "{function_8(s);return{s.x0};}");
  Check(alias < wrapper && wrapper != std::string::npos);

  // The magnitude of a high-bit step needs an unsigned decimal literal.
  constexpr auto stride = std::uint64_t{1} << 63;
  const auto array = CompactView(DefineReturnView(9, 13, stride, {total}));
  Check(array.find("usingReturnArray9=abcd::native::RecordArray<9223372036854775808ull,ReturnView9>;") !=
        std::string::npos);
  Check(array.find("ReturnHeader") == std::string::npos && array.find("ReturnSlices") == std::string::npos);
  Check(array.find("[[nodiscard]]ReturnArray9function_9_view(RegisterState&s)"
                   "{function_9(s);return{s.x13};}") != std::string::npos);
  const auto slices = CompactView(DefineReturnView(10, 1, 16, {word}, 0, {}, Steps{stride}));
  Check(slices.find("usingReturnArray10=abcd::native::RecordArray<16,ReturnView10>;") != std::string::npos);
  Check(slices.find("usingReturnSlices10=abcd::native::AddressArray<9223372036854775808ull,ReturnArray10>;") !=
        std::string::npos);
  Check(slices.find("[[nodiscard]]ReturnSlices10function_10_view(RegisterState&s)"
                    "{function_10(s);return{s.x1};}") != std::string::npos);
}

void CheckRepeatedCalls() {
  constexpr std::size_t callers = 128, calls = 64;
  ReturnUseIndex index;
  const auto fields = Fields(0, {word, total});
  for (std::size_t caller = callers; caller-- > 0;) {
    Source source{};
    for (std::size_t i = 0; i < calls; ++i) {
      const auto definition = 16 * i;
      source.returned_addresses.push_back({definition, 0, 0});
      source.local_address_uses.push_back({definition, definition + 4, 1, fields});
      source.local_address_uses.push_back({definition, definition + 8, 1, fields});
      source.unclassified_returns.push_back({definition + 12, 0, 0});
    }
    index.Observe(caller + 2, source);
  }
  const auto rows = std::move(index).Finish();
  Check(rows.size() == 1);
  const auto& row = rows.front();
  Check(row.target == 0 && row.layout == ReturnLayout::kFixed && !row.stride &&
        row.members == AddressMembers{word, total} && row.sites.size() == callers * calls &&
        row.unclassified == callers * calls);
  for (std::size_t i = 0; i < row.sites.size(); ++i)
    Site(row, i, 2 + i / calls, 16 * (i % calls));
}
}  // namespace

int main() {
  CheckNestedResults();
  CheckNestedArrays();
  CheckJoinedReloads();
  CheckForwardedResults();
  CheckPointerField();
  CheckFixed();
  CheckArrays();
  CheckForwardedArrays();
  CheckDistributedHeader();
  CheckSlices();
  CheckConflicts();
  CheckIncomplete();
  CheckReturnViews();
  CheckRepeatedCalls();
}
