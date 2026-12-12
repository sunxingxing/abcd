// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cell_names.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include "abcd/abc/literal_array.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/scalar_expression.h"
#include "abcd/corpus/abc_file.h"
namespace abcd::source {
namespace {
using Error = TreeConstantError;
struct Site { analysis::OpId operation; abc::EntityOffset literal; std::uint16_t slots; };
struct Entry { std::uint16_t slot; abc::EntityOffset name; };
}
std::variant<std::monostate, TreeConstantError, abc::MetadataError> ResolveCellNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::EntityOffset method, const analysis::ValueProgram& graph,
    std::vector<std::u16string>& names, std::vector<LocalNameSyntax>& hints) {
  try {
    std::vector<Site> sites;
    if (graph.ops.size() >= UINT32_MAX) return Error::kResourceLimit;
    if (file.CheckReadConsistency()) return abc::MetadataError::kFileChanged;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      const auto* push = std::get_if<analysis::ValueEnvironmentPush>(&op.operation);
      if (op.life != analysis::ValueLife::kLive || !push || !push->scope) continue;
      const auto target = abc::ResolvePoolReference(file, header, index, method, *push->scope, abc::PoolEntityKind::kLiteralArray);
      if (const auto* error = std::get_if<abc::MetadataError>(&target)) return *error;
      sites.push_back({{static_cast<std::uint32_t>(i)}, std::get<abc::PoolReference>(target).offset, push->slots});
    }
    std::sort(sites.begin(), sites.end(), [&](const auto& a, const auto& b) { return a.literal < b.literal; });
    for (std::size_t first = 0; first < sites.size();) {
      auto end = first + 1; auto slots = sites[first].slots;
      while (end < sites.size() && sites[end].literal == sites[first].literal) {
        slots = std::min(slots, sites[end++].slots);
      }
      auto read = abc::ReadLiteralArray(file, header, sites[first].literal);
      if (const auto* error = std::get_if<abc::LiteralFailure>(&read))
        return error->kind == abc::LiteralError::kResourceLimit ? Error::kResourceLimit : Error::kLexicalName;
      const auto& values = std::get<abc::LiteralArray>(read).entries;
      constexpr std::size_t kPairEntries = 2;
      if (values.empty() || values.size() % kPairEntries != 1 || values.front().tag != abc::LiteralTag::kInteger)
        return Error::kLexicalName;
      std::vector<Entry> entries; entries.reserve((values.size() - 1) / kPairEntries);
      for (std::size_t i = 1; i < values.size(); i += kPairEntries) {
        if (values[i].tag != abc::LiteralTag::kString || values[i + 1].tag != abc::LiteralTag::kInteger)
          return Error::kLexicalName;
        const auto slot = std::get<abc::LiteralBits>(values[i + 1].value).value;
        if (slot >= slots) return Error::kLexicalName;
        entries.push_back({static_cast<std::uint16_t>(slot), std::get<abc::EntityOffset>(values[i].value)});
      }
      std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) { return a.slot < b.slot; });
      for (std::size_t i = 0; i < entries.size();) {
        auto next = i + 1;
        while (next < entries.size() && entries[next].slot == entries[i].slot) { ++next; }
        if (next != i + 1) { i = next; continue; }
        auto text = abc::ReadStringEntity(file, header, entries[i].name);
        if (const auto* error = std::get_if<abc::MetadataError>(&text)) return *error;
        const auto& name = std::get<std::u16string>(text);
        if (name != u"globalThis" && IsSourceIdentifier(std::u16string_view{name})) for (auto site = first; site < end; ++site) {
          if (names.size() >= UINT32_MAX) return Error::kResourceLimit;
          const NameId id{static_cast<std::uint32_t>(names.size())}; names.push_back(name);
          hints.push_back({sites[site].operation, {entries[i].slot}, id});
        }
        i = next;
      }
      first = end;
    }
    std::sort(hints.begin(), hints.end(), [&](const auto& a, const auto& b) {
      return std::pair{a.allocation.value,a.slot.value} < std::pair{b.allocation.value,b.slot.value};
    });
    if (file.CheckReadConsistency()) return abc::MetadataError::kFileChanged;
    return std::monostate{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}
