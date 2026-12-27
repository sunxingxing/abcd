// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "subobject_layout.h"

#include <algorithm>
#include <array>
#include <tuple>

#include "abcd/ir/memory_range.h"

namespace abcd::native::detail {
namespace {
using artifact::SubobjectLayout;
using ir::MemoryRange;

struct Window {
  SubobjectLayout view;
  std::int64_t first_field, end;
  bool dense;
  const ArgumentDefinition* definition;

  auto Key() const { return std::tuple(view.base, view.displacement, end); }
};

// All projections have already passed the member, stride and call checks.
// A second boundary is the actual argument, which can precede the first
// access. Never absorb another field between that boundary and the access.
struct Root {
  const artifact::AddressMembers* fields = nullptr;
  const artifact::AddressIndex* index = nullptr;
  std::uint64_t stride = 0;
  std::int64_t anchor = 0;
};

std::optional<Window> Project(const Root& root,
                              const artifact::AddressArgument& argument,
                              const artifact::ArgumentLayout& edge) {
  const auto start = argument.displacement;
  if (!root.fields || edge.observed_members < 2 || start <= 0) return {};
  // A concrete layout owns one index. A shared element type only owns
  // relative coordinates. Each selecting edge must retain its own index.
  if (root.index) {
    if (*root.index != argument.index) return {};
  } else if (!argument.index.width || !root.stride || argument.index.Stride() != root.stride) {
    return {};
  }
  const auto& fields = *root.fields;
  const auto first = edge.first_member;
  if (first >= fields.size() || edge.member_count > fields.size() - first ||
      edge.member_count < edge.observed_members) return {};
  // A forwarded member list retains the callee's coordinates. Translate
  // only the endpoints we inspect. The view starts at the actual argument,
  // even when another call shifts the first observed field further along.
  const auto position = [&](std::size_t i) {
    return MemoryRange::Shift(root.anchor, fields[i].displacement);
  };
  const auto first_field = position(first);
  if (!first_field || *first_field < start) return {};
  if (first) {
    const auto previous = position(first - 1);
    if (!previous) return {};
    const auto limit = MemoryRange::Shift(*previous, fields[first - 1].bits / 8);
    if (!limit || *limit > start) return {};
  }
  const auto last = first + edge.member_count - 1;
  const auto last_field = position(last);
  if (!last_field) return {};
  const auto end = MemoryRange::Shift(*last_field, fields[last].bits / 8);
  if (!end || *end <= start || (root.stride && static_cast<std::uint64_t>(*end) > root.stride))
    return {};
  return Window{{argument.base, start, first, edge.member_count, {}, false, !root.index},
                *first_field, *end,
                edge.member_count == edge.observed_members, {}};
}

// Open views are nested. A crossing invalidates the suffix rooted at
// the outermost crossed view, including closed descendants. An enclosing
// view still has its own call proof and keeps its disjoint children.
void BuildForest(ControlLayout& layout, std::span<const Window> windows,
                 std::vector<std::size_t>& accepted) {
  std::vector<std::size_t> open;
  auto& views = layout.subobjects;
  auto& uses = layout.subobject_uses;
  for (std::size_t i = 0; i < windows.size();) {
    auto end = windows[i].end;
    const auto base = windows[i].view.base;
    std::int64_t rejected_end = 0;
    open.clear();
    do {
      const auto first = i++;
      const auto& current = windows[first];
      end = std::max(end, current.end);
      while (i < windows.size() && windows[i].Key() == current.Key()) ++i;
      auto view = current.view;
      while (!open.empty() && windows[accepted[open.back()]].end <= view.displacement)
        open.pop_back();
      auto rollback = views.size();
      while (!open.empty()) {
        const auto& parent = windows[accepted[open.back()]];
        if (parent.end >= current.end && parent.view.displacement < view.displacement) break;
        rollback = open.back();
        open.pop_back();
      }
      if (rollback != views.size()) {
        while (!uses.empty() && uses.back().view >= rollback) uses.pop_back();
        views.resize(rollback);
        accepted.resize(rollback);
        rejected_end = current.end;
      }
      // A later overlap can extend the conflict past another ancestor.
      // Do the stack check above even for starts inside the rejected span.
      if (view.displacement < rejected_end) {
        rejected_end = std::max(rejected_end, current.end);
        continue;
      }
      if (!open.empty()) view.parent = open.back();
      auto representative = first;
      for (auto j = first; j < i; ++j) {
        if (windows[j].dense) representative = j;
        const auto* definition = windows[j].definition;
        if (!definition) continue;
        using Origin = ArgumentDefinition::Origin;
        using Kind = SubobjectUse::Kind;
        const bool reloaded = definition->origin == Origin::kReload;
        if (!reloaded && (layout.complete_fields & (1u << base)) &&
            (!view.parent || views[*view.parent].rendered)) {
          uses.push_back({definition->site, views.size(), Kind::kRecord});
          view.rendered = true;
        } else if (definition->origin != Origin::kWriteback) {
          // This exact addition has an immutable, in-scope definition.
          // Name it at its original site, even if a sibling projection
          // shares the same layout. Never borrow the sibling's operand.
          uses.push_back({definition->site, views.size(), reloaded ? Kind::kReload : Kind::kLocal});
        }
      }
      open.push_back(views.size());
      accepted.push_back(representative);
      views.push_back(view);
    } while (i < windows.size() && windows[i].view.base == base &&
             windows[i].view.displacement < end);
  }
}

// Sweep local fields once. Sparse observations certify just the two
// endpoints unless a dense projection covers the same span. The nearest
// dense ancestor still owns a field in a hole of a sparse child.
void AssignFields(ControlLayout& layout, std::span<const Window> windows,
                  std::span<const std::size_t> accepted) {
  struct Active {
    std::size_t view;
    std::optional<std::size_t> dense;
  };
  std::vector<Active> active;
  layout.field_parents.resize(layout.address_fields.size());
  std::size_t next = 0;
  for (std::size_t f = 0; f < layout.address_fields.size(); ++f) {
    const auto& field = layout.address_fields[f];
    while (!active.empty()) {
      const auto& top = windows[accepted[active.back().view]];
      if (top.view.base == field.base && field.displacement < top.end) break;
      active.pop_back();
    }
    while (next < accepted.size()) {
      const auto& view = layout.subobjects[next];
      if (view.base > field.base ||
          (view.base == field.base && view.displacement > field.displacement)) break;
      const auto id = next++;
      const auto& window = windows[accepted[id]];
      if (!view.rendered || view.base != field.base || window.end <= field.displacement) continue;
      std::optional<std::size_t> dense;
      if (window.dense) dense = id;
      else if (!active.empty()) dense = active.back().dense;
      active.push_back({id, dense});
    }
    if (active.empty()) continue;
    const auto& top = active.back();
    const auto& window = windows[accepted[top.view]];
    if (window.first_field == field.displacement ||
        window.end == MemoryRange::Shift(field.displacement, field.bits / 8))
      layout.field_parents[f] = top.view;
    else layout.field_parents[f] = top.dense;
  }
}
// Both outputs are sorted by base. Remove function-local coordinates
// exactly once before the call index shares the immutable type evidence.
void PublishElementSubobjects(ControlLayout& layout, unsigned inherited, unsigned selected) {
  std::size_t next = 0;
  for (auto& element : layout.element_layouts) {
    while (next < layout.subobjects.size() && layout.subobjects[next].base < element.base) ++next;
    const auto begin = next;
    while (next < layout.subobjects.size() && layout.subobjects[next].base == element.base) ++next;
    if (element.base >= 8) continue;
    const auto bit = 1u << element.base;
    if (!(selected & bit)) continue;
    if (begin == next || !layout.subobjects[begin].element_relative) {
      // The local windows crossed or otherwise lost their proof.
      element.subobjects.reset();
      continue;
    }
    if ((inherited & bit) && !element.subobjects) continue;
    auto forest = std::make_shared<artifact::ElementSubobjects>();
    forest->reserve(next - begin);
    for (auto i = begin; i < next; ++i) {
      const auto& view = layout.subobjects[i];
      auto parent = view.parent;
      if (parent) *parent -= begin;
      forest->push_back({view.displacement, view.first_member, view.member_count, parent});
    }
    if (inherited & bit) {
      // Never replace a downstream consensus with the local forest.
      // Keep the SSA instances on this function even for private views.
      element.subobjects = IntersectElementWindows(forest, *element.members, element);
    } else {
      element.subobjects = std::move(forest);
    }
  }
}
}  // namespace

namespace {
// Parents precede children. Dropping a proof also drops its descendants,
// never an unrelated sibling. Allocate only after the first real change.
template<class ProjectWindow>
ElementWindows FilterWindows(const ElementWindows& windows, ProjectWindow project) {
  if (!windows) return {};
  std::shared_ptr<artifact::ElementSubobjects> result;
  std::vector<std::size_t> remap;
  const auto count = windows->size();
  for (std::size_t i = 0; i < count; ++i) {
    const auto& input = (*windows)[i];
    auto node = input;
    bool keep = !input.parent || *input.parent < i;
    if (keep && input.parent && !remap.empty()) {
      node.parent = remap[*input.parent];
      keep = *node.parent != count;
    }
    if (keep) keep = project(input, node.first_member);
    if (!result) {
      if (keep && node.first_member == input.first_member) continue;
      result = std::make_shared<artifact::ElementSubobjects>();
      result->reserve(count);
      result->insert(result->end(), windows->begin(), windows->begin() + i);
    }
    if (!keep && remap.empty()) {
      remap.resize(count, count);
      for (std::size_t j = 0; j < i; ++j) remap[j] = j;
    }
    if (keep) {
      if (!remap.empty()) remap[i] = result->size();
      result->push_back(node);
    }
  }
  if (!result) return windows;
  return result->empty() ? ElementWindows{} : result;
}
}  // namespace

// Each forest has unique starts in increasing order. A parent is identified
// by its matched start, not by its position among unrelated siblings.
ElementWindows IntersectElementWindows(const ElementWindows& windows,
                                       const artifact::AddressMembers& original,
                                       const artifact::ElementLayout& next) {
  if (!next.subobjects || !next.members) return {};
  const auto& other = *next.subobjects;
  const auto& fields = *next.members;
  std::size_t j = 0;
  return FilterWindows(windows, [&](const auto& a, std::size_t&) {
    while (j < other.size() && other[j].displacement < a.displacement) ++j;
    if (j == other.size()) return false;
    const auto& b = other[j];
    if (a.displacement != b.displacement || a.parent.has_value() != b.parent.has_value()) return false;
    if (a.parent && (*b.parent >= j ||
        (*windows)[*a.parent].displacement != other[*b.parent].displacement)) return false;
    return a.member_count && a.member_count == b.member_count &&
           a.first_member < original.size() && a.member_count <= original.size() - a.first_member &&
           b.first_member < fields.size() && b.member_count <= fields.size() - b.first_member &&
           original[a.first_member].displacement == fields[b.first_member].displacement &&
           original[a.first_member + a.member_count - 1].displacement ==
               fields[b.first_member + b.member_count - 1].displacement;
  });
}

ElementWindows RebaseElementWindows(const ElementWindows& windows,
                                    const artifact::AddressMembers& original,
                                    const artifact::AddressMembers& merged) {
  if (merged.size() < original.size()) return {};
  // MergeCallMembers already proved a lossless union of disjoint ranges.
  if (original.size() == merged.size()) return windows;
  std::size_t index = 0;
  return FilterWindows(windows, [&](const auto& child, std::size_t& first) {
    while (index < merged.size() && merged[index].displacement < child.displacement) ++index;
    if (index) {
      const auto& previous = merged[index - 1];
      const auto end = MemoryRange::Shift(previous.displacement, previous.bits / 8);
      if (!end || *end > child.displacement) return false;
    }
    // The same cardinality up to the original last field rules out new
    // interior members, including fields before the first observed access.
    if (!child.member_count || child.first_member >= original.size() ||
        child.member_count > original.size() - child.first_member ||
        child.member_count > merged.size() - index ||
        merged[index + child.member_count - 1].displacement !=
            original[child.first_member + child.member_count - 1].displacement) return false;
    first = index;
    return true;
  });
}

void PlanSubobjects(ControlLayout& layout, std::span<const artifact::AddressArgument> arguments,
                    std::span<const ArgumentDefinition> definitions) {
  std::array<Root, 8> roots{};
  for (const auto& root : layout.parameter_layouts)
    if (root.through_call && root.base < roots.size())
      roots[root.base] = {root.members.get(), &root.index, 0, root.displacement};
  for (const auto& root : layout.element_layouts)
    if (!root.displacement && !root.prefix && root.base < roots.size() &&
        !(layout.complete_fields & (1u << root.base)))
      roots[root.base] = {root.members.get(), nullptr, root.stride};
  std::vector<Window> windows;
  unsigned inherited = 0, selected = 0;
  for (std::size_t i = 0; i < layout.argument_layouts.size(); ++i) {
    const auto& edge = layout.argument_layouts[i];
    const auto& argument = arguments[edge.argument_index];
    if (argument.base >= roots.size()) continue;
    if (edge.elements) {
      inherited |= 1u << argument.base;
      continue;
    }
    auto window = Project(roots[argument.base], argument, edge);
    if (!window) continue;
    if (window->view.element_relative) selected |= 1u << argument.base;
    while (!definitions.empty() && definitions.front().projection < i)
      definitions = definitions.subspan(1);
    if (!definitions.empty() && definitions.front().projection == i)
      window->definition = &definitions.front();
    windows.push_back(*window);
  }
  if (windows.empty()) return;
  std::ranges::sort(windows, {}, &Window::Key);
  std::vector<std::size_t> accepted;
  BuildForest(layout, windows, accepted);
  if (selected) PublishElementSubobjects(layout, inherited, selected);
  auto& uses = layout.subobject_uses;
  if (uses.empty()) return;
  std::ranges::sort(uses, {}, &SubobjectUse::site);
  uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
  if (std::ranges::any_of(layout.subobjects, &SubobjectLayout::rendered))
    AssignFields(layout, windows, accepted);
}
}  // namespace abcd::native::detail
