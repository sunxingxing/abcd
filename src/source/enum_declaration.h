// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ENUM_DECLARATION_H_
#define ABCD_SOURCE_ENUM_DECLARATION_H_

#include "binding_initializer.h"
#include "function_family.h"

namespace abcd::source {
// A TypeScript interpretation of observed module writes. It is never a
// license to replace the executable object, its identity or its setters.
struct EnumDeclaration {
  struct Computed { ExprId expression; std::string spelling; };
  using Value = std::variant<double, std::u16string_view, Computed>;
  struct Entry {
    std::u16string_view name;
    Value value;
    StmtId forward;
    std::optional<StmtId> adjacent_reverse;
  };
  std::u16string_view name;
  std::vector<Entry> entries;
  bool computed = false;
};
struct EnumCandidate {
  FamilyId function;
  StmtId declaration;
};
std::vector<EnumCandidate> ModuleEnumCandidates(const ConstructedFamily&);
std::optional<EnumDeclaration> InferEnumDeclaration(const FunctionTree&, const BindingInitializers&);
}  // namespace abcd::source
#endif
