// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_REST_PLAN_H_
#define ABCD_SOURCE_OBJECT_REST_PLAN_H_
#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
// A native pattern consumes existing Get commits, followed by the rest copy.
// It is not permission to repeat property reads or turn an arbitrary copy into
// destructuring. Keys retain original value identities and ordered Get sites.
struct ObjectRestField {
  std::optional<analysis::OpId> read;
  analysis::ValueOperand key;
  // The Ark frontend can supply two operands for one computed key. The
  // exclusion is raw, while the Get performs its own property-key coercion.
  std::optional<analysis::ValueOperand> extraction_key = {};
};
struct ObjectRestEntry {
  analysis::OpId copy;
  analysis::ValueId source;
  std::vector<ObjectRestField> fields;
  bool at_first_read = false;
  // A conditional field severs the single effect predecessor. The checked
  // source expression can discharge this obligation before publication.
  [[nodiscard]] bool NeedsFieldSelection() const {
    return !fields.empty() && !fields.front().read;
  }
};
enum class ObjectRestPlacement : std::uint8_t { kOrdinary, kSnapshot, kTarget };
struct ObjectRestPlan {
  std::vector<ObjectRestEntry> entries;
  // Exact pattern targets and saved operands. Targets can require a binding
  // even when the bytecode has no later use. Snapshots stay at their original
  // evaluation sites until the pattern's independent tree check.
  std::vector<ObjectRestPlacement> placements;
  // Borrowed semantic facts become these two-bit non-nullish proofs for
  // deferred fields. No separate topology or dominance computation.
  std::vector<std::uint8_t> nonnull;
  std::size_t allocated_bytes = 0;
};
[[nodiscard]] inline bool IsObjectRestTarget(const EvaluationPlan& plan, analysis::OpId operation) {
  return plan.object_rest && operation.value < plan.object_rest->placements.size() &&
      plan.object_rest->placements[operation.value] == ObjectRestPlacement::kTarget;
}
[[nodiscard]] inline bool IsObjectRestRetained(const EvaluationPlan& plan, analysis::OpId operation) {
  return plan.object_rest && operation.value < plan.object_rest->placements.size() &&
      plan.object_rest->placements[operation.value] != ObjectRestPlacement::kOrdinary;
}
[[nodiscard]] ObjectRestPlan BuildObjectRests(const analysis::ValueProgram&,const EvaluationPlan&);
[[nodiscard]] bool MatchesObjectRestRead(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::OpId, analysis::ValueOperand source, analysis::ValueOperand key);
[[nodiscard]] bool VerifyObjectRests(const analysis::ValueProgram&,const EvaluationPlan&,const ObjectRestPlan&);
void PinObjectRests(const EvaluationPlan&,std::span<std::uint8_t>);
}
#endif
