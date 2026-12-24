// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abi/aapcs64.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <map>
#include <utility>

namespace abcd::abi {
using native::Op;
using Offset = std::int64_t;
// Only methods with an indexed stack access need this domain. Each block
// tracks the same demanded registers, but carries its own validity mask.
struct Aapcs64::State::Indices {
  std::array<std::uint64_t, 32> values{};
};

bool Aapcs64::State::JoinIndices(const State& incoming) {
  auto common = known & incoming.known;
  if (indices != incoming.indices) {
    for (auto bits = common; bits; bits &= bits - 1) {
      const auto id = std::countr_zero(bits);
      if (indices->values[id] != incoming.indices->values[id])
        common &= ~(std::uint32_t{1} << id);
    }
  }
  if (known == common) return false;
  known = common;
  return true;
}

void Aapcs64::State::UpdateIndices(const native::Operation& op,
                                   const native::RegisterRoles& roles) {
  auto forget = [&](unsigned id) { known &= ~(std::uint32_t{1} << id); };
  if (op.memory.Writeback() && !op.memory.stack) forget(op.left);
  if (op.ConditionalStore()) forget(op.memory.status);
  if (!op.GeneralData() || op.op == Op::kStore || op.op == Op::kAdjustStack)
    return;
  if (op.memory.pair) forget(op.memory.second);
  if (op.dst == roles.zero) return;
  const auto bit = std::uint32_t{1} << op.dst;
  if (!(tracked & bit)) return;
  auto value = op.value;
  if (op.op == Op::kInsert && (known & bit)) {
    value |= indices->values[op.dst] & ~(std::uint64_t{0xffff} << op.distance);
  } else if (op.op != Op::kConstant) {
    forget(op.dst);
    return;
  }
  if (op.bits == 32) value &= UINT32_MAX;
  if ((known & bit) && indices->values[op.dst] == value) return;
  if (!indices)
    indices = std::make_shared<Indices>();
  else if (indices.use_count() != 1)
    indices = std::make_shared<Indices>(*indices);
  indices->values[op.dst] = value;
  known |= bit;
}

bool Aapcs64::State::IndexOffset(const native::Operation& op,
                                 const native::RegisterRoles& roles,
                                 Offset& delta) const {
  delta = 0;
  if (op.right == roles.zero) return true;
  if (op.right >= roles.size || !(known & (std::uint32_t{1} << op.right)) ||
      op.distance > (op.memory.bits == 128 ? 4u : 3u))
    return false;
  auto value = indices->values[op.right];
  if (op.right_extension.width == 32) {
    value &= UINT32_MAX;
    if (op.right_extension.sign && (value >> 31))
      value |= ~std::uint64_t{UINT32_MAX};
  } else if (op.right_extension.width != 64)
    return false;
  delta = std::bit_cast<Offset>(value << op.distance);
  return true;
}

struct Aapcs64::State::Saves {
  // Distinct entry values cannot both occupy the same aligned doubleword.
  std::map<Offset, unsigned> origins;
  std::array<std::size_t, 40> counts{};
};

Aapcs64::State::Saves& Aapcs64::State::Edit() {
  // States are local to one synchronous solve. Never edit a predecessor.
  if (!slots)
    slots = std::make_shared<Saves>();
  else if (slots.use_count() != 1)
    slots = std::make_shared<Saves>(*slots);
  return *slots;
}

bool Aapcs64::State::Matches(Offset start, unsigned id) const {
  if (!slots) return false;
  auto it = slots->origins.find(start);
  return it != slots->origins.end() && it->second == id;
}

void Aapcs64::State::Invalidate(Offset start, Offset end) {
  if (!slots || start >= end || start >= 0) return;
  // Each tracked interval occupies exactly 8 aligned bytes.
  const auto first = start & ~Offset{7};
  const auto it = slots->origins.lower_bound(first);
  if (it == slots->origins.end() || it->first >= end) return;
  auto& saves = Edit();
  auto pos = saves.origins.lower_bound(first);
  while (pos != saves.origins.end() && pos->first < end) {
    --saves.counts[pos->second];
    pos = saves.origins.erase(pos);
  }
  if (saves.origins.empty()) slots.reset();
}

native::JoinResult Aapcs64::Join(State& previous, const State& incoming) {
  if (previous.offset != incoming.offset)
    return {false, "inconsistent_stack_join"};
  bool changed = (incoming.dirty & ~previous.dirty) != 0;
  previous.dirty |= incoming.dirty;
  if (previous.known && previous.JoinIndices(incoming)) changed = true;
  if (!previous.slots || previous.slots == incoming.slots) return {changed};
  if (!incoming.slots) {
    previous.slots.reset();
    return {true};
  }
  const auto missing = [&](const auto& item) {
    return !incoming.Matches(item.first, item.second);
  };
  const auto& before = previous.slots->origins;
  if (std::none_of(before.begin(), before.end(), missing)) return {changed};
  auto next = std::make_shared<State::Saves>(*previous.slots);
  auto& saves = *next;
  std::erase_if(saves.origins, [&](const auto& item) {
    if (!missing(item)) return false;
    --saves.counts[item.second];
    return true;
  });
  previous.slots = saves.origins.empty() ? nullptr : std::move(next);
  return {true};
}

namespace {
struct StackAccess {
  Offset next;
  Offset start = 0;
  Offset end = 0;
};
std::string_view Locate(const native::Operation& op, Offset stack, Offset delta,
                        StackAccess& location) {
  const auto& access = op.memory;
  using Bounds = std::numeric_limits<Offset>;
  if (stack % 16) return "unaligned_stack_access";
  if ((delta < 0 && stack < Bounds::min() - delta) ||
      (delta > 0 && stack > Bounds::max() - delta))
    return "stack_offset_overflow";
  const auto adjusted = stack + delta;
  if (access.Writeback() || op.op == Op::kAdjustStack) {
    if (adjusted > 0) return "stack_above_entry";
    if (adjusted % 16) return "unaligned_stack_adjustment";
    location.next = adjusted;
  }
  if (!access.stack) return {};
  if (!op.AccessesMemory() ||
      (access.bits != 8 && access.bits != 16 && access.bits != 32 &&
       access.bits != 64 &&
       !(access.bits == 128 &&
         op.data_view == native::RegisterView::kVectorFull)))
    return "unsupported_stack_access";
  const auto span = op.TransferBytes();
  location.start =
      access.mode == native::AddressMode::kPostIndex ? stack : adjusted;
  const auto active =
      access.mode == native::AddressMode::kPreIndex ? adjusted : stack;
  if (location.start < active) return "below_stack_pointer";
  if (location.start > Bounds::max() - span) return "stack_range_overflow";
  location.end = location.start + span;
  return {};
}
}  // namespace
std::string_view Aapcs64::Transfer(const native::Operation& op,
                                   const native::RegisterRoles& roles,
                                   State& state, bool* private_writes,
                                   artifact::ByteOrder data_order) {
  if (roles.size > 32) return "invalid_register_roles";
  if (op.op == Op::kReturn || op.op == Op::kTailCall) {
    if (op.op == Op::kReturn && (op.bits != 64 || op.left != roles.link))
      return "nonstandard_return";
    if (state.offset != 0) return "unbalanced_stack";
    if (state.dirty) return "unrestored_register";
    return {};
  }
  if (op.op == Op::kNop || op.Barrier() || op.op == Op::kClearExclusive ||
      native::Branch(op.op))
    return {};
  if (op.op == Op::kStackAddress && op.dst != roles.frame)
    return "stack_pointer_operand";
  const auto& access = op.memory;
  StackAccess location{state.offset};
  if (access.stack || op.op == Op::kAdjustStack) {
    auto delta = op.displacement;
    if (access.Indexed() && !state.IndexOffset(op, roles, delta))
      return "unproven_stack_index";
    if (auto error = Locate(op, state.offset, delta, location); !error.empty())
      return error;
  }
  const bool pre =
      access.stack && access.mode == native::AddressMode::kPreIndex;
  if (pre && location.next > state.offset)
    state.Invalidate(state.offset, location.next);
  // Slots 32..39 represent the preserved low halves of V8..V15.
  // An upper-lane insert does not modify the preserved value.
  const auto data_id = [&](unsigned reg) {
    if (op.GeneralData()) return reg;
    return (op.data_view == native::RegisterView::kVectorLow ||
            op.data_view == native::RegisterView::kVectorFull) &&
                   reg >= 8 && reg <= 15
               ? 32u + (reg - 8)
               : 40u;
  };
  const auto protected_id = [&](unsigned id) {
    return (id >= 32 && id < 40) || id == roles.link ||
           (id >= roles.first_preserved && id <= roles.last_preserved);
  };
  const bool structure = access.layout != native::StructureLayout::kNone;
  // Only contiguous doublewords prove the origin of a saved D register.
  // For interleaved .2d transfers the low words precede the high words.
  // A Q transfer is one 128-bit value. Unlike LD1/ST1 .2d, the low
  // doubleword is at the higher address on big-endian targets.
  const bool quad = !structure && access.bits == 128 &&
                    op.data_view == native::RegisterView::kVectorFull;
  const auto slot =
      location.start +
      (quad && access.stack && data_order == artifact::ByteOrder::kBig ? 8 : 0);
  const bool full =
      access.stack && location.start % 8 == 0 &&
      (quad || (access.bits == 64 &&
                (structure ? op.data_view != native::RegisterView::kVectorHigh
                           : op.bits == 64)));
  const unsigned stride = access.layout == native::StructureLayout::kContiguous
                              ? op.bits / 8
                              : access.bits / 8;
  const auto data_register = [&](unsigned i) {
    return data_id(i ? (op.dst + i) % 32 : op.dst);
  };
  const unsigned count = structure ? op.register_count : 1;
  auto write = [&](unsigned id, Offset from, bool reload) -> std::string_view {
    if (id == roles.platform) return "platform_register_modified";
    if (!protected_id(id)) return {};
    const auto bit = std::uint64_t{1} << id;
    if (reload && full && state.Matches(from, id))
      state.dirty &= ~bit;
    else {
      if (!state.slots || !state.slots->counts[id])
        return id == roles.link ? "link_register_modified"
                                : "preserved_register_modified";
      state.dirty |= bit;
    }
    return {};
  };
  if (op.op == Op::kCall) {
    // The callee summary guarantees balanced stack, private writes and
    // preserved registers. The call itself replaces the link register.
    if (!op.symbolic_pc && !op.value) return "unresolved_call";
    if (state.offset > 0 || state.offset % 16 ||
        (state.slots && !state.slots->origins.empty() &&
         (state.slots->origins.begin()->first < state.offset ||
          state.slots->origins.rbegin()->first > -8)))
      return "invalid_call_frame";
    state.known = 0;
    return write(roles.link, 0, false);
  }
  if (access.Writeback() && !access.stack) {
    if (auto error = write(op.left, 0, false); !error.empty()) return error;
  }
  const bool atomic = op.op == Op::kAtomic;
  if (op.WritesMemory()) {
    if (private_writes && (!access.stack || location.end > 0))
      *private_writes = false;
    if (!access.stack)
      state.slots.reset();
    else {
      state.Invalidate(location.start, location.end);
      const auto save = [&](unsigned id, Offset at) {
        if (full && at < 0 && protected_id(id) &&
            !(state.dirty & (std::uint64_t{1} << id))) {
          auto& slots = state.Edit();
          slots.origins.emplace(at, id);
          ++slots.counts[id];
        }
      };
      // Neither a computed value nor a conditional write establishes a save.
      if (!atomic && !op.ConditionalStore()) {
        for (unsigned i = 0; i < count; ++i)
          save(data_register(i), slot + i * stride);
        if (access.pair) save(data_id(access.second), slot + access.bits / 8);
      }
    }
  }
  if (op.ConditionalStore()) {
    if (auto error = write(access.status, 0, false); !error.empty())
      return error;
  } else if (op.op != Op::kStore && op.op != Op::kAdjustStack) {
    for (unsigned i = 0; i < count; ++i)
      if (auto error =
              write(data_register(i), slot + i * stride, op.op == Op::kLoad);
          !error.empty())
        return error;
    if (access.pair) {
      if (auto error = write(data_id(access.second), slot + access.bits / 8,
                             op.op == Op::kLoad);
          !error.empty())
        return error;
    }
  }
  // A post-index load observes the old frame before its slots expire.
  if (!pre && location.next > state.offset)
    state.Invalidate(state.offset, location.next);
  if (state.tracked) state.UpdateIndices(op, roles);
  state.offset = location.next;
  return {};
}
}  // namespace abcd::abi
