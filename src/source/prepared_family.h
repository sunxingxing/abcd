// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PREPARED_FAMILY_H_
#define ABCD_SOURCE_PREPARED_FAMILY_H_

#include <memory>

#include "class_creator.h"
#include "family_cells.h"
#include "family_print.h"
#include "family_tree.h"

namespace abcd::source {
// Deferred class members were read with complete coverage for the class
// write proof. Only their enclosing record can publish an already-marked
// frame approximation. This never upgrades the physical frame proof.
inline bool PublishDeferredClassFrame(const FunctionTree& tree, RecoveryMode enclosing) {
  const auto& frame = tree.conditional_binding_join;
  return enclosing == RecoveryMode::kAllowPartial && tree.home_object == HomeObjectBinding::kClass &&
      IsMethodCallable(tree.callable) && tree.recovery_issues.empty() && !tree.close_frame_selection &&
      frame && frame->method == tree.method && frame->approximation_at_join &&
      frame->ordinary_frame_approximation == frame->join && !frame->frame_reads &&
      frame->arrivals.empty() && !frame->terminal_scope_exit && !frame->preserve_ancestry;
}
// Caller-proven destination, not facts inferred from ABC or free-name spelling.
// The enclosing generated code must already be strict. Non-simple signatures
// cannot be made strict by inserting a directive into their function body.
struct FamilyDestination {
  Strictness strictness;
  const GlobalScope* globals;
  FunctionFragment fragment = FunctionFragment::kFunctionExpression;
  // Caller-reserved syntax namespace. FamilyId remains an occurrence index.
  FunctionOwnerId first_owner{};
  // Construction only; it cannot replace a final checked printing destination.
  const ClassCaptureParent* captures = nullptr;
  // Final enclosing structure must have checked this ClassExpr and its actual
  // member roots; this borrowed view never survives synchronous printing.
  const ClassCaptureDestination* enclosure = nullptr;
  std::shared_ptr<const ClassInnerScopeProof> class_inner;
  std::uint32_t class_family = 0;
  std::u16string_view class_name;
  const ClassTree* sendable_class = nullptr;
};
enum class FamilyPrepareError : std::uint8_t {
  kStrictness, kCallable, kModules, kAbi, kFileChanged, kResourceLimit, kWorkLimit,
  kSources, kReceipt, kPlacement, kClassRequirements
};
struct FamilyPrepareFailure {
  std::variant<FamilyPrepareError, CreationContextFailure, FamilyFileFailure,
      FamilyTreeFailure, FamilyEnclosureFailure, ClassContextFailure> cause;
};
// Discovery/residual preparation has no enclosing AST and publishes no receipt.
// Storage identity stays in root_capture; each request keeps its own occurrence.
class FamilyPreparation {
 public:
  FamilyPreparation(FamilyPreparation&&) noexcept = default;
  FamilyPreparation& operator=(FamilyPreparation&&) noexcept = delete;
  static std::variant<FamilyPreparation, FamilyPrepareFailure> Read(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const analysis::MethodRoleIndex&,
      const analysis::FunctionCreationSites&, FunctionContext,
      FamilyDestination, RecoveryMode,
      const ParentModuleInput*, ClassCreator,
      const analysis::ClassMethodSites* = nullptr,
      const CaptureStorage* creator_storage = nullptr,
      ClassRootBinding root_binding = ClassRootBinding::kBind,
      FamilyModuleInput record_modules = {}, FamilyClassMode class_mode = FamilyClassMode::kReject,
      const ClassPrivateInstallation* private_class = nullptr,
      const ClassPrivateFieldSites* template_fields = {});
  std::variant<std::monostate, FamilyTreeFailure> RebindRequirements(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, std::span<const FamilyCellDemand>);
  std::variant<std::monostate, FamilyPrepareFailure> BindCreator(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, ClassCreator, const CaptureStorage*);
  std::variant<std::pair<FunctionContext, ConstructedFamily>, FamilyPrepareFailure> BuildFields(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, FamilyDestination, ClassCreator,
      const CaptureStorage*) &&;
  bool RequirementsOnly() const { return requirements_only_; }
  const CaptureCells* RootCapture() const {
    const auto& capture = input_.Input().root_capture; return capture ? &*capture : nullptr;
  }
  const FunctionContext& Context() const { return root_; }
  const FileFamily& Input() const { return input_.Input(); }
  std::span<const CaptureUse> RootUses() const { return input_.Input().members.front().function.Capture().Input().Captures(); }
  std::size_t MemberCount() const { return input_.Input().members.size(); }
  std::size_t OwnerCount() const { return input_.OwnerCount(); }
  std::optional<std::uint32_t> ClassSelfFamily() const { return class_self_family_; }
  std::variant<std::monostate, FamilyTreeFailure> PlaceClassOwners(
      FunctionOwnerId, DescendantClasses&&, std::optional<std::uint32_t>);
 private:
  friend class PreparedFamily;
  FamilyPreparation(FunctionContext root, FamilyTreeInput input, RecoveryMode recovery)
      : root_(std::move(root)), input_(std::move(input)), recovery_(recovery) {}
  FunctionContext root_;
  FamilyTreeInput input_;
  std::optional<std::uint32_t> class_self_family_;
  RecoveryMode recovery_;
  bool requirements_only_ = false;
};
// Immutable, file-backed preparation, not a record-completion receipt. Factory
// consumes a real creation occurrence and runs every family pass itself. No
// constructor accepts caller-built trees, diagnostic counters or cached proof.
// Caller owns/admitted file indexes. Destination spans are borrowed only during
// preparation; embedding elsewhere requires a fresh destination check.
// Explicit AllowPartial retains the existing capture-free straight-line gaps
// for class-body drafts. Such members have no ABI/source proof and keep a stage
// below TreeVerified; complete FamilyEmission rejects them before publication.
class PreparedFamily {
 public:
  PreparedFamily(PreparedFamily&&) noexcept;
  PreparedFamily& operator=(PreparedFamily&&) noexcept;
  ~PreparedFamily();
  [[nodiscard]] static std::variant<PreparedFamily, FamilyPrepareFailure> PrepareCreated(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
      analysis::FunctionSiteId site, RouteInputIdentity identity,
      FamilyDestination destination);
  [[nodiscard]] static std::variant<PreparedFamily, FamilyPrepareFailure>
  PrepareClass(const corpus::AbcFile& file, const abc::Header& header,
               const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
               const analysis::MethodRoleIndex& roles,
               const analysis::FunctionCreationSites& functions,
               const analysis::ClassMethodSites& classes,
               analysis::ClassSiteId site, RouteInputIdentity identity,
               FamilyDestination destination,
               RecoveryMode recovery = RecoveryMode::kCompleteOnly,
               const ParentModuleInput* modules = nullptr,
               ClassCreator creator = nullptr, const ClassPrivateInstallation* private_class = nullptr);
  [[nodiscard]] static std::variant<PreparedFamily, FamilyPrepareFailure>
  PrepareConstructor(const corpus::AbcFile&, const abc::Header&,
                     const abc::MetadataIndex&, const abc::MethodLookup&,
                     const analysis::MethodRoleIndex&,
                     const analysis::FunctionCreationSites&,
                     ClassCreator creator, analysis::OpId creation,
                     RouteInputIdentity, FamilyDestination,
                     RecoveryMode recovery = RecoveryMode::kCompleteOnly,
                     const ClassPrivateInstallation* private_class = nullptr);
  [[nodiscard]] static std::variant<PreparedFamily, FamilyPrepareFailure>
  PrepareDefinedMember(const corpus::AbcFile&, const abc::Header&,
                       const abc::MetadataIndex&, const abc::MethodLookup&,
                       const analysis::MethodRoleIndex&,
                       const analysis::FunctionCreationSites&, ClassCreator,
                       analysis::OpId, abc::ClassMethodKind, RouteInputIdentity,
                       FamilyDestination,
                       RecoveryMode recovery = RecoveryMode::kCompleteOnly,
                       const ClassPrivateInstallation* private_class = nullptr);
  // Preparation storage is already admitted. Returned cost covers this stage only.
  static std::variant<PreparedFamily, FamilyPrepareFailure> Finish(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, FamilyPreparation, FamilyDestination, ClassCreator,
      const CaptureStorage* creator_storage = nullptr, bool retire_inputs = false,
      RecoveryMode enclosing = RecoveryMode::kCompleteOnly);
  [[nodiscard]] const ConstructedFamily& Family() const;
  [[nodiscard]] const RouteInputIdentity& Identity() const;
  [[nodiscard]] const ClassTreeContext* ClassContext() const;
  [[nodiscard]] const analysis::ClassMethodSite* ClassCreation() const;
  [[nodiscard]] const ClassDefinedMember* DefinedMemberCreation() const;
  [[nodiscard]] const analysis::FunctionCreationSite* FunctionCreation() const;
  [[nodiscard]] std::u16string_view Name() const;
  // The immutable occurrence already owns the checked route fields. Build the
  // boundary receipt on demand; a construction receipt cannot claim printing.
  [[nodiscard]] MethodRouteReceipt Receipt(FamilyId) const;
  // Conservative preparation charge, including released scratch, not RSS.
  [[nodiscard]] std::variant<FamilyEnclosure, FamilyPrepareFailure> CheckDestination(
      FamilyDestination destination) const;
  // Shared printer and original-PC positions, still no executable receipt.
  // Rechecks the actual embedding before writing any bytes. On output failure
  // the caller must discard the partial stream, as with PrintFamilyDraft.
  // Optional preparation is borrowed only during synchronous printing; its
  // exact trees and external context must stay unchanged throughout the call.
  [[nodiscard]] std::variant<PrintedFamilyDraft, FamilyPrepareFailure, TreePrintFailure> PrintDraft(
      FamilyDestination destination, std::ostream& output, std::size_t indent = 0,
      const ClassNames* prepared = nullptr, const ClassKeyWriter* key = nullptr,
      ConcurrentReferenceProof* concurrent = nullptr, const PrivateFieldPrintScope* private_fields = nullptr) const;
 private:
  struct Storage;
  static std::variant<PreparedFamily, FamilyPrepareFailure> Prepare(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles,
      const analysis::FunctionCreationSites& sites, FunctionContext context,
      FamilyDestination destination,
      RecoveryMode recovery = RecoveryMode::kCompleteOnly,
      const ParentModuleInput* modules = nullptr,
      ClassCreator creator = nullptr, const ClassPrivateInstallation* private_class = nullptr);
  explicit PreparedFamily(std::unique_ptr<const Storage> storage);
  std::unique_ptr<const Storage> storage_;
};
}  // namespace abcd::source
#endif
