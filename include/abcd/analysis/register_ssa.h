// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_SSA_H_
#define ABCD_ANALYSIS_REGISTER_SSA_H_

#include "abcd/analysis/dominators.h"
#include "abcd/analysis/register_uses.h"

namespace abcd::analysis {
class RawEventGraph;
struct InstructionId {
  std::uint32_t value = 0;
  auto operator<=>(const InstructionId&) const = default;
};
struct SsaValueId {
  std::uint32_t value = 0;
  auto operator<=>(const SsaValueId&) const = default;
};
struct MethodEntry {};
struct InstructionValue {
  InstructionId instruction;
};
struct PhiValue {
  BlockId block;
};
struct RegisterValue {
  ScalarSlot slot;
  std::variant<MethodEntry, InstructionValue, PhiValue> origin;
};
struct SsaRead {
  InstructionId instruction;
  // Ordinal in RegisterEffect reads followed by expanded range, not ABC
  // operand. Fixed inputs plus a range can exceed a 16-bit encoded count;
  // keep this width aligned with value-IR and guarded-read occurrences.
  std::uint32_t ordinal = 0;
  SsaValueId value;
};
// Consecutive ordinals of one instruction reading consecutive entry
// registers and SSA IDs. A singleton may instead read any SSA definition.
struct SsaReadRun {
  SsaRead first;
  std::uint32_t count;
};
struct SsaWrite {
  InstructionId instruction;
  SsaValueId value;
};
struct SsaEdge {
  BlockId source;
  std::uint8_t successor = 0;
};
struct PhiInput {
  SsaValueId phi;
  std::variant<MethodEntry, SsaEdge> edge;
  SsaValueId value;
};
enum class SsaError { kWorkLimit, kResourceLimit };
// Complete IDF keeps state joins even without upward reads. Owners can query
// persistent state snapshots without inserting a dense binding/read matrix.
enum class SsaPlacement { kPruned, kComplete };
struct SsaWork {
  std::uint64_t rename_instructions = 0;
  std::uint64_t units = 0;
  std::size_t phis = 0;
  std::size_t peak_bytes = 0;
};

// Register SSA only: entry values are UNKNOWN VM values, not JS undefined or
// proof of language-value/sentinel type. Instructions retain all their effects.
// Body API requires validated body and unchanged normal CFG; rejects handlers/
// resumes. BuildSites instead accepts an owner-certified effect program and
// complete graph, including an explicitly staged exceptional topology.
// Owned immutable arrays, no borrowed body/graph/index or PMR pointers. Build
// is a bounded synchronous primitive, not the lazy function-task service.
// A nonempty semantic span supplies the owner-proven effects for every body
// instruction, including unreachable ones. PCs and register bounds are checked;
// semantic equivalence is the owner's obligation. The span is borrowed only
// during Build and must remain immutable, as must body and graph.
class RegisterSsa {
 public:
  RegisterSsa(RegisterSsa&&) noexcept = default;
  RegisterSsa& operator=(RegisterSsa&&) noexcept = default;
  [[nodiscard]] static std::variant<RegisterSsa, RegisterUseFailure, IdfError,
                                    DominatorError, SsaError>
  Build(const abc::MethodBody& body, const NormalFlow& graph,
        std::uint64_t frame_size,
        std::span<const SemanticInstruction> semantics = {});
  // SSA IDs index this supplied effect program. In particular InstructionValue
  // is a site index, not an original ABC instruction index; owners retain the
  // provenance mapping. No fabricated opcode/body or exception bypass is used.
  [[nodiscard]] static std::variant<RegisterSsa, RegisterUseFailure, IdfError,
                                    DominatorError, SsaError>
  BuildSites(std::span<const RegisterSite> sites, const NormalFlow& graph,
             std::uint64_t frame_size,
             SsaPlacement placement = SsaPlacement::kPruned);
  // Borrow the original phase arcs. An empty offset span assigns one effect
  // site per phase. Otherwise offsets partition the contiguous site program
  // into nonempty ranges, with a terminal offset equal to sites.size().
  // A phase owner can take the same dominance proof used for renaming.
  [[nodiscard]] static std::variant<RegisterSsa, RegisterUseFailure, IdfError,
                                    DominatorError, SsaError>
  BuildPhases(std::span<const RegisterSite> sites, const ExceptionFlow& graph,
              std::span<const std::uint32_t> site_offsets, std::uint64_t frame_size, DominatorTree* dominance = nullptr);
  // Borrow a connected raw event graph whose owner checked reachable effects.
  // SSA coordinates remain raw event node IDs in their original order.
  [[nodiscard]] static std::variant<RegisterSsa, RegisterUseFailure, IdfError,
                                    DominatorError, SsaError>
  BuildRawEvents(const RawEventGraph&, std::uint64_t frame_size);
  // Non-materializing access. Indices must be below the corresponding
  // count. ReadRun starts at the requested global read index.
  [[nodiscard]] std::size_t ValueCount() const {
    return values_ || compact_ ? value_count_ : 0;
  }
  [[nodiscard]] std::size_t ReadCount() const {
    return reads_ || compact_ ? read_count_ : 0;
  }
  [[nodiscard]] RegisterValue ValueAt(std::size_t index) const;
  [[nodiscard]] SsaReadRun ReadRun(std::size_t index) const;

  // Contiguous compatibility views materialize the corresponding array once.
  // Readers may share the immutable result across threads.
  [[nodiscard]] std::span<const RegisterValue> Values() const;
  [[nodiscard]] std::span<const SsaRead> Reads(InstructionId instruction) const;
  // Sorted by instruction then operand ordinal.
  [[nodiscard]] std::span<const SsaRead> AllReads() const;
  // Instruction order, with at most one register write per instruction.
  [[nodiscard]] std::span<const SsaWrite> AllWrites() const {
    return {writes_.get(), writes_ ? write_count_ : 0};
  }
  [[nodiscard]] std::span<const PhiInput> AllInputs() const {
    return {inputs_.get(), inputs_ ? input_count_ : 0};
  }
  [[nodiscard]] std::optional<SsaValueId> Write(
      InstructionId instruction) const;
  [[nodiscard]] std::span<const PhiInput> Inputs(SsaValueId phi) const;
  [[nodiscard]] std::size_t AllocatedBytes() const;
  SsaWork work;

 private:
  static std::variant<RegisterSsa, RegisterUseFailure, IdfError,
                      DominatorError, SsaError>
  BuildImpl(const abc::MethodBody* body, const detail::RegisterFlow& graph,
            std::uint64_t frame_size,
            std::span<const SemanticInstruction> semantics,
            std::span<const RegisterSite> sites,
            SsaPlacement placement = SsaPlacement::kPruned, DominatorTree* dominance = nullptr);
  struct Builder;
  struct Compact;
  struct DeleteCompact { void operator()(Compact*) const noexcept; };
  std::unique_ptr<Compact, DeleteCompact> compact_;
  RegisterSsa() = default;
  std::unique_ptr<RegisterValue[]> values_;
  std::unique_ptr<SsaRead[]> reads_;
  std::unique_ptr<SsaWrite[]> writes_;
  std::unique_ptr<PhiInput[]> inputs_;
  std::size_t value_count_ = 0;
  std::size_t read_count_ = 0;
  std::size_t write_count_ = 0;
  std::size_t input_count_ = 0;
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_REGISTER_SSA_H_
