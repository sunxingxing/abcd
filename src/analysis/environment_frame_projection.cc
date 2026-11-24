#include "abcd/analysis/environment_frames.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "abcd/analysis/detail/idf_scratch.h"

namespace abcd::analysis {
std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::VerifySelectionProjection(
    const EnvironmentFrames& projected, std::span<const EnvironmentFrameSelectionPair> observations,
    SemanticBudget budget) const {
  using Error = EnvironmentFrameError;
  if (phases_.size() != projected.phases_.size()) return Error::kCorrespondence;
  if (observations.empty()) return std::uint64_t{0};
  auto work = budget.work;
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw Error::kWorkLimit;
    work -= count;
  };
  try {
    detail::IdfScratch memory(budget.bytes);
    std::pmr::vector<std::optional<EnvironmentFrameSelectionPair>> matched(&memory);
    std::pmr::vector<EnvironmentFrameSelectionPair> pending(&memory);
    std::pmr::vector<EnvironmentFrameInput> original_inputs(&memory), projected_inputs(&memory);
    // Admit one proved relation per original phi. The worklist grows by
    // its incoming edges once; sorting is local to that phi.
    step(definitions_.size());
    matched.resize(definitions_.size());
    step(observations.size());
    pending.assign(observations.begin(), observations.end());
    const auto by_edge = [&](const auto& a, const auto& b) {
      step();
      return a.edge < b.edge;
    };
    for (std::size_t i = 0; i < pending.size(); ++i) {
      // Compose even an ancestor offset above the encoded ISA depth without
      // walking the local spine. Only the unresolved phi or the terminal owner
      // remains. The common ancestry index has one level per depth bit.
      step(2 * std::numeric_limits<decltype(CapturedDepth{}.value)>::digits);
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
        if (!lowered || push->phase != lowered->phase || a->depth.value || b->depth.value)
          return Error::kCorrespondence;
        continue;
      }
      const auto* phi = std::get_if<EnvironmentFramePhi>(&original);
      const auto* lowered = std::get_if<EnvironmentFramePhi>(&replacement);
      if (!phi || !lowered || phi->phase != lowered->phase || phi->input_count != lowered->input_count)
        return Error::kCorrespondence;
      auto& pair = matched[a->frame.value];
      if (pair) {
        // Both executions entered this same phi on the same original edge.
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
      step(lhs.size() + rhs.size());
      original_inputs.assign(lhs.begin(), lhs.end());
      projected_inputs.assign(rhs.begin(), rhs.end());
      std::sort(original_inputs.begin(), original_inputs.end(), by_edge);
      std::sort(projected_inputs.begin(), projected_inputs.end(), by_edge);
      for (std::size_t j = 0; j < original_inputs.size(); ++j) {
        step();
        if (original_inputs[j].edge != projected_inputs[j].edge) return Error::kCorrespondence;
        pending.push_back({{original_inputs[j].value, a->depth}, {projected_inputs[j].value, b->depth}});
      }
    }
    return budget.work - work;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis
