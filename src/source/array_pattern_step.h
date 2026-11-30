#ifndef ABCD_SOURCE_ARRAY_PATTERN_STEP_H_
#define ABCD_SOURCE_ARRAY_PATTERN_STEP_H_

#include <span>
#include <vector>

#include "abcd/analysis/exception_dispatch.h"
#include "array_pattern_replay.h"
#include "generator_delegate.h"

namespace abcd::source {

struct ArrayStepInput {
  std::size_t begin, end;
  analysis::DispatchTarget step_handler, context_handler;
  abc::RegisterId iterator, next, done, closed;
  bool needs_next;
  ArrayPatternAliases aliases;
};

struct ArrayStepProof {
  // One existing StoreAccumulator site, when the step itself binds the value.
  std::optional<std::size_t> binding;
  bool accumulator_value = false;
  std::vector<abc::RegisterId> removed_writes;
  std::vector<abc::RegisterId> normal_writes;
  // The enclosing handler must read one of these values before any close.
  std::vector<abc::RegisterId> exhausted_on_throw;
  // Equal external versions at every original throw into the context catch.
  std::vector<ArrayPatternAlias> abrupt_aliases;
};

// Check the pinned IteratorStep outcome relation on original bytecode edges.
// The enclosing activation separately owns the exit-liveness and close proof.
[[nodiscard]] std::optional<ArrayStepProof> ProveArrayPatternStep(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayStepInput, std::size_t bytes);

}  // namespace abcd::source
#endif
