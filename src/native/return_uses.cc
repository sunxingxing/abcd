// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/return_uses.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>

#include "member_composition.h"

namespace abcd::artifact {
void ReturnUseIndex::Group::UseStride(std::uint64_t stride) {
  if (coordinates && summary.stride != stride) conflict = true;
  coordinates = true;
  summary.stride = stride;
}

void ReturnUseIndex::Observe(std::size_t caller, const Source& source) {
  for (const auto& use : source.unclassified_returns) ++other_[use.target];
  if (source.returned_addresses.empty()) return;

  // Offsets are local to this function. A forwarded argument names a
  // different target; its defining call owns the return observation.
  struct Origin {
    Group* group;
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
    const auto [it, inserted] = origins.emplace(result.definition, Origin{&group});
    if (!inserted) {
      if (it->second.group != &group) it->second.group->conflict = group.conflict = true;
      continue;
    }
    row.sites.push_back({caller, result.definition, result.result_register});
  }
  for (const auto& use : source.local_dereferences) {
    const auto it = origins.find(use.definition);
    if (it == origins.end()) continue;
    auto& group = *it->second.group;
    it->second.used = true;
    group.UseStride(use.index.Stride());
    if (!native::detail::MemberRange(use.member, 0, use.index)) group.conflict = true;
    if (!group.conflict) group.summary.members.push_back(use.member);
  }
  for (const auto& use : source.local_address_uses) {
    const auto it = origins.find(use.definition);
    if (it == origins.end()) continue;
    auto& group = *it->second.group;
    it->second.used = true;
    const auto* shape = std::get_if<ParameterLayout>(&use.layout);
    if (!shape || shape->index.width || !shape->members || shape->members->empty()) {
      group.incomplete = true;
      continue;
    }
    group.UseStride(use.index.Stride());
    if (group.conflict) continue;
    // Adjacent uses of the same immutable callee table still count as
    // separate sites. Their identical interval run contributes only once.
    auto& runs = group.runs;
    if (!runs.empty() && runs.back().members == shape->members &&
        runs.back().displacement == shape->displacement) continue;
    runs.push_back({0, shape->displacement, {}, shape->members, true});
  }
  for (const auto& [offset, origin] : origins)
    if (!origin.used) origin.group->incomplete = true;
}

void ReturnUseIndex::Group::FinishLayout() {
  // Coalesce equal intervals and validate each independent coordinate
  // before combining immutable, translated target runs. The synthetic
  // index is only a stride bound; no caller's physical register escapes.
  auto& fields = summary.members;
  std::ranges::sort(fields, {}, &AddressMember::displacement);
  std::size_t count = 0;
  std::int64_t end = 0;
  for (const auto& field : fields) {
    if (count && fields[count - 1].displacement == field.displacement &&
        fields[count - 1].bits == field.bits) {
      fields[count - 1].Include(field);
      continue;
    }
    if (field.displacement < end) {
      conflict = true;
      break;
    }
    end = field.displacement + field.bits / 8;  // MemberRange checked on insertion.
    fields[count++] = field;
  }
  fields.resize(count);
  if (!conflict && !runs.empty()) {
    if (!fields.empty())
      runs.push_back({0, 0, {}, std::make_shared<const AddressMembers>(std::move(fields)), false});
    if (summary.stride)
      for (auto& run : runs) run.index = {0, 64, false, summary.stride};
    const auto merged = native::detail::MergeCallMembers(runs, 0);
    if (merged) fields = *merged;
    else conflict = true;
  }
  if (conflict || incomplete || fields.empty()) {
    fields.clear();
    summary.stride = 0;
    summary.layout = conflict ? ReturnLayout::kIncompatible : ReturnLayout::kIncomplete;
  } else {
    summary.layout = summary.stride ? ReturnLayout::kArray : ReturnLayout::kFixed;
  }
}

std::vector<ReturnUseSummary> ReturnUseIndex::Finish() && {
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
    result.push_back(std::move(row));
  }
  std::ranges::sort(result, {}, &ReturnUseSummary::target);
  return result;
}
}  // namespace abcd::artifact
