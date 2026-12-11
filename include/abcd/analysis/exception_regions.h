// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_REGIONS_H_
#define ABCD_ANALYSIS_EXCEPTION_REGIONS_H_

#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
enum class CatchPart : std::uint8_t { kProtected, kHandler };
struct CatchScope {
  TryId region;
  CatchPart part;
  bool operator==(const CatchScope&) const = default;
};
struct InstructionRange {
  InstructionId begin;
  InstructionId end;  // Exclusive; may equal instruction count.
  bool operator==(const InstructionRange&) const = default;
};
// Original TryId and instruction ranges survive projection. The counts cover
// every protected instruction exactly once. A live shared handler is owned by
// the sole other region selected on reachable exception arcs at its entry.
struct InactiveExceptionRegion {
  TryId region;
  InstructionRange body, handler;
  std::uint32_t nonthrowing = 0, dispatched_elsewhere = 0, unreachable = 0;
  std::optional<TryId> shared_handler = {};
  bool operator==(const InactiveExceptionRegion&) const = default;
};
struct CatchRegion {
  InstructionRange body;
  // Physical envelope. An inferred handler can have live gaps owned by other scopes.
  InstructionRange handler;
  HandlerId handler_id;
  std::optional<CatchScope> parent;
  std::optional<TryId> outer_dispatch;
  std::optional<InactiveExceptionRegion> inactive;
  // The original end of a proposed protected tail. Its projected try must
  // be erased by a verified route to outer_dispatch before source recovery.
  std::optional<InstructionId> forwarding_tail;
};
struct ExceptionRegions {
  // Indexed by encoded TryId, never reordered to change handler priority.
  std::vector<CatchRegion> regions;
  // Active regions in outer-before-inner source order; original TryIds remain stable.
  std::vector<TryId> source_order;
  // Innermost lexical ownership at each original instruction.
  std::vector<std::optional<CatchScope>> scopes;
  std::size_t allocated_bytes = 0;
  std::uint64_t work_units = 0;
  bool requires_forwarding = false;
};
enum class CatchRegionLayout : std::uint8_t { kLexical, kProposeForwarding };
enum class CatchRegionError : std::uint8_t {
  kBoundary, kHandlerShape, kCrossingScopes, kNormalEntry,
  kDispatchMismatch, kInvalidFlow, kResourceLimit
};
struct CatchRegionFailure {
  CatchRegionError kind;
  abc::CodeOffset pc;
  std::optional<TryId> region;
  // For an incompatible envelope, this is the enclosing scope. For a normal
  // cross-entry, it is the source scope, when one exists.
  std::optional<CatchScope> conflicting_scope;
};

// Matching decoded body and unchanged phased flow. Proves disjoint/nested
// lexical scopes, normal entries and actual selected dispatch. Inferred
// handlers may occupy several runs of original instructions.
// Gaps between protected body and handler belong to the surrounding scope,
// except a trailing back edge within the body or an inert tail required to
// contain a nested handler. A shadowed protection tail can end before a
// sibling arm when its live dispatches all precede that arm. Normal entries
// and actual dispatch are replayed after laying out both arms.
// kProposeForwarding may also extend a crossing protected range. Its caller
// must discharge each forwarding_tail before any source layout is published.
// No inferred finally, shared/typed handlers, dispatcher lowering or code
// motion. Normal exits still require the common region/AST branch lowering.
// This is a control-region certificate, not value or source admission.
// Reuses the phased flow and bounds handler reachability and sparse run
// sorting/sweeping with the shared byte and work budget.
[[nodiscard]] std::variant<ExceptionRegions, CatchRegionFailure>
BuildExceptionRegions(const abc::MethodBody& body, const ExceptionFlow& flow,
                      SemanticBudget budget = {}, CatchRegionLayout layout = CatchRegionLayout::kLexical);
}  // namespace abcd::analysis
#endif
