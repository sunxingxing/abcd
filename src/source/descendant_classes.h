// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DESCENDANT_CLASSES_H_
#define ABCD_SOURCE_DESCENDANT_CLASSES_H_
#include "creator_classes.h"
namespace abcd::source {
// Occurrence-indexed preparation, owned until the corresponding creator is
// built. Class layouts are shared only with that creator's draft constants.
struct DescendantClasses {
  std::vector<std::optional<CreatorClasses>> creators;
  std::vector<NameReference> references;
  // One immutable index for nested member families. Any name used in this
  // class subtree is unavailable as a generated binding in its builders.
  std::shared_ptr<const std::vector<std::u16string>> ambient_names;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::uint64_t owner_end = 0;
};
// Prepare storage and capture links before a record adapter builds its entry
// tree. Assembly consumes these same classes and the already checked entry.
struct PreparedRecordFamily {
  DescendantClasses classes;
  FamilyCellCost cost;
};
// Ordinary script and module roots consume the same direct creation requests.
// Keep their occurrence order for the independent capture diagnostics.
[[nodiscard]] std::variant<std::vector<DeferredCellInitialization>, FamilyTreeError>
CollectRecordEntryDeferredCells(const FileFamily*, const CreatorClasses&,
                                analysis::SemanticBudget);
[[nodiscard]] std::variant<PreparedRecordFamily, FamilyTreeFailure, CreatorClassFailure> PrepareRecordFamilyTrees(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, FileFamily&,
    analysis::SemanticBudget, const abc::MethodLookup&, const GlobalScope*,
    CreatorClassInput* = nullptr, CreatorClasses* = nullptr);
[[nodiscard]] std::variant<ConstructedFamily, FamilyTreeFailure> BuildRecordFamilyTrees(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, FileFamily,
    FamilyMember entry, DescendantClasses&, analysis::SemanticBudget,
    const RecordModuleContext*, ModuleOwnerId, const abc::MethodLookup*, const GlobalScope*);
[[nodiscard]] std::variant<DescendantClasses, FamilyTreeFailure> PrepareDescendantClasses(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const FileFamily&, bool entry, const GlobalScope*,
    RecoveryMode, std::vector<FamilyCellDemand>&, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, FamilyTreeFailure> BindDescendantClasses(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const FileFamily&, DescendantClasses&,
    analysis::SemanticBudget);
[[nodiscard]] std::variant<CreatorClassCost, FamilyTreeFailure> FinishDescendantClasses(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const FileFamily&, FamilyId, CreatorClasses&,
    const GlobalScope*, const CaptureTree&, RecoveryMode, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, FamilyTreeFailure> PrepareClassSelfMemberNames(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, ClassSelfDeferred&, const GlobalScope*, analysis::SemanticBudget);
}
#endif
