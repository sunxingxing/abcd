// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "capture_aliases.h"
#include "class_inner_scope.h"

#include <limits>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using Error = CaptureTreeError;
void Require(bool condition, Error error) { if (!condition) throw error; }
}  // namespace
std::variant<CaptureAliases, CaptureTreeError> BindCaptureAliases(
    const CaptureCells& cells, CaptureTree parent, FunctionOwnerId child,
    NameId first_name, const ClassCaptureAnchor* class_anchor) {
  try {
    const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t count) {
      values.reserve(count);
    };
    const auto& tree = parent.tree;
    const auto& flow = parent.flow;
    Require(tree.owner != child && tree.identity == cells.identity && tree.method == cells.parent, Error::kOwner);
    Require(tree.value_revision == cells.parent_revision && tree.cfg_revision == cells.parent_cfg &&
        flow.value_revision == cells.parent_revision && flow.cfg_revision == cells.parent_cfg, Error::kRevision);
    CaptureRange range{};
    if (class_anchor) {
      const auto checked = VerifyClassCaptureAnchor(cells, parent, *class_anchor);
      if (const auto* error = std::get_if<Error>(&checked)) throw *error;
    } else {
      std::uint64_t examined = 0;
      const auto expression = FunctionCreationExpression(parent, cells.creation, &examined);
      Require(expression.has_value(), Error::kCreation); examined = 0;
      const auto* creation = CreationFunctionExpr(tree, *expression, child, &examined);
      Require(creation != nullptr, Error::kCreation);
      range = creation->captures;
      Require(range.first <= tree.closure_captures.size() && range.count <= tree.closure_captures.size() - range.first &&
          range.count == cells.targets.size(), Error::kCoverage);
    }
    Require(cells.targets.size() <= std::numeric_limits<std::uint32_t>::max() - first_name.value, Error::kResourceLimit);
    CaptureAliases result;
    reserve(result.aliases, cells.targets.size()); reserve(result.names, cells.targets.size());
    for (std::size_t i = 0; i < cells.targets.size(); ++i) {
      const auto& binding = cells.targets[i];
      Require(i == 0 || cells.targets[i - 1].child < binding.child, Error::kCoverage);
      const auto* target = std::get_if<ParentCell>(&binding.target);
      Require(target != nullptr, Error::kOuterCapture);
      Require(target->cell.value < flow.cells.size() && flow.cells[target->cell.value], Error::kCell);
      const auto symbol = *flow.cells[target->cell.value];
      Require(symbol.value < tree.symbols.size() &&
          (class_anchor || tree.closure_captures[range.first + i] == symbol), Error::kTarget);
      const auto& source = tree.symbols[symbol.value];
      if (source.kind == BindingKind::kClassInner) {
        Require(tree.class_scope && tree.class_inner &&
            tree.class_inner->binding == tree.class_scope->Binding() &&
            source.scope == tree.class_inner->scope &&
            source.name == tree.class_inner->name &&
            source.declaration == DeclarationKind::kConst, Error::kCell);
      } else Require(source.kind == BindingKind::kLocal || source.kind == BindingKind::kCapture, Error::kCell);
      Require(source.name.value < tree.names.size(), Error::kName);
      const auto& name = tree.names[source.name.value];

      auto& copied = result.names.emplace_back(name);
      result.aliases.push_back({binding.child, {tree.owner, symbol},
          {first_name.value + static_cast<std::uint32_t>(i)}, source.evidence});
    }
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
