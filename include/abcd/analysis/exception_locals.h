// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_LOCALS_H_
#define ABCD_ANALYSIS_EXCEPTION_LOCALS_H_

#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/capture_effect.h"
#include "abcd/analysis/exception_value_flow.h"
#include "abcd/analysis/semantic_validation.h"

namespace abcd::analysis {
struct ExceptionCaptureScope {
  LocalCellId cell;
  std::uint32_t begin;
  std::uint32_t end;
};
// A unique local initialization store, with the original allocation's complete
// exception-CFG dominance interval. This is an activation fact, not a source
// declaration/initialization premise at a preceding closure creation.
struct ExceptionDeferredInitialization {
  LocalCellId cell;
  InstructionId store;
  std::uint32_t begin;
  std::uint32_t end;
};
// Several original stores have no common initializing Commit. The allocation
// nevertheless owns all the stores and every capture inside this interval.
// The consumer must retain one state for that activation and check each read.
struct ExceptionCaptureActivation {
  LocalCellId cell;
  std::uint32_t begin;
  std::uint32_t end;
  bool operator==(const ExceptionCaptureActivation& other) const {
    return cell.value == other.cell.value && begin == other.begin && end == other.end;
  }
};
struct ExceptionSendableStoreScope {
  InstructionId store;
  std::uint32_t begin, end;
  bool operator==(const ExceptionSendableStoreScope&) const = default;
};
enum class SendableStoreScopes : std::uint8_t { kOmit, kRetain };
struct ExceptionLocals {
  LocalAccessPlan plan;  // Original instruction coordinates for the AST.
  std::vector<ExceptionLoadFact> loads;  // Normal Commit value premises.
  // Complete phase-graph intervals for initialized cells under writes below
  // (or exact preservation evidence). All stores must pass VerifyExceptionInputs.
  // These are initialization facts, not a claim of one runtime allocation per
  // site. Shared cell-lifetime/AST scope checks preserve dynamic loop instances.
  std::vector<ExceptionCaptureScope> capture_scopes;
  std::vector<std::uint32_t> capture_entries;  // Indexed by phase node.
  std::vector<ExceptionDeferredInitialization> deferred_initializations;
  std::vector<ExceptionCaptureActivation> guarded_activations;
  // Successful store subtrees from the same exception dominators as ordinary
  // captures. The module owner separately proves head, slot and stored value.
  std::vector<ExceptionSendableStoreScope> sendable_stores;
  // Conditional family premise, NOT preservation or an immutable-cell claim.
  // A publisher must discharge every transitive child's store-domain obligation.
  ClosureWrites writes = ClosureWrites::kUnknown;
  std::size_t AllocatedBytes() const {
    return plan.AllocatedBytes() + loads.capacity() * sizeof(ExceptionLoadFact) +
           capture_scopes.capacity() * sizeof(ExceptionCaptureScope) +
           capture_entries.capacity() * sizeof(std::uint32_t) +
           sendable_stores.capacity() * sizeof(ExceptionSendableStoreScope) +
           deferred_initializations.capacity() * sizeof(ExceptionDeferredInitialization) +
           guarded_activations.capacity() * sizeof(ExceptionCaptureActivation);
  }
};
enum class ExceptionLocalError : std::uint8_t {
  kInvalidEnvironment, kUninitialized, kCapturedEnvironment, kResourceLimit
};
struct ExceptionLocalFailure {
  ExceptionLocalError kind;
  abc::CodeOffset pc;
};

// Same unchanged flow/environment analysis. Conditional proof: after applying
// loads to value propagation, EVERY store must pass VerifyExceptionInputs.
// Allocation dominates a completed store, whose subtree covers each load.
// Capture-capable creation marks its current local environment and ancestors
// escaped unless an explicit closure-write proof supplies an exemption.
// ClosureWrites::kLanguage is an explicit CONDITIONAL family premise, not such
// a preservation proof. It permits mutation but requires every transitive child
// store to be verified before publication; the result retains that premise.
// Sorted same-body capture-preservation certificates exempt only their exact
// creation PCs. They do not prove initialization or change exceptional edges.
// No normal-only dominance, default undefined, or branch-union initialization.
// Returned plan has no normal-CFG capture-initialization certificate.
// capture_scopes instead retain phase-graph initialization for
// closure-write-safe cells; owners must validate all stores before binding.
// O((N+E)log N + L log L + I + A) time; bounded O(N+E+I+A+L) space,
// for phase nodes/edges, lexical accesses, instructions and environments.
[[nodiscard]] std::variant<ExceptionLocals, ExceptionLocalFailure>
ProveExceptionLocals(const ExceptionFlow& flow, const EnvironmentFlow& environments,
                     std::span<const CapturePreservation> preserved = {},
                     ClosureWrites writes = ClosureWrites::kUnknown,
                     SendableStoreScopes sendable = SendableStoreScopes::kOmit,
    std::span<const std::uint32_t> guarded_stores = {});
// Re-derive the deferred activation index from immutable flow/environment
// inputs. No supplied interval, store, CellId or write premise is authority.
[[nodiscard]] std::variant<std::uint64_t, ExceptionLocalFailure>
VerifyExceptionDeferredInitializations(const ExceptionFlow& flow,
    const EnvironmentFlow& environments, const ExceptionLocals& locals,
    std::span<const CapturePreservation> preserved = {},
    ClosureWrites writes = ClosureWrites::kUnknown,
    SendableStoreScopes sendable = SendableStoreScopes::kOmit,
    std::span<const std::uint32_t> guarded_stores = {});
}  // namespace abcd::analysis
#endif
