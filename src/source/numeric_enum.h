// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NUMERIC_ENUM_H_
#define ABCD_SOURCE_NUMERIC_ENUM_H_

#include "binding_initializer.h"
#include "function_family.h"

namespace abcd::source {
// A TypeScript interpretation of observed module writes. It is never a
// license to replace the executable object, its identity or its setters.
struct NumericEnum {
  struct Entry {
    std::u16string_view name;
    double number;
    StmtId forward;
    std::optional<StmtId> adjacent_reverse;
  };
  std::u16string_view name;
  std::vector<Entry> entries;
};
struct EnumCandidate {
  FamilyId function;
  StmtId declaration;
};
std::vector<EnumCandidate> ModuleEnumCandidates(const ConstructedFamily&);
std::optional<NumericEnum> InferNumericEnum(const FunctionTree&, const BindingInitializers&);
}  // namespace abcd::source
#endif
