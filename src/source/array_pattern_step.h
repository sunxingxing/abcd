// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_STEP_H_
#define ABCD_SOURCE_ARRAY_PATTERN_STEP_H_

#include <functional>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/semantic_ir.h"
#include "array_pattern_replay.h"
#include "generator_delegate.h"

namespace abcd::source {

struct ArrayStepInput {
  std::size_t begin, end;
  analysis::DispatchTarget step_handler, context_handler;
  abc::RegisterId iterator, next, done, closed;
  bool needs_next;
  ArrayPatternAliases aliases;
  // Exact undefined initialized by the pattern prelude before the first step.
  std::optional<abc::RegisterId> initialized_undefined = {};
  // A retained strict member Set follows this boundary. Its receiver and
  // register key must still have their incoming values on every outcome.
  std::span<const abc::RegisterId> member_inputs = {};
  // Copies omitted from the retained target preparation carry the current
  // completion flag at the original protected step entry.
  std::span<const abc::RegisterId> prepared_done = {};
  // Bindings without member inputs can still throw, including module stores.
  bool throwing_binding = false;
  // A copy across a join can still restore its incoming version.
  std::function<bool(abc::RegisterId, abc::RegisterId)> same_entry = {};
  // Primitive definitions established on every normal route of an earlier
  // step and still available at this entry.
  std::function<std::optional<analysis::PatternDefault>(abc::RegisterId)> saved_literal = {};
  bool initially_active = false;
  bool retain_default = false;
};

struct ArrayStepResultCopy {
  std::size_t instruction;
  abc::RegisterId target;
  // An absent register denotes an original accumulator store of the step result.
  std::optional<abc::RegisterId> source;
  // Only a dependency of a later copy. The original final value of this
  // register may differ, so it cannot discharge exit liveness itself.
  bool temporary = false;
};
struct ArrayDefaultFlow {
  std::vector<std::size_t> sites, throwing;
  std::vector<abc::RegisterId> inputs, outputs;
};
struct ArrayStepProof {
  std::optional<ArrayDefaultFlow> selection;
  std::vector<abc::RegisterId> normal_done;
  // One existing StoreAccumulator site, when the step itself binds the value.
  std::optional<std::size_t> binding;
  bool accumulator_value = false;
  std::optional<analysis::PatternDefault> fallback;
  // Each retained transport receives the exact step value from the accumulator,
  // the direct binding or an earlier transport in physical instruction order.
  std::vector<ArrayStepResultCopy> result_copies;
  struct SavedLiteral {
    abc::RegisterId slot;
    analysis::PatternDefault value;
  };
  std::vector<SavedLiteral> saved_literals;
  std::vector<abc::RegisterId> removed_writes;
  std::vector<abc::RegisterId> normal_writes;
  // The enclosing handler must read one of these values before any close.
  std::vector<abc::RegisterId> exhausted_on_throw;
  // Equal external versions at every original throw into the context catch.
  std::vector<ArrayPatternAlias> abrupt_aliases;
  std::optional<ArrayWriteFailure> active_write_failure;
  std::optional<ArrayWriteFailure> exhausted_write_failure;
};

// Check the pinned IteratorStep outcome relation on original bytecode edges.
// The enclosing activation separately owns the exit-liveness and close proof.
[[nodiscard]] std::optional<ArrayStepProof> ProveArrayPatternStep(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayStepInput);

struct ArrayRestStepInput {
  ArrayStepInput step;
  abc::RegisterId array;
  std::span<const abc::RegisterId> unit_values;
  std::function<bool(abc::RegisterId)> is_unit;
  std::function<bool(abc::RegisterId)> is_zero;
};
struct ArrayRestBinding {
  std::size_t instruction;
  // A lexical store keeps its original environment address in the body.
  // Register stores also publish their retained slot for exit liveness.
  std::optional<abc::RegisterId> register_slot;
  bool operator==(const ArrayRestBinding&) const = default;
};
// The collector's strict Set throws into the step handler. Its post-handler
// facts join the other step errors before the enclosing close is checked.
struct ArrayRestStoreStepThrow { std::size_t instruction; };
struct ArrayRestStepProof {
  ArrayStepProof step;
  std::variant<ArrayWriteFailure, ArrayRestStoreStepThrow> store_failure;
  std::optional<ArrayRestBinding> result_binding;
};
[[nodiscard]] std::optional<ArrayRestStepProof> ProveArrayPatternRestStep(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayRestStepInput);

}  // namespace abcd::source
#endif
