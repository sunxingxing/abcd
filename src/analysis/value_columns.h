// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_COLUMNS_H_
#define ABCD_ANALYSIS_VALUE_COLUMNS_H_

#include <bit>
#include "abcd/analysis/value_ir.h"
#include "../worker_context.h"

namespace abcd::analysis::detail {
// Import and rewrite can coexist. Each borrower takes exclusive ownership
// of an empty allocation. A published graph never points back to a worker.
class ValueColumns {
 public:
  template<class T>
  class Spare {
   public:
    void Reserve(std::vector<T>& out, std::size_t count) {
      if (!count) return;
      auto& [recent, other] = slots_[Bin(count)];
      auto* slot = &recent;
      if (other.capacity() >= count &&
          (recent.capacity() < count || other.capacity() < recent.capacity()))
        slot = &other;
      if (slot->capacity() >= count && slot->capacity() / 4 < count) out.swap(*slot);
      else out.reserve(count);
    }

    void Retire(std::vector<T>& retired) noexcept {
      if (!retired.capacity()) return;
      retired.clear();
      auto& [recent, other] = slots_[Bin(retired.capacity())];
      if (recent.capacity()) recent.swap(other);
      recent.swap(retired);
    }

   private:
    // Two successive powers of two share a slot pair. A larger size
    // can map to the same pair, so check the fit before borrowing. A
    // tiny suspended graph must not pin a much larger prior allocation.
    static std::size_t Bin(std::size_t n) noexcept {
      return (std::bit_width(n - 1) / 2) % 4;
    }
    struct Pair { std::vector<T> recent, other; };
    Pair slots_[4];
  };

  Spare<WorkBlock> blocks;
  Spare<WorkEdge> edges;
  Spare<ValueOp> ops;
  Spare<ValueDefinition> values;
  Spare<OperandUse> uses;
  Spare<ValueOrigin> origins;
  Spare<ValueExceptionalExit> exits;
  Spare<std::optional<OpId>> sites;
  Spare<ValueId> inputs;

  void RetireEdits(ValueProgram& retired) noexcept {
    blocks.Retire(retired.blocks);
    edges.Retire(retired.edges);
    ops.Retire(retired.ops);
    values.Retire(retired.values);
    uses.Retire(retired.uses);
    origins.Retire(retired.origins);
  }

  void Retire(ValueProgram& retired) noexcept {
    RetireEdits(retired);
    exits.Retire(retired.exceptional_exits);
    sites.Retire(retired.input.sites);
    inputs.Retire(retired.input.values);
  }
};
}  // namespace abcd::analysis::detail

namespace abcd {
inline analysis::detail::ValueColumns& WorkerContext::ValueRows() noexcept {
  static thread_local analysis::detail::ValueColumns rows;
  return rows;
}
}  // namespace abcd
#endif
