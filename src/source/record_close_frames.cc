// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_close_frames.h"

#include <algorithm>
#include <bit>

#include "abcd/source/global_reference.h"
#include "class_tree.h"
#include "original_flow.h"
#include "recovery_scratch.h"
#include "record_positions.h"

namespace abcd::source {
namespace {
using Slot = std::pair<analysis::CapturedDepth, std::uint16_t>;

// All captured stores retain their raw working operation and resolved address.
// Consult that census even when source recovery absorbed a write into an update.
bool WritesProtectedCell(const RecordPositionOwner& owner, std::span<const std::uint8_t> protected_symbols,
                         TreeCheckBudget& budget) {
  const auto* original = owner.original;
  if (!original || !original->cells || !original->environments) return true;
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<Slot> slots(&scratch);
  for (const auto& cell : original->cells->bindings) {
    budget.Step();
    if (cell.binding.value >= protected_symbols.size()) return true;
    if (!protected_symbols[cell.binding.value]) continue;
    if (const auto* depth = std::get_if<analysis::CapturedDepth>(&cell.storage.environment)) {
      slots.emplace_back(*depth, cell.storage.slot.value);
    }
  }
  std::sort(slots.begin(), slots.end(), [&](auto a, auto b) { budget.Step(); return a < b; });
  for (const auto& site : original->environments->flow.bindings) {
    budget.Step();
    const auto* depth = std::get_if<analysis::CapturedDepth>(&site.binding.environment);
    if (!depth) continue;
    if (site.instruction >= original->operations.size()) return true;
    const auto& op = original->operations[site.instruction];
    const auto effects = op.normal | op.before_throw;
    if ((static_cast<unsigned>(effects) & static_cast<unsigned>(analysis::LanguageEffect::kLexicalWrite)) == 0)
      continue;
    budget.Step(std::bit_width(slots.size()) + 1);
    if (std::binary_search(slots.begin(), slots.end(), Slot{*depth, site.binding.slot.value})) return true;
  }
  return false;
}

// The suffix uses only '_'. Scan each source and host spelling once so a user
// binding in any descendant or an imported alias cannot become shadowed.
struct FreshName {
  std::string_view base;
  std::size_t suffix = 0;

