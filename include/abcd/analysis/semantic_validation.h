// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SEMANTIC_VALIDATION_H_
#define ABCD_ANALYSIS_SEMANTIC_VALIDATION_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/internal_value_failure.h"
#include "abcd/analysis/capture_effect.h"
#include "abcd/analysis/linear_lexicals.h"
#include "abcd/analysis/instruction_rank.h"
#include "abcd/analysis/register_value_flow.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis {
struct CapturedReadFact {
  InstructionId instruction;
  CapturedSlot cell;
};
// Conditional on complete child-template validation and capture rebasing.
// kLanguage preserves the value domain, NOT identity, non-undefinedness or
// immutability. Every transitive child write must discharge this premise.
enum class ClosureWrites : std::uint8_t { kUnknown, kLanguage };
// kNamespace: a GETMODULENAMESPACE read. GetModuleNamespaceInternal returns
// the requested module's namespace (or native/CJS exports), never Hole, so no
// initialization guard exists or is needed.
enum class ModuleReadProof : std::uint8_t {
  kGuarded, kInitialized, kCallerGuarded, kCatchGuarded, kStored, kNamespace, kApproximate
};
constexpr bool IsGuardedModuleRead(ModuleReadProof proof) {
  switch (proof) {
    case ModuleReadProof::kGuarded:
    case ModuleReadProof::kCallerGuarded:
    case ModuleReadProof::kCatchGuarded: return true;
    case ModuleReadProof::kInitialized:
    case ModuleReadProof::kStored:
    case ModuleReadProof::kNamespace:
    case ModuleReadProof::kApproximate: return false;
  }
  return false;
}
struct ModuleReadFact {
  InstructionId instruction;
  // kApproximate describes the emitted JS GetValue. The ABC load may still
  // produce Hole. Every published occurrence must carry this distinction.
  ModuleReadProof proof;
  // kStored uses common all-path initialization. A direct-entry backlink is
  // optional provenance only; joins need not have one dominating store. Full
  // input verification discharges every store's Language obligation. Never
  // forward its value: reads retain live-binding semantics after calls.
  std::optional<InstructionId> store;
  // kGuarded: the HoleGuard instruction. It follows the load in the same
  // block, separated only by accumulator-to-register copies (`sta vN`), which
  // neither change acc nor have effects; the guard still checks the load.
  std::optional<InstructionId> guard;
};
enum class LocalAccessKind : std::uint8_t { kLoad, kStore };
struct LocalAccessFact {
  InstructionId instruction;
  LocalCellId cell;
  LocalAccessKind kind;
};
struct LocalStoreSite {
  LocalCellId cell;
  InstructionId instruction;
};
struct LocalInitialization {
  LocalCellId cell;
  InstructionId store;
  BlockId block;
  std::uint32_t begin;
  std::uint32_t end;
  // All original stores covered by this outermost dominance region.
  std::uint32_t covered_stores = 1;
};
struct CaptureGuard {
  LocalCellId cell;
  InstructionId instruction;
  std::uint32_t begin;
  std::uint32_t end;
};
struct DefinedCaptures {
  // Disjoint dominator intervals, sorted by (cell, begin), and block entries.
  // Valid only with no later direct stores or transitive closure writes.
  std::vector<CaptureGuard> guards;
  std::vector<std::uint32_t> block_entries;
  std::uint64_t work_units = 0;
  std::size_t AllocatedBytes() const {
    return guards.capacity() * sizeof(CaptureGuard) +
           block_entries.capacity() * sizeof(std::uint32_t);
  }
};
struct LocalAccessPlan {
  std::vector<LocalCell> cells;
  std::vector<LocalAccessFact> accesses;
  std::vector<LocalStoreSite> stores;
  std::vector<std::optional<InstructionId>> allocations;
  // Activation certificate: allocation dominates each retained store;
  // disjoint dominator subtrees are sorted by (cell, begin). Multiple branches
  // need separate regions, never a first store selected by address. These are
  // initialization witnesses, not reaching values. All stores remain Language
  // obligations; joins without a dominating store require another proof.
  std::vector<LocalInitialization> initializations;
  [[nodiscard]] std::optional<InstructionId> InitializationBefore(
      LocalCellId cell, BlockId block, InstructionId site) const;
  // Allocation-to-store straight-line prefix with no observer or escape of
  // the new environment. Capture may precede this store, but no child can run
  // before it. This is not an initialized value at the creation instruction.
  struct UnexposedInitialization {
    InstructionId allocation;
    InstructionId store;
    // Optional original capture occurrence certified by a private all-path
    // initialization owner. This replaces a block-local interval for that one
    // actual capture, not a raw value/Defined premise or arbitrary PC window.
    std::optional<InstructionId> capture;
  };
  std::vector<std::optional<UnexposedInitialization>> unexposed_initializations;
  // Descriptive candidate only: the same straight-line grammar also permits
  // ModuleStore. It does NOT certify publication, slot bounds, resource-only
  // failure or a non-shared owner; capture admission must qualify all of these.
  std::vector<std::optional<UnexposedInitialization>> module_prefix_initializations;
  std::vector<std::uint32_t> block_entries;
  // Original normal CFG dominance intervals, paired with block_entries.
  // These certify allocation activation, not cell initialization or values.
  std::vector<std::uint32_t> block_exits;
  // Sorted creation instructions lacking same-body CapturePreservation.
  // Includes callable/class/buffer captures; not merely the previous function.
  // Empty means the verifier found no unpreserved sites, not initialization.
  std::vector<InstructionId> capture_barriers;
  // Reachable DAG ranks and the latest unpreserved creation rank on ANY path
  // before each site. Rank alone never proves path membership or dominance.
  std::vector<std::optional<InstructionRank>> site_order;
  std::vector<std::optional<InstructionRank>> capture_before;
  [[nodiscard]] bool PreservesSince(InstructionId allocation, InstructionId site) const;
  std::uint64_t work_units = 0;
  std::size_t AllocatedBytes() const {
    return cells.capacity() * sizeof(LocalCell) +
           accesses.capacity() * sizeof(LocalAccessFact) +
           stores.capacity() * sizeof(LocalStoreSite) +
           allocations.capacity() * sizeof(std::optional<InstructionId>) +
           initializations.capacity() * sizeof(LocalInitialization) +
           unexposed_initializations.capacity() * sizeof(std::optional<UnexposedInitialization>) +
           module_prefix_initializations.capacity() * sizeof(std::optional<UnexposedInitialization>) +
           block_entries.capacity() * sizeof(std::uint32_t) +
           block_exits.capacity() * sizeof(std::uint32_t) +
           capture_barriers.capacity() * sizeof(InstructionId) +
           site_order.capacity() * sizeof(std::optional<InstructionRank>) +
           capture_before.capacity() * sizeof(std::optional<InstructionRank>);
  }
};
enum class FrameLocalInitialization : std::uint8_t { kUnproved, kUndefined };
struct SemanticProof {
  EnvironmentFlow environments;
  RegisterValueFlow values;
  std::size_t allocated_bytes = 0;
  // Load + adjacent static-name guard may become a throwing source binding
  // read. This is a lowering proof, not a claim that raw loads cannot be Hole.
  // Initialized facts instead depend on an explicit callable-owner premise.
  std::vector<ModuleReadFact> module_reads;
  // Parametric premises, not resolved source bindings. The owner must rebase
  // every emitted capture and discharge its Language premise before publication.
  std::vector<CapturedReadFact> captured_reads;
  LocalAccessPlan locals;
  ClosureWrites closure_writes = ClosureWrites::kUnknown;
  DefinedCaptures defined_captures;
  FrameReceiver receiver = FrameReceiver::kUnknown;
  std::optional<ArgumentFrameFact> arguments;
  ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime;
  FrameLocalInitialization frame_locals = FrameLocalInitialization::kUnproved;
};
enum class SemanticProofError : std::uint8_t {
  kAccumulator,  // Retained serialized value; generic proof now uses SSA.
  kEnvironment,
  kRegisterValue,
  kInternalValue,
  kSsaMismatch,
  kResourceLimit,
  kModulePremise,
  kArgumentOwner,
};
struct SemanticProofFailure {
  SemanticProofError kind;
  abc::CodeOffset pc;
  std::size_t allocated_bytes = 0;
  std::uint64_t work_units = 0;
  std::optional<InternalValueEvidence> internal_value;
  // The normal route cannot express this guard's proved terminal completion.
  // The phased reader must independently re-derive it before changing edges.
  bool definite_named_tdz = false;
};
using SemanticProofResult = std::variant<SemanticProof,
                                         SemanticProofFailure>;

