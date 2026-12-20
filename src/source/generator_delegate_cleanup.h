// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_DELEGATE_CLEANUP_H_
#define ABCD_SOURCE_GENERATOR_DELEGATE_CLEANUP_H_

#include "abcd/analysis/catch_payload_domain.h"
#include "generator_delegate_flow.h"

namespace abcd::source {
struct DelegateFinalizer {
  std::size_t save, predicate, branch, cleanup, completion, reload;
  std::vector<std::size_t> pending_copies;
  std::vector<GeneratorDelegate> nested;
  std::vector<std::size_t> private_sites;
};

[[nodiscard]] bool MatchDelegateReturnEffects(const abc::MethodBody&, const abc::FrameLayout&,
    const GeneratorNames&, const analysis::ExceptionFlow&, const analysis::ExceptionSsa&, const DelegateOpenReturns&,
    const analysis::ExceptionDispatch&, std::span<DelegateModeFact>, DelegateOrigins&,
    std::optional<DelegateFinalizer>* = nullptr);

struct DelegateCleanup {
  abc::CodeOffset acquisition;
  // Covered original instructions in the delegate's projection interval.
  // A prefix proof grants no authority over a shared external handler.
  std::vector<std::uint8_t> covered;
  // Original exception edges that leave the interval on the closed RETURN
  // paths alone. Replacing those paths removes only these inputs to a
  // shared catch. The caller still proves the interval has no other entry.
  std::vector<analysis::CompletionEdge> replaced_exceptions;
};

// Prove both injected returns against one surrounding iterator acquisition.
// Source placement must independently bind the acquisition to an active loop.
[[nodiscard]] std::variant<DelegateCleanup, FunctionEmitError, abc::MetadataError> ProveDelegateCleanup(
    const abc::MethodBody&, const abc::FrameLayout&, const GeneratorNames&, const analysis::ExceptionFlow&,
    const analysis::ExceptionDispatch&, const analysis::ExceptionSsa&, std::span<DelegateModeFact>,
    const DelegateOpenReturns&, abc::CodeOffset rejection_handler, analysis::ExternalExceptionPolicy);
}  // namespace abcd::source
#endif
