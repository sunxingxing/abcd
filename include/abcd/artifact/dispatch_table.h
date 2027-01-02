// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <bit>
#include <compare>
#include <concepts>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {

// Comparable only within one image. A zero alignment denotes an absolute
// address. Otherwise this is a linked coordinate conditional on an aligned
// load bias, even when that alignment is one. Neither implies valid contents.
struct LoadCoordinate {
  std::uint64_t address;
  std::uint64_t bias_alignment;

  // Address before adding any register index.
  static std::optional<LoadCoordinate> From(const Address& start, const TargetLoad& load) {
    if (!load.table_base) return {};
    return From(start, load, *load.table_base);
  }

  // The caller supplies the base proven in the same projection as the
  // operand. A normal response cannot inherit the entry prefix's proof.
  static std::optional<LoadCoordinate> From(const Address& start, const TargetLoadOperand& load,
                                            const TargetLoad::TableBase& base) {
    // Guest address addition is modular. The PC itself must be locatable.
    LoadCoordinate key{base.value + static_cast<std::uint64_t>(load.displacement), 0};
    if (base.pc_offset) {
      const auto* va = std::get_if<VirtualAddress>(&start);
      if (!va || *base.pc_offset > UINT64_MAX - va->value || base.alignment_shift >= 64)
        return {};
      key.bias_alignment = std::uint64_t{1} << base.alignment_shift;
      key.address += (va->value + *base.pc_offset) & ~(key.bias_alignment - 1);
    }
    return key;
  }

  // Only an unindexed, anchored load identifies one linked slot. The
  // coordinate still assumes the recorded alignment of the load bias.
  static std::optional<LoadCoordinate> LinkedSlot(const Address& start, const TargetLoadOperand& load,
                                                  const TargetLoad::TableBase& base) {
    if (load.index_width || load.stack || !base.pc_offset) return {};
    return From(start, load, base);
  }

  // For code containment do not infer an image coordinate by wrapping
  // the linked PC. Absolute constants have no load-bias provenance.
  static std::optional<LoadCoordinate> LinkedTarget(const Address& start,
                                                    TargetLoad::TableBase expression) {
    if (!expression.pc_offset) return {};
    const auto delta = std::bit_cast<std::int64_t>(expression.value);
    expression.value = 0;
    auto pc = From(start, TargetLoadOperand{}, expression);
    if (!pc) return {};
    const auto target = RelativeTarget(pc->address, delta);
    if (!target) return {};
    return LoadCoordinate{*target, pc->bias_alignment};
  }

  static std::optional<LoadCoordinate> ReadingValue(const Address& start, const ReadingInput& input) {
    if (!input.pc_address || input.bits != 64 ||
        input.evaluation != ReadingInput::Evaluation::kImmutable) return {};
    return LinkedTarget(start, *input.pc_address);
  }
};

// Conditional on the first load still holding the observed pointer.
struct BaseSlotObservation {
  LoadCoordinate coordinate;
  // Present only for a named object, including zero-sized declarations.
  std::optional<std::uint64_t> object_bytes{};

  std::optional<LoadCoordinate> FixedSlot(const TargetLoadOperand& load, std::uint64_t addend) const {
    constexpr std::uint64_t pointer_bytes = 8;
    if (!coordinate.bias_alignment || load.index_width || load.stack) return {};
    const auto adjusted = RelativeTarget(coordinate.address, std::bit_cast<std::int64_t>(addend));
    if (!adjusted) return {};
    const auto slot = RelativeTarget(*adjusted, load.displacement);
    if (!slot || *slot % pointer_bytes || *slot > UINT64_MAX - (pointer_bytes - 1)) return {};
    if (object_bytes && (*object_bytes < pointer_bytes || *object_bytes - 1 > UINT64_MAX - coordinate.address ||
                         *slot < coordinate.address || *slot - coordinate.address > *object_bytes - pointer_bytes))
      return {};
    return LoadCoordinate{*slot, coordinate.bias_alignment};
  }
};

// A projection publishes one source per physical load result. Start only
// from anchored observations, so a cycle cannot seed itself. Each result
// wakes its consumers once, even when several calls share a long suffix.
using BaseSlotIndex = std::map<std::pair<std::size_t, LoadPart>, BaseSlotObservation>;

// Both projections name a physical read by offset and pair element.
// Entry regions link by local index, call summaries by producer identity.
inline const TargetLoadOperand* PriorBase(std::span<const TargetLoad> loads, const TargetLoad& load) {
  if (load.table_base || !load.base_read || *load.base_read >= loads.size()) return nullptr;
  return &loads[*load.base_read];
}

