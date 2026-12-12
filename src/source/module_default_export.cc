// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "tree_print_trace.h"
#include "module_default_export.h"

#include <new>
#include <set>
#include <stdexcept>

#include "class_tree.h"

namespace abcd::source {
namespace {
using Error = TreePrintError;
}
std::variant<DefaultExportCheck, TreePrintFailure> CheckModuleDefaultExport(
    const FunctionTree& root, const ConstructedFamily* family,
    ModuleDefaultExport candidate) {
  TreePrintTrace trace(true);
  TreePrintLocationScope location(root);
  TreePrintSiteScope site(TreePrintSite::kVariableProjection);
  try {
    const auto result = [](bool eligible) { return DefaultExportCheck{eligible}; };
    if (family && (family->root.value >= family->members.size() ||
        &family->members[family->root.value].tree != &root)) return result(false);
    if (candidate.declaration.value >= root.statements.size() || root.body.value >= root.statements.size())
      return result(false);
    const auto* declaration = std::get_if<DeclarationStmt>(&root.statements[candidate.declaration.value].statement);
    const auto* body = std::get_if<BlockStmt>(&root.statements[root.body.value].statement);
    if (!declaration || !declaration->initializer || !body ||
        declaration->symbol.value >= root.symbols.size() ||
        declaration->initializer->value >= root.expressions.size() ||
        body->first_child > root.children.size() || body->child_count > root.children.size() - body->first_child)
      return result(false);
    const auto symbol = declaration->symbol;
    const auto& binding = root.symbols[symbol.value];
    if (binding.kind != BindingKind::kLocal || binding.evidence != NameEvidence::kSynthesized ||
        binding.scope != root.body_scope ||
        (binding.declaration != DeclarationKind::kLet && binding.declaration != DeclarationKind::kConst)) return result(false);
    bool direct = false;
    for (std::uint32_t i = 0; i < body->child_count; ++i) {
      direct |= root.children[body->first_child + i] == candidate.declaration;
    }
    if (!direct) return result(false);
    const auto& initializer = root.expressions[declaration->initializer->value].expression;
    if (const auto* function = std::get_if<FunctionExpr>(&initializer)) {
      // A function initializer needs its actual owned body and creation-proven
      // runtime name; absent evidence is not the empty name. Native default
      // NamedEvaluation is handled by the common printer, without hoisting
      // this creation or adding a source binding for the wire-only sentinel.
      if (!family) return result(false);
      bool owned = false;
      for (const auto& member : family->members) {
        owned |= member.tree.owner == function->child && member.tree.owner != root.owner &&
            member.tree.inferred_name && member.tree.inferred_name->value < member.tree.names.size();
      }
      if (!owned) return result(false);
    }
    std::size_t local_aliases = 0;
    for (const auto& alias : root.modules) {
      // A source symbol cannot also stand for a different runtime slot.
      if (alias.symbol == symbol && alias.target != candidate.binding) return result(false);
      if (alias.target != candidate.binding) continue;
      if (alias.symbol != symbol || !alias.local || alias.access != ModuleAccess::kMutable) return result(false);
      ++local_aliases;
    }
    if (local_aliases != 1) return result(false);
    std::vector<const FunctionTree*> pending;
    const auto less_tree = [&](const FunctionTree* a, const FunctionTree* b) {
      return std::less<const FunctionTree*>{}(a, b);
    };
    const auto less_class = [&](const ClassTree* a, const ClassTree* b) {
      return std::less<const ClassTree*>{}(a, b);
    };
    std::set<const FunctionTree*, decltype(less_tree)> seen_trees(less_tree);
    std::set<const ClassTree*, decltype(less_class)> seen_classes(less_class);
    const auto add_tree = [&](const FunctionTree& tree) {
      if (seen_trees.insert(&tree).second) pending.push_back(&tree);
    };
    const auto add_family = [&](const ConstructedFamily& nested) {
      for (const auto& member : nested.members) add_tree(member.tree);
    };
    if (family) add_family(*family); else add_tree(root);
    for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
      const auto& tree = *pending[cursor];
      if (!tree.recovery_issues.empty()) return result(false);
      if (&tree != &root) for (const auto& alias : tree.modules) {
        if (alias.target == candidate.binding) return result(false);
      }
      for (const auto& capture : tree.captures) {
        if (capture.target == CapturedSymbol{root.owner, symbol}) return result(false);
      }
      if (&tree == &root) {
        for (const auto captured : tree.closure_captures) { if (captured == symbol) return result(false); }
        std::size_t declarations = 0;
        for (const auto& statement : tree.statements) {
          const auto* node = std::get_if<DeclarationStmt>(&statement.statement);
          if (node && node->symbol == symbol) ++declarations;
        }
        if (declarations != 1) return result(false);
      }
      for (const auto& expression : tree.expressions) {
        if (&tree == &root) {
          if (const auto* read = std::get_if<SymbolExpr>(&expression.expression); read && read->symbol == symbol) return result(false);
          if (const auto* update = std::get_if<UpdateExpr>(&expression.expression); update && update->symbol == symbol) return result(false);
          if (const auto* write = std::get_if<AssignmentExpr>(&expression.expression))
            if (const auto* target = std::get_if<SymbolTarget>(&write->target); target && target->symbol == symbol) return result(false);
        }
        if (const auto* node = std::get_if<ClassExpr>(&expression.expression)) {
          if (!node->definition) return result(false);
          if (!seen_classes.insert(node->definition.get()).second) continue;
          const auto& definition = *node->definition;
          if (!definition.BodiesPrepared()) return result(false);
          add_family(definition.constructor->Family());
          for (const auto& member : definition.members) { add_family(member->Family()); }
          for (const auto& site : definition.definitions) for (const auto& member : site.bodies) {
            if (member) add_family(member->Family());
          }
          if (definition.initializer) {
            if (const auto* family = definition.initializer->Family()) add_family(*family);
            else add_tree(definition.initializer->Tree());
          }
          if (definition.instance_fields) {
            if (const auto* family = definition.instance_fields->Family()) add_family(*family);
            else add_tree(definition.instance_fields->Tree());
          }
        }
      }
    }
    return result(true);
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) {return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) {return trace.Capture(Error::kResourceLimit); }
}
}