  template<class String> void Observe(const String& name, TreeCheckBudget& budget) {
    budget.Step();
    if (name.size() < base.size() || !std::equal(base.begin(), base.end(), name.begin())) return;
    budget.Step(name.size());
    if (std::all_of(name.begin() + base.size(), name.end(), [](auto c) { return c == '_'; }))
      suffix = std::max(suffix, name.size() - base.size() + 1);
  }
  std::string Finish(TreeCheckBudget& budget) const {
    const auto size = base.size() + suffix;
    budget.Admit(size + 1, 1);
    std::string name(size, '_');
    std::copy(base.begin(), base.end(), name.begin());
    budget.Admit(name.capacity() - size, 1);
    return name;
  }
};
}  // namespace

std::optional<RecordCloseFrames> RecordCloseFrames::Prove(std::span<const RecordPositionOwner> owners,
    const GlobalScope& scope, TreeCheckBudget& budget) {
  std::vector<std::size_t> offsets;
  budget.Array(offsets, owners.size() + 1);
  std::size_t count = 0;
  for (std::size_t i = 0; i < owners.size(); ++i) {
    budget.Step();
    const auto& tree = *owners[i].tree;
    if ((i && owners[i - 1].tree->owner >= tree.owner) || !tree.recovery_issues.empty() ||
        !tree.capture_requirements.empty()) return {};
    if (tree.conditional_binding_join) {
      // An approximation is publication evidence, never a physical-frame proof.
      if (tree.conditional_binding_join->ordinary_frame_approximation || !tree.close_frame_selection) return {};
      ++count;
    }
    offsets[i + 1] = offsets[i] + tree.symbols.size();
  }
  if (!count) return {};
  RecordCloseFrames result;
  budget.Admit(count, sizeof(const FunctionTree*));
  result.methods_.reserve(count);
  budget.Admit(result.methods_.capacity() - count, sizeof(const FunctionTree*));
  std::vector<std::uint8_t> protected_symbols;
  budget.Array(protected_symbols, offsets.back());
  const auto index = [&](CapturedSymbol target) -> std::optional<std::size_t> {
    budget.Step(std::bit_width(owners.size()) + 1);
    const auto it = std::ranges::lower_bound(owners, target.owner, {}, [](const auto& o) { return o.tree->owner; });
    if (it == owners.end() || it->tree->owner != target.owner || target.symbol.value >= it->tree->symbols.size())
      return {};
    return offsets[it - owners.begin()] + target.symbol.value;
  };
  for (const auto& owner : owners) {
    budget.Step();
    if (!owner.tree->conditional_binding_join) continue;
    result.methods_.push_back(owner.tree);
    const auto& selection = *owner.tree->close_frame_selection;
    result.arkts_ |= !selection.returns.empty();
    if (selection.live && !result.arkts_)
      result.arkts_ = std::ranges::any_of(selection.live->reads, [&](const auto& read) {
        budget.Step();
        return std::holds_alternative<CloseFrameIntrinsic>(read.alternate);
      });
    for (const auto& read : selection.reads) {
      const auto* value = std::get_if<CloseCreatorValue>(&read.value);
      if (!value) continue;
      const auto key = index(value->storage);
      if (!key || value->storage.owner >= owner.tree->owner) return {};
      protected_symbols[*key] = true;
    }
  }
  FreshName marker{"frameClosed"}, payload{"closeValue"};
  const auto name = [&](const auto& spelling) { marker.Observe(spelling, budget); payload.Observe(spelling, budget); };
  for (std::size_t i = 0; i < owners.size(); ++i) {
    budget.Step();
    const auto& tree = *owners[i].tree;
    auto local = std::span(protected_symbols).subspan(offsets[i], tree.symbols.size());
    bool incoming = false;
    for (const auto& capture : tree.captures) {
      const auto key = index(capture.target);
      if (!key || capture.target.owner >= tree.owner || capture.symbol.value >= local.size()) return {};
      if (protected_symbols[*key]) { local[capture.symbol.value] = true; incoming = true; }
    }
    if (incoming && WritesProtectedCell(owners[i], local, budget)) return {};
    for (const auto& text : tree.names) name(text);
    for (const auto& expression : tree.expressions) {
      budget.Step();
      if (const auto* cls = std::get_if<ClassExpr>(&expression.expression); cls && cls->definition)
        name(cls->definition->name);
    }
  }
  for (auto text : scope.enclosing_bindings) name(text);
  for (auto text : scope.parameter_bindings) name(text);
  for (auto text : scope.record_bindings) name(text);
  for (auto text : scope.import_names) name(text);
  for (const auto& text : scope.import_bindings) name(text);
  for (const auto& text : scope.module_local_names) name(text);
  name(scope.self_binding); name(scope.class_binding);
  if (scope.realm_binding) name(scope.realm_binding->name);
  if (scope.symbol_binding) name(scope.symbol_binding->name);
  if (scope.argument_snapshot_binding) name(scope.argument_snapshot_binding->name);
  if (scope.iterator_bindings) { name(scope.iterator_bindings->acquire); name(scope.iterator_bindings->check_object); }
  if (scope.receiver_call_binding) name(scope.receiver_call_binding->name);
  if (scope.construct_apply_binding) name(scope.construct_apply_binding->name);
  result.marker_ = marker.Finish(budget);
  result.payload_ = payload.Finish(budget);
  return result;
}

bool RecordCloseFrames::AllEmitted(std::span<const PrintedFunction> fragments, TreeCheckBudget& budget) const {
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::uint8_t> emitted(methods_.size(), 0, &scratch);
  std::pmr::vector<std::span<const PrintedFunction>> pending(&scratch);
  pending.push_back(fragments);
  while (!pending.empty()) {
    const auto row = pending.back();
    pending.pop_back();
    for (const auto& fragment : row) {
      budget.Step(1 + std::bit_width(methods_.size()));
      if (!fragment.class_members.empty()) pending.push_back(fragment.class_members);
      const auto it = std::ranges::lower_bound(methods_, fragment.owner, {}, &FunctionTree::owner);
      if (it == methods_.end() || (*it)->owner != fragment.owner) continue;
      auto& seen = emitted[it - methods_.begin()];
      if (seen || fragment.incomplete || !fragment.bytes || fragment.method != (*it)->method ||
          fragment.identity != (*it)->identity || fragment.value_revision != (*it)->value_revision ||
          fragment.cfg_revision != (*it)->cfg_revision) return false;
      seen = true;
    }
  }
  budget.Step(emitted.size());
  return std::ranges::find(emitted, 0) == emitted.end();
}

const CloseFrameSelection* RecordCloseFrames::Find(const FunctionTree& tree) const {
  const auto it = std::ranges::lower_bound(methods_, tree.owner, {}, &FunctionTree::owner);
  return it != methods_.end() && *it == &tree ? tree.close_frame_selection.get() : nullptr;
}
}  // namespace abcd::source
