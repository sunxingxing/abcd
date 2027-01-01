// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <algorithm>
#include <array>
#include <utility>

#include "abcd/artifact/stack_aliases.h"
#include "abcd/ir/memory_range.h"
#include "scalar_transfer.h"

namespace abcd::artifact {
void VisitStackConflicts(const CheckedWrite& site, const StackConflictVisitor& visit) {
  if (site.writes.empty() || site.saves.empty()) return;
  std::vector<ir::MemoryRange> saves, conflicts;
  for (const auto& save : site.saves) ir::IncludeRange(saves, {save.begin, save.end});
  for (std::size_t index = 0; index < site.writes.size(); ++index) {
    const auto& write = site.writes[index];
    conflicts.clear();
    for (const auto save : saves) {
      const auto bases = save.OverlappingBases({write.begin, write.end});
      if (!bases) {
        conflicts.clear();
        break;
      }
      ir::IncludeRange(conflicts, *bases);
    }
    for (const auto interval : conflicts) visit(index, interval.begin, interval.end);
  }
}
}  // namespace abcd::artifact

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

const FrameAccess* FramePlan::FindAccess(std::size_t site) const {
  const auto it = std::ranges::lower_bound(accesses, site, {}, &FrameAccess::site);
  return it != accesses.end() && it->site == site ? &*it : nullptr;
}

FramePlan PlanFrameSlots(std::span<const Point> graph, const RegisterRoles& roles,
                         std::vector<FrameAccess> accesses) {
  // Prologues and epilogues often contain only pairs and saved registers.
  // Reject those frames before sorting. If any load qualifies, retain
  // every access for the overlap proof, including the ineligible ones.
  const auto candidate = [&](const Operation& op) {
    return !op.memory.pair && op.dst != roles.link &&
           (op.dst < roles.first_preserved || op.dst > roles.last_preserved) && op.GeneralData();
  };
  if (std::ranges::none_of(accesses, [&](const FrameAccess& use) {
        const auto& op = *graph[use.site].operation;
        return op.op == Op::kLoad && candidate(op);
      })) return {};
  std::ranges::sort(accesses, {}, [](const FrameAccess& use) {
    return use.range.begin;
  });
  FramePlan plan;
  std::size_t kept = 0;
  for (std::size_t first = 0; first < accesses.size();) {
    const auto range = accesses[first].range;
    const auto next = OverlapEnd<FrameAccess>(accesses, first);
    std::size_t loads = 0, stores = 0;
    bool signed_reload = false, stack_view = true;
    const auto bytes = static_cast<std::uint64_t>(range.end) - static_cast<std::uint64_t>(range.begin);
    bool valid = range.begin < range.end && range.end <= 0 &&
                 (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8);
    for (auto i = first; i < next; ++i) {
      const auto& use = accesses[i];
      const auto& op = *graph[use.site].operation;
      const auto& access = op.memory;
      stack_view &= access.stack && !access.Writeback() && !access.Indexed() &&
                    op.PlainScalarTransfer();
      if (use.possible_store || use.range.begin != range.begin || use.range.end != range.end ||
          access.bits != bytes * 8 || access.Authenticated() || access.discard_result ||
          !candidate(op) || access.exclusive ||
          access.unprivileged_request || access.order != MemoryOrder::kPlain ||
          (op.op != Op::kLoad && op.op != Op::kStore))
        valid = false;
      if (op.op == Op::kLoad) {
        ++loads;
        signed_reload |= access.sign && access.bits < op.bits;
      } else {
        ++stores;
      }
    }
    if (valid && loads && stores) {
      plan.signed_reload |= signed_reload;
      // Share only the location and access policy, never the observed bits.
      stack_view &= loads > 1;
      for (auto i = first; i < next; ++i) {
        accesses[i].repeated_load = loads > 1 && graph[accesses[i].site].operation->op == Op::kLoad;
        accesses[i].stack_view = stack_view;
      }
      plan.slots.push_back({range.begin, static_cast<unsigned>(bytes) * 8, loads, stores, stack_view});
      // Partition only the processed prefix. Keep rejected rows in its
      // suffix until we know whether any origin can be tracked.
      if (kept != first)
        for (auto i = first; i < next; ++i) std::swap(accesses[kept + (i - first)], accesses[i]);
      kept += next - first;
    }
    first = next;
  }
  // Without a tracked slot no store needs an exclusion. In particular,
  // never expose the temporary range order to site-indexed lookup.
  if (!kept) return {};
  // Rejected components are disjoint from every retained interval, even
  // if their own saves, pairs or mixed-width stores overlap. Check each
  // complete request, never just the first lane or the group's width.
  for (auto i = kept; i < accesses.size(); ++i) {
    const auto& use = accesses[i];
    const auto& op = *graph[use.site].operation;
    // Every component containing a call row was rejected above. One
    // witness therefore suffices even for noncontiguous writes.
    if (use.complete_call_footprint && op.op == Op::kCall &&
        (op.PlainDirectCall() || graph[use.site].HasFrameRegisterEntry())) {
      plan.isolated_stores.push_back(use.site);
      continue;
    }
    if (use.possible_store || op.op != Op::kStore || !op.PlainDataTransfer() || op.memory.Writeback() ||
        use.range.end > 0) continue;
    const auto written = ir::MemoryRange::Project(use.range.begin, op.TransferSequence());
    if (written && written->end == use.range.end)
      plan.isolated_stores.push_back(use.site);
  }
  std::ranges::sort(plan.isolated_stores);
  accesses.resize(kept);
  std::ranges::sort(accesses, {}, &FrameAccess::site);
  plan.accesses = std::move(accesses);
  return plan;
}

