// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <map>
#include <optional>
#include <string>

#include "abcd/artifact/frontend.h"
#include "abcd/artifact/record_view.h"

namespace abcd::native {
using artifact::record_view::Adjusted;
using artifact::record_view::AppendField;
using artifact::record_view::FieldIdentifier;
using artifact::record_view::FieldType;

// Outer-scope declarations only. Member lists are owned by the sealed
// reading plan and outlive the renderer. Keep the single-view case inline.
class RecordDeclarations {
  using Members = artifact::AddressMembers;
  struct Projection {
    artifact::record_view::Field operator()(const artifact::AddressMember& member) const {
      return {member.displacement, member.bits, member.uses.address};
    }
  };
  using Less = artifact::record_view::Less<Projection>;
  const Members* first_ = nullptr;
  std::string name_;
  std::optional<std::map<const Members*, std::string, Less>> others_;

 public:
  // Null selects a new declaration. An existing spelling is a type
  // alias only and must never replace a load, a slot or an SSA value.
  const std::string* Bind(const Members& members, const std::string& name) {
    if (!first_) {
      first_ = &members;
      name_ = name;
      return nullptr;
    }
    if (!Less{}(first_, &members) && !Less{}(&members, first_)) return &name_;
    if (!others_) others_.emplace();
    const auto [it, fresh] = others_->try_emplace(&members, name);
    return fresh ? nullptr : &it->second;
  }
};
}  // namespace abcd::native
