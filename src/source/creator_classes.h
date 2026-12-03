#ifndef ABCD_SOURCE_CREATOR_CLASSES_H_
#define ABCD_SOURCE_CREATOR_CLASSES_H_

#include "abcd/source/creator_class_occurrence.h"
#include "class_creator.h"
#include "class_tree.h"

namespace abcd::source {
// Borrowed input identity belongs to this occurrence, not to the constructor's
// method entity. No source symbol or class body is allocated by discovery.
struct CreatorClassInput {
  const corpus::AbcFile& file;
  const abc::Header& header;
  const abc::MetadataIndex& index;
  const abc::MethodLookup& lookup;
  const analysis::MethodRoleIndex& roles;
  const analysis::FunctionCreationSites& functions;
  const analysis::ClassMethodSites& classes;
  ClassCreator creator;
  RouteInputIdentity identity;
  CreatorClassOccurrence occurrence;
  const CaptureStorage* storage = nullptr;
  const ClassPrivateInstallations* private_installations = nullptr;
};
struct ClassOwnerRange {
  std::uint64_t begin, end;  // Half-open; end may be UINT32_MAX + 1.
  bool operator==(const ClassOwnerRange&) const = default;
};
struct CreatorClassTask {
  analysis::OpId operation;
  std::shared_ptr<ClassTree> tree;
  std::span<const ClassDefinitionSite> definitions;
  const ClassInitializerCall* initializer = nullptr;
  std::optional<ClassPreparation> preparation;
  // Absent until all ordinary member-family occurrences have been counted.
  // A discovered layout never pretends to reserve a complete owner namespace.
  std::optional<ClassOwnerRange> owners;
};
struct CreatorClasses {
  CreatorClassOccurrence occurrence;
  RouteInputIdentity identity;
  abc::EntityOffset creator{};
  analysis::IrRevision value_revision{};
  analysis::CfgRevision cfg_revision{};
  std::vector<ClassDefinitionSite> definitions;
  std::vector<CreatorClassTask> tasks;
  // One combined original-graph proof per creator, never one CFG scan per class.
  std::optional<ClassProjection> initialization_projection;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Attached plans are checked by the enclosing creation's complete owner
  // census. Rewalking their descendants at each level is quadratic in depth.
  bool enclosing_owner_check = false;
};
struct CreatorClassFailure {
  ClassTreeFailure cause;
  std::optional<analysis::OpId> operation;
};
struct CreatorClassCost {
  std::size_t allocated_bytes;
  std::uint64_t work;
  // Finishing consumes these private arenas from the earlier preparation.
  // Only a caller that still holds that earlier charge can return it.
  std::size_t released_input_bytes = 0;
};
[[nodiscard]] std::variant<CreatorClasses, CreatorClassFailure> DiscoverCreatorClasses(
    const CreatorClassInput&, analysis::SemanticBudget = {});
// Re-resolves original pool identities and checks complete occurrence coverage.
// Discovery is not capture/declaration/barrier fulfilment or printing permission.
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> VerifyCreatorClasses(
    const CreatorClassInput&, const CreatorClasses&, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> PrepareCreatorClasses(
    const CreatorClassInput&, CreatorClasses&, const GlobalScope*, FunctionOwnerId,
    RecoveryMode, analysis::SemanticBudget = {},
    ClassRootBinding root_binding = ClassRootBinding::kBind,
    FamilyModuleInput modules = {}, FamilyClassMode class_mode = FamilyClassMode::kReject,
    StaticFieldInput static_fields = StaticFieldInput::kAutomatic);
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> FinishCreatorClasses(
    const CreatorClassInput&, CreatorClasses&, const GlobalScope*, FunctionOwnerId,
    const CaptureTree*, RecoveryMode, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> VerifyCreatorClassOwners(
    const CreatorClasses&, FunctionOwnerId, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> CollectCreatorClassDemands(
    const CreatorClassInput&, const CreatorClasses&, FamilyId,
    std::vector<FamilyCellDemand>&, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure>
BindCreatorClasses(const corpus::AbcFile&, const abc::Header&,
                   const abc::MetadataIndex&, const abc::MethodLookup&,
                   ClassCreator, const CaptureStorage*, CreatorClasses&,
                   analysis::SemanticBudget = {});
[[nodiscard]] std::variant<CreatorClassCost, CreatorClassFailure> VerifyFinishedClassOwners(
    const CreatorClasses&, FunctionOwnerId, analysis::SemanticBudget = {});
// Allocation-free validation used at preparation and final construction.
[[nodiscard]] bool ValidClassOwnerRange(ClassOwnerRange range, std::uint64_t expected);
}
#endif
