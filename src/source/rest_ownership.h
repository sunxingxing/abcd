// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_REST_OWNERSHIP_H_
#define ABCD_SOURCE_REST_OWNERSHIP_H_
#include "../analysis/guarded_reads.h"
#include "abcd/analysis/value_environment.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_tree.h"
namespace abcd::source {
struct CellPlan;
struct ModuleAliases;
enum class RestOwnershipError : std::uint8_t { kFrame, kAllocation, kArgumentUse, kOrder, kResourceLimit, kWorkLimit };
enum class RestDeclarationRole : std::uint8_t {
  kEnvironment,
  kFunction,
  kCellStore,
  kCellLoad,
  kGuardedCellLoad,
  kCellGuard,
  kIsolatedEvaluation,
  kModuleRead,
  kModuleGuard
};
struct RestDeclarationEvent {
  analysis::OpId operation;
  RestDeclarationRole role;
  bool operator==(const RestDeclarationEvent&) const = default;
};
struct RestOwnershipFailure {
  RestOwnershipError kind = RestOwnershipError::kOrder;
  std::optional<analysis::OpId> operation;
  std::optional<abc::CodeOffset> pc;
};
struct RestOwnership {
  std::size_t allocated_bytes;
  std::uint64_t work;
  std::vector<RestDeclarationEvent> declarations;
};
struct RestFrameEvidence {
  Strictness strictness = Strictness::kSloppy;
  const CellPlan* cells = nullptr;
  const ModuleAliases* modules = nullptr;
};
// Verified normal or phased IR and its original body/frame. Use the graph's
// original-site provenance to check physical writes across normalization.
// Native rest hoists one allocation across unobservable argument transport or
// verified private declaration instantiation and binding reads with checked
// exception paths. Borrow guarded cell reads and bound module evaluations from
// the same phased input. Strict frames without an early closure also permit
// user evaluation isolated from the invocation slots and private cells.
// Residual order is unchanged. Private scalar stores require same-cell rest overwrite
// before observation. Argument snapshots read the checked original scalar slot and
// still need their own native-source proof. Ordinary scalar uses, slot writes
// and repeated allocation stay distinct. The optional environment owner is already
// verified for this graph and remains alive/charged through the call. It is
// required only for declaration prefixes. No register numbering, prologue
// length or instruction-adjacency template.
[[nodiscard]] std::variant<RestOwnership, RestOwnershipError>
ProveRestOwnership(const analysis::ValueProgram&, const abc::MethodBody&,
                   const abc::FrameLayout&, std::uint16_t first,
                   RestOwnershipFailure* = nullptr,
                   const analysis::ValueEnvironments* = nullptr,
                   const analysis::GuardedReads* = nullptr,
                   RestFrameEvidence = {});
// Re-derive declaration membership, storage and frame ownership from immutable
// inputs, not the candidate event labels. Scratch is bounded by the same proof.
[[nodiscard]] std::variant<RestOwnership, RestOwnershipError>
VerifyRestOwnership(const analysis::ValueProgram&, const abc::MethodBody&,
                    const abc::FrameLayout&, std::uint16_t first,
                    const RestOwnership&,
                    const analysis::ValueEnvironments* = nullptr,
                    const analysis::GuardedReads* = nullptr,
                    RestFrameEvidence = {});
}
#endif
