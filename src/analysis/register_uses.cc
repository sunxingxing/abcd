// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/register_uses.h"

#include <algorithm>
#include <memory_resource>
#include <stdexcept>

#include "abcd/analysis/semantic_ir.h"
#include "register_flow.h"

namespace abcd::analysis {
namespace {
bool SlotLess(ScalarSlot left, ScalarSlot right) {
  const auto* a = std::get_if<abc::RegisterId>(&left);
  const auto* b = std::get_if<abc::RegisterId>(&right);
  if (!a || !b) return !a && b;
  return a->value < b->value;
}
bool SameSlot(ScalarSlot left, ScalarSlot right) {
  return !SlotLess(left, right) && !SlotLess(right, left);
}
enum class AccessKind { kRead, kWrite };
struct RegisterEvent {
  ScalarSlot slot;
  BlockId block;
  std::uint32_t instruction;
  AccessKind kind;
};
}  // namespace

std::optional<RegisterBindingId> RegisterUses::Find(ScalarSlot slot) const {
  const auto bindings = Bindings();
  const auto found =
      std::lower_bound(bindings.begin(), bindings.end(), slot,
                       [](const RegisterBinding& item, ScalarSlot key) {
                         return SlotLess(item.slot, key);
                       });
  if (found == bindings.end() || !SameSlot(found->slot, slot)) return {};
  return RegisterBindingId{static_cast<std::size_t>(found - bindings.begin())};
}
std::span<const BlockId> RegisterUses::Definitions(RegisterBindingId id) const {
  if (id.value >= Bindings().size()) return {};
  const auto& binding = bindings_[id.value];
  if (binding.definitions_count == 0) return {};
  return {definitions_.get() + binding.definitions_begin,
          binding.definitions_count};
}
std::span<const BlockId> RegisterUses::UpwardUses(RegisterBindingId id) const {
  if (id.value >= Bindings().size()) return {};
  const auto& binding = bindings_[id.value];
  if (binding.upward_count == 0) return {};
  return {upward_.get() + binding.upward_begin, binding.upward_count};
}
std::size_t RegisterUses::AllocatedBytes() const {
  return Bindings().size_bytes() +
         (definitions_ ? definitions_count_ * sizeof(BlockId) : 0) +
         (upward_ ? upward_count_ * sizeof(BlockId) : 0);
}

std::variant<RegisterUses, RegisterUseFailure> RegisterUses::Build(
    const abc::MethodBody& body, const NormalFlow& graph,
    std::uint64_t frame_size,
    std::span<const SemanticInstruction> semantics) {
  return BuildImpl(&body, detail::RegisterFlow{graph}, frame_size, semantics, {});
}
std::variant<RegisterUses, RegisterUseFailure> RegisterUses::BuildSites(
    std::span<const RegisterSite> sites, const NormalFlow& graph,
    std::uint64_t frame_size) {
  return BuildImpl(nullptr, detail::RegisterFlow{graph}, frame_size, {}, sites);
}
std::variant<RegisterUses, RegisterUseFailure> RegisterUses::BuildImpl(
    const abc::MethodBody* body, const detail::RegisterFlow& graph,
    std::uint64_t frame_size,
    std::span<const SemanticInstruction> semantics,
    std::span<const RegisterSite> sites, detail::SsaLayout* layout) {
  using Error = RegisterUseError;
  if (body && (!body->tries.empty() || !body->handlers.empty()))
    return RegisterUseFailure{Error::kExceptionRegions, {}, {}};
  const auto count = body ? body->instructions.size() : graph.EffectCount(sites);
  if (count > UINT32_MAX)
    return RegisterUseFailure{Error::kResourceLimit, {}, {}};
  if (graph.Size() > count || !graph.ValidRanges())
    return RegisterUseFailure{Error::kInvalidGraph, {}, {}};
  if (!semantics.empty() && semantics.size() != count)
    return RegisterUseFailure{Error::kInvalidEffects, {}, {}};
  try {
    const auto supplied = body ? semantics.size() : graph.EffectCount(sites);
    for (std::size_t i = 0; i < supplied; ++i) {
      const auto pc = body ? semantics[i].pc : graph.EffectPc(sites, i);
      const auto& effect = body ? semantics[i].effects.normal_registers : graph.Effect(sites, i);
      const auto valid_slot = [&](ScalarSlot slot) {
        const auto* reg = std::get_if<abc::RegisterId>(&slot);
        return !reg || reg->value < frame_size;
      };
      if ((body && pc != body->instructions[i].offset) ||
          effect.read_count > effect.reads.size() ||
          (effect.write && !valid_slot(*effect.write)))
        return RegisterUseFailure{Error::kInvalidEffects, pc, {}};
      for (std::size_t read = 0; read < effect.read_count; ++read) {
        if (!valid_slot(effect.reads[read]))
          return RegisterUseFailure{Error::kInvalidEffects, pc, {}};
      }
      if (effect.range &&
          (effect.range->first.value > frame_size ||
           effect.range->count > frame_size - effect.range->first.value ||
           (effect.range->count != 0 &&
            std::uint64_t(effect.range->first.value) + effect.range->count - 1 >
                UINT32_MAX) ||
           effect.range->count > UINT32_MAX - effect.read_count))
        return RegisterUseFailure{Error::kInvalidEffects, pc, {}};
    }
    std::size_t covered = 0;
    for (std::size_t i = 0; i < graph.Size(); ++i) {
      const auto block = graph.Sites(i);
      if (block.first != covered || block.count == 0 ||
          block.count > count - covered || !graph.Valid(i))
        return RegisterUseFailure{Error::kInvalidGraph, graph.Begin(i), {}};
      covered += block.count;
      for (std::size_t j = 0; j < graph.Count(i); ++j) {
        const auto edge = graph.Edge(i, j);
        if (edge.target.value >= graph.Size())
          return RegisterUseFailure{Error::kInvalidGraph, graph.Begin(i), {}};
        switch (edge.kind) {
          case FlowEdgeKind::kTaken:
          case FlowEdgeKind::kFallthrough:
            break;
          case FlowEdgeKind::kResume:
            return RegisterUseFailure{Error::kResumeEdge, graph.Begin(i), {}};
          default:
            return RegisterUseFailure{Error::kInvalidGraph, graph.Begin(i), {}};
        }
      }
    }
    if (graph.Size() == 0 || covered != count)
      return RegisterUseFailure{Error::kInvalidGraph, {}, {}};
    if (layout) {
      layout->linear = graph.Size() == 1 && graph.Count(0) == 0;
      if (!layout->linear) layout->blocks.resize(graph.Size());
    }
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<std::uint8_t> reached(graph.Size(), 0, &memory);
    std::pmr::vector<BlockId> pending{&memory};
    std::pmr::vector<RegisterEvent> events{&memory};
    reached[0] = 1;
    pending.push_back({0});
    RegisterUses result;
    for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
      const auto id = pending[cursor];
      const auto block = graph.Sites(id.value);
      const auto first_read = layout ? layout->reads : 0;
      const auto first_write = layout ? layout->writes : 0;
      for (std::size_t pc = block.first;
           pc < std::size_t(block.first) + block.count;
           ++pc) {
        ++result.work.instructions;
        const auto offset = body ? body->instructions[pc].offset : graph.EffectPc(sites, pc);
        const auto lifted = !body
            ? std::variant<RegisterEffect, ScalarError>{graph.Effect(sites, pc)}
            : semantics.empty()
            ? LiftRegisterEffect(body->instructions[pc].decoded, frame_size)
            : std::variant<RegisterEffect, ScalarError>{
                  semantics[pc].effects.normal_registers};
        if (const auto* error = std::get_if<ScalarError>(&lifted))
          return RegisterUseFailure{Error::kInstruction, offset,
                                    *error};
        const auto& effect = std::get<RegisterEffect>(lifted);
        if (layout) {
          const auto reads = effect.read_count + (effect.range ? effect.range->count : 0u);
          if (reads > SIZE_MAX - layout->reads)
            return RegisterUseFailure{Error::kResourceLimit, offset, {}};
          layout->reads += reads;
          layout->writes += effect.write.has_value();
          if (layout->linear) {
            for (std::size_t i = 0; i < effect.read_count; ++i) layout->Include(effect.reads[i]);
            if (effect.range) layout->Include(effect.range->first, effect.range->count);
            if (effect.write) {
              layout->Include(*effect.write);
              layout->writes_register |= std::holds_alternative<abc::RegisterId>(*effect.write);
            }
            continue;
          }
        }
        const auto append = [&](ScalarSlot slot, AccessKind kind) {
          events.push_back({slot, id, static_cast<std::uint32_t>(pc), kind});
        };
        for (std::size_t i = 0; i < effect.read_count; ++i)
          append(effect.reads[i], AccessKind::kRead);
        if (effect.range) {
          for (std::uint32_t i = 0; i < effect.range->count; ++i)
            append(abc::RegisterId{effect.range->first.value + i},
                   AccessKind::kRead);
        }
        if (effect.write) append(*effect.write, AccessKind::kWrite);
      }
      if (layout && !layout->linear)
        layout->blocks[id.value] = {layout->reads - first_read, layout->writes - first_write};
      for (std::size_t i = 0; i < graph.Count(id.value); ++i) {
        const auto target = graph.Target(id.value, i);
        if (!reached[target.value]) {
          reached[target.value] = 1;
          pending.push_back(target);
        }
      }
    }
    if (layout && layout->linear) return result;
    result.work.accesses = events.size();
    std::sort(events.begin(), events.end(), [&](const auto& a, const auto& b) {
      if (!SameSlot(a.slot, b.slot)) return SlotLess(a.slot, b.slot);
      if (a.block != b.block) return a.block < b.block;
      if (a.instruction != b.instruction) return a.instruction < b.instruction;
      return a.kind < b.kind;
    });
    std::pmr::vector<RegisterBinding> bindings{&memory};
    std::pmr::vector<BlockId> definitions{&memory}, upward{&memory};
    // One sorted pass, not one CFG scan per binding. A self-copy reads before
    // writing; later reads after that first definition cannot seed live-in.
    for (std::size_t cursor = 0; cursor < events.size();) {
      RegisterBinding binding{events[cursor].slot, definitions.size(), 0,
                              upward.size(), 0};
      do {
        const auto block = events[cursor].block;
        bool defined = false, used = false;
        do {
          if (events[cursor].kind == AccessKind::kWrite)
            defined = true;
          else if (!defined)
            used = true;
          ++cursor;
        } while (cursor < events.size() &&
                 SameSlot(events[cursor].slot, binding.slot) &&
                 events[cursor].block == block);
        if (defined) definitions.push_back(block);
        if (used) upward.push_back(block);
      } while (cursor < events.size() &&
               SameSlot(events[cursor].slot, binding.slot));
      binding.definitions_count =
          definitions.size() - binding.definitions_begin;
      binding.upward_count = upward.size() - binding.upward_begin;
      bindings.push_back(binding);
    }
    // Admit owned arrays while all scratch is still live, including vector
    // growth overlap. No scratch pointer escapes and failure publishes nothing.
    const auto copy = [&]<class T>(const std::pmr::vector<T>& source,
                                   std::unique_ptr<T[]>& target) {
      if (!source.empty()) {
        target = std::make_unique<T[]>(source.size());
        std::copy(source.begin(), source.end(), target.get());
      }
    };
    copy(bindings, result.bindings_);
    copy(definitions, result.definitions_);
    copy(upward, result.upward_);
    result.count_ = bindings.size();
    result.definitions_count_ = definitions.size();
    result.upward_count_ = upward.size();
    return result;
  } catch (const std::bad_alloc&) {
    return RegisterUseFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) {
    return RegisterUseFailure{Error::kResourceLimit, {}, {}};
  }
}
}  // namespace abcd::analysis
