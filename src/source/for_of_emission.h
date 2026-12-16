// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_OF_EMISSION_H_
#define ABCD_SOURCE_FOR_OF_EMISSION_H_
#include "abcd/source/source_tree.h"
#include "exception_copy_emission.h"
#include "loop_step_stages.h"
#include "for_of_evaluation_plan.h"
#include <memory>
#include <span>
#include <utility>
namespace abcd::source {
struct EvaluationPlan;
struct SelectionRegion;
struct ForOfEmissionLoop {
  IteratorProtocolId protocol;
  std::optional<LoopId> loop;
  ControlId header, decision, body;
  analysis::EdgeId success, exhausted;
  analysis::UseId iterable;
  analysis::ValueId binding;
  bool exhaustion_only=true;
  std::optional<IteratorProtocolId> enclosing;
  ForOfScope scope;
  ForOfLowering lowering = ForOfLowering::kLanguage;
  bool operator==(const ForOfEmissionLoop&) const = default;
};
// A close remains effectful. These are entry-qualified native completion
// ports, never transparent handler forwarding or permission to erase effects.
struct ForOfUndefined { bool operator==(const ForOfUndefined&) const = default; };
using ForOfExitPayload=std::variant<analysis::ValueId,ForOfUndefined>;
struct ForOfLoopResume {
  LoopTransferKind kind;
  LoopId loop;
  bool operator==(const ForOfLoopResume&) const = default;
};
struct ForOfLabelResume {
  ForwardScopeId scope;
  analysis::WorkBlockId landing;
  bool iterator_exit;
  bool operator==(const ForOfLabelResume&) const = default;
};
struct ForOfEmissionClose {
  IteratorProtocolId protocol;
  analysis::CompletionEdge entry;
  analysis::PendingCompletion pending;
  std::uint32_t first_port, port_count;
  analysis::EdgeId edge;
  std::optional<ForOfExitPayload> payload;
  // Verified projected jump for an inline Ark close, even when its syntax
  // origin is a try wrapper and no exit copies are needed.
  std::optional<ControlId> transfer;
  // A terminal jump to an enclosing loop outside this iterator protocol.
  // Its verified transfer remains relevant with no staged exit copies.
  std::optional<ForOfLoopResume> enclosing_transfer;
  std::optional<ForOfLabelResume> label_resume;
  // The qualified entry preserves a Return without executing this close.
  bool closed_return = false;
  bool requires_finalizer = false;
  std::optional<analysis::OpId> yield;
  // The protocol retains its original completion. A verified enclosing
  // jump determines the source action after any staged copies.
  analysis::PendingCompletionKind ResumeKind() const {
    if (!enclosing_transfer) return pending.kind;
    return enclosing_transfer->kind == LoopTransferKind::kContinue
        ? analysis::PendingCompletionKind::kContinue : analysis::PendingCompletionKind::kBreak;
  }
  bool operator==(const ForOfEmissionClose&) const = default;
};
// Keep the original control IDs available to every consumer. Ordinary units
// have no close payload, so their slot is just the zero index.
class ForOfEmissionCloses {
 public:
  ForOfEmissionCloses() = default;
  ForOfEmissionCloses(std::size_t units, std::vector<std::uint32_t> lookup,
      std::vector<ForOfEmissionClose> rows)
      : units_(units), storage_(rows.empty() ? nullptr :
            std::make_unique<Storage>(std::move(lookup), std::move(rows))) {}
  ForOfEmissionCloses(const ForOfEmissionCloses& other)
      : units_(other.units_), storage_(other.storage_ ? std::make_unique<Storage>(*other.storage_) : nullptr) {}
  ForOfEmissionCloses& operator=(const ForOfEmissionCloses& other) {
    ForOfEmissionCloses copy(other);
    *this = std::move(copy);
    return *this;
  }
  ForOfEmissionCloses(ForOfEmissionCloses&&) noexcept = default;
  ForOfEmissionCloses& operator=(ForOfEmissionCloses&&) noexcept = default;

