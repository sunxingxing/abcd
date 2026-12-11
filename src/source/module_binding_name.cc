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
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo& module,
    analysis::SemanticBudget budget) {
  try {
    auto bytes = budget.bytes;
    auto work = budget.work;
    const auto step = [&](std::size_t count = 1) {
      if (count > work) throw Error::kWorkLimit;
      work -= count;
    };
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > bytes / width) throw Error::kResourceLimit;
      bytes -= count * width;
    };
    const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t count) {
      admit(count, sizeof(T)); values.reserve(count);
      admit(values.capacity() - count, sizeof(T));
    };
    if (file.Size() != header.file_size || file.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    ModuleBindingNames result;
    reserve(result.locals, module.local_exports.size());
    reserve(result.evidence, module.local_exports.size());
    reserve(result.rows, module.local_exports.size());
    std::vector<abc::EntityOffset> entities;
    const auto add = [&](abc::EntityOffset entity) { step(); entities.push_back(entity); };
    const auto imports = module.imports.size();
    if (module.namespace_imports.size() > bytes / sizeof(abc::EntityOffset) ||
        imports > bytes / sizeof(abc::EntityOffset) - module.namespace_imports.size())
      throw Error::kResourceLimit;
    const auto external = imports + module.namespace_imports.size();
    if (module.local_exports.size() > bytes / sizeof(abc::EntityOffset) ||
        external > bytes / sizeof(abc::EntityOffset) - module.local_exports.size())
      throw Error::kResourceLimit;
    reserve(entities, external + module.local_exports.size());
    for (const auto& entry : module.imports) add(entry.local);
    for (const auto& entry : module.namespace_imports) add(entry.local);
    for (const auto& entry : module.local_exports) add(entry.local);
    std::sort(entities.begin(), entities.end(), [&](auto a, auto b) { step(); return a < b; });
    entities.erase(std::unique(entities.begin(), entities.end(), [&](auto a, auto b) {
      step(); return a == b;
    }), entities.end());
    std::vector<std::u16string> decoded;
    reserve(decoded, entities.size());
    std::size_t underscores = 0;
    const auto observe = [&](std::u16string_view text) {
      step(text.size() + 1);
      if (!text.starts_with(kAnonymousPrefix)) return;
      std::size_t count = 0;
      while (kAnonymousPrefix.size() + count < text.size() &&
          text[kAnonymousPrefix.size() + count] == u'_') ++count;
      underscores = std::max(underscores, count + 1);
    };
    for (const auto entity : entities) {
      step();
      auto parsed = abc::ReadStringEntity(file, header, entity, {bytes});
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) throw *error;
      auto text = std::get<std::u16string>(std::move(parsed));
      admit(text.capacity() + 1, sizeof(char16_t));
      observe(text);
      decoded.push_back(std::move(text));
    }
    // Content equality is interned once as well: two distinct long-name
    // entities alternating in many alias rows must not rescan their text.
    std::vector<std::size_t> order, classes;
    reserve(order, decoded.size()); reserve(classes, decoded.size());
    for (std::size_t i = 0; i < decoded.size(); ++i) { order.push_back(i); classes.push_back(0); }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      step(std::min(decoded[a].size(), decoded[b].size()) + 1);
      return decoded[a] < decoded[b];
    });
    std::size_t group = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
      step();
      if (i) {
        const auto& a = decoded[order[i - 1]];
        const auto& b = decoded[order[i]];
        step(std::min(a.size(), b.size()) + 1);
        if (a != b) ++group;
      }
      classes[order[i]] = group;
    }
    // Content classes identify the original spellings. Reuse the
    // ordering scratch to claim a unique source spelling for each VM slot.
    step(order.size());
    std::fill(order.begin(), order.end(), 0);
    bool needs_alias = false;
    const auto spelling = [&](std::size_t id, auto& names, auto& evidence) {
      const auto& text = decoded[id];
      step(text.size() + 1);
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
      admit(text.size() + 1, sizeof(char16_t));
      auto& copy = names.emplace_back(text);
      admit(copy.capacity() - text.size(), sizeof(char16_t));
    };
    const auto entity_index = [&](abc::EntityOffset entity) {
      const auto found = std::lower_bound(entities.begin(), entities.end(), entity,
          [&](auto a, auto b) { step(); return a < b; });
      return static_cast<std::size_t>(found - entities.begin());
    };
    std::optional<std::size_t> previous;
    for (const auto& entry : module.local_exports) {
      const auto id = entity_index(entry.local);
      if (!previous || classes[*previous] != classes[id]) spelling(id, result.locals, result.evidence);
      previous = id;
      result.rows.push_back(result.locals.size() - 1);
    }
    reserve(result.imports, external); reserve(result.import_evidence, external);
    for (const auto& entry : module.imports)
      spelling(entity_index(entry.local), result.imports, result.import_evidence);
    for (const auto& entry : module.namespace_imports)
      spelling(entity_index(entry.local), result.imports, result.import_evidence);
    if (needs_alias) {
      // If a metadata name uses this stem, extend it past its longest underscore run.
      // Append the VM slot to distinguish nonadjacent equal sentinel rows.
      const auto prefix_size = kAnonymousPrefix.size() + underscores;
      admit(prefix_size + 1, sizeof(char16_t));
      std::u16string prefix;
      prefix.reserve(prefix_size);
      admit(prefix.capacity() - prefix_size, sizeof(char16_t));
      prefix.append(kAnonymousPrefix);
      prefix.append(underscores, u'_');
      const auto synthesize = [&](auto& names, const auto& evidence, std::u16string_view space) {
        for (std::size_t i = 0; i < names.size(); ++i) {
          step();
          if (evidence[i] == NameEvidence::kMetadata) continue;
          const auto number = std::to_string(i);
          const auto size = prefix.size() + space.size() + number.size();
          admit(size + 1, sizeof(char16_t));
          std::u16string name; name.reserve(size);
          admit(name.capacity() - size, sizeof(char16_t));
          name.append(prefix); name.append(space); name.append(number.begin(), number.end());
          step(name.size()); names[i] = std::move(name);
        }
      };
      // Imports and local exports are distinct VM storage, even when their
      // metadata names coincide. Distinct suffixes keep both generated sets
      // disjoint even when their numeric indices coincide.
      synthesize(result.locals, result.evidence, u"Value");
      synthesize(result.imports, result.import_evidence, u"Import");
    }
    if (file.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    result.allocated_bytes = budget.bytes - bytes;
    result.work = budget.work - work;
    return result;
  } catch (Error error) { return ModuleBindingNameFailure{error};
  } catch (abc::MetadataError error) { return ModuleBindingNameFailure{error};
  } catch (const std::bad_alloc&) { return ModuleBindingNameFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return ModuleBindingNameFailure{Error::kResourceLimit}; }
}
}  // namespace abcd::source
