// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/return_uses.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>

#include "abcd/native/return_view.h"
#include "member_composition.h"

namespace abcd::native {
bool ValidReturnView(std::uint64_t stride, const artifact::AddressMembers& members,
                     std::int64_t displacement, const artifact::AddressMembers& prefix,
                     std::span<const std::uint64_t> slice_strides) {
  const auto ordered = [](const artifact::AddressMembers& fields) {
    std::int64_t end = 0;
    for (const auto& field : fields) {
      if (field.bits != 8 && field.bits != 16 && field.bits != 32 && field.bits != 64) return false;
      const auto range = detail::MemberRange(field, 0, {});
      if (!range || field.displacement < end) return false;
      end = range->end;
    }
    return true;
  };
  if (members.empty() || !ordered(members)) return false;
  if (!stride) return slice_strides.empty() && !displacement && prefix.empty();
  if (std::ranges::find(slice_strides, 0) != slice_strides.end()) return false;
  // A slice translates the header and all elements together. It need not
  // be disjoint from another slice. Only the inner step bounds a field.
  return ordered(prefix) && detail::ElementCoordinatesFit(
      stride, members, displacement, prefix.empty() ? nullptr : &prefix);
}
bool ValidReturnPointees(const artifact::AddressMembers& root,
                         const artifact::AddressMembers& prefix,
                         std::span<const artifact::ReturnPointee> pointees) {
  const auto key = [](const auto& child) {
    return std::tuple{child.parent, child.in_header, child.offset};
  };
  for (std::size_t i = 0; i < pointees.size(); ++i) {
    const auto& child = pointees[i];
    if (child.parent > i || !ValidReturnView(child.stride, child.members, child.displacement,
                                             child.prefix, child.slice_strides)) return false;
    if (i && key(child) <= key(pointees[i - 1])) return false;
    const auto& parent = child.in_header
        ? (child.parent ? pointees[child.parent - 1].prefix : prefix)
        : (child.parent ? pointees[child.parent - 1].members : root);
    const auto field = std::ranges::lower_bound(parent, child.offset, {}, &artifact::AddressMember::displacement);
    if (field == parent.end() || field->displacement != child.offset || field->bits != 64 ||
        !field->read || !field->uses.address) return false;
  }
  return true;
}
}  // namespace abcd::native

