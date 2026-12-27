// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "address_expression.h"
#include "argument_layouts.h"

#include <limits>
#include <set>
#include <tuple>

namespace quality::subobjects {
// Infer the expected forest only from source call coordinates. A slice
// includes contextual fields, but that does not authorize a local access.
struct Node {
  unsigned base;
  std::int64_t begin, end;
  std::size_t first, count;
  std::optional<std::size_t> parent{};
  std::set<std::int64_t> observed{};
};
using Forest = std::vector<Node>;

inline Forest Nest(Forest candidates) {
  std::ranges::sort(candidates, {}, [](const Node& node) {
    return std::tuple{node.base, node.begin, node.end};
  });
  Forest result;
  // The source catalog is small. Check every overlapping pair rather
  // than depending on the order in which the planner saw the calls.
  for (std::size_t i = 0; i < candidates.size();) {
    auto limit = candidates[i].end;
    auto next = i + 1;
    std::vector<bool> rejected{false};
    while (next < candidates.size() && candidates[next].base == candidates[i].base &&
           candidates[next].begin < limit) {
      const auto& inner = candidates[next];
      rejected.push_back(false);
      for (auto j = i; j < next; ++j) {
        const auto& outer = candidates[j];
        if (inner.begin < outer.end && inner.end > outer.end)
          rejected[j - i] = rejected[next - i] = true;
      }
      limit = std::max(limit, inner.end);
      ++next;
    }
    {
      const auto root = result.size();
      for (auto j = i; j < next; ++j) {
        auto& node = candidates[j];
        bool dependent = false;
        for (auto k = i; k <= j; ++k) {
          if (rejected[k - i] && candidates[k].end >= node.end) dependent = true;
        }
        if (dependent) continue;
        if (result.size() > root && result.back().begin == node.begin) {
          const auto& seen = node.observed;
          result.back().observed.insert(seen.begin(), seen.end());
          continue;
        }
        for (auto k = result.size(); k > root; --k) {
          if (result[k - 1].end >= node.end) {
            node.parent = k - 1;
            break;
          }
        }
        result.push_back(std::move(node));
      }
    }
    i = next;
  }
  return result;
}

inline Forest Expected(const Example& example) {
  Forest candidates;
  for (const auto& edge : argument_layouts::Expectations(example)) {
    const auto& arg = edge.argument;
    if (edge.child.Elements() || edge.child.index.width ||
        arg.displacement <= 0 || edge.child.members.size() < 2)
      continue;
    if (edge.parent.Elements()) {
      if (edge.parent.anchor || !arg.index.width || arg.index.Stride() != edge.parent.element_stride) continue;
    } else if (edge.parent.index != arg.index) continue;
    if (std::ranges::any_of(example.accesses, [&](const Access& access) {
          if (access.base != arg.base) return false;
          const auto index = access.stride ? argument_layouts::AddressIndex{1, 32, false, access.stride}
                                           : argument_layouts::AddressIndex{};
          return index != arg.index;
        })) continue;
    const auto window = argument_layouts::ExpectedWindow(edge);
    // Evaluate every source offset in caller coordinates independently
    // of the production planner's endpoint checks.
    auto members = edge.parent.members;
    const auto delta = edge.parent.anchor;
    if (std::ranges::any_of(members, [delta](const auto& member) {
          using Limits = std::numeric_limits<std::int64_t>;
          return (delta > 0 && member.displacement > Limits::max() - delta) ||
                 (delta < 0 && member.displacement < Limits::min() - delta);
        })) continue;
    for (auto& member : members) member.displacement += delta;
    const auto& last = members[window.first + window.count - 1];
    if (members[window.first].displacement < arg.displacement ||
        last.displacement > std::numeric_limits<std::int64_t>::max() - last.bits / 8) continue;
    if (window.first) {
      const auto& previous = members[window.first - 1];
      if (previous.displacement > arg.displacement - previous.bits / 8) continue;
    }
    Node node{arg.base, arg.displacement, last.displacement + last.bits / 8, window.first, window.count};
    for (std::size_t i = 0; i < window.count; ++i)
      if (window.fields.at(i).at("observed").get<bool>())
        node.observed.insert(members[window.first + i].displacement);
    candidates.push_back(std::move(node));
  }
  return Nest(std::move(candidates));
}

inline string ElementFieldType(const ReadArgument& argument) {
  if (!argument.stride || argument.displacement <= 0 || argument.callee_displacement ||
      argument.callee_stride || argument.members.size() != 1 || argument.members.front().displacement)
    return {};
  return "abcd::native::ElementField<" + std::to_string(argument.displacement) + "," +
         std::to_string(argument.members.front().bits) + ">";
}

inline string FieldBaseType(const ReadArgument& argument) {
  if (!argument.displacement || argument.callee_stride || argument.members.size() != 1 ||
      (argument.displacement < 0 && argument.stride))
    return {};
  const auto& field = argument.members.front();
  const auto base = argument.callee_displacement;
  using Limits = std::numeric_limits<std::int64_t>;
  if ((base > 0 && field.displacement > Limits::max() - base) ||
      (base < 0 && field.displacement < Limits::min() - base) ||
      (argument.displacement > 0 && base + field.displacement == 0)) return {};
  return "abcd::native::FieldBase<" + std::to_string(argument.displacement) + "," +
         std::to_string(base + field.displacement) + "," + std::to_string(field.bits) + ">";
}

// Derive the path from source windows, not the published parent chain.
// A flattened displacement with the same sum is a different view.
inline string InstanceType(const Forest& forest, const ReadArgument& argument) {
  auto it = std::ranges::find_if(forest, [&](const Node& node) {
    return node.base == argument.base && node.begin == argument.displacement;
  });
  if (it == forest.end()) {
    auto type = ElementFieldType(argument);
    return type.empty() ? FieldBaseType(argument) : type;
  }
  string path;
  const Node* node = &*it;
  while (node) {
    const auto* parent = node->parent ? &forest[*node->parent] : nullptr;
    const auto offset = node->begin - (parent ? parent->begin : 0);
    path = std::to_string(offset) + (path.empty() ? "" : "," + path);
    node = parent;
  }
  return "abcd::native::GuestSubobject<" + path + ">";
}

// Build a token-exact witness for the declaration. Coordinates stay
// absolute for initialization, names are relative to the owning node.
inline ChildView ExpectedView(const Example& example, const Forest& forest, unsigned base) {
  ChildView view;
  if (!example.Combined() || !std::ranges::any_of(forest, [=](const Node& n) { return n.base == base; }))
    return view;
  const auto slot = std::to_string(base);
  const auto record = "record" + slot;
  using Owner = std::optional<std::size_t>;
  std::map<std::int64_t, std::pair<unsigned, Owner>> fields;
  string origin;
  for (const auto& access : example.accesses) {
    if (access.base != base) continue;
    origin = access.stride ? "element" + slot + "_address" : "address" + slot;
    Owner owner;
    for (std::size_t i = 0; i < forest.size(); ++i) {
      const auto& node = forest[i];
      if (node.base != base || !node.observed.contains(access.displacement)) continue;
      if (node.observed.size() == node.count || access.displacement == *node.observed.begin() ||
          access.displacement == *node.observed.rbegin()) owner = i;
    }
    fields[access.displacement] = {access.bits, owner};
  }
  if (fields.empty()) return view;
  auto address = [&](std::int64_t offset) {
    return offset ? origin + "+" + std::to_string(offset) + "ull" : origin;
  };
  auto build = [&](auto&& self, Owner owner, const string& path, bool indexed) -> std::pair<string, string> {
    const auto start = owner ? forest[*owner].begin : 0;
    string types = owner || indexed ? "u64address;" : "";
    const auto initializer = [&](std::int64_t offset) -> string {
      if (!indexed) return ";";
      if (offset == start) return "{address};";
      return "{address+" + std::to_string(offset - start) + "ull};";
    };
    string values = owner ? address(start) : "";
    std::map<std::int64_t, std::pair<string, string>> parts;
    for (const auto& [offset, field] : fields) {
      if (field.second != owner) continue;
      const auto name = "field_" + std::to_string(offset - start);
      view.fields[offset] = path + "." + name;
      parts[offset] = {"abcd::native::GuestField<" + std::to_string(field.first) + ">" + name + initializer(offset),
                       "{" + address(offset) + "}"};
    }
    for (std::size_t i = 0; i < forest.size(); ++i) {
      const auto& node = forest[i];
      if (node.base != base || node.parent != owner) continue;
      const auto name = "child_" + std::to_string(node.begin - start);
      const auto child = path + "." + name;
      view.addresses[node.begin] = child + ".address";
      auto [members, initializers] = self(self, i, child, indexed);
      parts[node.begin] = {"struct{" + members + "}" + name + initializer(node.begin), "{" + initializers + "}"};
    }
    for (const auto& item : parts) {
      const auto& [type, value] = item.second;
      types += type;
      if (!values.empty()) values += ",";
      values += value;
    }
    return {types, values};
  };
  const auto [types, values] = build(build, std::nullopt, record, false);
  view.declaration = "conststruct{" + types + "}" + record + "{" + values + "}";
  if (origin.starts_with("element"))
    view.indexed_type = "structInputElement" + slot + "{" + build(build, std::nullopt, record, true).first + "}";
  return view;
}
}  // namespace quality::subobjects
