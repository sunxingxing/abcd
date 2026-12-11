// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_DERIVED_PROJECTION_H_
#define ABCD_SOURCE_PHASED_DERIVED_PROJECTION_H_

#include <algorithm>

#include "derived_projection.h"

namespace abcd::source {
class FilePhasedFunction;
struct CellPlan;
struct FunctionBinding;
struct ReceiverCapture {
  analysis::OpId creation;
  CellId cell;
  auto operator<=>(const ReceiverCapture&) const = default;
};
// The immutable file owner supplies the original phase CFG and register SSA.
// A successful Commit initializes the native receiver. Reads, returns and
// nonthrowing guard anchors also require the original and working operands to
// agree. A guarded explicit result borrows the member's live phased availability
// proof. An exceptional edge never borrows the call's successful receiver.
class PhasedDerivedProjection {
 public:
  [[nodiscard]] static std::variant<PhasedDerivedProjection, DerivedProjectionError> Prove(
      const FilePhasedFunction&, const FunctionContext&, analysis::SemanticBudget,
      const DerivedCaptureInput* = nullptr, const CellPlan* = nullptr,
      std::span<const FunctionBinding> children = {});

  bool Matches(const FilePhasedFunction&, const analysis::ValueProgram&) const;
  std::span<const analysis::OpId> Calls() const { return calls_; }
  std::span<const analysis::OpId> Guards() const { return guards_; }
  DerivedConstructorForm Form() const { return form_; }
  const DerivedNativeProtocol* Native() const { return native_ ? &*native_ : nullptr; }
  // These original property-base occurrences read this invocation's receiver.
  // The working operand and phase SSA value were checked at the same site.
  std::span<const analysis::UseId> PropertyReceivers() const { return property_receivers_; }
  // A capture observes this allocation's initialized receiver, at this
  // creation. Neither a CellId alone nor generic Language grants that fact.
  bool CapturesReceiver(ReceiverCapture capture) const {
    return std::ranges::binary_search(captures_, capture);
  }
  std::size_t AllocatedBytes() const {
    return sizeof(*this) + (calls_.capacity() + guards_.capacity()) * sizeof(analysis::OpId) +
        captures_.capacity() * sizeof(ReceiverCapture) +
        (native_ ? native_->AllocatedBytes() : 0) +
        property_receivers_.capacity() * sizeof(analysis::UseId);
  }
  std::uint64_t Work() const { return work_; }

 private:
  PhasedDerivedProjection(const FilePhasedFunction& owner, DerivedProjection projection,
                         std::vector<ReceiverCapture> captures,
                         std::vector<analysis::UseId> property_receivers)
      : owner_(&owner), revision_(projection.revision), cfg_(projection.cfg_revision),
        form_(projection.form),
        calls_(std::move(projection.calls)), guards_(std::move(projection.guards)),
        native_(std::move(projection.native)),
        captures_(std::move(captures)),
        property_receivers_(std::move(property_receivers)),
        work_(projection.work) {}
  const FilePhasedFunction* owner_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_;
  DerivedConstructorForm form_;
  std::vector<analysis::OpId> calls_, guards_;
  std::optional<DerivedNativeProtocol> native_;
  std::vector<ReceiverCapture> captures_;
  std::vector<analysis::UseId> property_receivers_;
  std::uint64_t work_;
};
}  // namespace abcd::source
#endif
