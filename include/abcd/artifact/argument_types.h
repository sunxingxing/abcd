// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <limits>
#include <span>
#include <utility>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// A path through published call arguments from one artifact snapshot.
// Narrow the original slice at each transfer. Neither the slice nor a
// field type carries a memory effect, index identity or object extent.
class ArgumentTypes {
 public:
  struct Field {
    std::int64_t displacement;
    unsigned bits;
    bool operator==(const Field&) const = default;
  };

  static std::optional<ArgumentTypes> Project(const Source& caller, std::size_t projection) {
    return Select(caller, projection, nullptr);
  }

  // Supply the Source for this target and the next outgoing projection.
  // The same receiver can have different contexts at two call sites.
  std::optional<ArgumentTypes> Follow(std::size_t function, const Source& receiver,
                                      std::size_t projection) const {
    if (function != edge_.target) return {};
    return Select(receiver, projection, this);
  }

  std::size_t Size() const { return edge_.member_count; }
  std::optional<Field> At(std::size_t index) const {
    if (index >= Size()) return {};
    const auto& item = (*members_)[edge_.first_member + index];
    return Field{Coordinate(item), item.bits};
  }

 private:
  using Storage = std::shared_ptr<const AddressMembers>;
  ArgumentTypes(Storage owner, ArgumentLayout edge, unsigned slot)
      : members_(std::move(owner)), edge_(edge), slot_(slot) {}

  // Ordered offsets can straddle zero. Use an unsigned distance so even
  // the difference of INT64_MAX and INT64_MIN is representable.
  std::uint64_t Distance(const AddressMember& item) const {
    return std::uint64_t(item.displacement) - std::uint64_t((*members_)[edge_.first_member].displacement);
  }
  std::int64_t Coordinate(const AddressMember& item) const {
    return static_cast<std::int64_t>(std::uint64_t(edge_.first_displacement) + Distance(item));
  }

  std::optional<std::size_t> Find(const AddressMember& member) const {
    auto window = std::span(*members_).subspan(edge_.first_member, Size());
    auto offset = [this](const auto& item) { return Coordinate(item); };
    const auto it = std::ranges::lower_bound(window, member.displacement, {}, offset);
    if (it == window.end() || offset(*it) != member.displacement || it->bits != member.bits) return {};
    return edge_.first_member + (it - window.begin());
  }

  static std::optional<ArgumentTypes> Select(const Source& caller, std::size_t projection,
                                              const ArgumentTypes* incoming) {
    if (projection >= caller.argument_layouts.size()) return {};
    auto edge = caller.argument_layouts[projection];
    if (edge.argument_index >= caller.address_arguments.size() || !edge.observed_members ||
        edge.observed_members > edge.member_count) return {};
    const auto& argument = caller.address_arguments[edge.argument_index];
    const auto base = argument.base;
    if (incoming && incoming->slot_ != base) return {};
    const auto position = std::ranges::find(caller.parameter_layouts, base, &ParameterLayout::base);
    const auto element = std::ranges::find(caller.element_layouts, base, &ElementLayout::base);
    const bool elements = element != caller.element_layouts.end();
    if (elements == (position != caller.parameter_layouts.end())) return {};
    const auto& members = elements ? element->members : position->members;
    if (!members || edge.first_member >= members->size() ||
        edge.member_count > members->size() - edge.first_member) return {};
    if (incoming) {
      const auto& previous = incoming->edge_;
      const auto origin = elements ? element->displacement : position->displacement;
      if (previous.elements != elements || previous.displacement != origin ||
          previous.observed_members != members->size() ||
          previous.first_displacement != members->front().displacement) return {};
      // Equal counts imply exactly the receiving observations. Otherwise
      // retain only contextual fields inside the next two endpoints.
      if (incoming->Size() == members->size()) {
        edge.first_member += previous.first_member;
      } else {
        const auto first = incoming->Find((*members)[edge.first_member]);
        const auto last = incoming->Find((*members)[edge.first_member + edge.member_count - 1]);
        if (!first || !last || *last < *first || *last - *first + 1 < edge.member_count) return {};
        edge.first_member = *first;
        edge.member_count = *last - *first + 1;
      }
    }
    ArgumentTypes result(incoming ? incoming->members_ : members, edge, argument.argument);
    const auto& last = (*result.members_)[edge.first_member + edge.member_count - 1];
    const auto limit = std::uint64_t(std::numeric_limits<std::int64_t>::max());
    if (result.Distance(last) > limit - std::uint64_t(edge.first_displacement)) return {};
    return result;
  }

  Storage members_;
  ArgumentLayout edge_;
  unsigned slot_;
};
}  // namespace abcd::artifact
