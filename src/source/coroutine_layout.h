#ifndef ABCD_SOURCE_COROUTINE_LAYOUT_H_
#define ABCD_SOURCE_COROUTINE_LAYOUT_H_

#include <optional>
#include <vector>

#include "abcd/abc/method_body.h"

namespace abcd::source {
struct AsyncStateCopies;
struct CoroutineLayout {
  abc::MethodBody body;
  std::vector<abc::CodeOffset> original;
  abc::CodeOffset Original(abc::CodeOffset pc) const;
};

// Apply checked state substitutions together with the existing branch and
// handler rebasing. Caller must still verify the full completion protocol.
std::optional<CoroutineLayout> RewriteStateCopies(const abc::MethodBody&,
    abc::ProfileId, const AsyncStateCopies&);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_COROUTINE_LAYOUT_H_
