// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_SELF_DEFERRED_H_
#define ABCD_SOURCE_CLASS_SELF_DEFERRED_H_
#include "class_tree.h"
#include "creator_classes.h"
#include "family_file.h"

namespace abcd::source {
// The nested roots and creator views borrow stable graphs and bodies from the
// retained families and heap-owned plans. The direct roots are reconstructed
// after the surrounding preparation moves.
struct ClassSelfNestedFamilies {
  std::vector<std::unique_ptr<CreatorClasses>> plans;
  std::vector<ClassSelfNestedCreator> creators;
  std::vector<ClassSelfFamilyInput> roots;
  // Indexed by original family, including the initializer and direct members.
  std::vector<std::uint64_t> owner_counts;
};
// The early reader has no creator syntax. Retain its sealed ORIGINAL inputs
// until the common class preparation has the actual CaptureTree. Retained
// families retain raw evidence until enclosure. A creator can move between
// discovery and binding, so tree construction must use the current creator
// when rechecking borrowed module-parent evidence.
struct ClassSelfDeferred {
  FunctionContext context;
  FileFamily initializer_family;
  ClassPreparation members;
  ClassSelfInitializationProof initialization;
  ClassSelfScopeProof scope;
  ClassInitializerTreeDraft initializer;
  EvaluationPlan evaluation;
  ClassSelfInitializationDiagnostic diagnostic;
  ClassSelfNestedFamilies nested;
  ClassSelfOrder order;
  std::vector<ClassSelfOuterBinding> bindings;
  std::optional<TreeFlow> flow;
  ClassSelfInitializationCost enclosure_cost;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::optional<ConstructedFamily> family;
  FamilyModuleInput read_input;
  std::shared_ptr<const std::vector<std::u16string>> member_names;
  std::uint64_t Owners(std::size_t family, std::size_t own) const {
    return nested.owner_counts.empty() ? own : nested.owner_counts[family];
  }
  std::uint64_t InitializerOwners() const {
    return Owners(0, initializer_family.members.size());
  }
};
std::variant<ClassSelfInitializationCost, ClassSelfInitializationFailure>
VerifyDeferredClassSelf(const corpus::AbcFile&, const abc::Header&,
                        const abc::MetadataIndex&, const abc::MethodLookup&,
                        const analysis::MethodRoleIndex&,
                        const analysis::ClassMethodSites&, ClassCreator,
                        const ClassSelfDeferred&,
                        analysis::SemanticBudget = {});
std::variant<ClassSelfInitializationCost, ClassSelfInitializationFailure>
VerifyClassSelfEnclosure(const corpus::AbcFile&, const abc::Header&,
                         const abc::MetadataIndex&, const abc::MethodLookup&,
                         const analysis::MethodRoleIndex&,
                         const analysis::ClassMethodSites&, ClassCreator,
                         const ClassSelfDeferred&, const ClassTree&,
                         FunctionOwnerId, CaptureTree, const CaptureStorage*,
                         analysis::SemanticBudget = {});
// Still returns a typed gate if joint initialization/recovery is unproved.
ClassSelfInitializationDiagnostic BindDeferredClassSelf(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::ClassMethodSites&, ClassCreator, ClassSelfDeferred&,
    ClassTree&, FunctionOwnerId, CaptureTree, const CaptureStorage*,
    analysis::SemanticBudget = {}, const ModuleEnclosure* = nullptr,
    const GlobalScope* = nullptr, std::optional<FunctionOwnerId> member_start = {});
}  // namespace abcd::source
#endif
