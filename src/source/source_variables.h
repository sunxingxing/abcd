// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SOURCE_VARIABLES_H_
#define ABCD_SOURCE_SOURCE_VARIABLES_H_
#include "array_pattern_surface.h"
#include "binding_initializer.h"
#include "brace_plan.h"
#include "generator_invocation_syntax.h"
#include "readable_statements.h"
#include "loop_syntax.h"
#include "nullish_syntax.h"
namespace abcd::source {
struct OriginalFlow;
enum class EqualityProjection : std::uint8_t;
// One preparation result for one unchanged checked tree. Borrowed tree identity
// scopes reuse to this preparation lifetime, never a cross-revision cache.
// Consumers receive const access; changes require a fresh preparation result.
struct SourceVariables {
  const FunctionTree* tree = nullptr;
  const OriginalFlow* original = nullptr;
  NullishSyntax nullish;
  LoopSyntax loops;
  BindingInitializers bindings;
  BracePlan braces;
  std::vector<std::optional<std::uint32_t>> object_rests;
  std::vector<std::optional<ExprId>> object_rest_elisions;
  ReadableStatements readable;
  ArrayPatternSurfaces array_patterns;
  std::vector<EqualityProjection> readable_equalities;
  std::uint32_t generator_prefix = 0;
  std::vector<GeneratorFormalProperty> generator_formal_properties;
  // Peak preparation admission and conservative returned storage are distinct.
  // Callers admit the peak before releasing destroyed preparation scratch.
  std::size_t allocated_bytes = 0, retained_bytes = 0;
  std::uint64_t work = 0;
};
// Dependency order: syntax projections precede binding recovery; class-self
// naming and emission then consume the same final binding projection. This
// coordinator supplies the retained original input to the same revision-owned
// facts. Absence preserves the conservative language-only adapter.
[[nodiscard]] std::variant<SourceVariables,TreeStructureError> PrepareSourceVariables(
    const FunctionTree&,const OriginalFlow* = nullptr);
}
#endif
