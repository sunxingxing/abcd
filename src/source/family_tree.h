#ifndef ABCD_SOURCE_FAMILY_TREE_H_
#define ABCD_SOURCE_FAMILY_TREE_H_

#include "cell_default_proof.h"
#include "cell_defaults.h"
#include "class_creator.h"
#include "default_signature.h"
#include "derived_projection.h"
#include "family_cells.h"
#include "family_enclosure.h"
#include "family_file.h"
#include "family_writes.h"
#include "function_abi.h"
#include "function_tree.h"
#include "module_aliases.h"
#include "syntax_resolution.h"
#include "tree_semantics.h"

namespace abcd::source {
struct ExternalFamilyCapture {
  ClassCreator creator;
  ClassCaptureParent source;
  const CaptureStorage* storage = nullptr;
  std::shared_ptr<const ClassInnerScopeProof> class_inner;
  std::uint32_t class_family = 0;
  std::u16string_view class_name;
};
enum class FamilyTreeError : std::uint8_t {
  kContext, kParent, kModules, kResourceLimit, kWorkLimit, kDeferredCell
};
struct FamilyTreeFailure {
  struct AbiLengths {
    std::uint32_t declared, signature;
  };
  FamilyId member;
  std::variant<FamilyTreeError, FamilyFileFailure, DerivedProjectionError, DerivedProtocolFailure,
      SyntaxResolutionFailure, ControlError, ControlFailure,
      ConcurrentFailure, EvaluationFailure, FunctionTreeFailure, TreeFlowError, FunctionAbiError,
      ModuleAliasFailure, ModuleAliasTreeError, FamilyError,
      ParameterPlanError, CellDefaultError, CellDefaultProofError, DefaultBodyError,
      analysis::ValueEnvironmentError, CellError, ModuleGuardError, CaptureCellFailure,
      CaptureEvaluationFailure, DefaultSignatureError, TreeSemanticError,
      FamilyEnclosureFailure, FamilyWriteFailure, InstructionSourceError, DefaultCandidateError, ArrayInitializationError, PhasedParameterError, MethodTimeout> cause;
  // Discovery evidence only; no source initializer or erasure is authorized.
  std::optional<std::size_t> cell_default_candidates;
  bool cell_defaults_proved = false;
  // Resolved while the owned family is still alive; never a creation PC.
  std::optional<abc::EntityOffset> method;
  std::optional<DeferredCellEvidence> deferred;
  std::optional<CellParameterDefaultDiagnostic> cell_parameter_default;
  std::optional<AbiLengths> abi_lengths;
  std::shared_ptr<const PhasedOmissionRefusal> omission_refusal;
  std::optional<abc::EntityOffset> family_root;
  std::optional<FunctionOwnerId> first_owner;
  std::size_t reserved_owners = 0;
  // Immediate callers own both stages; split callers prepaid this input.
  FamilyCellCost preparation_cost{};
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  struct TimeoutCreation {
    abc::EntityOffset parent;
    abc::CodeOffset pc;
  };
  std::optional<TimeoutCreation> timeout_creation;
};
// Owns the final residual graphs and rebound occurrence demands, before any AST
// exists. Only Prepare can construct it; Build consumes it without reprojection.
struct DescendantClasses;
struct FamilyCellDemand;
struct FamilyInputRetirement {
  std::size_t prepaid_bytes;
  std::size_t released_bytes = 0;
};
class FamilyTreeInput {
 public:
  FamilyTreeInput(FamilyTreeInput&&) noexcept;
  ~FamilyTreeInput();
  std::size_t OwnerCount() const;
  std::variant<FamilyCellCost, FamilyTreeFailure> PlaceClassOwners(
      FunctionOwnerId, DescendantClasses&&, analysis::SemanticBudget);
  FamilyTreeInput& operator=(FamilyTreeInput&&) noexcept = delete;
  const FileFamily& Input() const { return family_; }
  std::variant<FamilyCellCost, FamilyTreeFailure> RebindRequirements(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, std::span<const FamilyCellDemand>, analysis::SemanticBudget);
  std::size_t AllocatedBytes() const { return bytes_; }
  std::uint64_t Work() const { return work_; }
  static std::variant<FamilyTreeInput, FamilyTreeFailure> Prepare(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      FileFamily, const FunctionContext&, analysis::SemanticBudget,
      const RecordModuleContext*, ModuleOwnerId, const abc::MethodLookup*,
      RecoveryMode, ClassCreator creator,
      const CaptureStorage* creator_storage = nullptr,
      const GlobalScope* globals = nullptr,
      FamilyClassMode class_mode = FamilyClassMode::kReject);
  std::variant<FamilyCellCost, FamilyTreeFailure> BindCreator(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const FunctionContext&, ClassCreator,
      const CaptureStorage*, analysis::SemanticBudget);
  std::variant<ConstructedFamily, FamilyTreeFailure> Build(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const FunctionContext&, analysis::SemanticBudget, const RecordModuleContext*,
      ModuleOwnerId, const abc::MethodLookup*, RecoveryMode, const ExternalFamilyCapture*,
      const GlobalScope* globals = nullptr, std::u16string_view sendable_class_name = {},
      FamilyInputRetirement* retirement = nullptr) &&;
 private:
  FamilyTreeInput(FileFamily, std::size_t, std::uint64_t, std::unique_ptr<DescendantClasses>, bool);
  std::unique_ptr<DescendantClasses> classes_;
  FileFamily family_;
  std::size_t bytes_;
  std::uint64_t work_;
  bool deferred_classes_;
};
// Rebind ordinary closure edges after merging class-member requirements. The
// family stays unpublished and must be discarded if rebinding fails.
[[nodiscard]] std::variant<FamilyCellCost, FamilyTreeFailure> RebindFamilyCellDemands(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, FileFamily&, std::span<const FamilyCellDemand>, analysis::SemanticBudget);
// Consumes a fresh, unchanged ReadFunctionFamily result and actual root context.
// Parent-first shared construction checks each incoming capture against the
// actual parent tree. Complete-family write domains are checked against original
// stores and residual trees, without granting immutability. No source receipt:
// root enclosure and global/module initialization remain publication gates.
// Proven value/cell literal defaults project before whole-family edge rebinding;
// mixed or effectful default prologues still require their own proof.
// Phase roots use the same member AST/ABI/source pipeline and require lookup
// from the input snapshot. Retain child contexts for post-projection rebinding.
// Existing file/index/context/family storage is caller-admitted. This allowance
// covers all additional construction/scratch; conservative accounting retains
// previous pass charges even after their storage is released.
// AllowPartial currently permits a capture-free leaf's straight-line body prefix;
// no ABI/source census or whole-family write proof is manufactured for a gap.
[[nodiscard]] std::variant<ConstructedFamily, FamilyTreeFailure> BuildFileFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, FileFamily family, const FunctionContext& root,
    analysis::SemanticBudget budget = {}, const RecordModuleContext* modules = nullptr,
    ModuleOwnerId module_owner = {}, const abc::MethodLookup* lookup = nullptr,
    RecoveryMode recovery = RecoveryMode::kCompleteOnly,
    const ExternalFamilyCapture* external = nullptr, const GlobalScope* globals = nullptr);
// Reuse a record adapter's root tree and checked flow, then construct all actual
// children with the same defaults/capture/ABI pipeline. No fictional creation
// context or function parameters are supplied for the module entry. Input and
// seed storage are caller-admitted. Class obligations require actual ClassExpr bodies; ordinary descendants
// prepare closed member families against their real creator before printing.
[[nodiscard]] std::variant<ConstructedFamily, FamilyTreeFailure> BuildRecordFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, FileFamily family, FamilyMember entry,
    analysis::SemanticBudget budget = {}, const RecordModuleContext* modules = nullptr,
    ModuleOwnerId module_owner = {}, const abc::MethodLookup* lookup = nullptr, const GlobalScope* globals = nullptr);
// Consumes the verified root and its input's descendant capture edges. Raw
// graphs stay at their sealed revisions; no further signature rewriting runs.
[[nodiscard]] std::variant<ConstructedFamily, FamilyTreeFailure> BuildClassInitializerFamilyTrees(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    FileFamily&, FamilyMember, const ClassInitializerFamilyRoot&,
    analysis::SemanticBudget, const RecordModuleContext*, ModuleOwnerId,
    const abc::MethodLookup&, const GlobalScope*, DescendantClasses* = nullptr);
}  // namespace abcd::source
#endif
