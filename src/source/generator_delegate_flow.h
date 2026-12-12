// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_
#define ABCD_SOURCE_GENERATOR_DELEGATE_FLOW_H_

#include "abcd/analysis/exception_ssa.h"
#include "generator_delegate.h"

namespace abcd::source {
// Method-local cache keyed by original SSA value ID, shared by candidate
// delegates. Raw input may have no single integer mode.
enum class DelegateModeFact : std::uint8_t { kUnseen, kUnproved, kReturn, kThrow, kNext };

using DelegateProofResult = std::variant<GeneratorDelegate, FunctionEmitError, abc::MetadataError>;

// Checks the delegation protocol over the original semantic
// operations and transfers. Register allocation and placement of copy-only
// edge programs are independent of the protocol.
[[nodiscard]] DelegateProofResult ProveGeneratorDelegateFlow(
    const abc::MethodBody&, std::size_t begin, std::size_t limit,
    abc::RegisterId state, const abc::FrameLayout&, const GeneratorNames&,
    const analysis::ExceptionFlow&, const analysis::ExceptionDispatch&,
    const analysis::ExceptionSsa&, std::span<DelegateModeFact>, std::size_t bytes,
    analysis::YieldExecution execution = analysis::YieldExecution::kSynchronous);
}  // namespace abcd::source
#endif