namespace abcd::artifact {
namespace {
bool ValidIndex(AddressIndex index) {
  if (!index.width) return !index.coefficient;
  return (index.width == 32 || index.width == 64) && index.Stride();
}
}  // namespace

auto ReturnUseIndex::Group::Coordinates(std::uint64_t stride, std::int64_t displacement,
                                        bool forward, AddressIndex outer) -> Runs& {
  if (!ValidIndex(outer) || (outer.width && !stride)) conflict = true;
  // Fixed accesses are relative to the returned address. Defer classification
  // as a record or header until all consumers have supplied their coordinates.
  if (!stride) {
    fixed_origin = true;
    return prefixes;
  }
  // R + i * step can describe a standalone element or a slice header.
  // Do not constrain an independent inner index with this selector.
  if (!outer.width && !displacement) {
    if (single_stride && single_stride != stride) conflict = true;
    single_stride = stride;
    single_forward_words &= forward;
    return single;
  }
  ArrayCoordinates(stride, displacement, forward, {&outer, std::size_t(outer.width != 0)});
  return runs;
}

void ReturnUseIndex::Group::ArrayCoordinates(std::uint64_t stride, std::int64_t displacement,
                                              bool forward, std::span<const AddressIndex> leading,
                                              std::span<const std::uint64_t> remaining) {
  auto& steps = summary.slice_strides;
  if (summary.stride) {
    if (summary.stride != stride || summary.displacement != displacement ||
        steps.size() != remaining.size() + leading.size() ||
        !std::ranges::equal(std::span(steps).first(leading.size()), leading, {}, {}, &AddressIndex::Stride) ||
        !std::ranges::equal(std::span(steps).last(remaining.size()), remaining))
      conflict = true;
  } else {
    summary.stride = stride;
    summary.displacement = displacement;
    steps.reserve(remaining.size() + leading.size());
    for (auto index : leading) steps.push_back(index.Stride());
    steps.insert(steps.end(), remaining.begin(), remaining.end());
  }
  // Only the inner selector can move an element into its own prefix.
  // The outer selector translates both together, even for reverse steps.
  forward_words &= forward;
}

auto ReturnUseIndex::Group::ObserveIndex(AddressIndex index, AddressIndex outer) -> Runs& {
  if (!ValidIndex(index)) conflict = true;
  return Coordinates(index.Stride(), 0, index.ForwardWord(), outer);
}

void ReturnUseIndex::Group::Forward(const LocalAddressUse& use) {
  // Capture direction and origin before deduplication. Identical member
  // tables can be selected with different index extensions at each site.
  auto append = [](auto& list, const auto& members, std::int64_t offset) {
    if (!list.empty() && list.back().members == members && list.back().displacement == offset)
      return;
    list.push_back({0, offset, {}, members, true});
  };
  if (const auto* shape = std::get_if<ParameterLayout>(&use.layout)) {
    if (!shape->members || shape->members->empty()) {
      incomplete = true;
      return;
    }
    auto& destination = shape->index.width || shape->index.coefficient
                            ? ObserveIndex(shape->index, use.index) : ObserveIndex(use.index);
    if (!conflict) append(destination, shape->members, shape->displacement);
    return;
  }
  const auto& elements = std::get<ElementLayout>(use.layout);
  if (!elements.members || elements.members->empty() || !elements.stride) {
    incomplete = true;
    return;
  }
  auto& destination = Coordinates(elements.stride, elements.displacement,
                                  elements.forward_word_indices, use.index);
  if (elements.prefix && !elements.displacement) conflict = true;
  if (conflict) return;
  // The array anchor is independent of its element-relative fields.
  append(destination, elements.members, 0);
  if (elements.prefix) append(prefixes, elements.prefix, 0);
}

auto ReturnUseIndex::Paths::Child(std::size_t target, std::size_t parent, Slot slot,
                                  std::int64_t offset) -> Group& {
  auto [it, inserted] = children.try_emplace(std::tuple{parent, slot, offset});
  if (inserted) {
    it->second.node = children.size();
    it->second.summary.target = target;
  }
  return it->second;
}

void ReturnUseIndex::Observe(std::size_t caller, const Source& source) {
  for (const auto& use : source.unclassified_returns) ++other_[use.target];
  if (!source.forwarded_results.empty()) {
    std::vector<Forward> sites;
    sites.reserve(source.forwarded_results.size());
    for (const auto& edge : source.forwarded_results) sites.push_back({edge, false, false});
    const auto offset = [](const Forward& link) { return link.edge.definition; };
    if (!std::ranges::is_sorted(sites, {}, offset)) std::ranges::sort(sites, {}, offset);
    const auto& first = sites.front().edge;
    auto mark = [&](const ReturnedAddress& use, bool Forward::*flag) {
      if (use.target != first.target || use.result_register != first.result_register) return;
      const auto it = std::ranges::lower_bound(sites, use.definition, {}, offset);
      if (it != sites.end() && offset(*it) == use.definition) (*it).*flag = true;
    };
    for (const auto& use : source.returned_addresses) mark(use, &Forward::direct);
    for (const auto& use : source.unclassified_returns) mark(use, &Forward::counted);
    // Never propagate just the subset of exits that happened to match.
    const auto& selections = source.return_selections;
    bool complete = std::ranges::all_of(selections, [](const auto& step) {
      return step.offset != SIZE_MAX && step.index.width && ValidIndex(step.index);
    });
    for (std::size_t i = 0; i < sites.size(); ++i) {
      const auto& [edge, direct, counted] = sites[i];
      if (edge.target != first.target || edge.result_register != first.result_register ||
          (edge.tail && !selections.empty()) ||
          (i && edge.definition == offset(sites[i - 1])) ||
          (!edge.tail && !direct && !counted)) {
        complete = false;
        break;
      }
    }
    if (complete) {
      ReturnPath path{std::move(sites), {}};
      path.selections.reserve(selections.size());
      for (const auto& step : selections) path.selections.push_back(step.index);
      forwards_.emplace(caller, std::move(path));
    }
  }
  if (source.returned_addresses.empty()) return;

  // Offsets are local to this function. A forwarded argument names a
  // different target; its defining call owns the return observation.
  struct Origin {
    Group* group;
    bool physical_call = false;
    bool used = false;
  };
  std::unordered_map<std::size_t, Origin> origins;
  origins.reserve(source.returned_addresses.size());
  for (const auto& result : source.returned_addresses) {
    auto& group = groups_[result.target];
    auto& row = group.summary;
    row.target = result.target;
    if (!row.sites.empty() && row.sites.front().result_register != result.result_register)
      group.conflict = true;
    const auto [it, inserted] = origins.emplace(result.definition, Origin{&group, true});
    if (!inserted) {
      if (it->second.group != &group) it->second.group->conflict = group.conflict = true;
      continue;
    }
    row.sites.push_back({caller, result.definition, result.result_register});
  }
  auto joined_group = [&](auto calls, auto offset) -> Group* {
    Group* group = nullptr;
    std::size_t previous = 0;
    for (const auto& item : calls) {
      const auto site = offset(item);
      const auto call = origins.find(site);
      if (call == origins.end() || !call->second.physical_call ||
          (group && (site <= previous || group != call->second.group))) return nullptr;
      group = call->second.group;
      previous = site;
    }
    for (const auto& item : calls) origins.at(offset(item)).used = true;
    return group;
  };
  auto observe_field = [](Group& group, const auto& use, std::span<const AddressIndex> slices = {}) {
    if (slices.empty()) group.ObserveIndex(use.index);
    else if (!ValidIndex(use.index) || !use.index.width) group.conflict = true;
    else group.ArrayCoordinates(use.index.Stride(), 0, use.index.ForwardWord(), slices);
    if (!native::detail::MemberRange(use.member, 0, use.index)) group.conflict = true;
    if (!group.conflict) {
      auto& fields = use.index.width ? group.summary.members : group.summary.prefix;
      fields.push_back(use.member);
    }
  };
  std::vector<AddressIndex> slices;
  for (const auto& view : source.joined_pointees) {
    if ((view.calls.size() < 2 && view.slices.empty()) || view.accesses.empty()) continue;
    slices.clear();
    for (const auto& step : view.slices) {
      if (!step.index.width || !ValidIndex(step.index) || step.offset == SIZE_MAX) break;
      slices.push_back(step.index);
    }
    if (slices.size() != view.slices.size()) continue;
    auto* group = joined_group(std::span(view.calls), std::identity{});
    if (!group) continue;
    for (const auto& access : view.accesses) {
      observe_field(*group, access, slices);
      if (!access.member.uses.address || group->conflict) continue;
      const auto target = group->summary.target;
      const Paths::Slot slot{slices.size() + (access.index.width != 0)};
      auto& child = paths_[target].Child(target, group->node, slot, access.member.displacement);
      origins.emplace(access.offset, Origin{&child});
    }
  }
  // Resolve only links that reach this caller's returned values. Load
  // definitions need not precede consumers in physical block order.
  std::unordered_map<std::size_t, const LocalDereference*> links;
  for (const auto& use : source.local_dereferences) {
    if (!use.member.uses.address || (!use.index.width && use.index_offset) ||
        !native::detail::MemberRange(use.member, 0, use.index)) continue;
    auto [it, unique] = links.emplace(use.offset, &use);
    if (!unique) it->second = nullptr;
  }
  std::vector<const LocalDereference*> chain;
  // A joined reload has one layout but several physical producers. Check
  // the entire relation before crediting any call, then cache the alias.
  auto lookup = [&](std::size_t definition) {
    auto found = origins.find(definition);
    const auto& reloads = source.reloaded_results;
    if (found != origins.end() || reloads.empty()) return found;
    const auto first = std::ranges::lower_bound(reloads, definition, {}, &ReloadedResult::reload);
    if (first == reloads.end() || first->reload != definition) return found;
    auto end = first + 1;
    while (end != reloads.end() && end->reload == definition) ++end;
    if (end == first + 1) {
      const auto call = origins.find(first->call);
      return call != origins.end() && call->second.physical_call ? call : origins.end();
    }
    auto* group = joined_group(std::span(first, end), [](const auto& link) { return link.call; });
    return group ? origins.emplace(definition, Origin{group}).first : origins.end();
  };
  auto resolve = [&](std::size_t definition) {
    auto found = lookup(definition);
    if (found != origins.end() || links.empty()) return found;
    chain.clear();
    while (found == origins.end()) {
      const auto link = links.find(definition);
      if (link == links.end() || !link->second) return origins.end();
      const auto* edge = link->second;
      links.erase(link);  // Consume once. Cycles cannot resolve themselves.
      chain.push_back(edge);
      definition = edge->definition;
      found = lookup(definition);
    }
    auto* parent = found->second.group;
    auto& paths = paths_[parent->summary.target];
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      const Paths::Slot slot{(*it)->index.width != 0};
      parent = &paths.Child(parent->summary.target, parent->node, slot, (*it)->member.displacement);
      found = origins.emplace((*it)->offset, Origin{parent}).first;
    }
    return found;
  };
  for (const auto& use : source.local_dereferences) {
    const auto it = resolve(use.definition);
    if (it == origins.end()) continue;
    it->second.used = true;
    observe_field(*it->second.group, use);
  }
  for (const auto& use : source.local_address_uses) {
    const auto it = resolve(use.definition);
    if (it == origins.end()) continue;
    auto& group = *it->second.group;
    it->second.used = true;
    group.Forward(use);
  }
  for (const auto& [offset, origin] : origins)
    if (!origin.used) origin.group->incomplete = true;
}

