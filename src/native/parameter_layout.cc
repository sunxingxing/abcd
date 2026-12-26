// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include "abcd/ir/memory_range.h"

namespace abcd::native::detail {
namespace {
using artifact::AddressIndex;
using artifact::AddressMembers;
using artifact::ParameterLayout;
using ir::MemoryRange;

// The member list is sorted, immutable and already checked for overlap.
// Check the translated endpoints without walking that list at every call.
// Offsets for layout evidence must not wrap even though guest arithmetic can.
bool Fits(const AddressMembers& members, std::int64_t displacement, AddressIndex index) {
  const auto begin = MemoryRange::Shift(displacement, members.front().displacement);
  const auto last = MemoryRange::Shift(displacement, members.back().displacement);
  if (!begin || !last) return false;
  const auto end = MemoryRange::Shift(*last, members.back().bits / 8);
  return end && (!index.width || (*begin >= 0 && std::uint64_t(*end) <= index.Stride()));
}

void Single(std::vector<ParameterLayout>& result, const Flow& flow, const ControlLayout& layout,
            unsigned base, std::size_t slot, bool derived) {
  const auto* use = derived ? &layout.address_uses[slot] : nullptr;
  const auto& op = *flow.graph[use ? use->site : slot].operation;
  const auto& access = op.memory;
  if (!layout.NamedBase(op, use) || !op.GeneralData() ||
      (op.op != Op::kLoad && op.op != Op::kStore) || !access.bits ||
      access.pair || access.stack || access.Authenticated() || access.exclusive ||
      access.unprivileged_request || access.non_temporal || access.order != MemoryOrder::kPlain ||
      access.mode == AddressMode::kRuntimeScaled) return;
  const auto term = use ? use->index : AddressIndex{};
  if ((term.width && !layout.NamedIndex(use)) ||
      (!term.width && access.Indexed() && !(use && use->folded_offset))) return;
  const auto offset = op.AccessDisplacement(use ? use->displacement : 0);
  const auto range = MemoryRange::Project(offset, op.TransferSequence());
  if (!range || (term.width && (range->begin < 0 || std::uint64_t(range->end) > term.Stride())))
    return;
  auto members = std::make_shared<AddressMembers>();
  members->push_back({offset, access.bits, op.op == Op::kLoad, op.op == Op::kStore});
  result.push_back({base, 0, term, std::move(members), false});
}
}  // namespace

std::vector<ParameterLayout> ProjectParameterLayouts(
    const Flow& flow, const RegisterFacts& facts, std::uint32_t inputs,
    const ControlLayout& layout, const ParameterSites& sites, bool derived,
    std::span<const artifact::AddressArgument> arguments) {
  std::vector<ParameterLayout> result;
  const auto local = layout.addresses.Registers() & UINT8_MAX;
  for (auto bits = local & sites.seen & ~sites.multiple; bits; bits &= bits - 1) {
    const unsigned base = std::countr_zero(bits);
    Single(result, flow, layout, base, sites.first[base], derived);
  }
  // Preserve the relative field coordinates of the callee. An argument's
  // displacement refers to the whole subobject, not its first field.
  std::span<const artifact::AddressField> fields = layout.address_fields;
  while (!fields.empty()) {
    const auto base = fields.front().base;
    const auto count = std::ranges::find_if(fields, [base](const auto& next) {
      return next.base != base;
    }) - fields.begin();
    const auto group = fields.first(count);
    fields = fields.subspan(count);
    if (!(local & layout.complete_fields & (1u << base))) continue;
    auto members = std::make_shared<AddressMembers>();
    members->reserve(group.size());
    for (const auto& item : group)
      members->push_back({item.displacement, item.bits, item.loads != 0, item.stores != 0});
    result.push_back({base, 0, group.front().index, std::move(members), false});
  }

  // Both streams follow physical site order. Conflicting observations
  // permanently revoke a projection for that origin, independent of order.
  std::array<unsigned, 8> positions{};
  std::uint32_t conflicts = 0;
  auto calls = layout.state_calls;
  for (const auto& argument : arguments) {
    if (argument.base >= positions.size()) continue;
    const auto bit = 1u << argument.base;
    if (conflicts & bit) continue;
    while (!calls.empty() && flow.graph[calls.front().site].Word(calls.front().site) * 4 < argument.offset)
      calls = calls.subspan(1);
    if ((local & bit) || calls.empty() ||
        flow.graph[calls.front().site].Word(calls.front().site) * 4 != argument.offset) {
      conflicts |= bit;
      continue;
    }
    const auto& call = calls.front();
    const auto shapes = call.parameter_layouts;
    const auto shape = std::ranges::find(shapes, argument.argument, &ParameterLayout::base);
    if (shape == shapes.end() || (shape->index.width && argument.index.width)) {
      conflicts |= bit;
      continue;
    }
    const auto anchor = MemoryRange::Shift(argument.displacement, shape->displacement);
    auto index = argument.index.width ? argument.index : shape->index;
    if (shape->index.width && !(call.retained & (1u << index.input))) {
      // Only a callee consuming the low word can ignore the missing
      // high half of a copy. Replay its own extension at the original width.
      auto from = facts.At(call.site, RegisterFacts::Purpose::kForwardedAddress, index.input);
      if (!from && index.width == 32)
        from = facts.At(call.site, RegisterFacts::Purpose::kForwardedWord, index.input);
      if (!from || *from >= 32 || !(inputs & (1u << *from))) {
        conflicts |= bit;
        continue;
      }
      index.input = static_cast<std::uint8_t>(*from);
    }
    if (!anchor || !Fits(*shape->members, *anchor, index)) {
      conflicts |= bit;
      continue;
    }
    auto& position = positions[argument.base];
    if (!position) {
      result.push_back({argument.base, *anchor, index, shape->members, true});
      position = static_cast<unsigned>(result.size());
    } else {
      const auto& prior = result[position - 1];
      if (prior.displacement != *anchor || prior.index != index ||
          (prior.members != shape->members && *prior.members != *shape->members))
        conflicts |= bit;
    }
  }
  if (conflicts)
    std::erase_if(result, [conflicts](const auto& item) { return conflicts & (1u << item.base); });
  if (result.size() > 1) std::ranges::sort(result, {}, &ParameterLayout::base);
  return result;
}
}  // namespace abcd::native::detail
