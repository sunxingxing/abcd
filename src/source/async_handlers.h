// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ASYNC_HANDLERS_H_
#define ABCD_SOURCE_ASYNC_HANDLERS_H_

#include <optional>
#include <span>

#include "abcd/abc/frame_layout.h"
#include "abcd/abc/method_body.h"
#include "abcd/source/async_failure.h"

namespace abcd::source {
// The completion region/handler must be last in file order. Earlier regions
// and every referenced handler stay inside its protected body. This is not a
// license to erase user catches or to reorder overlapping dispatch regions.
// A shorter protected range needs a verified, nonthrowing suffix.
enum class CompletionCatchCoverage : std::uint8_t { kFull, kNonthrowingSuffix };
bool HasAsyncCompletionCatch(const abc::MethodBody& body,
                             abc::CodeOffset begin,
                             abc::CodeOffset handler,
                             abc::ProfileId profile,
                             const abc::FrameLayout& frame,
                             CompletionCatchCoverage coverage);

// Requires HasAsyncCompletionCatch and matching sorted original-PC provenance.
// Retains only user regions/handlers, mapping exact retained boundaries or a
// removed RESOLVE immediately preceding its retained RETURN. The removed outer
// handler entry maps to the new code end, never to a user instruction.
// Empty protected ranges retain their encoded order and handler indices.
// removed_copies (sorted original PCs) are protocol-only promise copies; a
// boundary at one moves to the following original instruction.
std::optional<FunctionEmitError> RebaseAsyncHandlers(
    std::span<const abc::BodyInstruction> instructions, std::span<const abc::TryRegion> tries,
    std::span<const abc::CatchHandler> handlers, std::span<const abc::CodeOffset> origins,
    abc::MethodBody& source, AsyncCompletionEvidence* evidence = nullptr,
    std::span<const abc::CodeOffset> removed_copies = {});

inline std::optional<FunctionEmitError> RebaseAsyncHandlers(
    const abc::MethodBody& original, std::span<const abc::CodeOffset> origins,
    abc::MethodBody& source, AsyncCompletionEvidence* evidence = nullptr,
    std::span<const abc::CodeOffset> removed_copies = {}) {
  return RebaseAsyncHandlers(original.instructions, original.tries, original.handlers,
      origins, source, evidence, removed_copies);
}
}  // namespace abcd::source
#endif
