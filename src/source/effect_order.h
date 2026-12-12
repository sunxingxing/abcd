// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EFFECT_ORDER_H_
#define ABCD_SOURCE_EFFECT_ORDER_H_
#include "../analysis/value_flow.h"
#include <array>
#include <memory>
namespace abcd::source {
struct EntryEffect { bool operator==(const EntryEffect&) const = default; };
struct EffectJoin {
  analysis::WorkBlockId representative;
  bool operator==(const EffectJoin&) const = default;
};
using EffectPredecessor = std::variant<EntryEffect, EffectJoin, analysis::OpId>;
enum class ExecutionAnchor : std::uint8_t { kNone, kRequired };
struct EffectOrderFacts {
  analysis::DominatorTree owned_dominators;
  std::shared_ptr<const analysis::DominatorTree> shared_dominators;
  [[nodiscard]] const analysis::DominatorTree& Dominators() const {
    return shared_dominators ? *shared_dominators : owned_dominators;
  }
  // Exact first effect reached by all paths from method entry, including empty
  // entry blocks. This is a control fact, not the first physical operation.
  std::optional<analysis::OpId> first;
  std::vector<EffectPredecessor> before;
  // Exact next ordered effect reached by every path, before any divergence or
  // normal exit. Absence is no permission to advance an effect across control.
  std::vector<std::optional<analysis::OpId>> after;
  // All normal paths after this operation reach a real return without another
  // ordered effect or divergence. Return values remain the caller's obligation.
  // Distinct return occurrences can agree on completion without equating PCs.
  std::vector<std::uint8_t> normal_return;
  std::vector<std::uint32_t> position;
  // Phased writes become available only after their successful Commit. This
  // index keeps normal effect reachability separate from exceptional exits.
  std::vector<std::optional<analysis::WorkBlockId>> completions;
  [[nodiscard]] bool Before(const analysis::ValueProgram&, analysis::OpId,
      analysis::WorkBlockId, std::uint32_t) const;
};
// An uncached result owns its facts inline. A cached result and its readers
// share one immutable owner, even if the scope later caches a different key.
class EffectOrder {
 public:
  EffectOrder() = default;
  EffectOrder(EffectOrderFacts facts)
      : facts_(std::move(facts)) {}
  EffectOrder(std::shared_ptr<const EffectOrderFacts> facts)
      : facts_(std::move(facts)) {}
  [[nodiscard]] const EffectOrderFacts* operator->() const {
    if (const auto* shared = std::get_if<std::shared_ptr<const EffectOrderFacts>>(&facts_))
      return shared->get();
    return &std::get<EffectOrderFacts>(facts_);
  }
  [[nodiscard]] bool Before(const analysis::ValueProgram& graph, analysis::OpId operation,
      analysis::WorkBlockId block, std::uint32_t order) const {
    return (*this)->Before(graph, operation, block, order);
  }
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;

 private:
  std::variant<EffectOrderFacts, std::shared_ptr<const EffectOrderFacts>> facts_;
};

// Lives only while a family member lends an immutable graph. Keep the raw
// order and the most recent exact order for each kind of projection. This
// prevents sibling proofs from evicting the common order between retries.
class ScopedEffectOrder {
 public:
  explicit ScopedEffectOrder(const analysis::ValueProgram&);
  ~ScopedEffectOrder();
  ScopedEffectOrder(const ScopedEffectOrder&) = delete;
  ScopedEffectOrder& operator=(const ScopedEffectOrder&) = delete;

 private:
  friend std::variant<EffectOrder, analysis::ValueAvailabilityError> BuildEffectOrder(
      const analysis::ValueProgram&,
      std::span<const analysis::OpId>, std::span<const ExecutionAnchor>,
      std::span<const analysis::OpId>);
  [[nodiscard]] bool Matches(const analysis::ValueProgram&) const;
  enum class Projection : std::size_t { kRaw, kAnchors, kOwners, kCount };
  struct Entry {
    std::vector<analysis::OpId> owners;
    std::vector<ExecutionAnchor> anchors;
    std::shared_ptr<const EffectOrderFacts> order;
  };
  [[nodiscard]] Entry& Select(Projection);
  inline static thread_local ScopedEffectOrder* active_ = nullptr;
  const analysis::ValueProgram& graph_;
  const analysis::IrRevision revision_;
  const analysis::CfgRevision cfg_revision_;
  ScopedEffectOrder* previous_;
  std::array<Entry, static_cast<std::size_t>(Projection::kCount)> entries_;
};
// Structural execution order only: selected events, not a language-effect
// projection. Ignored calls/reads remain real and require a separate proof.
struct ExecutionAnchorOrder {
  std::vector<std::optional<analysis::OpId>> next;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] std::variant<ExecutionAnchorOrder, analysis::ValueAvailabilityError>
BuildExecutionAnchorOrder(const analysis::ValueProgram&,
    std::span<const ExecutionAnchor>);
[[nodiscard]] bool HasOrderedEffect(const analysis::ValueOp&);
// Normal and phased SSA. The original full-flow dominators prove successful
// availability; effect equations use ordinary edges, while catch dispatch and
// before-throw copies remain the caller's separate obligations.
// Equal effect histories pass through arbitrary pure CFG
// splits/joins. Different histories remain opaque joins, never equal counts.
// Iterative Kosaraju contracts pure dependency SCCs, including pure loops;
// effects cut dependencies. O((B+E) log B + U log U + O+V), O(B+E+O+U+V)
// storage, including shared availability/dominance. No per-object graph walks.
// execution_owners projects already checked operand subtrees into their source
// consumer event. The caller owns expression, execution-count, leaf availability
// and catch obligations; this projection alone never authorizes folding effects.
// Required anchors expose caller-selected execution points in the same must-reach
// equations, even if pure. They prove count/order, never invent language effects.
// receiver_guards are sorted sites discharged by the owning receiver proof.
// Their original anchors and full-flow dominance are retained.
[[nodiscard]] std::variant<EffectOrder, analysis::ValueAvailabilityError>
BuildEffectOrder(const analysis::ValueProgram&,
    std::span<const analysis::OpId> execution_owners = {},
    std::span<const ExecutionAnchor> anchors = {},
    std::span<const analysis::OpId> receiver_guards = {});
}
#endif
