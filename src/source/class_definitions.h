// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_DEFINITIONS_H_
#define ABCD_SOURCE_CLASS_DEFINITIONS_H_
#include "abcd/analysis/value_ir.h"
#include "abcd/abc/class_buffer.h"
#include "member_definitions.h"
#include <span>
namespace abcd::source {
class ClassSelfOrder;
struct ClassInitializerCalls;
// Preserve the class projection interface while sharing occurrence discovery
// with ordinary object constructions. FindClassDefinitions selects class owners.
using ClassAccessorDefinition = AccessorDefinition;
using ClassMethodDefinition = MethodDefinition;
using ClassDefinitionMethod = DefinitionMethod;
using ClassDefinitionSite = MemberDefinitionSite;
using ClassDefinitionSites = MemberDefinitionSites;
// Fresh simplified normal IR. Discover exact class/home/function occurrences
// without consulting method names. A shared EffectOrder supplies execution
// positions; sites remain sorted by definition ID only for indexed lookup.
// O((B+E) log B + U log U + ops + values). This does not move effects:
// prototype names, descriptor semantics, class escape corridors, and actual
// member bodies still need checking before projection into native class syntax.
[[nodiscard]] std::variant<ClassDefinitionSites, ClassDefinitionError> FindClassDefinitions(
    const analysis::ValueProgram&, analysis::SemanticBudget = {},
    const ClassInitializerCalls* checked_initializers = nullptr, EffectOrder* retained_order = nullptr);
using ClassDefinitionProjection = MemberDefinitionProjection;
// Conditional movement into the class creation. Rechecks occurrences and proves
// the entire class-to-last-definition corridor unobserved. Prototype spellings,
// descriptor keys and prepared bodies remain source-level obligations. No live
// definition-result alias or escaping prototype is silently discarded.
// Bounded shared SSA/effect constructions, then O(ops + uses + sites) projection.
// Total O((blocks + edges) log blocks + uses log uses + values +
//         (ops + sites) log(ops + sites + 1)),
// including repeated definitions on the same class; no per-class CFG walks.
// With nonempty sites, success can transfer the same order to a subsequent
// check on the unchanged graph. The caller accounts for its storage.
[[nodiscard]] std::variant<ClassDefinitionProjection, ClassDefinitionError>
ProjectClassDefinitions(const analysis::ValueProgram&,
                        std::span<const ClassDefinitionSite>,
                        analysis::SemanticBudget = {},
                        const ClassSelfOrder* = nullptr,
    std::span<const analysis::OpId> home_consumers = {}, EffectOrder* retained_order = nullptr);
// Discover every definition of one class and project those exact sites in
// one pass. Returns the order even for a class with no installations.
// The result cost includes both retained outputs.
[[nodiscard]] std::variant<ClassDefinitionProjection, ClassDefinitionError>
ProjectClassInstallations(const analysis::ValueProgram&, analysis::OpId creation,
                          const ClassInitializerCalls*, const ClassSelfOrder*,
                          std::span<const analysis::OpId> home_consumers,
                          analysis::SemanticBudget, std::vector<ClassDefinitionSite>&,
                          EffectOrder&);
}
#endif
