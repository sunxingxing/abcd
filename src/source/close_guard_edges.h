// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_GUARD_EDGES_H_
#define ABCD_SOURCE_CLOSE_GUARD_EDGES_H_

#include <map>
#include <memory_resource>

#include "close_loop_body.h"

namespace abcd::source {
// This sparse proof borrows the original topology and its predecessor index.
// The caller has verified the Boolean value tested by the close guard and
// supplied its original true successor. No conclusion is global to a value.
template<class Step>
class CloseGuardEdges {
 public:
  CloseGuardEdges(Step step, std::pmr::memory_resource* memory)
      : less_{step}, edges_(less_, memory), copies_(less_, memory) {}

  [[nodiscard]] bool Record(const analysis::ExceptionFlow& flow,
      std::span<const std::uint32_t> predecessors, analysis::CompletionEdge edge,
      analysis::SsaValueId tested, std::optional<analysis::ExceptionNodeId> phi,
      const auto& write, const auto& pure_copy) {
    const auto [found, fresh] = edges_.try_emplace(edge, EdgeValue{tested, {edge, 0}});
    if (!fresh) return found->second.tested == tested && found->second.position.guard == edge;
    auto at = edge;
    auto position = found->second.position;
    for (;;) {
      less_.step();
      const auto next = flow.nodes[at.source.value].successors[at.successor].target;
      // Method entry, Catch, reentry, and alternate predecessors require
      // their own proof. Distinct guards cannot share a uniquely entered,
      // unbranched corridor. A static SSA ID alone cannot justify a fact
      // across execution of its definition in another loop activation.
      if (next.value == 0 || predecessors[next.value + 1] - predecessors[next.value] != 1 ||
          !IsCloseTransport(flow, next)) break;
      const auto written = write(next);
      if (phi == next || written == tested) break;
      const auto input = written ? pure_copy(*written) : std::nullopt;
      const bool copies_true = input && (*input == tested || CopyOn(*input, position));
      ++position.order;
      if (copies_true && !copies_.emplace(*written, position).second) return false;
      at = {next, 0};
      if (!edges_.emplace(at, EdgeValue{tested, position}).second) return false;
    }
    return true;
  }

  [[nodiscard]] bool ProvesTrue(analysis::SsaValueId value, analysis::CompletionEdge edge) const {
    const auto found = edges_.find(edge);
    if (found == edges_.end()) return false;
    const auto& proof = found->second;
    return proof.tested == value || CopyOn(value, proof.position);
  }

 private:
  struct Position {
    analysis::CompletionEdge guard;
    std::uint32_t order;
  };
  struct EdgeValue {
    analysis::SsaValueId tested;
    Position position;
  };
  struct Less {
    Step step;
    bool operator()(const auto& left, const auto& right) const {
      step();
      return left < right;
    }
  };
  bool CopyOn(analysis::SsaValueId value, Position position) const {
    const auto copy = copies_.find(value);
    return copy != copies_.end() && copy->second.guard == position.guard &&
        copy->second.order <= position.order;
  }
  Less less_;
  std::pmr::map<analysis::CompletionEdge, EdgeValue, Less> edges_;
  std::pmr::map<analysis::SsaValueId, Position, Less> copies_;
};
}  // namespace abcd::source
#endif  // ABCD_SOURCE_CLOSE_GUARD_EDGES_H_