template<class Load>
inline void FollowBaseSlots(std::span<const Load> loads, BaseSlotIndex& slots, auto observe)
    requires (std::same_as<Load, TargetBaseLoad> || std::same_as<Load, TargetLoad>) &&
    requires(std::size_t index, const BaseSlotObservation& base, LoadCoordinate address) {
      { observe(index, base, address) } -> std::same_as<std::optional<BaseSlotObservation>>;
    }
{
  if (slots.empty()) return;
  using Key = BaseSlotIndex::key_type;
  struct Consumer {
    std::size_t index;
    const TargetLoadOperand& operand;
    std::uint64_t addend;
  };
  std::multimap<Key, Consumer> consumers;
  for (std::size_t i = 0; i < loads.size(); ++i) {
    const auto& load = loads[i];
    if constexpr (std::same_as<Load, TargetLoad>) {
      if (const auto* source = PriorBase(loads, load))
        consumers.emplace(Key{source->offset, source->part}, Consumer{i, load, 0});
    } else {
      const auto& source = load.base_source;
      if (!load.selection_input_only && source && !source->computed_index &&
          source->kind == ReadingCall::BaseSource::Kind::kLoad)
        consumers.emplace(Key{source->offset, source->part}, Consumer{i, load.operand, source->value});
    }
  }
  if (consumers.empty()) return;
  std::vector<BaseSlotIndex::const_iterator> pending;
  for (auto it = slots.begin(); it != slots.end(); ++it) pending.push_back(it);
  while (!pending.empty()) {
    const auto& [key, base] = *pending.back();
    pending.pop_back();
    const auto [first, last] = consumers.equal_range(key);
    for (auto it = first; it != last; ++it) {
      const auto& [index, operand, addend] = it->second;
      const auto address = base.FixedSlot(operand, addend);
      if (!address) continue;
      if (auto next = observe(index, base, *address)) {
        const auto [position, inserted] = slots.emplace(Key{operand.offset, operand.part}, *next);
        if (inserted) pending.push_back(position);
      }
    }
  }
}

// An operand of a computation is not itself a destination. Follow only
// identity alternatives, once per region even when many stops share them.
inline bool RestoredJump(const EntryStop& stop, const RegisterDestination& reg) {
  return stop.kind == EntryStop::Kind::kJump && !reg.authenticated && reg.frame == ExitFrame::kRestored;
}
enum class TargetScope { kObservation, kRestoredJump };
inline std::vector<bool> DirectTargetSources(const TargetSources& sources,
                                             std::span<const EntryStop> stops,
                                             TargetScope scope = TargetScope::kObservation) {
  std::vector<bool> direct(sources.nodes.size());
  std::vector<std::uint32_t> work;
  const auto include = [&](std::uint32_t id) {
    if (id < direct.size() && !direct[id]) {
      direct[id] = true;
      work.push_back(id);
    }
  };
  for (const auto& stop : stops) {
    const auto* reg = std::get_if<RegisterDestination>(&stop.destination);
    if (reg && !reg->authenticated && reg->target_source &&
        (scope == TargetScope::kObservation || RestoredJump(stop, *reg))) include(*reg->target_source);
  }
  for (std::size_t i = 0; i < work.size(); ++i)
    if (const auto* merge = std::get_if<TargetSources::Merge>(&sources.nodes[work[i]]))
      for (auto input : merge->inputs) include(input);
  return direct;
}

struct DispatchTableKey {
  std::uint64_t address;
  std::uint64_t bias_alignment;
  std::uint8_t stride;
  auto operator<=>(const DispatchTableKey&) const = default;

  // Only complete pointer-width elements. The two module indices are
  // sorted by slot, while the import write list retains loader order.
  enum class Declaration { kDefinition, kImport };
  template<class Visit>
  void VisitDeclarations(const ModuleInfo& module, std::uint64_t upper, Visit visit) const {
    if (!bias_alignment || stride != 8 || address % 8 || upper > (UINT64_MAX - address) / stride ||
        !module.import_writes || module.incomplete) return;
    const auto limit = address + upper * stride;
    const auto& writes = *module.import_writes;
    const auto scan = [&](const auto& slots, auto coordinate, auto emit) {
      auto it = std::ranges::lower_bound(slots, address, {}, coordinate);
      for (; it != slots.end(); ++it) {
        const auto at = coordinate(*it);
        if (at > limit) break;
        emit((at - address) / stride, it);
      }
    };
    scan(module.pointer_definitions, [](const ProcedureDefinition& d) { return d.destination.value; },
         [&](auto index, auto it) { visit(index, Declaration::kDefinition, it - module.pointer_definitions.begin()); });
    scan(module.function_slots, [&](std::size_t id) { return writes[id].destination.value; },
         [&](auto index, auto it) { visit(index, Declaration::kImport, *it); });
  }

