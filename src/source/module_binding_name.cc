// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_binding_name.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

#include "abcd/abc/string_entity.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
namespace {
using Error = ModuleBindingNameError;
// Output-only namespace. One scan measures its longest existing '_' run, so
// choosing a disjoint prefix cannot require repeated whole-inventory searches.
constexpr std::u16string_view kAnonymousPrefix = u"default";
}
std::variant<ModuleBindingNames, ModuleBindingNameFailure> ResolveModuleBindingNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo& module) {
  try {
    if (file.Size() != header.file_size || file.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    ModuleBindingNames result;
    result.locals.reserve(module.local_exports.size());
    result.evidence.reserve(module.local_exports.size());
    result.rows.reserve(module.local_exports.size());
    std::vector<abc::EntityOffset> entities;
    const auto add = [&](abc::EntityOffset entity) { entities.push_back(entity); };
    const auto imports = module.imports.size();
    if (module.namespace_imports.size() > entities.max_size() ||
        imports > entities.max_size() - module.namespace_imports.size())
      throw Error::kResourceLimit;
    const auto external = imports + module.namespace_imports.size();
    if (module.local_exports.size() > entities.max_size() ||
        external > entities.max_size() - module.local_exports.size())
      throw Error::kResourceLimit;
    entities.reserve(external + module.local_exports.size());
    for (const auto& entry : module.imports) add(entry.local);
    for (const auto& entry : module.namespace_imports) add(entry.local);
    for (const auto& entry : module.local_exports) add(entry.local);
    std::sort(entities.begin(), entities.end());
    entities.erase(std::unique(entities.begin(), entities.end()), entities.end());
    std::vector<std::u16string> decoded;
    decoded.reserve(entities.size());
    std::size_t underscores = 0;
    const auto observe = [&](std::u16string_view text) {
      if (!text.starts_with(kAnonymousPrefix)) return;
      std::size_t count = 0;
      while (kAnonymousPrefix.size() + count < text.size() &&
          text[kAnonymousPrefix.size() + count] == u'_') ++count;
      underscores = std::max(underscores, count + 1);
    };
    for (const auto entity : entities) {
      auto parsed = abc::ReadStringEntity(file, header, entity);
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) throw *error;
      auto text = std::get<std::u16string>(std::move(parsed));
      observe(text);
      decoded.push_back(std::move(text));
    }
    // Content equality is interned once as well: two distinct long-name
    // entities alternating in many alias rows must not rescan their text.
    std::vector<std::size_t> order, classes;
    order.reserve(decoded.size()); classes.reserve(decoded.size());
    for (std::size_t i = 0; i < decoded.size(); ++i) { order.push_back(i); classes.push_back(0); }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      return decoded[a] < decoded[b];
    });
    std::size_t group = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (i) {
        const auto& a = decoded[order[i - 1]];
        const auto& b = decoded[order[i]];
        if (a != b) ++group;
      }
      classes[order[i]] = group;
    }
    // Content classes identify the original spellings. Reuse the
    // ordering scratch to claim a unique source spelling for each VM slot.
    std::fill(order.begin(), order.end(), 0);
    bool needs_alias = false;
    const auto spelling = [&](std::size_t id, auto& names, auto& evidence) {
      const auto& text = decoded[id];
      auto name_evidence = NameEvidence::kSynthesized;
      if (IsSourceIdentifier(std::u16string_view(text))) {
        const bool claimed = std::exchange(order[classes[id]], 1U) != 0;
        name_evidence = claimed ? NameEvidence::kRenamedModuleSlot : NameEvidence::kMetadata;
      }
      evidence.push_back(name_evidence);
      if (name_evidence != NameEvidence::kMetadata) {
        needs_alias = true;
        names.emplace_back();
        return;
      }
      names.emplace_back(text);
    };
    const auto entity_index = [&](abc::EntityOffset entity) {
      const auto found = std::lower_bound(entities.begin(), entities.end(), entity);
      return static_cast<std::size_t>(found - entities.begin());
    };
    std::optional<std::size_t> previous;
    for (const auto& entry : module.local_exports) {
      const auto id = entity_index(entry.local);
      if (!previous || classes[*previous] != classes[id]) spelling(id, result.locals, result.evidence);
      previous = id;
      result.rows.push_back(result.locals.size() - 1);
    }
    result.imports.reserve(external); result.import_evidence.reserve(external);
    for (const auto& entry : module.imports)
      spelling(entity_index(entry.local), result.imports, result.import_evidence);
    for (const auto& entry : module.namespace_imports)
      spelling(entity_index(entry.local), result.imports, result.import_evidence);
    if (needs_alias) {
      // If a metadata name uses this stem, extend it past its longest underscore run.
      // Append the VM slot to distinguish nonadjacent equal sentinel rows.
      const auto prefix_size = kAnonymousPrefix.size() + underscores;
      std::u16string prefix;
      prefix.reserve(prefix_size);
      prefix.append(kAnonymousPrefix);
      prefix.append(underscores, u'_');
      const auto synthesize = [&](auto& names, const auto& evidence, std::u16string_view space) {
        for (std::size_t i = 0; i < names.size(); ++i) {
          if (evidence[i] == NameEvidence::kMetadata) continue;
          const auto number = std::to_string(i);
          const auto size = prefix.size() + space.size() + number.size();
          std::u16string name; name.reserve(size);
          name.append(prefix); name.append(space); name.append(number.begin(), number.end());
          names[i] = std::move(name);
        }
      };
      // Imports and local exports are distinct VM storage, even when their
      // metadata names coincide. Distinct suffixes keep both generated sets
      // disjoint even when their numeric indices coincide.
      synthesize(result.locals, result.evidence, u"Value");
      synthesize(result.imports, result.import_evidence, u"Import");
    }
    if (file.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    return result;
  } catch (Error error) { return ModuleBindingNameFailure{error};
  } catch (abc::MetadataError error) { return ModuleBindingNameFailure{error};
  } catch (const std::bad_alloc&) { return ModuleBindingNameFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return ModuleBindingNameFailure{Error::kResourceLimit}; }
}
}  // namespace abcd::source