namespace {
void CollectFieldUses(std::span<const Point> graph, ControlLayout& layout, const RegisterRoles& roles);
}  // namespace

std::array<std::uint8_t, 32> ControlLayout::SharedRecordOwners() const {
  std::array<std::uint8_t, 32> owners{};
  if (address_fields.empty() || address_fields.front().base == address_fields.back().base)
    return owners;

  // Compare the final field projections, not the inferred pointee types.
  // Per-use extension, read/write direction and counts stay on each base.
  std::uint32_t nested = 0;
  for (const auto& child : subobjects)
    if (child.rendered && child.base < owners.size()) nested |= 1u << child.base;
  using Fields = std::span<const artifact::AddressField>;
  std::array<Fields, 32> representatives;
  std::size_t count = 0;
  Fields rest = address_fields;
  while (!rest.empty()) {
    const auto base = rest.front().base;
    const auto end = std::ranges::find_if(rest, [base](const auto& field) { return field.base != base; });
    const auto group = rest.first(end - rest.begin());
    rest = rest.subspan(group.size());
    if (base >= owners.size() || (nested & (1u << base)) || group.front().index.width) continue;
    auto same = [&](Fields prior) {
      return std::ranges::equal(prior, group, [](const auto& a, const auto& b) {
        return a.displacement == b.displacement && a.bits == b.bits && a.uses.address == b.uses.address;
      });
    };
    const auto active = std::span(representatives).first(count);
    const auto match = std::ranges::find_if(active, same);
    if (match == active.end()) {
      representatives[count++] = group;
    } else {
      const auto owner = match->front().base;
      owners[base] = owners[owner] = static_cast<std::uint8_t>(owner + 1);
    }
  }
  return owners;
}

