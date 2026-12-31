// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NATIVE_ARGUMENTS_H_
#define ABCD_SOURCE_NATIVE_ARGUMENTS_H_
#include "tree_checks.h"

namespace abcd::source {
struct CellPlan;
enum class NativeArgumentsError : std::uint8_t {
  kOwner, kMultiplicity, kEntry, kParameter, kShadowed, kCorrespondence
};
struct NativeArgumentsProof {
  analysis::OpId snapshot;
  analysis::IrRevision revision;
  analysis::ArgumentFrameFact frame;
  bool operator==(const NativeArgumentsProof&) const = default;
};
// Entry means the unique snapshot is reached by the invocation's single normal
// prefix. V10 also admits reads that cannot access the implicit object.
// Verified cells allocated within that
// prefix can be accessed without observing the implicit arguments object.
// The borrowed cell plan must already be verified against this graph.
std::variant<NativeArgumentsProof,NativeArgumentsError> ProveNativeArguments(
    const analysis::ValueProgram&, CallableKind, const CellPlan* = nullptr,
    SourceContract = SourceContract::kLanguageSourceV1);
void VerifyNativeArgumentsNames(const FunctionTree&);
}  // namespace abcd::source
#endif