namespace {
bool CoalesceDirect(AddressMembers& fields) {
  // Coalesce equal intervals and validate each independent coordinate
  // before combining immutable, translated target runs. The synthetic
  // index is only a stride bound; no caller's physical register escapes.
  if (fields.size() < 2) return true;
  std::ranges::sort(fields, {}, &AddressMember::displacement);
  std::size_t count = 0;
  std::int64_t end = 0;
  for (const auto& field : fields) {
    if (count && fields[count - 1].displacement == field.displacement &&
        fields[count - 1].bits == field.bits) {
      fields[count - 1].Include(field);
      continue;
    }
    if (field.displacement < end) return false;
    end = field.displacement + field.bits / 8;  // MemberRange checked on insertion.
    fields[count++] = field;
  }
  fields.resize(count);
  return true;
}

// The synthetic index bounds each translated interval. Caller registers
// and the direction of each physical computation stay at their use sites.
std::shared_ptr<const AddressMembers> MergeCoordinate(std::vector<ParameterLayout>& runs,
                                                      AddressMembers& direct, std::uint64_t stride) {
  if (!direct.empty()) {
    runs.push_back({0, 0, {}, std::make_shared<const AddressMembers>(std::move(direct)), false});
    direct.clear();
  }
  if (stride)
    for (auto& run : runs) run.index = {0, 64, false, stride};
  return native::detail::MergeCallMembers(runs, 0);
}
}  // namespace

