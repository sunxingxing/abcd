// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <compare>
#include <cstdint>
#include <string>

namespace abcd::artifact::record_view {
// Only the emitted relative field declaration participates in type identity.
// Each use retains its own effects, signed extensions and guest address.
struct Field {
  std::int64_t offset;
  unsigned bits;
  bool address;
  auto operator<=>(const Field&) const = default;
};

// Borrow immutable member lists only for the duration of one projection.
// A structural comparison, not a hash or a physical slot, decides reuse.
template<class Project>
struct Less {
  template<class Members>
  bool operator()(const Members* left, const Members* right) const {
    if (left == right) return false;
    if (left->size() != right->size()) return left->size() < right->size();
    return std::lexicographical_compare(left->begin(), left->end(), right->begin(), right->end(),
        [](const auto& a, const auto& b) { return Project{}(a) < Project{}(b); });
  }
};

// Reading projections can expose a common set of fields even if one
// consumer also observes interior members. Borrow a real declaration,
// never synthesize a union or infer the extent of the underlying object.
// Both projections must have ordered, distinct displacements.
template<class Project, class Members>
bool ContainsView(const Members& whole, const Members& view) {
  if (view.size() < 2 || whole.size() < view.size()) return false;
  auto next = view.begin();
  std::int64_t previous{};
  for (auto it = whole.begin(); it != whole.end(); ++it) {
    const auto field = Project{}(*it);
    if (it != whole.begin() && field.offset <= previous) return false;
    previous = field.offset;
    if (next != view.end() && field == Project{}(*next)) ++next;
  }
  return next == view.end();
}

inline std::string Adjusted(std::string base, std::int64_t delta) {
  if (!delta) return base;
  base += delta < 0 ? " - " : " + ";
  base += std::to_string(delta < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(delta)
                                   : static_cast<std::uint64_t>(delta));
  base += "ull";
  return base;
}

inline std::string FieldType(unsigned bits, bool address) {
  if (address && bits == 64) return "abcd::native::GuestAddressField";
  return "abcd::native::GuestField<" + std::to_string(bits) + ">";
}

inline std::string FieldIdentifier(std::int64_t offset) {
  if (offset < 0) return "field_minus_" + std::to_string(0 - static_cast<std::uint64_t>(offset));
  return "field_" + std::to_string(offset);
}

inline void AppendField(std::string& body, unsigned bits, std::int64_t offset,
                        bool relative, bool address = false) {
  body += FieldType(bits, address) + " " + FieldIdentifier(offset);
  if (relative) body += "{" + Adjusted("address", offset) + "}";
  body += ";\n";
}
}  // namespace abcd::artifact::record_view
