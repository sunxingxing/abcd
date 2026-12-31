// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "lexical_super.h"
#include "function_family.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using Error = FamilyError;
void Require(bool condition, Error error) { if (!condition) throw error; }
enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
}  // namespace

void ConstructedFamily::ReleaseWorkingFlows() {
  for (auto& member : members) {
    member.flow = TreeFlow{.original = std::move(member.flow.original)};
    // Instruction sources have a separate lifetime for prepared emission.
    member.incoming.reset();
    std::vector<CarriedCapture>().swap(member.carried);
    std::vector<CarriedCapture>().swap(member.source_carried);
  }
}

std::variant<ConstructedFamily, FamilyError> BuildFunctionFamily(
    std::vector<FamilyMember> members, FunctionOwnerId root,
    std::span<const CapturedReceiverIdentity> receivers) {
  try {
    Require(!members.empty() && members.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kRoot);
    std::vector<FamilyId> owners, path;
    std::vector<Visit> visits;
    ConstructedFamily result{std::move(members), {0}};
    const auto count = result.members.size();
    owners.reserve(count); path.reserve(count); visits.reserve(count);
    result.parents.reserve(count); result.order.reserve(count);
    visits.resize(count, Visit::kUnseen); result.parents.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
      owners.push_back({static_cast<std::uint32_t>(i)});
    }
    const auto owner = [&](FamilyId id) { return result.members[id.value].tree.owner; };
    std::sort(owners.begin(), owners.end(), [&](FamilyId a, FamilyId b) {
      return owner(a) < owner(b);
    });
    for (std::size_t i = 1; i < count; ++i) {
      Require(owner(owners[i - 1]) != owner(owners[i]), Error::kOwner);
    }
    const auto find = [&](FunctionOwnerId wanted, Error error) {
      const auto found = std::lower_bound(owners.begin(), owners.end(), wanted,
          [&](FamilyId id, FunctionOwnerId value) { return owner(id) < value; });
      Require(found != owners.end() && owner(*found) == wanted, error);
      return *found;
    };
    result.root = find(root, Error::kRoot);
    std::vector<bool> literal_homes(count);
    for (std::size_t i = 0; i < count; ++i) {
      const auto& member = result.members[i];
      Require(member.tree.identity == result.members[result.root.value].tree.identity, Error::kOwner);
      // Only a native member definition supplies the literal as [[HomeObject]].
      // A data property holding the same callable does not establish that link.
      for (const auto& property : member.tree.properties) {
        if (property.kind == ObjectPropertyKind::kData) continue;
        Require(property.value.value < member.tree.expressions.size(), Error::kHomeObject);
        const auto* method = std::get_if<FunctionExpr>(&member.tree.expressions[property.value.value].expression);
        Require(method != nullptr, Error::kHomeObject);
        const auto child = find(method->child, Error::kMissingChild);
        Require(!literal_homes[child.value], Error::kHomeObject);
        literal_homes[child.value] = true;
      }
      for (const auto& item : member.tree.expressions) {
        const auto* assignment = std::get_if<AssignmentExpr>(&item.expression);
        if (!assignment || assignment->installation == MemberInstallation::kNone) continue;
        Require(member.tree.identity.contract == SourceContract::kLanguageSourceV10 &&
            assignment->value.value < member.tree.expressions.size(), Error::kHomeObject);
        const auto* method = std::get_if<FunctionExpr>(&member.tree.expressions[assignment->value.value].expression);
        Require(method != nullptr, Error::kHomeObject);
        const auto child = find(method->child, Error::kMissingChild);
        Require(!literal_homes[child.value] && IsMethodCallable(result.members[child.value].tree.callable), Error::kHomeObject);
        literal_homes[child.value] = true;
      }
      for (std::size_t e = 0; e < member.tree.expressions.size(); ++e) {
        const auto* expression = std::get_if<FunctionExpr>(&member.tree.expressions[e].expression);
        if (!expression) continue;
        Require(e <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
        const auto child = find(expression->child, Error::kMissingChild);
        Require(!result.parents[child.value], Error::kMultipleParents);
        result.parents[child.value] = FamilyParent{{static_cast<std::uint32_t>(i)},
            ExprId{static_cast<std::uint32_t>(e)}};
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto& member = result.members[i];
      const auto& parent = result.parents[i];
      if (member.tree.home_object == HomeObjectBinding::kObject)
        Require(literal_homes[i] && IsMethodCallable(member.tree.callable), Error::kHomeObject);
      if (i == result.root.value) {
        Require(!parent && !member.incoming, Error::kRoot);
        continue;
      }
      Require(parent.has_value(), Error::kMissingChild);
      Require(member.incoming.has_value(), Error::kCapture);
      const auto& outer = result.members[parent->function.value];
      const auto creation = member.incoming->creation;
      const auto expression = FunctionCreationExpression({outer.tree, outer.flow}, creation);
      Require(expression.has_value(), Error::kCapture);
      const auto* created = CreationFunctionExpr(outer.tree, *expression,
          member.tree.owner);
      Require(created && created == std::get_if<FunctionExpr>(
          &outer.tree.expressions[parent->expression.value].expression), Error::kCapture);
      if (!member.tree.recovery_issues.empty()) {
        // A capture-free incomplete leaf needs the actual creation identity,
        // but has no complete child flow to certify. Do not invent one merely
        // to retain other reliable members. Captured partial bodies stay closed.
        const auto& cells = *member.incoming;
        const auto& inner = member.tree;
        const auto& expression = std::get<FunctionExpr>(outer.tree.expressions[parent->expression.value].expression);
        Require(cells.identity == inner.identity && cells.parent == outer.tree.method && cells.child == inner.method &&
            cells.targets.empty() && inner.captures.empty() && expression.captures.count == 0 &&
            expression.captures.first <= outer.tree.closure_captures.size() &&
            inner.value_revision == cells.child_revision && inner.cfg_revision == cells.child_cfg &&
            outer.tree.value_revision == cells.parent_revision && outer.tree.cfg_revision == cells.parent_cfg &&
            outer.flow.value_revision == cells.parent_revision && outer.flow.cfg_revision == cells.parent_cfg,
            Error::kCapture);
        continue;
      }
      const auto checked = VerifyCaptureTree(*member.incoming, {outer.tree, outer.flow},
          {member.tree, member.flow});
      if (const auto* error = std::get_if<CaptureTreeError>(&checked))
        return *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit :
            *error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit : Error::kCapture;
    }
    // Parent pointers form a functional graph. Each node enters/exits once;
    // active reentry is a syntax ownership cycle, not runtime recursion through
    // mutable cells. No recursive C++ stack or repeated ancestor walk.
    for (std::size_t i = 0; i < count; ++i) {
      std::optional<FamilyId> cursor = FamilyId{static_cast<std::uint32_t>(i)};
      while (cursor && visits[cursor->value] != Visit::kDone) {
        Require(visits[cursor->value] != Visit::kActive, Error::kCycle);
        visits[cursor->value] = Visit::kActive; path.push_back(*cursor);
        const auto& parent = result.parents[cursor->value];
        cursor = parent ? std::optional{parent->function} : std::nullopt;
      }
      while (!path.empty()) {
        const auto id = path.back(); path.pop_back();
        visits[id.value] = Visit::kDone; result.order.push_back(id);
      }
    }
    const auto super = VerifyFamilySuper(result, receivers);
    if (const auto* error = std::get_if<FamilyError>(&super)) return *error;
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
