// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_aliases.h"
#include "../phase_arena.h"
#include <memory_resource>

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using Error = ModuleAliasTreeError;
void Require(bool condition, Error error) { if (!condition) throw error; }
}  // namespace

std::variant<std::uint64_t, ModuleAliasTreeError> VerifyModuleAliasTree(
    const ModuleAliases& bindings, const EvaluationPlan& evaluation,
    const FunctionTree& tree, std::span<const ModuleSyntax> additional) {
  try {
    Require(tree.identity == bindings.identity && tree.method == bindings.method, Error::kIdentity);
    Require(tree.value_revision == bindings.revision && tree.cfg_revision == bindings.cfg_revision &&
        evaluation.revision == bindings.revision && evaluation.cfg_revision == bindings.cfg_revision, Error::kRevision);
    Require(evaluation.modules.size() == bindings.evaluations.size() &&
        tree.modules.size() == bindings.aliases.size() + additional.size() &&
        bindings.names.size() == bindings.aliases.size(), Error::kCoverage);
    for (std::size_t i = 0; i < evaluation.modules.size(); ++i) {
      const auto& actual = evaluation.modules[i];
      const auto& expected = bindings.evaluations[i];
      Require(actual.pair == expected.pair && actual.read == expected.read &&
          actual.target == expected.target, Error::kTarget);
    }
    Require(tree.module_scope.has_value() == !tree.modules.empty(), Error::kCoverage);
    if (tree.module_scope)
      Require(tree.module_scope->value < tree.scopes.size() &&
          tree.scopes[tree.module_scope->value].kind == ScopeKind::kModule, Error::kTarget);
    PhaseArena scratch;
    std::pmr::vector<ModuleSymbol> writes{&scratch};
    writes.reserve(bindings.writes.size());
    std::optional<analysis::OpId> previous_write;
    for (const auto& write : bindings.writes) {
      Require((!previous_write || *previous_write < write.operation) &&
          write.operation.value < evaluation.operations.size() && !write.binding.initialize &&
          write.binding.target.owner == bindings.owner, Error::kCoverage);
      previous_write = write.operation;
      writes.push_back(write.binding.target);
    }
    std::sort(writes.begin(), writes.end(), [&](auto a, auto b) { return a < b; });
    writes.erase(std::unique(writes.begin(), writes.end(), [&](auto a, auto b) { return a == b; }), writes.end());
    std::size_t next_write = 0;
    std::pmr::vector<std::size_t> order{&scratch};
    const auto& aliases = tree.modules;
    const auto disorder = std::adjacent_find(aliases.begin(), aliases.end(),
        [](const auto& a, const auto& b) { return !(a.target < b.target); });
    if (disorder != aliases.end()) {
      order.reserve(aliases.size());
      for (std::size_t i = 0; i < aliases.size(); ++i) order.push_back(i);
      std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        return aliases[a].target < aliases[b].target;
      });
    }
    for (std::size_t i = 0; i < aliases.size(); ++i) {
      const auto& actual = aliases[order.empty() ? i : order[i]];
      Require((order.empty() || i == 0 || aliases[order[i - 1]].target < actual.target) &&
          actual.symbol.value < tree.symbols.size(), Error::kTarget);
      // Private Sendable symbols are appended after the real ESM inventory.
      if (i >= bindings.aliases.size()) {
        const auto& expected = additional[i - bindings.aliases.size()];
        const auto& symbol = tree.symbols[actual.symbol.value];
        Require(expected.target.owner == bindings.owner && actual.target == expected.target &&
            actual.local == expected.local && actual.access == expected.access &&
            symbol.name == expected.name &&
            symbol.evidence == expected.evidence, Error::kTarget);
        if (expected.local) {
          Require(bindings.entry && evaluation.sendable_function_storage && expected.access == ModuleAccess::kMutable &&
              symbol.kind == BindingKind::kLocal && symbol.scope == tree.body_scope &&
              symbol.declaration == DeclarationKind::kLet, Error::kAccess);
        } else {
          const bool assigned = expected.access == ModuleAccess::kMutable;
          Require((!assigned || (bindings.entry && evaluation.class_projection.sendable_allocation)) &&
              symbol.kind == BindingKind::kModule && symbol.scope == *tree.module_scope &&
              symbol.declaration == (assigned ? DeclarationKind::kLet : DeclarationKind::kConst), Error::kAccess);
        }
        continue;
      }
      const auto& expected = bindings.aliases[i];
      Require(expected.target.owner == bindings.owner && actual.target == expected.target, Error::kTarget);
      const auto& symbol = tree.symbols[actual.symbol.value];
      Require(next_write == writes.size() || writes[next_write] >= expected.target, Error::kTarget);
      const bool written = next_write < writes.size() && writes[next_write] == expected.target;
      if (written) ++next_write;
      if (expected.local) {
        // Only the record's module entry owns local bindings: it declares
        // them (`let`, mutable) at its proved first stores.
        Require(bindings.entry && actual.local && symbol.kind == BindingKind::kLocal &&
            expected.access == ModuleAccess::kMutable && actual.access == ModuleAccess::kMutable &&
            symbol.declaration == DeclarationKind::kLet, Error::kAccess);
      } else {
        Require(symbol.kind == BindingKind::kModule && symbol.scope == *tree.module_scope, Error::kTarget);
        // Fresh binding evidence grants writes only for proved initialized slots.
        // Child aliases never become initializer-owned declarations.
        Require(expected.access == (written ? ModuleAccess::kMutable : ModuleAccess::kReadOnly), Error::kAccess);
        Require(!actual.local && actual.access == expected.access &&
            symbol.declaration == (expected.access == ModuleAccess::kMutable ? DeclarationKind::kLet : DeclarationKind::kConst), Error::kAccess);
      }
      Require(expected.name.value >= bindings.first_name.value &&
          expected.name.value - bindings.first_name.value < bindings.names.size() &&
          symbol.name.value < tree.names.size() && symbol.evidence == expected.evidence, Error::kName);
      const auto& name = bindings.names[expected.name.value - bindings.first_name.value];
      const auto& spelling = tree.names[symbol.name.value];
      Require(spelling.size() == name.size(), Error::kName);
      Require(spelling == name, Error::kName);
    }
    Require(next_write == writes.size(), Error::kCoverage);
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
