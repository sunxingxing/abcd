// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "abcd/analysis/environment_frames.h"

#include <algorithm>
#include <limits>
#include <ranges>
#include <stdexcept>


namespace abcd::analysis {
template<class Selections>
std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyEntryAncestorSelections(
    const Selections& selections, CapturedDepth depth) const {
  using Error = EnvironmentFrameError;
  try {
    if (selections.empty() || !ancestry_) return Error::kInput;
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<std::optional<CapturedDepth>> seen(&memory);
    std::pmr::vector<EnvironmentFrameAncestor> pending(&memory);
    bool entry = false;
    const auto include = [&](EnvironmentFrameAncestor ancestor) {
      const auto normalized = SelectAncestor(ancestor, {});
      const auto* value = std::get_if<EnvironmentFrameAncestor>(&normalized);
      if (!value) throw Error::kBinding;
      const auto& definition = Definition(value->frame);
      if (std::holds_alternative<EnvironmentFrameEntry>(definition)) {
        if (value->depth != depth) throw Error::kBinding;
        entry = true;
        return;
      }
      if (!std::holds_alternative<EnvironmentFramePhi>(definition)) throw Error::kCorrespondence;
      if (seen.empty()) seen.resize(definitions_.size());
      auto& requested = seen[value->frame.value];
      if (requested) {
        // Different offsets in an acyclic parent chain cannot select the
        // same entry ancestor. Equal obligations close loop-carried phis.
        if (*requested != value->depth) throw Error::kBinding;
        return;
      }
      requested = value->depth;
      pending.push_back(*value);
    };
    for (const auto selection : selections) {
      if (!selection) return Error::kInput;
      include(*selection);
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto current = pending[i];
      const auto arms = Inputs(current.frame);
      if (arms.empty()) throw Error::kInput;
      for (const auto& arm : arms) include({arm.value, current.depth});
    }
    if (!entry) return Error::kCorrespondence;
    return std::uint64_t{};
  } catch (Error error) { return error; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyEntryFrames(
    std::span<const ExceptionNodeId> phases) const {
  const auto selections = phases | std::views::transform([&](ExceptionNodeId phase)
      -> std::optional<EnvironmentFrameAncestor> {
    const auto frame = Before(phase);
    if (!frame) return {};
    return EnvironmentFrameAncestor{*frame, {}};
  });
  return VerifyEntryAncestorSelections(selections, {});
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyEntryAncestors(
    std::span<const EnvironmentFrameAncestor> selections, CapturedDepth depth) const {
  return VerifyEntryAncestorSelections(selections | std::views::transform([](auto selection) {
    return std::optional{selection};
  }), depth);
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyAllocationAbsent(
    ExceptionNodeId allocation, std::span<const EnvironmentFrameAncestor> roots) const {
  using Error = EnvironmentFrameError;
  try {
    if (!ancestry_) return Error::kInput;
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    if (std::ranges::none_of(definitions_, [&](const auto& definition) {
          const auto* push = std::get_if<EnvironmentFramePush>(&definition);
          return push && push->phase == allocation;
        })) return Error::kInput;
    std::pmr::vector<std::optional<CapturedDepth>> proved_from(definitions_.size(), {}, &memory);
    std::pmr::vector<EnvironmentFrameAncestor> pending(&memory);
    const auto discover = [&](EnvironmentFrameAncestor ancestor) {
      const auto selected = SelectAncestor(ancestor, {});
      if (const auto* error = std::get_if<Error>(&selected)) throw *error;
      const auto position = std::get<EnvironmentFrameAncestor>(selected);
      const auto& definition = Definition(position.frame);
      if (std::holds_alternative<EnvironmentFrameEntry>(definition)) return;
      auto& depth = proved_from[position.frame.value];
      if (depth) {
        // The already requested suffix covers any deeper ancestor. These
        // constraints can close a backedge without unfolding its iterations.
        if (position.depth < *depth) throw Error::kCorrespondence;
        return;
      }
      depth = position.depth;
      pending.push_back(position);
    };
    for (const auto root : roots) discover(root);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto position = pending[i];
      if (const auto* push = std::get_if<EnvironmentFramePush>(&Definition(position.frame))) {
        if (position.depth.value || push->phase == allocation) return Error::kCorrespondence;
        discover({push->parent, {}});
      } else {
        const auto inputs = Inputs(position.frame);
        if (inputs.empty()) return Error::kInput;
        for (const auto& input : inputs) discover({input.value, position.depth});
      }
    }
    return std::uint64_t{};
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifySelectionProjection(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations) const {
  return CompareSelections(projected, observations, nullptr, SelectionExtent::kFrame);
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyAncestorChainProjection(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations) const {
  return CompareSelections(projected, observations, nullptr, SelectionExtent::kAncestors);
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyAlignedSelections(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations,
    const EnvironmentFrameSelectionAlignment& alignment) const {
  return CompareSelections(projected, observations, &alignment, SelectionExtent::kFrame);
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifyAlignedAncestorChains(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations,
    const EnvironmentFrameSelectionAlignment& alignment) const {
  return CompareSelections(projected, observations, &alignment, SelectionExtent::kAncestors);
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::CompareSelections(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations,
    const EnvironmentFrameSelectionAlignment* alignment, SelectionExtent extent) const {
  using Error = EnvironmentFrameError;
  if (!alignment && phases_.size() != projected.phases_.size()) return Error::kCorrespondence;
  if (observations.empty()) return std::uint64_t{0};
  try {
    const auto sorted = [&](auto pairs) {
      for (std::size_t i = 1; i < pairs.size(); ++i) {
        if (pairs[i - 1].original >= pairs[i].original) return false;
      }
      return true;
    };
    if (alignment && (!sorted(alignment->allocations) || !sorted(alignment->joins))) return Error::kInput;
    const auto peer = [&](auto pairs, auto original) {
      const auto found = std::lower_bound(pairs.begin(), pairs.end(), original, [&](const auto& row, auto key) {
        return row.original < key;
      });
      return found != pairs.end() && found->original == original ? &*found : nullptr;
    };
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<std::optional<EnvironmentFrameSelectionPair>> matched(&memory);
    std::pmr::vector<EnvironmentFrameSelectionPair> pending(&memory);
    std::pmr::vector<EnvironmentFrameInput> original_inputs(&memory), projected_inputs(&memory);
    std::pmr::vector<std::optional<EnvironmentFrameAncestor>> original_cases(&memory), projected_cases(&memory);
    const auto collect = [&](const EnvironmentFrames& frames, auto inputs, auto labels,
        CapturedDepth depth, auto& cases, std::uint32_t count) {
      cases.assign(count, std::nullopt);
      for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (labels[i] >= count) throw Error::kInput;
        const auto selection = frames.SelectAncestor({inputs[i].value, depth}, {});
        const auto* selected = std::get_if<EnvironmentFrameAncestor>(&selection);
        if (!selected) throw Error::kBinding;
        auto& representative = cases[labels[i]];
        if (representative && *representative != *selected) throw Error::kCorrespondence;
        representative = *selected;
      }
    };
    // Expand one relation per original phi. Locally normalize each case
    // before queuing its peer, so edge splitting cannot square the work.
    matched.resize(definitions_.size());
    pending.assign(observations.begin(), observations.end());
    const auto by_edge = [&](const auto& a, const auto& b) {
      return a.edge < b.edge;
    };
    for (std::size_t i = 0; i < pending.size(); ++i) {
      // Compose even an ancestor offset above the encoded ISA depth without
      // walking the local spine. Only the unresolved phi or the terminal owner
      // remains. The common ancestry index has one level per depth bit.
      const auto left = SelectAncestor(pending[i].original, {});
      const auto right = projected.SelectAncestor(pending[i].projected, {});
      const auto* a = std::get_if<EnvironmentFrameAncestor>(&left);
      const auto* b = std::get_if<EnvironmentFrameAncestor>(&right);
      if (!a || !b) return Error::kBinding;
      const auto& original = Definition(a->frame);
      const auto& replacement = projected.Definition(b->frame);
      if (std::holds_alternative<EnvironmentFrameEntry>(original)) {
        if (!std::holds_alternative<EnvironmentFrameEntry>(replacement) || a->depth != b->depth)
          return Error::kCorrespondence;
        continue;
      }
      if (const auto* push = std::get_if<EnvironmentFramePush>(&original)) {
        const auto* lowered = std::get_if<EnvironmentFramePush>(&replacement);
        if (!lowered || a->depth.value || b->depth.value)
          return Error::kCorrespondence;
        if (alignment) {
          const auto* match = peer(alignment->allocations, push->phase);
          if (!match || match->projected != lowered->phase) return Error::kCorrespondence;
        } else if (push->phase != lowered->phase) return Error::kCorrespondence;
        if (extent == SelectionExtent::kAncestors) {
          if (push->slots != lowered->slots) return Error::kCorrespondence;
          auto& pair = matched[a->frame.value];
          if (pair && pair->projected.frame != b->frame) return Error::kCorrespondence;
          if (!pair) {
            // Shared parent suffixes are verified once even if many creators
            // or selected descendants refer to them.
            pair = EnvironmentFrameSelectionPair{*a, *b};
            pending.push_back({{push->parent, {}}, {lowered->parent, {}}});
          }
        }
        continue;
      }
      const auto* phi = std::get_if<EnvironmentFramePhi>(&original);
      const auto* lowered = std::get_if<EnvironmentFramePhi>(&replacement);
      if (!phi || !lowered || (!alignment &&
          (phi->phase != lowered->phase || phi->input_count != lowered->input_count)))
        return Error::kCorrespondence;
      auto& pair = matched[a->frame.value];
      if (pair) {
        // Both executions entered the paired joins in the same case.
        // Once two ancestors agree, taking more parents on both sides cannot
        // distinguish them. This closes pop loops by induction on the number
        // of arrivals, without enumerating unbounded depths. An incompatible
        // or shallower relation needs a different proof.
        if (b->frame != pair->projected.frame || a->depth.value < pair->original.depth.value ||
            b->depth.value < pair->projected.depth.value ||
            a->depth.value - pair->original.depth.value != b->depth.value - pair->projected.depth.value)
          return Error::kCorrespondence;
        continue;
      }
      pair = EnvironmentFrameSelectionPair{*a, *b};
      const auto lhs = Inputs(a->frame);
      const auto rhs = projected.Inputs(b->frame);
      if (alignment) {
        const auto* join = peer(alignment->joins, a->frame);
        if (!join || join->projected != b->frame) return Error::kCorrespondence;
        const auto count = join->case_count;
        if (!count || count > std::min(lhs.size(), rhs.size()) || join->original_cases.size() != lhs.size() ||
            join->projected_cases.size() != rhs.size()) return Error::kInput;
        collect(*this, lhs, join->original_cases, a->depth, original_cases, count);
        collect(projected, rhs, join->projected_cases, b->depth, projected_cases, count);
        for (std::size_t c = 0; c < count; ++c) {
          if (!original_cases[c] || !projected_cases[c]) return Error::kCorrespondence;
          pending.push_back({*original_cases[c], *projected_cases[c]});
        }
        continue;
      }
      original_inputs.assign(lhs.begin(), lhs.end());
      projected_inputs.assign(rhs.begin(), rhs.end());
      std::sort(original_inputs.begin(), original_inputs.end(), by_edge);
      std::sort(projected_inputs.begin(), projected_inputs.end(), by_edge);
      for (std::size_t j = 0; j < original_inputs.size(); ++j) {
        if (original_inputs[j].edge != projected_inputs[j].edge) return Error::kCorrespondence;
        pending.push_back({{original_inputs[j].value, a->depth}, {projected_inputs[j].value, b->depth}});
      }
    }
    return std::uint64_t{};
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis
