// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "cli_fixture.h"
#include "abcd/artifact/argument_types.h"

#include <algorithm>
#include <map>
#include <memory>

namespace quality::argument_layouts {
using abcd::artifact::AddressArgument;
using abcd::artifact::AddressIndex;
using abcd::artifact::AddressMembers;
using abcd::artifact::ArgumentLayout;
using abcd::artifact::Source;

// All coordinates and member lists here come from the source catalog.
// A concrete position can itself have an index. Only the element type
// lacks a unique position and uses a stride instead of that index.
struct Shape {
  const AddressMembers& members;
  std::int64_t anchor = 0;
  AddressIndex index{};
  std::uint64_t element_stride = 0;

  bool Elements() const { return element_stride != 0; }

  bool Matches(const Source& source, unsigned base) const {
    unsigned count = 0;
    bool match = false;
    for (const auto& layout : source.parameter_layouts) {
      if (layout.base != base) continue;
      ++count;
      match = !Elements() && layout.displacement == anchor && layout.index == index &&
              layout.members && *layout.members == members;
    }
    for (const auto& layout : source.element_layouts) {
      if (layout.base != base) continue;
      ++count;
      match = Elements() && layout.displacement == anchor && layout.stride == element_stride &&
              layout.members && *layout.members == members;
    }
    return count == 1 && match;
  }
};

struct Edge {
  string target;
  AddressArgument argument;  // Offset filled from the independently linked transfer.
  Shape parent, child;
};

inline std::vector<Edge> Expectations(const Example& example) {
  std::vector<Edge> edges;
  auto read = [&](const ReadArgument& call, Shape parent) {
    const auto child_index = call.callee_stride ? AddressIndex{1, 32, false, call.callee_stride} : AddressIndex{};
    edges.push_back({call.target, {0, call.slot, call.base, call.displacement, call.Index(),
                                  true, call.write, bool(call.callee_stride)},
                     parent, {call.members, call.callee_displacement, child_index}});
  };
  if (example.read_argument) {
    const auto& call = *example.read_argument;
    auto index = call.Index();
    if (call.callee_stride) index = {1, 32, false, call.callee_stride};
    if (example.Combined()) read(call, {example.combined_members, 0, index});
    else read(call, {call.members, call.displacement + call.callee_displacement, index});
  } else if (example.read_pair) {
    const auto& pair = *example.read_pair;
    for (const auto& call : pair.calls) {
      if (pair.IndependentElements()) read(call, {pair.element_members, 0, {}, call.stride});
      else read(call, {pair.members, 0, call.Index()});
    }
  } else if (example.element_forward) {
    const auto& forward = *example.element_forward;
    const auto [anchor, hop] = example.projection.value_or(ElementProjection{});
    edges.push_back({example.stateful_call->symbol, {0, forward.slot, forward.base, hop, {}, true, false, true},
                     {forward.members, anchor, {}, forward.stride},
                     {forward.members, std::int64_t{anchor} - hop, {}, forward.stride}});
  }
  return edges;
}

// Locate each observed source field by exact coordinates and width. The
// enclosing slice includes unobserved gaps only when a parent field is
// actually present there. No read/write direction travels with the slice.
struct Window {
  std::size_t first = 0, count = 0, observed = 0;
  Json fields = Json::array();
};

inline Window ExpectedWindow(const Edge& edge) {
  Window result;
  const auto& parent = edge.parent.members;
  const auto& child = edge.child.members;
  const auto shift = edge.parent.anchor - edge.argument.displacement - edge.child.anchor;
  for (std::size_t i = 0; i < parent.size() && result.observed < child.size(); ++i) {
    const auto offset = parent[i].displacement + shift;
    const auto& wanted = child[result.observed];
    const bool observed = offset == wanted.displacement && parent[i].bits == wanted.bits;
    if (!result.observed && !observed) continue;
    if (!result.observed) result.first = i;
    result.fields.push_back({{"displacement", offset}, {"bits", parent[i].bits}, {"observed", observed}});
    result.observed += observed;
    ++result.count;
  }
  cli_fixture::Require(result.observed && result.observed == child.size(),
                       "inconsistent source field coordinates for " + edge.target);
  return result;
}

struct Match {
  bool site = false, parent = false, child = false, anchor = false, slice = false, observations = false;
  bool Complete() const { return site && parent && child && anchor && slice && observations; }
};

inline Match Inspect(const Edge& edge, const Window& window, const Source* caller,
                     const std::optional<CallTarget>& linked) {
  Match match;
  if (!caller || !linked || !linked->callee) return match;
  auto expected = edge.argument;
  expected.offset = linked->offset;
  const auto slot = expected.argument;
  const auto& callee = *linked->callee;
  match.parent = edge.parent.Matches(*caller, expected.base);
  match.child = edge.child.Matches(callee, slot);
  const auto bit = std::uint32_t{1} << slot;
  if ((callee.stateful_references & bit) || std::ranges::any_of(caller->stateful_calls, [&](const auto& call) {
        return call.offset == linked->offset && (call.references & bit);
      })) return match;
  std::optional<std::size_t> argument;
  for (std::size_t i = 0; i < caller->address_arguments.size(); ++i) {
    const auto& actual = caller->address_arguments[i];
    if (actual.offset != linked->offset || actual.argument != slot) continue;
    if (argument || actual != expected) return match;
    argument = i;
  }
  if (!argument) return match;
  const ArgumentLayout* record = nullptr;
  for (const auto& layout : caller->argument_layouts) {
    if (layout.argument_index != *argument) continue;
    if (record) return match;
    record = &layout;
  }
  if (!record || record->target != linked->index) return match;
  match.site = true;
  match.child &= record->elements == edge.child.Elements();
  match.anchor = record->displacement == edge.child.anchor;
  // Compare indices before ever slicing. Malformed publications must not
  // be able to index the parent, wrap an end offset or move the denominator.
  match.slice = record->first_member == window.first && record->member_count == window.count;
  const auto types = abcd::artifact::ArgumentTypes::Project(
      *caller, static_cast<std::size_t>(record - caller->argument_layouts.data()));
  match.slice &= types && types->Size() == window.count;
  for (std::size_t i = 0; match.slice && i < window.count; ++i) {
    const auto field = types->At(i);
    match.slice = field && field->displacement == window.fields.at(i).at("displacement") &&
                  field->bits == window.fields.at(i).at("bits");
  }
  match.observations = record->observed_members == window.observed;
  // An extra contextual member must not appear as a new local access at
  // the callee. Check its own coordinates, independently of the slice.
  if (window.count > window.observed && !edge.child.Elements()) {
    for (const auto& field : callee.address_fields) {
      if (field.base != slot || field.index != edge.child.index) continue;
      const bool known = std::ranges::any_of(edge.child.members, [&](const auto& member) {
        return field.displacement == edge.child.anchor + member.displacement && field.bits == member.bits &&
               (!field.loads || member.read) && (!field.stores || member.write);
      });
      if (!known) match.observations = false;
    }
  }
  return match;
}

struct Hop {
  string target;
  unsigned base, slot;
  bool elements, matched;
};
using Paths = std::map<string, std::vector<Hop>>;

// Follow the source edges even when an intermediate symbol was refused.
// Each branch through a multi-call node has its own terminal observation.
inline void Trace(const Paths& paths, const Hop& hop, std::vector<string>& path, bool matched, Json& results) {
  cli_fixture::Require(std::ranges::find(path, hop.target) == path.end(), "cyclic source call fixture");
  path.push_back(hop.target);
  matched &= hop.matched;
  bool leaf = true;
  for (const auto& next : paths.at(hop.target)) {
    if (next.base != hop.slot) continue;
    leaf = false;
    Trace(paths, next, path, matched, results);
  }
  if (leaf && path.size() > 2) results.push_back({{"symbols", path}, {"matched", matched}});
  path.pop_back();
}

inline void CheckScoring() {
  using cli_fixture::Require;
  const AddressMembers parent{{0, 64, true, false}, {8, 32, true, false}, {12, 32, false, true},
                              {16, 64, true, false}, {24, 32, true, false}};
  const AddressMembers child{{0, 32, true, false}, {8, 64, true, false}};
  // The callee anchor is negative. The field at parent offset 12 is
  // contextual only. Neither the prefix nor the trailing field is included.
  const Edge edge{"inner", {0, 0, 1, 16, {2, 32, false, 32}, true, false, false},
                  {parent, 0, {}, 32}, {child, -8}};
  const auto window = ExpectedWindow(edge);
  Require(window.first == 1 && window.count == 3 && window.observed == 2 &&
          window.fields.at(1).at("displacement") == 4 && window.fields.at(1).at("observed") == false,
          "incorrect source member interval");
  Source caller{}, callee{};
  caller.element_layouts.push_back({1, 32, std::make_shared<const AddressMembers>(parent)});
  callee.parameter_layouts.push_back({0, -8, {}, std::make_shared<const AddressMembers>(child), false});
  caller.address_arguments.push_back({4, 0, 2, 8, {}, true, false, false});
  caller.address_arguments.push_back(edge.argument);
  caller.address_arguments.back().offset = 12;
  const CallTarget target{3, false, 12, false, &callee};
  const ArgumentLayout valid{1, 3, -8, 1, 3, 2, false};
  caller.argument_layouts.push_back(valid);
  auto matches = [&] { return Inspect(edge, window, &caller, target).Complete(); };
  Require(matches(), "valid element-to-parameter projection rejected");
  // A second call to the same function sees only the two observed fields.
  // The records deliberately run in the opposite order to the arguments.
  const Edge other{"inner", caller.address_arguments.front(), {child}, {child, -8}};
  const auto plain = ExpectedWindow(other);
  const CallTarget earlier{3, false, 4, false, &callee};
  caller.parameter_layouts.push_back({2, 0, {}, callee.parameter_layouts.front().members, true});
  caller.argument_layouts.push_back({0, 3, -8, 0, 2, 2, false});
  auto earlier_matches = [&] { return Inspect(other, plain, &caller, earlier).Complete(); };
  Require(earlier_matches() && matches(), "same-target call sites conflated");
  caller.argument_layouts.back().member_count = 3;
  Require(!earlier_matches() && matches(), "one site's context leaked into its sibling");
  caller.argument_layouts.pop_back();
  caller.parameter_layouts.clear();
  auto reject = [&](auto change) {
    auto& record = caller.argument_layouts.front();
    change(record);
    Require(!matches(), "invalid argument projection credited");
    record = valid;
  };
  reject([](auto& r) { r.argument_index = 0; });
  reject([](auto& r) { ++r.target; });
  reject([](auto& r) { r.displacement = 8; });
  reject([](auto& r) { r.first_member = 0; });
  reject([](auto& r) { ++r.first_displacement; });
  reject([](auto& r) { r.member_count = 2; });
  reject([](auto& r) { r.member_count = 4; });
  reject([](auto& r) { r.observed_members = 3; });
  reject([](auto& r) { r.elements = true; });
  caller.argument_layouts.push_back(valid);
  Require(!matches(), "duplicate layout credited");
  caller.argument_layouts.pop_back();
  callee.stateful_references = 1;
  Require(!matches(), "reference argument credited");
  callee.stateful_references = 0;
  caller.stateful_calls.push_back({12, 3, {}, 1, false, false});
  Require(!matches(), "reference at the call site credited");
  caller.stateful_calls.clear();
  caller.parameter_layouts.push_back({1, 0, {}, caller.element_layouts.front().members, true});
  Require(!matches(), "ambiguous parent credited");
  caller.parameter_layouts.clear();
  const auto original = callee.parameter_layouts.front().members;
  auto inflated = child;
  inflated.insert(inflated.begin() + 1, abcd::artifact::AddressMember{4, 32, false, true});
  callee.parameter_layouts.front().members = std::make_shared<const AddressMembers>(inflated);
  Require(!matches(), "context fields credited as observed");
  callee.parameter_layouts.front().members = original;
  callee.address_fields.push_back({0, 32, -4, 0, 1});
  Require(!matches(), "context field became a local write");
  callee.address_fields.clear();
  Require(matches(), "independent projection evidence was modified");
  caller.argument_layouts.clear();
  Require(!matches(), "missing layout credited");

  const Paths paths{{"outer", {{"inner", 0, 1, false, true}}},
                    {"inner", {{"left", 1, 0, false, true}, {"right", 1, 0, false, false}}},
                    {"left", {}}, {"right", {}}};
  std::vector<string> path{"outer"};
  auto results = Json::array();
  Trace(paths, paths.at("outer").front(), path, true, results);
  Require(results.size() == 2 && results.at(0).at("matched") == true && results.at(1).at("matched") == false,
          "a missing branch must only invalidate its own path");
}
}  // namespace quality::argument_layouts
