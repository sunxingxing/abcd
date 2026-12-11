// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_TRANSPARENT_RETHROW_H_
#define ABCD_ANALYSIS_TRANSPARENT_RETHROW_H_

#include <span>

#include "abcd/abc/method_body.h"

namespace abcd::analysis {
enum class RethrowProofError { kIdentity, kResourceLimit };
// Catch initializes acc to the pending exception. Prove how many consecutive
// pure copies and the final THROW form an identity rethrow. The caller owns
// single entry, dispatch leaving the method, and removal of local writes.
[[nodiscard]] std::variant<std::size_t, RethrowProofError> ProveTransparentRethrow(
    std::span<const abc::BodyInstruction>, std::uint64_t registers,
    std::uint64_t locals, std::size_t bytes);

// Exception-transparent catch regions (semantic, not layout, normalization).
//
// A handler whose first instruction is THROW rethrows the caught exception
// unchanged: the pinned interpreter enters a handler with the exception in the
// accumulator. The rethrow re-enters dispatch at the handler PC. When EVERY
// try region of a method has only such handlers and NO region covers any
// handler PC, every exception leaves the method with the same value whether or
// not the regions exist, so erasing all of them preserves observable
// behaviour. A covered handler (self or mutual rethrow chain) keeps them all. Partially transparent methods are
// left unchanged, because erasing one region could redirect an exception to a
// later overlapping region.
//
// Provenance: es2panda PandaGen::AddCatchBlockForImplicitSuperCallChecks
// (ets_frontend compiler/core/pandagen.cpp:1286) wraps derived-constructor
// super-call checks in such regions; the rule itself is generic.
//
// After erasure, trailing handler instructions that no normal edge reaches
// (not a branch target, previous instruction does not fall through) are
// removed. Returns true if the body changed.
// O(instructions + (regions + handlers) log regions).
[[nodiscard]] bool HasOnlyTransparentRethrowRegions(const abc::MethodBody& body);
[[nodiscard]] bool EraseTransparentRethrowRegions(abc::MethodBody& body);
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_TRANSPARENT_RETHROW_H_
