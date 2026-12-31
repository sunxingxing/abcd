// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_FAMILY_H_
#define ABCD_SOURCE_FUNCTION_FAMILY_H_

#include <memory>
#include "capture_tree.h"
#include "abcd/source/function_abi.h"
#include "instruction_sources.h"

namespace abcd::source {
class DynamicAsync;
struct FamilyId { std::uint32_t value; auto operator<=>(const FamilyId&) const = default; };
struct FamilyMember {
  FunctionTree tree;
  TreeFlow flow;
  // Verified input/work proof for this member's incoming creation; absent for
  // the root. The graph/input products used to check it must remain unchanged.
  std::optional<CaptureCells> incoming;
  // Same-input census retained by file-backed construction. Synthetic layout
  // fixtures may omit it; a mutable census is not publication evidence.
  std::optional<FunctionAbi> abi;
  std::optional<InstructionSources> sources;
  // File-backed factory provenance. Synthetic layout inputs may omit it, but
  // module publication must compare it with the actual destination record.
  std::optional<abc::EntityOffset> record;
  // Construction handoff, independently rederived before family publication.
  std::vector<CarriedCapture> carried;
  // Verified incoming source carriers for forwarding to a descendant.
  std::vector<CarriedCapture> source_carried;
  // A checked leaf owns its original instruction plan through draft printing.
  std::shared_ptr<const DynamicAsync> dynamic{};
};
struct FamilyParent { FamilyId function; ExprId expression; };
// Construction diagnostics only, not transferable publication evidence.
struct FamilyWriteFacts {
  std::size_t stores = 0;
  std::size_t captured_stores = 0;
  std::size_t signature_stores = 0;
  std::size_t creations = 0;
  std::size_t primitive_objects = 0;
  std::size_t primitive_arrays = 0;
  std::size_t descriptor_objects = 0;
};
struct ConstructedFamily {
  std::vector<FamilyMember> members;
  FamilyId root;
  std::vector<std::optional<FamilyParent>> parents;
  std::vector<FamilyId> order; // Parent before child, independent of input order.
  std::optional<FamilyWriteFacts> writes;
  // Owned external class-root cell evidence, separate from intra-family edges.
  // The actual enclosing syntax is borrowed anew at each embedding.
  std::optional<CaptureCells> root_capture;
  // Full syntax namespace including prepared class-member families.
  std::size_t owner_count = 0;
  std::size_t OwnerCount() const { return owner_count ? owner_count : members.size(); }
  // Terminal draft printing only, after capture, write and destination checks.
  // Prepared families still need sources. Keep original print correspondences.
  void ReleaseWorkingFlows();
};
enum class FamilyError : std::uint8_t {
  kRoot, kOwner, kMissingChild, kMultipleParents, kCycle, kCapture,
  kResourceLimit, kWorkLimit, kHomeObject, kSuperReceiver
};
// File-backed capture proof, translated to a checked tree symbol at its actual
// creation. The receiver is guaranteed for this capture, not for the parent
// storage before its successful initialization.
struct CapturedReceiverIdentity {
  FunctionOwnerId function;
  SymbolId symbol;
  FunctionOwnerId receiver;
  auto Key() const { return std::pair(function, symbol); }
};
// Takes ownership of unchanged common tree/flow and checked capture products.
// Caller admits their full storage (including moved vector capacity) alongside
// this call's additional layout/scratch allowance. No per-edge graph replay.
// A conditional construction product, NOT immutable publication evidence:
// callable/name/strictness, root enclosure and transitive effects remain gates.
// A marked partial child can retain a checked capture-free creation without
// complete child flow. Its body remains incomplete; captured gaps are rejected.
[[nodiscard]] std::variant<ConstructedFamily, FamilyError> BuildFunctionFamily(
    std::vector<FamilyMember> members, FunctionOwnerId root,
    std::span<const CapturedReceiverIdentity> receivers = {});
}  // namespace abcd::source
#endif