void ReturnUseIndex::Group::FinishLayout() {
  if (sealed) return;
  sealed = true;
  auto& fields = summary.members;
  if (!conflict && (!CoalesceDirect(fields) || !CoalesceDirect(summary.prefix))) conflict = true;
  if (single_stride && !summary.stride) {
    summary.stride = single_stride;
    forward_words = single_forward_words;
    runs.swap(single);
  } else if (!conflict && single_stride) {
    // Translate only single-selector fields that fit both their original
    // element and the prefix of the independently proven inner array.
    if (summary.slice_strides.size() != 1 || single_stride != summary.slice_strides.front() ||
        !forward_words || summary.displacement <= 0) {
      conflict = true;
    } else {
      auto header = MergeCoordinate(single, fields, single_stride);
      if (!header) conflict = true;
      else prefixes.push_back({0, 0, {}, std::move(header), false});
    }
  }
  if (!summary.stride) {
    fields.swap(summary.prefix);
    runs.swap(prefixes);
  } else if (fixed_origin && (!summary.slice_strides.empty() || !forward_words || summary.displacement <= 0)) {
    // A fixed access cannot follow a selected slice or an unbounded index.
    conflict = true;
  }
  if (!conflict && !runs.empty()) {
    const auto merged = MergeCoordinate(runs, fields, summary.stride);
    if (!merged) conflict = true;
    else if (summary.displacement || !prefixes.empty()) {
      const auto prefix = MergeCoordinate(prefixes, summary.prefix, 0);
      if ((!prefixes.empty() && (!prefix || !forward_words)) ||
          !native::detail::ElementCoordinatesFit(
              summary.stride, *merged, summary.displacement, prefix.get()))
        conflict = true;
      else if (prefix) summary.prefix = *prefix;
    }
    if (!conflict) fields = *merged;
  }
  if (conflict || incomplete || fields.empty()) {
    fields.clear();
    summary.displacement = 0;
    summary.prefix.clear();
    summary.stride = 0;
    summary.slice_strides.clear();
    summary.layout = conflict ? ReturnLayout::kIncompatible : ReturnLayout::kIncomplete;
  } else {
    summary.layout = summary.stride ? ReturnLayout::kArray : ReturnLayout::kFixed;
  }
}

