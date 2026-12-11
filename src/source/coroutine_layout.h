// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COROUTINE_LAYOUT_H_
#define ABCD_SOURCE_COROUTINE_LAYOUT_H_

#include <optional>
#include <span>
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
// Candidate frame moves for the common await reader. Selection never proves
// erasure; the original topology must prove their input and destination equal.
std::vector<std::uint8_t> SelectAwaitCopies(const abc::MethodBody&, std::uint32_t registers,
    std::size_t bytes, std::span<const std::uint8_t> removed = {});
}  // namespace abcd::source
#endif  // ABCD_SOURCE_COROUTINE_LAYOUT_H_