std::uint32_t PlanAddressFields(std::span<const Point> graph, ControlLayout& layout,
                                bool derived, std::uint32_t candidates, const RegisterRoles& roles) {
  struct Access {
    ir::MemoryRange range;
    unsigned base;
    bool scalar, load, address;
  };
  auto eligible = layout.addresses.Registers();
  std::array<artifact::AddressIndex, 32> terms{};
  std::uint32_t seen = 0, paired = 0;
  std::vector<Access> accesses;
  auto observe = [&](std::size_t site, const Operation& op, unsigned base, std::uint64_t delta,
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
    const auto sequence = op.TransferSequence();
    const auto range = ir::MemoryRange::Project(op.AccessDisplacement(delta), sequence);
    if (!range ||
        (term.width && (range->begin < 0 ||
                        static_cast<std::uint64_t>(range->end) > term.Stride()))) {
      eligible &= ~bit;
      return;
    }
    if (op.PlainFieldPair() && sequence.count == 2 && range->begin >= 0) {
      // Bounds for the entire ordered transfer have already been checked.
      // Do not attribute a pointer use of one result to both halves.
      paired |= bit;
      const auto middle = range->begin + sequence.step_bytes;
      const bool load = op.op == Op::kLoad;
      accesses.push_back({{range->begin, middle}, base, true, load, false});
      accesses.push_back({{middle, range->end}, base, true, load, false});
      return;
    }
    accesses.push_back({*range, base, op.PlainFieldTransfer(), op.op == Op::kLoad,
                        layout.LoadedAddress(site)});
  };
  if (derived) {
    for (const auto& use : layout.address_uses)
      observe(use.site, *graph[use.site].operation, use.input, use.displacement, use.index,
              use.folded_offset);
  } else {
    for (std::size_t site = 0; site < graph.size(); ++site)
      if (const auto& op = graph[site].operation;
          op && op->AccessesMemory() && op->ReadsAddressBase())
        observe(site, *op, op->left, 0, {}, false);
  }
  if (accesses.empty() || !eligible || (accesses.size() < 2 && !candidates)) return 0;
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
    if (!(eligible & bit) || (count < 2 && !(candidates & bit))) continue;
    const auto before = fields.size();
    bool complete = true;
    while (!group.empty()) {
      const auto next = OverlapEnd(group, 0);
      const auto range = group.front().range;
      // A pointer may point beyond its sole scalar. Never admit a
      // negative record member or a field outside an indexed element.
      bool valid = range.begin >= 0 ||
                   ((candidates & bit) && !terms[base].width && next == count);
      std::size_t loads = 0;
      artifact::MemberUses uses{};
      for (const auto& use : group.first(next)) {
        valid &= use.scalar && use.range.begin == range.begin &&
                 use.range.end == range.end;
        loads += use.load;
        uses.address |= use.address;
      }
      complete &= valid;
      if (valid)
        fields.push_back({base, unsigned(range.end - range.begin) * 8,
                          range.begin, loads, next - loads, terms[base], uses});
      group = group.subspan(next);
    }
    // Losing either half would make the remaining record misleading.
    if (!complete && (paired & bit)) fields.resize(before);
    if (fields.size() == before + 1) {
      if (complete && (candidates & bit))
        provisional |= bit;
      else
        fields.pop_back();
    }
    if (complete && fields.size() != before) layout.complete_fields |= bit;
  }
  CollectFieldUses(graph, layout, roles);
  return provisional;
}

const artifact::AddressField* ControlLayout::TransferField(const Operation& op, const AddressUse* use) const {
  if (address_fields.empty() || !op.PlainFieldTransfer()) return nullptr;
  const auto* field = Field(use ? use->input : op.left,
                            op.AccessDisplacement(use ? use->displacement : 0),
                            NamedIndex(use) ? use->index : artifact::AddressIndex{});
  return field && field->bits == op.memory.bits ? field : nullptr;
}