  static std::optional<DispatchTableKey> From(const Address& start, const TargetLoad& load) {
    if (!load.index_width || !load.scale) return {};
    const auto base = LoadCoordinate::From(start, load);
    if (!base) return {};
    return DispatchTableKey{base->address, base->bias_alignment, load.scale};
  }
};

// Conditional file observation only. Neither the address nor the extent
// proves a runtime register value. A local definition may be interposed.
struct DispatchTableObservation {
  DispatchTableKey key;
  std::uint64_t upper;

  static std::optional<DispatchTableObservation> From(LoadCoordinate base, const TargetLoad& load,
                                                       std::optional<std::uint64_t> object_bytes = {}) {
    if (!base.bias_alignment || load.table_base || !load.index_width ||
        load.scale != 8 || load.displacement || base.address % 8) return {};
    auto upper = load.index_upper;
    if (object_bytes) {
      const auto count = *object_bytes / load.scale;
      if (!count || *object_bytes - 1 > UINT64_MAX - base.address) return {};
      upper = std::min(upper.value_or(UINT64_MAX), count - 1);
    }
    if (!upper || *upper > (UINT64_MAX - base.address) / load.scale) return {};
    return DispatchTableObservation{{base.address, base.bias_alignment, load.scale}, *upper};
  }
};

// A relative table has two independent coordinates. A common image bias
// cancels in the offsets only if it preserves both PC alignments.
struct RelativeTableKey {
  std::uint64_t address, destination_base, bias_alignment;
  unsigned stride, bits, shift;
  bool sign;
  bool subtract = false;
  auto operator<=>(const RelativeTableKey&) const = default;

  static constexpr bool ElementWidth(unsigned width) {
    return width == 8 || width == 16 || width == 32 || width == 64;
  }

  static std::optional<RelativeTableKey> From(const Address& start, const RelativeTableTarget& target) {
    const auto data = DispatchTableKey::From(start, target.load);
    const auto base = LoadCoordinate::From(start, TargetLoadOperand{}, target.base);
    if (!data || !data->bias_alignment || !base || !base->bias_alignment ||
        !ElementWidth(target.bits) || target.shift >= 64)
      return {};
    return RelativeTableKey{data->address, base->address,
                            std::max(data->bias_alignment, base->bias_alignment),
                            data->stride, target.bits, target.shift, target.sign, target.subtract};
  }

  // Reject a truncated extent before walking even the first element.
  bool Covers(Bytes bytes, std::uint64_t upper) const {
    const auto width = bits / 8;
    return stride && width && width <= bytes.size() && upper <= (bytes.size() - width) / stride &&
           width - 1 <= UINT64_MAX - address && upper <= (UINT64_MAX - address - (width - 1)) / stride;
  }

  // A file observation is useful only when the linked address is
  // representable without wrapping. Guest execution remains modular.
  std::optional<VirtualAddress> Destination(std::uint64_t element) const {
    if (!ElementWidth(bits) || shift >= 64) return {};
    const auto mask = UINT64_MAX >> (64 - bits);
    if (element > mask) return {};
    const bool negative = sign && element > (mask >> 1);
    const auto magnitude = negative ? (mask - element) + 1 : element;
    // Reverse the direction, never negate a signed minimum.
    const bool backward = negative != subtract;
    const auto room = backward ? destination_base : UINT64_MAX - destination_base;
    if (magnitude > (room >> shift)) return {};
    const auto delta = magnitude << shift;
    return VirtualAddress{backward ? destination_base - delta : destination_base + delta};
  }
};

// Borrowed from one Backend visit. Separate the observed load from any
// later interpretation as an instruction or a function entry.
struct RelativeTableView {
  RelativeTableKey key;
  Bytes bytes;
  ByteOrder order;
  std::uint64_t upper;

  static std::optional<RelativeTableView> From(const Backend& backend, const Address& start,
                                               const RelativeTableTarget& target) {
    const auto key = RelativeTableKey::From(start, target);
    if (!key || !target.load.index_upper) return {};
    const auto data = backend.ReadOnlyData({key->address});
    if (!key->Covers(data, *target.load.index_upper)) return {};
    return RelativeTableView{*key, data, backend.Describe().order, *target.load.index_upper};
  }

  std::optional<std::uint64_t> Element(std::uint64_t index) const {
    if (index > upper || !key.Covers(bytes, index)) return {};
    const unsigned width = key.bits / 8;
    const auto element = bytes.subspan(index * key.stride, width);
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
      value = (value << 8) | element[order == ByteOrder::kBig ? i : width - i - 1];
    return value;
  }
};
}  // namespace abcd::artifact
