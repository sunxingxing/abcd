// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COROUTINE_LAYOUT_H_
#define ABCD_SOURCE_COROUTINE_LAYOUT_H_

#include <optional>
#include <span>
#include <vector>

#include "abcd/abc/method_body.h"

namespace abcd::analysis { struct SemanticInstruction; }

namespace abcd::source {
struct AsyncStateCopies;
// Pinned DEFINEFUNC reads the current home, module and environment and
// allocates a function without executing it. The caller checks target
// attributes, resource policy and what can observe the created function.
bool IsCoroutineFunctionAllocation(const analysis::SemanticInstruction&);
struct CoroutineLayout {
  abc::MethodBody body;
  std::vector<abc::CodeOffset> original;
  abc::CodeOffset Original(abc::CodeOffset pc) const;
  void RebaseOrigins(const CoroutineLayout& input);
};

// Apply checked state substitutions together with the existing branch and
// handler rebasing. Caller must still verify the full completion protocol.
std::optional<CoroutineLayout> RewriteStateCopies(const abc::MethodBody&,
    abc::ProfileId, const AsyncStateCopies&);
// Retry a disrupted synchronous protocol only with copies proved redundant
// on the original control flow. The caller rechecks the entire handshake.
std::optional<CoroutineLayout> NormalizeGeneratorCopies(const abc::MethodBody&,
    abc::ProfileId, std::uint32_t registers);
// Apply the shared rejection-path and continuation-edge proof. The caller
// still verifies the resulting full await protocol and publication boundary.
std::optional<CoroutineLayout> NormalizeAwaitBranches(const abc::MethodBody&,
    abc::ProfileId, std::uint32_t registers);
// Candidate frame moves for the common await reader. Selection never proves
// erasure; the original topology must prove their input and destination equal.
std::vector<std::uint8_t> SelectAwaitCopies(const abc::MethodBody&, std::uint32_t registers, std::span<const std::uint8_t> removed = {});
}  // namespace abcd::source
#endif  // ABCD_SOURCE_COROUTINE_LAYOUT_H_
