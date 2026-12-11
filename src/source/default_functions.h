// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DEFAULT_FUNCTIONS_H_
#define ABCD_SOURCE_DEFAULT_FUNCTIONS_H_

#include "default_signature.h"

namespace abcd::source {
class TreeCheckBudget;
// Exact occurrence/parameter association; capture scopes remain tree obligations.
std::vector<const SignatureFunctionBinding*> IndexSignatureFunctions(
    const DefaultBody&, std::span<const SignatureFunctionBinding>,
    std::size_t formal_count, TreeCheckBudget&);

struct DefaultFunctions {
  std::vector<FunctionBinding> body;
  std::vector<SignatureFunctionBinding> signature;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Partition actual family occurrences after capture rebinding. This preserves
// conditional child/capture obligations; it grants no signature scope or syntax.
// Bindings remain sorted by creation/property, with exact signature coverage.
[[nodiscard]] std::variant<DefaultFunctions, DefaultSignatureError>
PartitionDefaultFunctions(const DefaultBody&, std::span<const FunctionBinding>,
                          analysis::SemanticBudget = {});
[[nodiscard]] std::variant<std::uint64_t, DefaultSignatureError>
VerifyDefaultFunctions(const DefaultBody&, std::span<const FunctionBinding>,
                       const DefaultFunctions&, analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
