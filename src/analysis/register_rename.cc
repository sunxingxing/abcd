// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <map>

#include "abcd/analysis/semantic_ir.h"
#include "register_ssa_builder.h"

namespace abcd::analysis {
RegisterEffect RegisterSsa::Builder::Effect(std::size_t i) const {
  if (!body) return graph.Effect(sites, i);
  if (!semantics.empty()) return semantics[i].effects.normal_registers;
  return std::get<RegisterEffect>(LiftRegisterEffect(body->instructions[i].decoded, frame_size));
}

void RegisterSsa::Builder::RenameLinear() {
  auto& ranges = layout.ranges;
  std::ranges::sort(ranges, {}, &detail::SsaLayout::Range::first);
  std::size_t n = 0;
  for (const auto range : ranges) {
    if (n && range.first <= ranges[n - 1].end)
      ranges[n - 1].end = std::max(ranges[n - 1].end, range.end);
    else
      ranges[n++] = range;
  }
  const auto accesses = ranges.size();
  ranges.resize(n);
  std::size_t bindings = 0;
  for (auto& range : ranges) {
    range.base = bindings;
    if (range.end - range.first > UINT32_MAX - bindings)
      throw std::length_error("SSA entry index");
    bindings += static_cast<std::size_t>(range.end - range.first);
  }
  // Keep ordinary scalar code dense. Prefer intervals when storing one
  // row per source access costs less than the expanded read array.
  if (accesses && layout.reads / accesses > sizeof(Compact::Row) / sizeof(SsaRead)) {
    RenameIntervals(bindings);
    return;
  }
  Allocate(bindings);
  const auto index = [&](ScalarSlot slot) {
    const auto key = detail::SsaLayout::Key(slot);
    const auto it = std::ranges::upper_bound(ranges, key, {}, &detail::SsaLayout::Range::first);
    const auto& range = it[-1];  // Every access contributed its full range above.
    return range.base + static_cast<std::size_t>(key - range.first);
  };
  // For a read-only argument window the entry index is already the SSA
  // value ID. Only a register write needs a mutable version table.
  std::pmr::vector<SsaValueId> current{&memory};
  if (layout.writes_register) current.reserve(bindings);
  for (const auto& range : ranges) {
    for (auto key = range.first; key < range.end; ++key) {
      const auto slot = key ? ScalarSlot{abc::RegisterId{static_cast<std::uint32_t>(key - 1)}}
                            : ScalarSlot{Accumulator{}};
      const auto entry = Define(slot, MethodEntry{});
      if (layout.writes_register) current.push_back(entry);
    }
  }
  SsaValueId accumulator{};
  const auto value = [&](std::size_t binding) {
    return layout.writes_register ? current[binding] : SsaValueId{static_cast<std::uint32_t>(binding)};
  };
  instructions = graph.Sites(0).count;
  for (std::uint32_t i = 0; i < instructions; ++i) {
    const auto effect = Effect(i);
    const InstructionId instruction{i};
    std::uint32_t ordinal = 0;
    for (std::size_t j = 0; j < effect.read_count; ++j) {
      const auto slot = effect.reads[j];
      Read(instruction, ordinal++, std::holds_alternative<Accumulator>(slot) ? accumulator : value(index(slot)));
    }
    if (effect.range && effect.range->count) {
      const auto first = index(effect.range->first);
      for (std::uint32_t j = 0; j < effect.range->count; ++j)
        Read(instruction, ordinal++, value(first + j));
    }
    if (effect.write) {
      const auto next = Define(*effect.write, InstructionValue{instruction});
      if (std::holds_alternative<Accumulator>(*effect.write)) accumulator = next;
      else current[index(*effect.write)] = next;
      Write(instruction, next);
    }
  }
}

// For one acyclic block, every register starts at its sorted entry ID.
// Only written slots need versions. Split reads at those slots so a run
// never crosses an overwritten value or a gap in the register file.
void RegisterSsa::Builder::RenameIntervals(std::size_t bindings) {
  if (layout.writes > UINT32_MAX - bindings)
    throw std::length_error("SSA value index");
  value_capacity = bindings + layout.writes;
  output.compact_.reset(new Compact);
  auto& compact = *output.compact_;
  compact.entries = std::move(layout.ranges);
  compact.bindings = bindings;
  output.value_count_ = bindings;
  if (layout.writes) {
    output.values_ = std::make_unique_for_overwrite<RegisterValue[]>(layout.writes);
    output.writes_ = std::make_unique_for_overwrite<SsaWrite[]>(layout.writes);
  }
  std::map<std::uint64_t, SsaValueId> versions;
  instructions = graph.Sites(0).count;
  for (std::uint32_t i = 0; i < instructions; ++i) {
    const InstructionId instruction{i};
    const auto effect = Effect(i);
    std::uint32_t ordinal = 0;
    const auto append = [&](SsaValueId value, std::uint32_t count) {
      compact.rows.push_back({output.read_count_, {{instruction, ordinal, value}, count}});
      output.read_count_ += count;
      ordinal += count;
    };
    const auto read = [&](ScalarSlot slot, std::uint32_t count) {
      auto key = detail::SsaLayout::Key(slot);
      const auto end = key + count;
      const auto entry = std::ranges::upper_bound(
          compact.entries, key, {}, &detail::SsaLayout::Range::first);
      const auto& range = entry[-1];
      auto next = versions.lower_bound(key);
      while (key < end) {
        if (next != versions.end() && next->first == key) {
          append(next->second, 1);
          ++next;
          ++key;
        } else {
          const auto stop = next == versions.end() ? end : std::min(next->first, end);
          append({static_cast<std::uint32_t>(range.base + (key - range.first))},
                 static_cast<std::uint32_t>(stop - key));
          key = stop;
        }
      }
    };
    for (std::size_t j = 0; j < effect.read_count; ++j) read(effect.reads[j], 1);
    if (effect.range && effect.range->count) read(effect.range->first, effect.range->count);
    if (effect.write) {
      const SsaValueId id{static_cast<std::uint32_t>(output.value_count_++)};
      output.values_[output.write_count_] = {*effect.write, InstructionValue{instruction}};
      versions[detail::SsaLayout::Key(*effect.write)] = id;
      Write(instruction, id);
    }
  }
}

void RegisterSsa::Builder::Rename(const RegisterUses& uses,
                                  const DominatorTree& tree) {
  struct Undo {
    RegisterBindingId binding;
    SsaValueId previous;
  };
  struct Frame {
    std::uint32_t end;
    std::size_t undo_begin;
  };
  std::pmr::vector<Undo> undo{&memory};
  std::pmr::vector<Frame> frames{&memory};
  std::pmr::vector<SsaValueId> current{&memory};
  std::pmr::vector<BlockId> preorder(tree.nodes.size(), {}, &memory);
  std::pmr::vector<std::size_t> phi_begin(tree.nodes.size() + 1, 0, &memory);
  std::size_t reachable = 0;
  detail::SsaLayout::Offset end;
  // Blocks partition the program in instruction order. The dominator walk
  // writes into those disjoint slices, even when it visits a later block first.
  for (std::size_t i = 0; i < tree.nodes.size(); ++i) {
    auto& block = layout.blocks[i];
    end.reads += block.reads;
    end.writes += block.writes;
    block = end;
    if (tree.nodes[i].begin != 0) {
      preorder[tree.nodes[i].begin - 1] = {static_cast<std::uint32_t>(i)};
      ++reachable;
    }
  }
  current.reserve(uses.Bindings().size());
  for (const auto& binding : uses.Bindings())
    current.push_back(Define(binding.slot, MethodEntry{}));
  for (auto& phi : phis) {
    const auto slot = uses.Bindings()[phi.binding.value].slot;
    phi.value = Define(slot, PhiValue{phi.block});
    ++phi_begin[std::size_t(phi.block.value) + 1];
    // Entry can be a loop header. Its initial invocation is a real Phi input,
    // independent of incoming backedges and their current versions.
    if (phi.block.value == 0) {
      inputs.push_back({phi.value, MethodEntry{}, current[phi.binding.value]});
    }
  }
  for (std::size_t i = 1; i < phi_begin.size(); ++i) {
    phi_begin[i] += phi_begin[i - 1];
  }
  const auto assign = [&](RegisterBindingId binding, SsaValueId value) {
    undo.push_back({binding, current[binding.value]});
    current[binding.value] = value;
  };
  // Dominator subtree intervals replace recursive DFS. Undo only actual writes;
  // copying the full register map at every child would be quadratic.
  for (std::size_t order = 0; order < reachable; ++order) {
    const auto id = preorder[order];
    const auto& node = tree.nodes[id.value];
    while (!frames.empty() && node.begin >= frames.back().end) {
      while (undo.size() > frames.back().undo_begin) {
        const auto restored = undo.back();
        current[restored.binding.value] = restored.previous;
        undo.pop_back();
      }
      frames.pop_back();
    }
    frames.push_back({node.end, undo.size()});
    for (auto i = phi_begin[id.value]; i < phi_begin[std::size_t(id.value) + 1];
         ++i)
      assign(phis[i].binding, phis[i].value);
    const auto block = graph.Sites(id.value);
    const auto first = id.value ? layout.blocks[id.value - 1] : detail::SsaLayout::Offset{};
    output.read_count_ = first.reads;
    output.write_count_ = first.writes;
    for (std::size_t i = block.first;
         i < std::size_t(block.first) + block.count;
         ++i) {
      ++instructions;
      const InstructionId instruction{static_cast<std::uint32_t>(i)};
      // Def/use indexing and renaming consume the identical immutable effects.
      // Never re-lift bytecode when the owning semantic path supplied its IR.
      const auto effect = Effect(i);
      std::uint32_t ordinal = 0;
      const auto read = [&](ScalarSlot slot) {
        const auto binding = *uses.Find(slot);
        Read(instruction, ordinal++, current[binding.value]);
      };
      for (std::size_t r = 0; r < effect.read_count; ++r) read(effect.reads[r]);
      if (effect.range && effect.range->count) {
        // Every slot in this interval is present and bindings are sorted.
        const auto first = uses.Find(effect.range->first)->value;
        for (std::uint32_t r = 0; r < effect.range->count; ++r)
          Read(instruction, ordinal++, current[first + r]);
      }
      if (effect.write) {
        const auto value = Define(*effect.write, InstructionValue{instruction});
        assign(*uses.Find(*effect.write), value);
        Write(instruction, value);
      }
    }
    if (output.read_count_ != layout.blocks[id.value].reads ||
        output.write_count_ != layout.blocks[id.value].writes)
      throw std::length_error("SSA block layout mismatch");
    for (std::size_t edge = 0; edge < graph.Count(id.value); ++edge) {
      const auto target = graph.Target(id.value, edge).value;
      for (auto i = phi_begin[target]; i < phi_begin[std::size_t(target) + 1];
           ++i) {
        inputs.push_back({phis[i].value,
                          SsaEdge{id, static_cast<std::uint8_t>(edge)},
                          current[phis[i].binding.value]});
      }
    }
  }
  output.read_count_ = end.reads;
  output.write_count_ = end.writes;
  std::sort(inputs.begin(), inputs.end(),
            [&](const PhiInput& a, const PhiInput& b) {
              if (a.phi != b.phi) return a.phi < b.phi;
              const auto* left = std::get_if<SsaEdge>(&a.edge);
              const auto* right = std::get_if<SsaEdge>(&b.edge);
              if (!left || !right) return !left && right;
              return left->source != right->source
                         ? left->source < right->source
                         : left->successor < right->successor;
            });
}
}  // namespace abcd::analysis
