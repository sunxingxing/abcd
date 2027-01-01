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

// The default contract covers ordinary transfers only. A synchronized
// primitive additionally couples ordering, reservation and store outcome
// at each dynamic occurrence. Never infer that an exclusive store succeeds.
struct TransferProtocol {
  Ordering order = Ordering::kPlain;
  bool exclusive = false;
  // Opt in only for an indivisible read-modify-write.
  // The frontend still proves the action, operands and publication order.
  bool atomic_update = false;
  // Two load steps publish together. A conditional pair store issues
  // one full-width request and produces one success status.
  bool exclusive_pair = false;
  // A failed comparison still reads and returns the old value. Only
  // equality permits the write. No reservation or status register.
  bool conditional_update = false;

  constexpr bool Matches(const MemoryEffect& m) const {
    if (m.atomic_update != atomic_update || m.order != order || m.exclusive != exclusive)
      return false;
    if ((exclusive_pair && (!exclusive || atomic_update)) || (conditional_update && !atomic_update)) return false;
    if (atomic_update)
      return !exclusive && m.conditional == conditional_update && m.Reads() && m.reads == m.writes &&
             m.sequence.count == 1 && (order == Ordering::kPlain || order == Ordering::kAcquire ||
             order == Ordering::kRelease || order == Ordering::kAcquireRelease);
    if (m.Reads() == m.Writes() ||
        m.conditional != (exclusive && m.Writes())) return false;
    if (!exclusive && order == Ordering::kPlain) return true;
    if (m.sequence.count != (exclusive_pair && m.Reads() ? 2u : 1u)) return false;
    return order == Ordering::kPlain ||
           order == (m.Reads() ? Ordering::kAcquire : Ordering::kRelease);
  }
};

template<class Phase>
constexpr std::optional<OrderedFaults> ProjectOrderedFaults(const EffectView<Phase>& effects,
                                                           TransferProtocol protocol = {}) {
  if (effects.abrupt != Completion::kMayFault) return {};
  const auto supported = [protocol](const EffectPhase& phase) {
    const auto& m = phase.memory;
    return !phase.calls && !phase.other && !phase.barrier && !phase.prefetch &&
           !phase.reads_execution_state && m.sequence.Bytes() && protocol.Matches(m) &&
           !m.atomic_transfer && !m.authenticated_address && !m.guarded_stack &&
           !m.highest_address_first && !m.unprivileged_request && m.tags == AllocationTags::kNone &&
           m.write_check == WriteCheck::kNone && m.bulk.action == BulkTransfer::Action::kNone;
  };
  const auto normal = effects.Normal();
  const auto interrupted = effects.BeforeAbrupt();
  if (!supported(normal) || !supported(interrupted)) return {};
  const auto& a = normal.memory;
  const auto& b = interrupted.memory;
  if (a.reads != b.reads || a.writes != b.writes || a.sequence.count != b.sequence.count ||
      a.sequence.step_bytes != b.sequence.step_bytes) return {};
  return OrderedFaults{a.sequence, a.Writes()};
}
// The active mask and lane count are supplied on each execution. Never
// flatten a sparse store prefix into a fixed count of committed bytes.
template<class Phase>
constexpr bool MatchesPredicatedTransfer(const EffectView<Phase>& effects, bool load, unsigned bytes) {
  if (!bytes || effects.abrupt != Completion::kMayFault) return false;
  const auto matches = [&](const EffectPhase& phase) {
    const auto& m = phase.memory;
    return phase.reads_execution_state && !phase.calls && !phase.other && !phase.barrier && !phase.prefetch &&
           m.Reads() == load && m.Writes() != load && m.conditional && m.sequence.predicated &&
           m.sequence.count_is_runtime && !m.sequence.count && m.sequence.step_bytes == bytes &&
           m.order == Ordering::kPlain && !m.atomic_update && !m.exclusive && !m.atomic_transfer &&
           !m.unprivileged_request && !m.highest_address_first && !m.authenticated_address && !m.guarded_stack &&
           m.tags == AllocationTags::kNone && m.write_check == WriteCheck::kNone && m.bulk.action == BulkTransfer::Action::kNone;
  };
  const auto normal = effects.Normal();
  const auto interrupted = effects.BeforeAbrupt();
  return matches(normal) && matches(interrupted) && normal.memory.reads == interrupted.memory.reads &&
         normal.memory.writes == interrupted.memory.writes;
}
}  // namespace abcd::ir
