#ifndef ABCD_SOURCE_FOR_OF_EMISSION_H_
#define ABCD_SOURCE_FOR_OF_EMISSION_H_
#include "abcd/source/source_tree.h"
#include "exception_copy_emission.h"
#include "loop_step_stages.h"
#include "for_of_evaluation_plan.h"
namespace abcd::source {
struct EvaluationPlan;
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
  // A terminal break through an ordinary enclosing loop. Its verified
  // transfer remains relevant when there are no staged exit copies.
  std::optional<LoopId> enclosing_break;
  bool operator==(const ForOfEmissionClose&) const = default;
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
struct ForOfCloseStages {
  std::vector<ForOfCloseStageRange> entries;
  std::vector<StageAssignment> assignments;
  std::vector<std::optional<ForOfCloseStageSite>> before;
  std::vector<std::uint8_t> transfers;
  // A composed expression writes once at its shared Before port. Each
  // other original close entry still demands the same reaching slot values.
  std::vector<ForOfCloseStageCoverage> coverage;
  bool operator==(const ForOfCloseStages&) const = default;
};
enum class ForOfCopyPlacement : std::uint8_t {
  kOriginal, kAfterClose, kEquivalentExit, kUnreachable, kCloseSnapshot, kOnExhaustion, kStepSnapshot
};
struct ForOfLoopResume {
  LoopTransferKind kind;
  LoopId loop;
  bool operator==(const ForOfLoopResume&) const = default;
};
struct ForOfTransferCopies {
  analysis::EdgeId edge;
  // A local break falls through after its copies. A transfer across the
  // iterator resumes the projected loop jump after the last native close.
  std::optional<ForOfLoopResume> resume;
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
  std::vector<std::optional<std::uint32_t>> wrappers;
  std::vector<std::optional<ForOfEmissionClose>> closes;
  std::vector<ForOfClosePort> ports;
  std::vector<std::uint8_t> close_blocks;
  // Port indexed. CompletionPorts already supplies the qualified routes for
  // methods with multiple activation contexts.
  std::vector<std::optional<ForOfThrowRoute>> throw_routes;
  // Handler slot values transported to each raw close entry. These prove
  // operand identity at that edge, independently of physical source placement.
  ForOfCloseStages close_stages;
  LoopStepStages step_stages;
  ForOfExitCopies exit_copies;
  std::size_t allocated_bytes=0, peak_bytes=0;
  std::uint64_t work=0;
};
std::variant<ForOfEmissionView,ForOfIterationFailure> BuildForOfEmissionView(
    const analysis::ValueProgram&,const ForOfEvaluationInput&,const ForOfEvaluationPlan&,
    analysis::SemanticBudget = {}, const EvaluationPlan* = nullptr);
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEmissionView(
    const analysis::ValueProgram&,const ForOfEvaluationInput&,const ForOfEvaluationPlan&,
    const ForOfEmissionView&,analysis::SemanticBudget = {}, const EvaluationPlan* = nullptr);
}
#endif