void ReturnUseIndex::Paths::Publish(ReturnUseSummary& root) {
  if (root.layout != ReturnLayout::kFixed && root.layout != ReturnLayout::kArray) return;
  // Translate discovery IDs into stable IDs without recursive traversal.
  // A conflict only cuts off its own descendants.
  std::vector<std::size_t> pending{0};
  for (std::size_t parent = 0; parent < pending.size(); ++parent) {
    const auto id = pending[parent];
    const auto stride = parent ? root.pointees[parent - 1].stride : root.stride;
    const auto depth = (parent ? root.pointees[parent - 1].slice_strides : root.slice_strides).size();
    for (auto it = children.lower_bound({id, Slot{SIZE_MAX}, 0});
         it != children.end() && std::get<0>(it->first) == id; ++it) {
      auto& child = it->second;
      child.FinishLayout();
      auto& row = child.summary;
      if (row.layout != ReturnLayout::kFixed && row.layout != ReturnLayout::kArray) continue;
      // A header consumes all slice selectors but not the element index.
      const auto slot = std::get<1>(it->first);
      const bool header = stride && slot.indices == depth;
      root.pointees.push_back({parent, std::get<2>(it->first), std::move(row.members),
                               header, row.stride, row.displacement, std::move(row.prefix),
                               std::move(row.slice_strides)});
      pending.push_back(child.node);
    }
  }
}

// Transfer only the coalesced constraints, not every upstream observation.
// A fixed record may still become a header in the receiving group.
void ReturnUseIndex::Group::Include(const Group& source, std::span<const AddressIndex> selections) {
  const auto& row = source.summary;
  conflict |= row.layout == ReturnLayout::kIncompatible;
  incomplete |= row.layout == ReturnLayout::kIncomplete;
  if (conflict || incomplete) return;
  auto stride = row.stride;
  auto forward = source.forward_words;
  // A fixed result consumes its nearest selector as the element step.
  // For a downstream array every new step selects a whole slice.
  if (!stride && !selections.empty()) {
    stride = selections.back().Stride();
    forward = selections.back().ForwardWord();
    selections = selections.first(selections.size() - 1);
  }
  if (selections.empty() && row.slice_strides.empty() && !row.displacement) {
    Coordinates(stride, 0, forward, {});
    auto& out = stride ? summary.members : summary.prefix;
    out.insert(out.end(), row.members.begin(), row.members.end());
    return;
  }
  ArrayCoordinates(stride, row.displacement, forward, selections, row.slice_strides);
  runs.push_back({0, 0, {}, std::make_shared<const AddressMembers>(row.members), false});
  summary.prefix.insert(summary.prefix.end(), row.prefix.begin(), row.prefix.end());
}