  std::size_t size() const { return units_; }
  static constexpr std::size_t StorageBytes() { return sizeof(Storage); }
  std::size_t Bytes() const {
    return storage_ ? StorageBytes() + storage_->lookup.capacity() * sizeof(std::uint32_t) +
        storage_->rows.capacity() * sizeof(ForOfEmissionClose) : 0;
  }
  const ForOfEmissionClose* operator[](std::size_t unit) const {
    if (!storage_ || unit >= storage_->lookup.size()) return nullptr;
    const auto row = storage_->lookup[unit];
    return row && row <= storage_->rows.size() ? &storage_->rows[row - 1] : nullptr;
  }
  ForOfEmissionClose* operator[](std::size_t unit) {
    return const_cast<ForOfEmissionClose*>(std::as_const(*this)[unit]);
  }
  std::span<const ForOfEmissionClose> Rows() const {
    return storage_ ? std::span<const ForOfEmissionClose>(storage_->rows) : std::span<const ForOfEmissionClose>{};
  }

  ForOfEmissionClose* Place(ControlId unit, std::uint32_t row, ForOfEmissionClose close) {
    if (!storage_ || unit.value >= storage_->lookup.size() || storage_->lookup[unit.value] ||
        row >= storage_->rows.size()) return nullptr;
    storage_->lookup[unit.value] = row + 1;
    storage_->rows[row] = std::move(close);
    return &storage_->rows[row];
  }
  bool operator==(const ForOfEmissionCloses& other) const {
    return units_ == other.units_ && bool(storage_) == bool(other.storage_) &&
        (!storage_ || *storage_ == *other.storage_);
  }