namespace {
// The first member is present only when the complete pair survived
// overlap checks. Both members are adjacent in displacement order.
const artifact::AddressField* FirstPairField(const ControlLayout& layout,
                                             const Operation& op, const AddressUse* use) {
  const auto base = use ? use->input : op.left;
  if (base >= 32 || !(layout.complete_fields & (1u << base))) return nullptr;
  const auto* first = layout.Field(base, op.AccessDisplacement(use ? use->displacement : 0),
                                   layout.NamedIndex(use) ? use->index : artifact::AddressIndex{});
  if (!first || first == &layout.address_fields.back() || first->bits != op.memory.bits) return nullptr;
  const auto& second = first[1];
  if (second.base != base || second.index != first->index || second.bits != first->bits ||
      second.displacement != first->displacement + first->bits / 8) return nullptr;
  return first;
}

// Slice just the stored bits inside one basic block. Each bit in 'live'
// names the reaching version at this point, before Phi names are coalesced
// for printing. Addition, subtraction and XOR are bijective in either input
// modulo 2^width for a fixed other operand. Two paths reaching the same
// version could cancel, so never merge them. No graph or path expansion.
std::optional<std::size_t> UpdateLoad(std::span<const Point> graph, const ControlLayout& layout,
                                      const RegisterRoles& roles, std::size_t store,
                                      const artifact::AddressField& field, unsigned stored) {
  auto bit = [&](unsigned reg) -> std::uint32_t {
    return reg < 32 && reg != roles.zero ? std::uint32_t{1} << reg : 0;
  };
  auto live = bit(stored);
  bool transformed = false;
  for (auto site = store; live && site && !graph[site].leader;) {
    const auto& point = graph[--site];
    if (!point.operation) break;
    const auto& op = *point.operation;
    if (op.op == Op::kNop) continue;
    const auto dst = bit(op.dst);
    if (op.op == Op::kLoad && !op.memory.Writeback() &&
        (op.PlainFieldTransfer() || op.PlainFieldPair())) {
      const AddressUse* use = nullptr;
      if (!layout.address_uses.empty()) {
        const auto uses = layout.address_uses;
        const auto at = std::ranges::lower_bound(uses, site, {}, &AddressUse::site);
        if (at == uses.end() || at->site != site) break;
        use = &*at;
      }
      if (!layout.NamedBase(op, use) || layout.frame.At(site)) break;
      const auto* input = op.memory.pair ? FirstPairField(layout, op, use) : layout.TransferField(op, use);
      if (!input || input->base != field.base || input->index != field.index) break;
      const auto second = op.memory.pair ? bit(op.memory.second) : 0u;
      if (dst & second) break;
      if (input == &field || (op.memory.pair && input + 1 == &field)) {
        if (transformed && (live & (input == &field ? dst : second))) return site;
        break;
      }
      // A sibling field has a disjoint footprint in the same coordinates.
      live &= ~(dst | second);
      continue;
    }
    // Includes calls, control transfers, any intervening write and all
    // operations with unmodelled destinations. Never look past a store.
    const auto inputs = detail::ScalarTransfer::Describe(op, roles);
    if (!inputs) break;
    if (!(live & dst)) continue;
    if (op.bits < field.bits) break;
    live &= ~dst;
    if (op.RegisterMove(roles.zero)) {
      const auto source = bit(op.right);
      if (live & source) break;
      live |= source;
      continue;
    }
    // Setting flags also publishes a condition, but leaves this data
    // result unchanged. We do not substitute or move either operation.
    if ((op.op != Op::kAdd && op.op != Op::kSub && op.op != Op::kXor) ||
        op.distance || op.left_extension.width || op.right_extension.width) break;
    for (unsigned i = 0; i < inputs->count; ++i) {
      const auto source = bit(inputs->inputs[i]);
      if (live & source) return {};
      live |= source;
    }
    transformed = true;
  }
  return {};
}

void CollectFieldUses(std::span<const Point> graph, ControlLayout& layout, const RegisterRoles& roles) {
  // Only physical operations supply evidence. Aggregate before immutable
  // member publication and defer the local sites until layout validation.
  if (std::ranges::none_of(layout.address_fields, [](const auto& field) {
        return field.loads && (field.bits < 64 || field.stores);
      })) return;
  auto observe = [&](std::size_t site, const AddressUse* use) {
    const auto& op = *graph[site].operation;
    if (!layout.NamedBase(op, use) || layout.frame.At(site)) return;
    if (op.memory.pair && !op.PlainFieldPair()) return;
    const auto* field = op.memory.pair ? FirstPairField(layout, op, use) : layout.TransferField(op, use);
    if (!field) return;
    auto* first = &layout.address_fields[field - layout.address_fields.data()];
    if (op.op == Op::kLoad) {
      if (field->bits < op.bits) {
        // The whole interval was checked by TransferField or FirstPairField.
        // Record every member use but only one site for the instruction.
        const auto uses = artifact::MemberUses::Read(field->bits, op.bits, op.memory.sign);
        first->uses.Include(uses);
        if (op.memory.pair) first[1].uses.Include(uses);
        layout.field_sites.push_back({site, site, field->base});
      }
      return;
    }
    std::optional<std::size_t> previous;
    for (unsigned i = 0; i < (op.memory.pair ? 2u : 1u); ++i) {
      auto& member = first[i];
      if (!member.loads) continue;
      const auto load = UpdateLoad(graph, layout, roles, site, member, i ? op.memory.second : op.dst);
      if (!load) continue;
      member.uses.update = true;
      // Site evidence names instruction pairs, member evidence names fields.
      if (load != previous) layout.field_sites.push_back({site, *load, member.base});
      previous = load;
    }
  };
  if (!layout.address_uses.empty()) {
    for (const auto& use : layout.address_uses) observe(use.site, &use);
  } else {
    for (std::size_t site = 0; site < graph.size(); ++site)
      if (graph[site].operation && graph[site].operation->AccessesMemory()) observe(site, nullptr);
  }
}
}  // namespace
}  // namespace abcd::native
