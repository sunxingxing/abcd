#ifndef ABCD_SOURCE_ARRAY_PATTERN_CLOSE_H_
#define ABCD_SOURCE_ARRAY_PATTERN_CLOSE_H_

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "abcd/analysis/exception_dispatch.h"
#include "generator_delegate.h"

namespace abcd::source {

// Equal versions at both close entries, independently established by the
// caller. Origin is a canonical external register, not a protocol slot.
struct ArrayCloseAlias {
  abc::RegisterId slot, origin;
};

struct ArrayCloseInput {
  std::size_t begin, abrupt;
  abc::RegisterId iterator, done, closed;
  // Sorted register identities proven true on every suppressed-step throw.
  std::span<const abc::RegisterId> exhausted_on_throw;
  std::span<const ArrayCloseAlias> incoming_aliases;
};

struct ArrayCloseProof {
  std::size_t end;
  // Internal close catches. The caller separately owns the context catch.
  std::vector<std::size_t> regions;
  // Only changed versions at a normal or exceptional exit. Local restores of
  // an independently proven incoming alias leave no additional live write.
  std::vector<abc::RegisterId> removed_writes;
  // A throw may replace a version still needed by the normal continuation.
  std::vector<abc::RegisterId> normal_writes;
};

// Replay IteratorClose outcomes and the enclosing array-pattern handler.
// The caller still owns the fold's incoming edges and register exit liveness.
[[nodiscard]] std::optional<ArrayCloseProof> ProveArrayPatternClose(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionDispatch&, ArrayCloseInput, std::size_t bytes);

}  // namespace abcd::source
#endif
