// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_
#define ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_

#include <memory_resource>
#include <mutex>
#include <atomic>
#include <stdexcept>
#include "abcd/analysis/register_ssa.h"
#include "register_flow.h"

namespace abcd::analysis {
struct RegisterSsa::Compact {
  struct Row {
    std::size_t offset;
    SsaReadRun run;
  };
  std::vector<detail::SsaLayout::Range> entries;
  std::vector<Row> rows;
  std::size_t bindings = 0;
  std::once_flag values_once, reads_once;
  std::unique_ptr<RegisterValue[]> values;
  std::unique_ptr<SsaRead[]> reads;
  std::atomic<std::size_t> materialized{0};
};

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
  void RenameLinear();
  void RenameIntervals(std::size_t bindings);
  RegisterEffect Effect(std::size_t i) const;
  void Allocate(std::size_t bindings);
  void Read(InstructionId instruction, std::uint32_t ordinal, SsaValueId value) {
    if (output.read_count_ >= layout.reads) throw std::length_error("SSA read count");
    output.reads_[output.read_count_++] = {instruction, ordinal, value};
  }
  void Write(InstructionId instruction, SsaValueId value) {
    if (output.write_count_ >= layout.writes) throw std::length_error("SSA write count");
    output.writes_[output.write_count_++] = {instruction, value};
  }
  SsaValueId Define(
      ScalarSlot slot,
      std::variant<MethodEntry, InstructionValue, PhiValue> origin) {
    if (output.value_count_ >= value_capacity) throw std::length_error("SSA value count");
    const SsaValueId id{static_cast<std::uint32_t>(output.value_count_)};
    output.values_[output.value_count_++] = {slot, origin};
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
  detail::SsaLayout layout;
  RegisterSsa output;
  std::size_t value_capacity = 0;
  std::pmr::vector<PhiInput> inputs{&memory};
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_REGISTER_SSA_BUILDER_H_
