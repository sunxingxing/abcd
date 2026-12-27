// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/effects.h"

namespace abcd::ir {
// A fault at ordinal i leaves precisely the preceding i requests completed
// under a synchronous, fail-before-commit primitive. This is a contract on
// memory events only. The lowering separately proves register publication.
struct OrderedFaults {
  MemorySequence requests;
  bool store;

  constexpr std::optional<unsigned> CommittedBytes(unsigned ordinal) const {
    const auto step = requests.At(ordinal);
    if (!step) return {};
    return store ? step->offset : 0u;
  }
};

template<class Phase>
constexpr std::optional<OrderedFaults> ProjectOrderedFaults(const EffectView<Phase>& effects) {
  if (effects.abrupt != Completion::kMayFault) return {};
  const auto plain = [](const EffectPhase& phase) {
    const auto& m = phase.memory;
    return !phase.calls && !phase.other && !phase.barrier && !phase.prefetch &&
           !phase.reads_execution_state && m.Reads() != m.Writes() && m.sequence.Bytes() &&
           m.order == Ordering::kPlain && !m.conditional && !m.atomic_update && !m.exclusive &&
           !m.atomic_transfer && !m.authenticated_address && !m.guarded_stack &&
           !m.highest_address_first && !m.unprivileged_request && m.tags == AllocationTags::kNone &&
           m.write_check == WriteCheck::kNone && m.bulk.action == BulkTransfer::Action::kNone;
  };
  const auto normal = effects.Normal();
  const auto interrupted = effects.BeforeAbrupt();
  if (!plain(normal) || !plain(interrupted)) return {};
  const auto& a = normal.memory;
  const auto& b = interrupted.memory;
  if (a.reads != b.reads || a.writes != b.writes || a.sequence.count != b.sequence.count ||
      a.sequence.step_bytes != b.sequence.step_bytes) return {};
  return OrderedFaults{a.sequence, a.Writes()};
}
}  // namespace abcd::ir
