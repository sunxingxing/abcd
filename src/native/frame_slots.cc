// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <algorithm>
#include <array>
#include <utility>

namespace abcd::native {
namespace {
// Input is sorted by start within one origin. Extend the frontier even
// through rejected accesses so chained aliases invalidate the whole group.
template <class Access>
std::size_t OverlapEnd(std::span<const Access> uses, std::size_t first) {
  auto end = uses[first].range.end;
  auto next = first + 1;
  while (next < uses.size() && uses[next].range.begin < end) {
    end = std::max(end, uses[next].range.end);
    ++next;
  }
  return next;
}
}  // namespace

const FrameAccess* FramePlan::At(std::size_t site) const {
  const auto it = std::ranges::lower_bound(accesses, site, {}, &FrameAccess::site);
  return it != accesses.end() && it->site == site ? &*it : nullptr;
}

FramePlan PlanFrameSlots(std::span<const Point> graph, const RegisterRoles& roles,
                         std::vector<FrameAccess> accesses) {
  std::ranges::sort(accesses, {}, [](const FrameAccess& use) {
    return use.range.begin;
  });
  FramePlan plan;
  std::size_t kept = 0;
  for (std::size_t first = 0; first < accesses.size();) {
    const auto range = accesses[first].range;
    const auto next = OverlapEnd<FrameAccess>(accesses, first);
    std::size_t loads = 0, stores = 0;
    const auto bytes = static_cast<std::uint64_t>(range.end) - static_cast<std::uint64_t>(range.begin);
    bool valid = range.begin < range.end && range.end <= 0 &&
                 (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8);
    for (auto i = first; i < next; ++i) {
      const auto& use = accesses[i];
      const auto& op = *graph[use.site].operation;
      const auto& access = op.memory;
      if (use.range.begin != range.begin || use.range.end != range.end ||
          access.bits != bytes * 8 || access.Authenticated() || access.discard_result ||
          !op.GeneralData() || access.pair || access.exclusive ||
          access.unprivileged_request || access.order != MemoryOrder::kPlain ||
          op.dst == roles.link ||
          (op.dst >= roles.first_preserved && op.dst <= roles.last_preserved) ||
          (op.op != Op::kLoad && op.op != Op::kStore))
        valid = false;
      if (op.op == Op::kLoad)
        ++loads;
      else
        ++stores;
    }
    if (valid && loads && stores) {
      plan.slots.push_back({range.begin, static_cast<unsigned>(bytes) * 8, loads, stores});
      for (auto i = first; i < next; ++i) accesses[kept++] = accesses[i];
    } else if (valid && stores) {
      // OverlapEnd grouped all intersecting intervals, including rejected
      // accesses. These plain stores cannot change another group's value.
      for (auto i = first; i < next; ++i) plan.isolated_stores.push_back(accesses[i].site);
    }
    first = next;
  }
  // Without a tracked slot no store needs an exclusion. In particular,
  // never expose the temporary range order to site-indexed lookup.
  if (!kept) return {};
  std::ranges::sort(plan.isolated_stores);
  accesses.resize(kept);
  std::ranges::sort(accesses, {}, &FrameAccess::site);
  plan.accesses = std::move(accesses);
  return plan;
}

std::uint32_t PlanAddressFields(std::span<const Point> graph, ControlLayout& layout,
                                bool derived, std::uint32_t shared_bases) {
  struct Access {
    ir::MemoryRange range;
    unsigned base;
    bool scalar, load;
  };
  auto eligible = layout.addresses.Registers();
  std::array<artifact::AddressIndex, 32> terms{};
  std::uint32_t seen = 0;
  std::vector<Access> accesses;
  auto observe = [&](const Operation& op, unsigned base, std::uint64_t delta,
                     artifact::AddressIndex term, bool folded_offset) {
    if (base >= terms.size()) return;
    const auto bit = std::uint32_t{1} << base;
    if (!(eligible & bit)) return;
    const auto& memory = op.memory;
    // Keep one coordinate system per origin. Missing physical indices and
    // mixed terms cannot be treated as a displacement of the same element.
    if (memory.mode == AddressMode::kRuntimeScaled ||
        (memory.Indexed() && !folded_offset && !term.width) ||
        (term.width && (term.input >= 32 ||
                        !(layout.index_inputs & (std::uint32_t{1} << term.input)))) ||
        ((seen & bit) && terms[base] != term)) {
      eligible &= ~bit;
      return;
    }
    terms[base] = term;
    seen |= bit;
    const auto range = ir::MemoryRange::Project(op.AccessDisplacement(delta),
                                                op.TransferSequence());
    if (!range ||
        (term.width && (range->begin < 0 ||
                        static_cast<std::uint64_t>(range->end) > term.Stride()))) {
      eligible &= ~bit;
      return;
    }
    const bool scalar = op.GeneralData() && !memory.pair && !memory.exclusive &&
                        !memory.stack && !memory.Authenticated() && !memory.non_temporal &&
                        !memory.unprivileged_request &&
                        memory.order == MemoryOrder::kPlain &&
                        (op.op == Op::kLoad || op.op == Op::kStore);
    accesses.push_back({*range, base, scalar, op.op == Op::kLoad});
  };
  if (derived) {
    for (const auto& use : layout.address_uses)
      observe(*graph[use.site].operation, use.input, use.displacement, use.index,
              use.folded_offset);
  } else {
    for (const auto& point : graph)
      if (const auto& op = point.operation;
          op && op->AccessesMemory() && op->ReadsAddressBase())
        observe(*op, op->left, 0, {}, false);
  }
  if (accesses.empty() || !eligible || (accesses.size() < 2 && !shared_bases)) return 0;
  std::uint32_t provisional = 0;
  std::ranges::sort(accesses, {}, [](const Access& use) {
    return std::pair{use.base, use.range.begin};
  });
  auto& fields = layout.address_fields;
  std::span<const Access> rest = accesses;
  while (!rest.empty()) {
    const auto base = rest.front().base;
    const auto count = std::ranges::find_if(rest, [base](const Access& use) {
      return use.base != base;
    }) - rest.begin();
    auto group = rest.first(count);
    rest = rest.subspan(count);
    const auto bit = std::uint32_t{1} << base;
    if (!(eligible & bit) || (count < 2 && !(shared_bases & bit))) continue;
    const auto before = fields.size();
    bool complete = true;
    while (!group.empty()) {
      const auto next = OverlapEnd(group, 0);
      const auto range = group.front().range;
      bool valid = range.begin >= 0;
      std::size_t loads = 0;
      for (const auto& use : group.first(next)) {
        valid &= use.scalar && use.range.begin == range.begin &&
                 use.range.end == range.end;
        loads += use.load;
      }
      complete &= valid;
      if (valid)
        fields.push_back({base, unsigned(range.end - range.begin) * 8,
                          range.begin, loads, next - loads, terms[base]});
      group = group.subspan(next);
    }
    if (fields.size() == before + 1) {
      if (complete && (shared_bases & bit))
        provisional |= bit;
      else
        fields.pop_back();
    }
    if (complete && fields.size() != before) layout.complete_fields |= bit;
  }
  return provisional;
}
}  // namespace abcd::native
