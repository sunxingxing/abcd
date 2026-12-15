// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONSTRUCTOR_SPELLING_H_
#define ABCD_SOURCE_CONSTRUCTOR_SPELLING_H_
#include "class_names.h"

namespace abcd::source {
// Print-only projection. The verified tree and its original positions remain
// authoritative. A moved initializer keeps its own span in the signature.
struct ParameterProjection {
  std::vector<std::optional<NameId>> names;
  std::vector<std::optional<SymbolId>> parameters;
  std::vector<std::optional<ExprId>> defaults, retained;
  std::vector<bool> omitted;
};
ParameterProjection PlanParameterProjection(const FunctionTree&, const BindingInitializers&,
    const ClassNames&, const GlobalScope*);
}  // namespace abcd::source
#endif
