// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "debug_names.h"
#include "../phase_arena.h"
#include <algorithm>
#include <map>
#include "abcd/analysis/semantic_ir.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
std::optional<abc::MetadataError> ResolveDebugNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::FrameLayout& frame,
    const abc::MethodBody& body, const analysis::ValueProgram& graph,
    const abc::DebugScopes& scopes, std::vector<std::u16string>& names,
    std::vector<ValueNameSyntax>& hints) {
  using namespace analysis;
  PhaseArena scratch;
  std::pmr::vector<const abc::DebugLocal*> ranges{&scratch};
  for (const auto& local : scopes.locals) {
    if (local.reg >= 0 && static_cast<std::uint32_t>(local.reg) < frame.locals &&
        local.end && local.start < *local.end) ranges.push_back(&local);
  }
  if (ranges.empty()) return {};
  const auto key = [](const auto* local) { return std::pair{local->reg, local->start}; };
  std::sort(ranges.begin(), ranges.end(), [&](auto a, auto b) { return key(a) < key(b); });
  // Reject ambiguous lifetimes even for stores outside the overlap.
  for (std::size_t i = 1; i < ranges.size(); ++i)
    if (ranges[i]->reg == ranges[i-1]->reg && ranges[i]->start < *ranges[i-1]->end) return {};
  std::pmr::vector<std::pair<ValueId, abc::EntityOffset>> proposals{&scratch};
  const auto observe = [&](const ScalarSlot& write, ValueId value, const ValueOrigin& origin) {
    const auto* reg = std::get_if<abc::RegisterId>(&write);
    if (!reg || reg->value >= frame.locals || reg->value > INT32_MAX) return;
    const auto target = std::pair{static_cast<std::int32_t>(reg->value), origin.pc.value};
    const auto after = std::upper_bound(ranges.begin(), ranges.end(), target,
        [&](auto point, auto range) { return point < key(range); });
    if (after == ranges.begin()) return;
    const auto& range = **std::prev(after);
    if (range.reg != target.first || target.second >= *range.end) return;
    const auto& definition = graph.values[value.value];
    if (definition.life != ValueLife::kLive ||
        std::holds_alternative<EntryDefinition>(definition.origin)) return;
    proposals.emplace_back(value, range.name);
  };
  for (const auto& op : graph.ops) {
    if (op.origin.value >= graph.origins.size()) continue;
    const auto& origin = graph.origins[op.origin.value];
    if (origin.site.value >= body.instructions.size()) continue;
    const auto& instruction = body.instructions[origin.site.value];
    if (instruction.offset != origin.pc) continue;
    auto lifted = LiftSemanticInstruction(instruction, header.profile, frame.registers, &frame);
    const auto* semantic = std::get_if<SemanticInstruction>(&lifted);
    if (!semantic) {
      if (std::get<SemanticFailure>(lifted).kind == SemanticError::kResourceLimit)
        return abc::MetadataError::kResourceLimit;
      continue;
    }
    const auto& effect = semantic->effects.normal_registers;
    // A merge can reside directly in a named register with no subsequent store.
    // Use the original read ordinal, never the printed operand order.
    for (std::size_t i = 0; i < op.use_count; ++i) {
      const auto& use = graph.uses[op.first_use.value + i];
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (!value || !use.input || use.input->site != origin.site ||
          !std::holds_alternative<PhiDefinition>(graph.values[value->value].origin)) continue;
      const auto ordinal = use.input->ordinal;
      if (ordinal < effect.read_count) observe(effect.reads[ordinal], *value, origin);
      else if (effect.range && ordinal - effect.read_count < effect.range->count)
        observe(abc::RegisterId{effect.range->first.value + (ordinal - effect.read_count)}, *value, origin);
    }
    if (!op.result || !effect.write) continue;
    // Copy canonicalization rewrites uses before retiring the transport op.
    // Its retained input identifies the source value, including a phi join.
    auto value = *op.result;
    if (std::holds_alternative<ValueCopy>(op.operation) && op.use_count == 1) {
      const auto& input = graph.uses[op.first_use.value];
      if (const auto* source = std::get_if<ValueId>(&input.operand)) value = *source;
    }
    observe(*effect.write, value, origin);
  }
  std::sort(proposals.begin(), proposals.end());
  std::pmr::map<abc::EntityOffset, std::optional<NameId>> spellings{&scratch};
  for (std::size_t i = 0; i < proposals.size();) {
    const auto [value, offset] = proposals[i++];
    while (i < proposals.size() && proposals[i].first == value) ++i;
    if (proposals[i-1].second != offset) continue;
    auto [it, fresh] = spellings.try_emplace(offset);
    if (!fresh) {
      if (it->second) hints.push_back({value, *it->second});
      continue;
    }
    auto decoded = abc::ReadStringEntity(file, header, offset);
    if (const auto* error = std::get_if<abc::MetadataError>(&decoded)) {
      if (*error == abc::MetadataError::kRead || *error == abc::MetadataError::kFileChanged ||
          *error == abc::MetadataError::kResourceLimit) return *error;
      continue;
    }
    auto& name = std::get<std::u16string>(decoded);
    if (name == u"globalThis" || !IsSourceIdentifier(std::u16string_view(name))) continue;
    if (names.size() >= UINT32_MAX) return abc::MetadataError::kResourceLimit;
    it->second = NameId{static_cast<std::uint32_t>(names.size())};
    hints.push_back({value, *it->second});
    names.push_back(std::move(name));
  }
  return {};
}
}  // namespace abcd::source
