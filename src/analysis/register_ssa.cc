// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "abcd/analysis/register_ssa.h"

#include <algorithm>
#include <stdexcept>

#include "register_ssa_builder.h"
#include "dominator_builder.h"
#include "idf_marks.h"

namespace abcd::analysis {
DominatorResult detail::RegisterFlow::RawDominators(BlockId entry) const {
  try { return detail::DominatorBuilder(*this, entry).Build(); }
  catch (DominatorError error) { return error; }
  catch (const std::bad_alloc&) { return DominatorError::kResourceLimit; }
}
std::span<const SsaRead> RegisterSsa::Reads(InstructionId instruction) const {
  if (!reads_) return {};
  const std::span<const SsaRead> all{reads_.get(), read_count_};
  // Rename assigns contiguous operand ordinals starting at zero, including
  // explicit range operands. The last read identifies the complete row.
  const auto last = std::upper_bound(all.begin(), all.end(), instruction,
                                     [](InstructionId id, const SsaRead& read) {
                                       return id < read.instruction;
                                     });
  if (last == all.begin() || last[-1].instruction != instruction) return {};
  const auto count = static_cast<std::size_t>(last[-1].ordinal) + 1;
  return {last - count, last};
}
std::optional<SsaValueId> RegisterSsa::Write(InstructionId instruction) const {
  if (!writes_) return {};
  const std::span<const SsaWrite> all{writes_.get(), write_count_};
  const auto found =
      std::lower_bound(all.begin(), all.end(), instruction,
                       [](const SsaWrite& write, InstructionId id) {
                         return write.instruction < id;
                       });
  if (found == all.end() || found->instruction != instruction) return {};
  return found->value;
}
std::span<const PhiInput> RegisterSsa::Inputs(SsaValueId phi) const {
  if (!inputs_) return {};
  const std::span<const PhiInput> all{inputs_.get(), input_count_};
  const auto first = std::lower_bound(
      all.begin(), all.end(), phi,
      [](const PhiInput& input, SsaValueId id) { return input.phi < id; });
  const auto last = std::upper_bound(
      first, all.end(), phi,
      [](SsaValueId id, const PhiInput& input) { return id < input.phi; });
  return {first, last};
}
std::size_t RegisterSsa::AllocatedBytes() const {
  return Values().size_bytes() + (reads_ ? read_count_ * sizeof(SsaRead) : 0) +
         (writes_ ? write_count_ * sizeof(SsaWrite) : 0) +
         (inputs_ ? input_count_ * sizeof(PhiInput) : 0);
}

std::optional<IdfError> RegisterSsa::Builder::Place(const RegisterUses& uses,
                                                    const IdfIndex& index) {
  std::pmr::vector<std::uint32_t> rows{&memory};
  std::optional<detail::IdfMarks> workspace;
  bool promote = false;
  bool allow_workspace = true;
  const auto release_workspace = [&] {
    workspace.reset();
    std::pmr::vector<std::uint32_t>{&memory}.swap(rows);
    allow_workspace = false;
  };
  for (std::size_t binding = 0; binding < uses.Bindings().size(); ++binding) {
    const RegisterBindingId id{binding};
    const auto definitions = uses.Definitions(id), upward = uses.UpwardUses(id);
    if (definitions.empty()) continue;
    // Complete placement supports sparse state queries through persistent
    // snapshots without fabricating a read of every binding at every query.
    // It uses the same indexed IDF; no per-binding whole-CFG walk is added.
    if (placement == SsaPlacement::kComplete) {
      auto placed_result = index.Place(definitions, {});
      if (const auto* error = std::get_if<IdfError>(&placed_result)) return *error;
      const auto& placed = std::get<PhiPlacement>(placed_result);
      for (const auto block : placed.Blocks()) {
        phis.push_back({block, id, {}});
      }
      continue;
    }
    if (upward.empty()) continue;
    if (allow_workspace && !workspace && promote) {
      try {
        rows.resize(index.count_);
        workspace.emplace(&memory, rows);
      } catch (const std::bad_alloc&) {
        release_workspace();
      }
    }
    const auto place = [&] {
      return index.PlacePruned(definitions, upward, workspace ? &*workspace : nullptr);
    };
    auto placed_result = place();
    if (const auto* error = std::get_if<IdfError>(&placed_result);
        workspace && error && *error == IdfError::kResourceLimit) {
      release_workspace();
      placed_result = place();
    }
    if (const auto* error = std::get_if<IdfError>(&placed_result))
      return *error;
    const auto& placed = std::get<PhiPlacement>(placed_result);
    if (!workspace) promote = placed.marked_blocks > index.count_ / 2;
    for (const auto block : placed.Blocks()) {
      try {
        phis.push_back({block, id, {}});
      } catch (const std::bad_alloc&) {
        if (!workspace) throw;
        release_workspace();
        phis.push_back({block, id, {}});
      }
    }
  }
  std::sort(phis.begin(), phis.end(), [&](const PhiSite& a, const PhiSite& b) {
    return a.block != b.block ? a.block < b.block
                              : a.binding.value < b.binding.value;
  });
  return {};
}

RegisterSsa RegisterSsa::Builder::Publish() {
  RegisterSsa result;
  const auto copy = [&]<class T>(const std::pmr::vector<T>& source,
                                 std::unique_ptr<T[]>& target) {
    if (!source.empty()) {
      target = std::make_unique<T[]>(source.size());
      std::copy(source.begin(), source.end(), target.get());
    }
  };
  // Reserve copies together with all scratch/external owners still alive.
  // These final arrays own their allocator independently of Builder's PMR.
  copy(values, result.values_);
  copy(reads, result.reads_);
  copy(writes, result.writes_);
  copy(inputs, result.inputs_);
  result.value_count_ = values.size();
  result.read_count_ = reads.size();
  result.write_count_ = writes.size();
  result.input_count_ = inputs.size();
  result.work = {instructions, 0, phis.size(),
                 {}};
  return result;
}

std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError,
             SsaError>
RegisterSsa::Build(const abc::MethodBody& body, const NormalFlow& graph,
                   std::uint64_t frame_size,
                   std::span<const SemanticInstruction> semantics) {
  return BuildImpl(&body, detail::RegisterFlow{graph}, frame_size, semantics, {});
}
std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
RegisterSsa::BuildSites(std::span<const RegisterSite> sites, const NormalFlow& graph,
                       std::uint64_t frame_size, SsaPlacement placement) {
  return BuildImpl(nullptr, detail::RegisterFlow{graph}, frame_size, {}, sites, placement);
}
std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
RegisterSsa::BuildPhases(std::span<const RegisterSite> sites, const ExceptionFlow& graph,
    std::span<const std::uint32_t> site_offsets, std::uint64_t frame_size,
    DominatorTree* dominance) {
  return BuildImpl(nullptr, detail::RegisterFlow{graph, site_offsets}, frame_size, {}, sites,
      SsaPlacement::kPruned, dominance);
}
std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
RegisterSsa::BuildRawEvents(const RawEventGraph& graph, std::uint64_t frame_size) {
  return BuildImpl(nullptr, detail::RegisterFlow{graph}, frame_size, {}, {});
}
std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
RegisterSsa::BuildImpl(const abc::MethodBody* body, const detail::RegisterFlow& graph,
    std::uint64_t frame_size,
    std::span<const SemanticInstruction> semantics,
    std::span<const RegisterSite> sites, SsaPlacement placement, DominatorTree* dominance) {
  try {
    Builder builder{body, graph, frame_size, semantics, sites, placement};
    auto used = RegisterUses::BuildImpl(body, graph, frame_size, semantics, sites);
    if (const auto* error = std::get_if<RegisterUseFailure>(&used))
      return *error;
    const auto& uses = std::get<RegisterUses>(used);
    DominatorTree tree;
    {
      auto indexed =
          IdfIndex::Build(graph, {}, &tree);
      if (const auto* error = std::get_if<IdfError>(&indexed)) return *error;
      const auto& index = std::get<IdfIndex>(indexed);
      if (const auto error = builder.Place(uses, index)) return *error;
    }
    builder.Rename(uses, tree);
    auto result = builder.Publish();
    if (dominance) *dominance = std::move(tree);
    return result;
  } catch (const std::bad_alloc&) {
    return SsaError::kResourceLimit;
  } catch (const std::length_error&) {
    return SsaError::kResourceLimit;
  }
}
}  // namespace abcd::analysis