 private:
  struct Storage {
    std::vector<std::uint32_t> lookup;
    std::vector<ForOfEmissionClose> rows;
    bool operator==(const Storage&) const = default;
  };
  std::size_t units_ = 0;
  std::unique_ptr<Storage> storage_;
};
struct ForOfThrowRoute {
  // The original completion edge starts this private close entry. Absence
  // denotes a terminal port; its handler is absent only for a caller exit.
  std::optional<ControlId> continuation;
  std::optional<analysis::WorkBlockId> handler;
  std::optional<analysis::EdgeId> edge;
  bool operator==(const ForOfThrowRoute&) const = default;
};
enum class ForOfCloseStageProof : std::uint8_t { kNoDemand, kUnproved, kVerified };
struct ForOfCloseStageRange {
  ForOfCloseStageProof proof = ForOfCloseStageProof::kNoDemand;
  std::uint32_t first = 0, count = 0;
  bool operator==(const ForOfCloseStageRange&) const = default;
};
struct ForOfCloseStageSite {
  ControlId unit;
  analysis::OpId execution;
  bool operator==(const ForOfCloseStageSite&) const = default;
};
struct ForOfCloseStageCoverage {
  ControlId unit, owner;
  analysis::OpId entry;
  bool operator==(const ForOfCloseStageCoverage&) const = default;
};
// A retained throw can save handler state at its original Before unit
// without introducing a separate executable close action.
struct ForOfStageEntry {
  ControlId unit;
  analysis::EdgeId edge;
  std::variant<IteratorProtocolId, analysis::TryId> dispatch;
  bool operator==(const ForOfStageEntry&) const = default;
};
struct ForOfCloseStages {
  std::vector<ForOfCloseStageRange> entries;
  std::vector<StageAssignment> assignments;
  std::vector<std::optional<ForOfCloseStageSite>> before;
  std::vector<std::uint8_t> transfers;
  // A composed expression writes once at its shared Before port. Each
  // other original close entry still demands the same reaching slot values.
  std::vector<ForOfCloseStageCoverage> coverage;
  std::vector<ForOfStageEntry> retained_throws;
  bool operator==(const ForOfCloseStages&) const = default;
};
enum class ForOfCopyPlacement : std::uint8_t {
  kOriginal, kAfterClose, kEquivalentExit, kUnreachable, kCloseSnapshot, kOnExhaustion, kStepSnapshot
};
using ForOfResume = std::variant<ForOfLoopResume, ForwardScopeId>;
struct ForOfTransferCopies {
  analysis::EdgeId edge;
  // A local break falls through after its copies. A transfer across the
  // iterator resumes the checked loop jump or enclosing label after close.
  std::optional<ForOfResume> resume;
  bool operator==(const ForOfTransferCopies&) const = default;
};
using ForOfExhaustionStep = std::variant<analysis::OpId, analysis::EdgeId>;
struct ForOfExitCopies {
  // Per iterator, ordered from the innermost continuation outwards.
  std::vector<std::uint32_t> offsets;
  std::vector<ForOfTransferCopies> routes;
  // Each original transfer retains its target. Alternative transfers can share a route.
  std::vector<std::optional<std::uint32_t>> transfers;
  std::vector<ForOfCopyPlacement> edges;
  std::vector<std::uint32_t> exhaustion_offsets;
  std::vector<ForOfExhaustionStep> exhaustion_steps;
  std::vector<std::uint8_t> exhaustion_roots;
  std::vector<std::uint8_t> private_slots, private_phis;
  bool operator==(const ForOfExitCopies&) const = default;
  std::optional<std::uint32_t> Transfer(ControlId id) const {
    return transfers.empty() ? std::nullopt : transfers[id.value];
  }
  ForOfCopyPlacement Placement(analysis::EdgeId edge) const {
    return edges.empty() ? ForOfCopyPlacement::kOriginal : edges[edge.value];
  }
  bool Suppresses(analysis::EdgeId edge) const {
    const auto placement = Placement(edge);
    return placement == ForOfCopyPlacement::kEquivalentExit ||
        placement == ForOfCopyPlacement::kUnreachable || placement == ForOfCopyPlacement::kCloseSnapshot ||
        placement == ForOfCopyPlacement::kStepSnapshot;
  }
  bool ReplacesStage(analysis::EdgeId edge) const {
    return Placement(edge) == ForOfCopyPlacement::kCloseSnapshot;
  }
  bool Private(CatchSlotId slot) const { return !private_slots.empty() && private_slots[slot.value]; }
  bool Private(analysis::ValueId phi) const { return !private_phis.empty() && private_phis[phi.value]; }
  bool ExhaustionRoot(analysis::OpId op) const {
    return !exhaustion_roots.empty() && exhaustion_roots[op.value];
  }
  std::span<const ForOfExhaustionStep> Exhaustion(std::uint32_t protocol) const {
    if (exhaustion_offsets.empty()) return {};
    const auto first = exhaustion_offsets[protocol];
    return std::span(exhaustion_steps).subspan(first, exhaustion_offsets[protocol + 1] - first);
  }
  std::uint32_t First(std::uint32_t protocol) const {
    return offsets.empty() ? 0 : offsets[protocol];
  }
};
struct ForOfEmissionView {
  std::shared_ptr<const CompletionPorts> completion_ports;
  std::shared_ptr<const IteratorContinuationProof> continuations;
  std::shared_ptr<const SinglePassScopes> single_pass;
  ProtocolForwarding forwarding;
  std::vector<ForOfEmissionLoop> loops;
  // A local catch can isolate nested iterators without a shared close
  // route. Their control ancestry must still agree with source nesting.
  [[nodiscard]] bool NeedsEnclosure() const {
    return completion_ports || continuations || single_pass || loops.size() > 1;
  }
  std::vector<std::optional<std::uint32_t>> wrappers;
  ForOfEmissionCloses closes;
  std::vector<ForOfClosePort> ports;
  std::vector<std::uint8_t> close_blocks;
  // Indexed by original exceptional exit. A complete close relation proves
  // the raw handler edge impossible, independently of any phi copy placement.
  std::vector<std::uint8_t> excluded_close_throws;
  std::size_t retained_close_count = 0;
  // Port indexed. CompletionPorts already supplies the qualified routes for
  // methods with multiple activation contexts.
  std::vector<std::optional<ForOfThrowRoute>> throw_routes;
  // Handler slot values transported to each raw close entry. These prove
  // operand identity at that edge, independently of physical source placement.
  ForOfCloseStages close_stages;
  // Guards with a proved impossible source throw in selected expressions.
  // Original stage/coverage rows stay available to independent flow replay.
  std::vector<analysis::OpId> omitted_guard_saves;
  [[nodiscard]] const ForOfCloseStageSite* SourceStage(analysis::OpId operation) const;
  void BindSelectionGuards(const analysis::ValueProgram&, const EvaluationPlan&,
      std::span<const SelectionRegion>);
  LoopStepStages step_stages;
  ForOfExitCopies exit_copies;
  ForOfStageEntry StageEntry(ControlId unit) const;
};
std::variant<ForOfEmissionView,ForOfIterationFailure> BuildForOfEmissionView(
    const analysis::ValueProgram&,const ForOfEvaluationInput&,const ForOfEvaluationPlan&, const EvaluationPlan* = nullptr);
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEmissionView(
    const analysis::ValueProgram&,const ForOfEvaluationInput&,const ForOfEvaluationPlan&,
    const ForOfEmissionView&, const EvaluationPlan* = nullptr);
}
#endif
