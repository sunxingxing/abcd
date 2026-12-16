// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_CLOSE_H_
#define ABCD_SOURCE_ARRAY_PATTERN_CLOSE_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "abcd/analysis/exception_dispatch.h"
#include "array_pattern_replay.h"
#include "generator_delegate.h"

namespace abcd::source {

struct ArrayWriteFailureView {
  std::span<const abc::RegisterId> done_slots;
  std::span<const ArrayPatternAlias> aliases;
  std::span<const abc::RegisterId> iterator_slots = {};
};

struct ArrayCloseInput {
  std::size_t acquisition, begin, abrupt;
  abc::RegisterId iterator, done, closed;
  // Sorted register identities proven true on every suppressed-step throw.
  std::span<const abc::RegisterId> exhausted_on_throw;
  ArrayPatternAliases normal_aliases, abrupt_incoming;
  // Additional facts present only on the shared step-error entry.
  std::span<const ArrayPatternAlias> abrupt_aliases;
  std::optional<ArrayWriteFailureView> active_write_failure = {};
  std::optional<ArrayWriteFailureView> exhausted_write_failure = {};
  // Equal at every throwing binding, including copies inherited from a
  // previous element that the last Step did not touch.
  std::function<bool(abc::RegisterId, abc::RegisterId)> same_at_binding = {};
  std::function<bool(std::size_t, abc::RegisterId, abc::RegisterId)> same_at_entry = {};
  std::span<const abc::RegisterId> normal_done = {};
};

struct ArrayCloseExitDifference {
  std::size_t instruction;
  abc::RegisterId slot;
};

struct ArrayCloseRestore {
  abc::RegisterId slot;
  abc::RegisterId before, after;
  bool normal;
  auto operator<=>(const ArrayCloseRestore&) const = default;
};

// Inert assignments on the exhausted path whose final local values agree
// on every normal close exit. The caller still checks exit liveness.
struct ArrayCloseNumbers {
  std::vector<std::size_t> instructions;
  std::vector<abc::RegisterId> outputs;
};

// The normal jump can resume the checked continuation after the last
// required cleanup site. Only the incoming-edge index can locate a bypass.
struct ArrayCloseBypass {
  std::size_t jump, required_end;
};

struct ArrayCloseProof {
  std::size_t end;
  // When every normal outcome skips unrelated code, keep one original jump
  // to their shared continuation. The physical fold ends before that gap.
  std::optional<std::size_t> continuation_jump;
  // Internal close catches. The caller separately owns the context catch.
  std::vector<std::size_t> regions;
  // Changed versions at a normal exit. Local restores of an independently
  // proven incoming alias leave no additional live write.
  std::vector<abc::RegisterId> normal_writes;
  // Changes on routes that propagate an exception to the enclosing handler.
  std::vector<abc::RegisterId> abrupt_writes;
  // Normal routes bypassing the retained entry compare at their true exit.
  std::vector<ArrayCloseExitDifference> exit_differences;
  // Both versions come from unchanged slots at the pattern entry. Their
  // equality is checked against the original predecessors before folding.
  std::vector<ArrayCloseRestore> restores;
  ArrayCloseNumbers numbers;
  // A loop may use different edge copies for equivalent close outcomes.
  std::optional<std::size_t> retained_target;
  std::optional<ArrayCloseBypass> bypass;
};

// Replay IteratorClose outcomes and the enclosing array-pattern handler.
// The caller still owns the fold's incoming edges and register exit liveness.
[[nodiscard]] std::optional<ArrayCloseProof> ProveArrayPatternClose(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayCloseInput);

[[nodiscard]] std::optional<ArrayCloseProof> ProveArrayPatternRestClose(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayCloseInput);

}  // namespace abcd::source
#endif
