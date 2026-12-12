// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_
#define ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_

#include <memory_resource>
#include "abcd/analysis/register_ssa.h"
#include "register_flow.h"

namespace abcd::analysis {
struct RegisterSsa::Builder {
  struct PhiSite {
    BlockId block;
    RegisterBindingId binding;
    SsaValueId value;
  };
  Builder(const abc::MethodBody* input, const detail::RegisterFlow& flow,
          std::uint64_t frame,
          std::span<const SemanticInstruction> lifted,
          std::span<const RegisterSite> effects, SsaPlacement mode)
      : body(input),
        graph(flow),
        semantics(lifted),
        sites(effects),
        frame_size(frame),
        placement(mode) {}
  std::optional<IdfError> Place(const RegisterUses& uses,
                                const IdfIndex& index);
  void Rename(const RegisterUses& uses, const DominatorTree& tree);
  SsaValueId Define(
      ScalarSlot slot,
      std::variant<MethodEntry, InstructionValue, PhiValue> origin) {
    if (values.size() >= UINT32_MAX) throw std::bad_alloc{};
    const SsaValueId id{static_cast<std::uint32_t>(values.size())};
    values.push_back({slot, origin});
    return id;
  }
  RegisterSsa Publish();
  const abc::MethodBody* body;
  const detail::RegisterFlow& graph;
  std::span<const SemanticInstruction> semantics;
  std::span<const RegisterSite> sites;
  std::uint64_t frame_size;
  SsaPlacement placement;
  std::uint64_t instructions = 0;
  std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<PhiSite> phis{&memory};
  std::pmr::vector<RegisterValue> values{&memory};
  std::pmr::vector<SsaRead> reads{&memory};
  std::pmr::vector<SsaWrite> writes{&memory};
  std::pmr::vector<PhiInput> inputs{&memory};
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_