// Source admission for the unchanged decoded body/semantic method pair.
// ABI register entries are Language. A caller with a proved fresh VM frame
// may also supply the local-register entry semantics. The accumulator keeps
// its own domain. Lexical local loads require the local
// initialization certificate; by default capture creation blocks later loads.
// Every store must pass the same SSA Language check; no cell defaults to JS
// undefined.
// An adjacent module load/static-name guard in one block may
// lower to a throwing live-binding read; module_reads records that proof.
// initialized_modules are sorted, unique same-body LOCAL load sites whose
// owner proves initialization before invocation, with Language-only later
// writes. They are not inferred from an export name or an adjacent guard.
// Independently, common all-path same-body initialization authorizes later
// normal loads (kStored); every store operand must pass full Language checking.
// One branch alone, external loads and uninitialized cycles cannot establish
// that premise. Both routes preserve live module reads. The source policy can
// separately model eager external reads as JS GetValue with a published
// approximation marker. That domain describes the projection, not the VM.
// kLanguage enables parametric captured reads only; every resulting capture
// must be bound and its premise discharged by the parent before publication.
// Local cells use the separate initialization proof, not this option. The printer must separately
// prove same-record module binding identity and slot validity.
// closure_writes=kLanguage is a separate owner premise: every created callable
// must pass complete child-template emission with Language-only captured
// stores, including descendants, before the parent is publishable. This admits
// local reads after creation; it does not prove any captured value unchanged.
// preserved contains sorted, unique same-body creation PCs certified not to
// write incoming lexical cells. It removes only those capture barriers, never
// initialization or store-domain checks. The owning file/profile is unchanged.
// calls constrains normal call results under an execution contract; every
// read (including callees, arguments and explicit returns) is still checked.
// receiver is a caller-proven callable-owner premise, retained in the proof.
// It constrains frame.thisObj only, never the writable ABI register copy;
// derived initialization and arrow capture ownership require distinct proofs.
// arguments is a caller-certified current invocation, not one inferred from
// GETUNMAPPEDARGS or a parameter count. Correspondence and every current-slot
// value are checked independently; no absent-slot/Hole proof is waived.
[[nodiscard]] SemanticProofResult VerifySemanticSource(
    const abc::MethodBody& body, const SemanticMethod& method,
    std::uint64_t frame_size, std::uint32_t first_abi_register,
    SemanticBudget budget = {},
    CapturedValues captures = CapturedValues::kReject,
    std::span<const LanguageLoadFact> initialized_modules = {},
    ClosureWrites closure_writes = ClosureWrites::kUnknown,
    std::span<const CapturePreservation> preserved = {},
    CallResultValues calls = CallResultValues::kUnknown,
    FrameReceiver receiver = FrameReceiver::kUnknown,
    const ArgumentFrameFact* arguments = nullptr,
    ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime,
    GlobalReadValues globals = GlobalReadValues::kUnknown,
    ModuleReadPolicy module_reads = ModuleReadPolicy::kExact,
    FrameLocalInitialization frame_locals = FrameLocalInitialization::kUnproved);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_SEMANTIC_VALIDATION_H_
