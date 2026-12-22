// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ENVIRONMENT_CLEANUP_H_
#define ABCD_SOURCE_ENVIRONMENT_CLEANUP_H_

#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/environment_slot_writes.h"
#include "abcd/source/capture_preservation.h"

namespace abcd::abc { class MethodLookup; }
namespace abcd::source {
struct MethodConstants;
struct CleanupCaptureContext {
  const MethodConstants& constants;
  const abc::MethodLookup& methods;
  std::vector<CapturedBaseInitializer>* initializers = nullptr;
};
struct CleanupPop {
  analysis::InstructionId instruction;
  analysis::InstructionId allocation;
};
struct CleanupHandler {
  analysis::HandlerId handler;
  analysis::InstructionId rethrow;
  std::uint32_t first_pop;
  std::uint32_t pop_count;
};
enum class CleanupError : std::uint8_t {
  kNoRegions, kHandler, kEntry, kOwnership, kRethrow, kResourceLimit, kWorkLimit
};
using CleanupFailure = std::variant<CleanupError, analysis::SemanticFailure,
    analysis::FlowFailure, analysis::DispatchFailure, analysis::EnvironmentFlowFailure,
    analysis::EnvironmentFrameError>;

struct RetainedPrivateClassMember {
  analysis::LexicalSlot slot;
  abc::CodeOffset creation;
  abc::CodeOffset store;
  analysis::CapturedDepth class_depth;
  abc::PoolIndex method;
};

// Original CFG evidence for a private installation, before validating the
// method buffer, dynamic aliases, or when the class can first be observed.
struct PrivateNamePreparation {
  abc::CodeOffset installation;
  analysis::CreatePrivateNames creation;
  analysis::PushEnvironment allocation;
  std::vector<analysis::ValueKinds> direct_domains;
  abc::CodeOffset class_site;
  abc::CodeOffset allocation_site;
  // Explicit stores of this dynamic class preceded by this installation.
  // Does not cover earlier escapes, transitive observers, or indirect writes.
  std::vector<abc::CodeOffset> module_stores;
  // The same member creation reaches installation and every matched
  // observation through this write. The file still owns target resolution.
  std::optional<RetainedPrivateClassMember> retained_member;
  // The ordinary class creation receives the VM Hole heritage sentinel.
  // Its constructor captures the same frame as this private installation.
  std::optional<analysis::ClassCreation> base_class;
};
// A direct use for which the original slot SSA cannot prove a completed
// installation. A key candidate carries no proof of its file spelling.
struct PrivateClassDirectUse {
  abc::CodeOffset class_site;
  std::optional<abc::CodeOffset> observer;
  std::optional<abc::PoolIndex> prototype_key;
  bool prototype_receivers_closed = false;
};
// A missing allocation means the resolved slot could alias a local frame.
using PrivateSlotUse = std::pair<std::optional<abc::CodeOffset>, std::uint16_t>;
struct ResolvedCaptureRead {
  PrivateSlotUse storage;
  abc::CodeOffset creation;
  analysis::CapturedDepth depth;
  analysis::ExceptionNodeId before;
  std::optional<std::uint16_t> private_key = {};
};
// Same original frame and slot, with one successful direct store at the
// creation. This does not turn the live cell into a snapshot or prove writes
// through closures, source visibility, or any later invocation.
struct CaptureInitialization {
  abc::CodeOffset creation;
  analysis::CapturedSlot address;
  abc::CodeOffset allocation;
  abc::CodeOffset store;
};
struct PrivateNameDirectEffects {
  std::vector<PrivateSlotUse> accesses;
  std::vector<abc::CodeOffset> reinstalled_frames;
};
struct ComputedPrivateMemberKey {
  // Original Commit of a uniquely identified ToPropertyKey value, when
  // present. This is an origin fact, never a proof of moving the evaluation.
  std::optional<abc::CodeOffset> conversion;
};
struct PrivateMemberCreation {
  abc::CodeOffset class_site;
  abc::CodeOffset creation;
  analysis::CapturedDepth class_depth;
  std::optional<abc::PoolIndex> prototype_key;  // Absent for a static member.
  abc::CodeOffset installation;
  std::variant<std::monostate, abc::PoolIndex, ComputedPrivateMemberKey> key;
  abc::ClassMethodKind kind;
};

// Proves catch-all, local-environment-only cleanup followed by an unchanged
// pending-exception throw to the caller. Builds original exception topology and
// environment identities itself; no source names or sample identities enter.
// This is NOT permission to erase exception tables: a residual owner must also
// prove normal-path correspondence and retain the cleanup instructions' PCs.
// Structural route selector over the decoded body (after transparent-rethrow
// erasure): true when every handler is the catch-all shape Build proves, i.e.
// only acc/register moves and lexical-environment pops followed by THROW.
// It chooses the module-entry route; it never replaces Build's proof.
[[nodiscard]] bool OnlyEnvironmentCleanupHandlers(const abc::MethodBody& body);
enum class HandlerUse { kProveCleanup, kRetain };
class EnvironmentCleanup {
 public:
  EnvironmentCleanup(EnvironmentCleanup&&) noexcept = default;
  EnvironmentCleanup& operator=(EnvironmentCleanup&&) noexcept = default;
  static std::variant<EnvironmentCleanup, CleanupFailure> Build(
      const abc::MethodBody&, abc::ProfileId, const abc::FrameLayout&, const CleanupCaptureContext* = nullptr,
      HandlerUse = HandlerUse::kProveCleanup,
      analysis::LexicalAllocationFailures = analysis::LexicalAllocationFailures::kObservable);
  std::span<const CleanupHandler> Handlers() const { return handlers_; }
  const analysis::ExceptionDispatch& Dispatch() const { return dispatch_; }
  bool Matches(abc::ProfileId profile, const abc::FrameLayout& frame) const {
    return profile_ == profile && frame_ == frame;
  }
  std::span<const CleanupPop> Pops() const { return pops_; }
  // Handler acc<->register moves around the pops (optimizer form).
  std::span<const analysis::InstructionId> Moves() const { return moves_; }
  std::span<const PrivateNamePreparation> PrivateNames() const { return private_names_; }
  const PrivateNamePreparation* PrivateNamesAt(abc::CodeOffset) const;
  std::span<const PrivateClassDirectUse> PrivateClassUsesAt(abc::CodeOffset) const;
  // Covers indirect lexical writes only. Direct stores, other installations,
  // and the first execution of class members have independent proofs.
  bool CapturesPreserve(const PrivateNamePreparation&, const analysis::PrivateNameWindow&) const;
  // Ordinary reads must not reveal private symbols or give another closure
  // access to the retained initializer outside the checked class creation.
  enum class PrivateReadPurpose { kInstallation, kSignature };
  bool CapturesKeepNamesPrivate(const PrivateNamePreparation&, const analysis::PrivateNameWindow&,
      PrivateReadPurpose = PrivateReadPurpose::kInstallation) const;
  bool EntryPreserves(const PrivateNamePreparation&, const analysis::PrivateNameWindow&) const;
  std::span<const PrivateMemberCreation> PrivateMemberCreationsAt(abc::CodeOffset class_site) const;
  std::span<const PrivateMemberCreation> PrivateMemberInstallationAt(abc::CodeOffset class_site,
      std::optional<abc::PoolIndex> prototype, abc::CodeOffset creation, abc::CodeOffset installation, abc::ClassMethodKind kind) const;
  std::span<const CaptureInitialization> CaptureInitializationsAt(abc::CodeOffset creation) const;
  std::span<const PrivateCaptureTarget> PrivateTargetsAt(abc::CodeOffset creation) const;
  std::span<const CapturedPrivateAccess> PrivateAccessesFor(abc::MethodPosition) const;
  std::span<const BufferedMemberOccurrence> BufferedMembersAt(abc::CodeOffset creation) const;
  std::size_t AllocatedBytes() const { return bytes_; }
 private:
  EnvironmentCleanup(abc::ProfileId profile, const abc::FrameLayout& frame)
      : profile_(profile), frame_(frame) {}
  abc::ProfileId profile_;
  abc::FrameLayout frame_;
  analysis::ExceptionDispatch dispatch_;
  std::vector<CleanupHandler> handlers_;
  std::vector<CleanupPop> pops_;
  std::vector<analysis::InstructionId> moves_;
  std::vector<PrivateNamePreparation> private_names_;
  std::vector<PrivateClassDirectUse> direct_class_uses_;
  void PrepareCapturedAccesses(const abc::MethodBody&, const analysis::ExceptionFlow&,
      const analysis::EnvironmentFrames&, const CleanupCaptureContext&);
  PrivateNameDirectEffects direct_effects_;
  std::optional<std::vector<PrivateSlotUse>> captured_writes_;
  std::vector<ResolvedCaptureRead> captured_reads_;
  std::vector<CaptureInitialization> capture_initializations_;
  std::vector<PrivateMemberCreation> private_members_;
  std::vector<PrivateCaptureTarget> private_targets_;
  std::vector<CapturedPrivateAccess> private_accesses_;
  std::vector<BufferedMemberOccurrence> buffered_members_;
  std::size_t bytes_ = 0;
};
}  // namespace abcd::source
#endif