void ReturnUseIndex::Paths::Include(std::size_t target, Paths& source, std::size_t depth) {
  // Parent IDs precede their children and the map is ordered by parent.
  std::vector<std::size_t> ids(source.children.size() + 1);
  for (auto& [key, group] : source.children) {
    const auto& [parent, slot, offset] = key;
    // Only the root address acquired another selector. A pointer load
    // starts an independent coordinate space for all its descendants.
    auto translated = slot;
    if (!parent) translated.indices += depth;
    auto& child = Child(target, ids[parent], translated, offset);
    ids[group.node] = child.node;
    group.FinishLayout();
    child.Include(group);
  }
}

void ReturnUseIndex::PropagateReturns() {
  if (forwards_.empty() || groups_.empty()) return;
  std::unordered_map<std::size_t, std::size_t> incoming;
  for (const auto& [caller, path] : forwards_) ++incoming[path.sites.front().edge.target];
  std::vector<std::size_t> ready;
  for (const auto& [caller, link] : forwards_)
    if (!incoming.contains(caller)) ready.push_back(caller);
  // Out-degree is at most one. A remaining cycle has no independently
  // proven return origin, so no edge within it contributes evidence.
  while (!ready.empty()) {
    const auto caller = ready.back();
    ready.pop_back();
    const auto& [sites, selections] = forwards_.at(caller);
    const auto& edge = sites.front().edge;
    if (!--incoming.at(edge.target) && forwards_.contains(edge.target)) ready.push_back(edge.target);
    const auto from = groups_.find(caller);
    if (from == groups_.end()) continue;
    auto& source = from->second;
    source.FinishLayout();
    if (source.summary.members.empty() || source.summary.sites.empty() ||
        source.summary.sites.front().result_register != edge.result_register) continue;
    // A fixed record must fit one element. An independent inner array
    // keeps its own bound and all intervening selectors.
    if (!selections.empty() && !source.summary.stride &&
        !native::detail::MemberRange(source.summary.members.back(), 0, selections.back())) continue;
    auto& dest = groups_[edge.target];
    auto& row = dest.summary;
    row.target = edge.target;
    if (!row.sites.empty() && row.sites.front().result_register != edge.result_register)
      dest.conflict = true;
    for (const auto& [site, direct, counted] : sites) {
      if (direct) continue;
      row.sites.push_back({caller, site.definition, site.result_register, true, site.tail});
      if (counted) --other_.at(edge.target);
    }
    dest.Include(source, selections);
    if (const auto it = paths_.find(caller); it != paths_.end()) {
      auto& paths = it->second;
      paths_[edge.target].Include(edge.target, paths, selections.size());
    }
  }
}

std::vector<ReturnUseSummary> ReturnUseIndex::Finish() && {
  PropagateReturns();
  std::vector<ReturnUseSummary> result;
  result.reserve(groups_.size());
  for (auto& [target, group] : groups_) {
    auto& row = group.summary;
    if (row.sites.empty()) continue;
    if (auto it = other_.find(target); it != other_.end()) row.unclassified = it->second;
    const auto key = [](const auto& site) {
      return std::pair{site.caller, site.definition};
    };
    if (!std::ranges::is_sorted(row.sites, {}, key)) std::ranges::sort(row.sites, {}, key);
    group.FinishLayout();
    if (auto paths = paths_.find(target); paths != paths_.end()) paths->second.Publish(row);
    result.push_back(std::move(row));
  }
  std::ranges::sort(result, {}, &ReturnUseSummary::target);
  return result;
}
}  // namespace abcd::artifact
