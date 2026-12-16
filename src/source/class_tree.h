// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_TREE_H_
#define ABCD_SOURCE_CLASS_TREE_H_

#include <memory>
#include <utility>

#include "abcd/abc/class_buffer.h"
#include "abcd/source/sendable_failure.h"
#include "class_creator.h"
#include "class_initializer_file.h"
#include "function_tree.h"
#include "module_aliases.h"
#include "prepared_family.h"
#include "syntax_resolution.h"
namespace abcd::source {
struct ClassTree;
// One class-creation expression, with optional native static fields whose
// actual invocation is projected by the enclosing tree. Decorators, export
// stores and surrounding captures remain outside. Members keep wire order.
struct ClassFieldBody {
  FunctionContext context;
  struct Body {
    FunctionTree tree;
    abc::EntityOffset record;
    TreeFlow flow;
    std::optional<CaptureCells> captures;
  };
  std::variant<Body, ConstructedFamily> source;
  ClassFieldBody(FunctionContext context, FunctionTree tree,
      abc::EntityOffset record, TreeFlow flow = {}, std::optional<CaptureCells> captures = {})
      : context(std::move(context)),
        source(Body{std::move(tree), record, std::move(flow), std::move(captures)}) {}
  ClassFieldBody(FunctionContext context, ConstructedFamily family)
      : context(std::move(context)), source(std::move(family)) {}
  const ConstructedFamily* Family() const { return std::get_if<ConstructedFamily>(&source); }
  const FunctionTree& Tree() const {
    if (const auto* family = Family()) return family->members[family->root.value].tree;
    return std::get<Body>(source).tree;
  }
  const TreeFlow& Flow() const {
    if (const auto* family = Family()) return family->members[family->root.value].flow;
    return std::get<Body>(source).flow;
  }
  std::size_t OwnerCount() const { const auto* family = Family(); return family ? family->OwnerCount() : 1; }
  const CaptureCells* Captures() const {
    const auto* family = Family();
    const auto& captures = family ? family->root_capture : std::get<Body>(source).captures;
    return captures ? &*captures : nullptr;
  }
};
struct ClassStaticFields : ClassFieldBody {
  ClassInitializerCall call;
  ClassStaticFields(ClassInitializerCall call, FunctionContext context, FunctionTree tree,
      abc::EntityOffset record, TreeFlow flow = {}, std::optional<CaptureCells> captures = {})
      : ClassFieldBody(std::move(context), std::move(tree), record, std::move(flow), std::move(captures)), call(call) {}
  ClassStaticFields(ClassInitializerCall call, FunctionContext context, ConstructedFamily family)
      : ClassFieldBody(std::move(context), std::move(family)), call(call) {}
};
// Native instance fields from a certified stored instance initializer. Its
// constructor event is consumed by the constructor's entry projection.
struct ClassInstanceFields : ClassFieldBody {
  ClassInstanceInitializer site;
  ClassInstanceFields(ClassInstanceInitializer site, FunctionContext context, FunctionTree tree,
      abc::EntityOffset record, TreeFlow flow, std::optional<CaptureCells> captures)
      : ClassFieldBody(std::move(context), std::move(tree), record, std::move(flow), std::move(captures)), site(site) {}
  ClassInstanceFields(ClassInstanceInitializer site, FunctionContext context, ConstructedFamily family)
      : ClassFieldBody(std::move(context), std::move(family)), site(site) {}
};
// Actual unpublished syntax, not another raw-analysis diagnostic. In particular
// ordinary captured cells remain unresolved requirements, never fake aliases.
struct ClassSelfClassDraft {
  ClassInitializerTreeDraft initializer;
  ClassSelfOrder order;
  EvaluationPlan evaluation;
};
struct ClassSelfOuterBinding {
  IncomingCell storage;
  analysis::CaptureDomain domain;
  CapturedSymbol target;
};
std::variant<ClassSelfClassDraft, ClassSelfInitializationFailure>
BuildClassSelfClassDraft(const ClassSelfInitializationInput&,
                         const ClassSelfInitialization&, const ClassSelfScope&,
                         ClassTree&, FileFunction* creator,
                         const RecordModuleContext* = nullptr);
std::variant<std::monostate, ClassSelfInitializationFailure>
VerifyClassSelfClassDraft(const ClassSelfInitializationInput&,
                          const ClassSelfInitialization&, const ClassSelfScope&,
                          const ClassTree&, const EvaluationPlan&,
                          const ClassInitializerTreeDraft&,
                          std::span<const ClassSelfOuterBinding> = {},
                          std::optional<FunctionOwnerId> = {});
// Original input or body failure at a real root or descendant creation occurrence.
// The entire containing class member is omitted; a nested callback never gets
// a fabricated FunctionTree/body/signature or source receipt.
struct ClassMemberOmission {
  ClassTreeContext context;
  std::variant<analysis::SemanticProofFailure, analysis::ExceptionInputFailure,
      PhasedControlFailure, PhasedFlowFailure, MethodTimeout, analysis::SemanticFailure, CallPlanFailure, CompletionError> failure;
  abc::EntityOffset root;
  abc::EntityOffset method;
  std::optional<abc::EntityOffset> parent;
  std::optional<abc::CodeOffset> creation_pc;
  std::optional<abc::CodeOffset> working_pc;
  std::shared_ptr<const FamilyTreeFailure> later_body;
  [[nodiscard]] std::optional<abc::CodeOffset> Pc() const {
    return std::visit([](const auto& proof) -> std::optional<abc::CodeOffset> {
      if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedControlFailure>) {
        if (proof.pc) return proof.pc;
        if (proof.input_gap) return proof.input_gap->cause.pc;
        return {};
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, MethodTimeout> ||
                         std::is_same_v<std::decay_t<decltype(proof)>, CompletionError>) return {};
      else return proof.pc;
    }, failure);
  }
  [[nodiscard]] bool InputGap() const {
    const auto* call = std::get_if<CallPlanFailure>(&failure);
    const auto* completion = std::get_if<CompletionError>(&failure);
    if (call || completion) {
      if (!later_body || context.Constructor() || root != context.Target() ||
          later_body->method != method || later_body->family_root != root || !later_body->first_owner ||
          !later_body->reserved_owners || later_body->reserved_owners >
              std::uint64_t{UINT32_MAX} + 1 - later_body->first_owner->value) return false;
      const auto* built = later_body->MemberCallRefusal();
      const auto& creation = later_body->failure_creation;
      const bool nested = later_body->member != FileFamily::kRoot;
      if (completion) {
        if (*completion != CompletionError::kRetainedContinuation || working_pc ||
            !later_body->UnresolvedCloseReturn()) return false;
      } else if (!built || built->kind != call->kind || built->cause != call->cause ||
                 built->reference != call->reference || built->pc != call->pc ||
                 built->working_pc != call->working_pc || built->working_pc != working_pc) return false;
      return (method != root) == nested && creation.has_value() == nested &&
          parent.has_value() == nested && creation_pc.has_value() == nested &&
          (!creation || (parent == creation->parent && creation_pc == creation->pc));
    }
    if (const auto* timeout = std::get_if<MethodTimeout>(&failure)) {
      if (timeout->kind != MethodLimitError::kTimeout || timeout->elapsed <= kMethodTimeout ||
          timeout->method != method || root != context.Target() || context.Constructor() ||
          parent.has_value() != creation_pc.has_value() || (method != root) != parent.has_value() ||
          working_pc) return false;
      if (!later_body) return true;
      const auto* built = std::get_if<MethodTimeout>(&later_body->cause);
      const auto& creation = later_body->failure_creation;
      return built && built->method == method && built->elapsed == timeout->elapsed &&
          later_body->method == method && later_body->family_root == root && later_body->first_owner &&
          (method != root) == creation.has_value() &&
          (!creation || (parent == creation->parent && creation_pc == creation->pc)) &&
          later_body->reserved_owners && later_body->reserved_owners <=
              std::uint64_t{UINT32_MAX} + 1 - later_body->first_owner->value;
    }
    if(later_body) {
      const auto* tree=std::get_if<FunctionTreeFailure>(&later_body->cause);
      if(!tree || tree->kind==FunctionTreeError::kResourceLimit || tree->kind==FunctionTreeError::kWorkLimit)return false;
    }
    if (later_body && (later_body->method != method || later_body->family_root != root ||
        !later_body->first_owner || !later_body->reserved_owners ||
        later_body->reserved_owners > std::uint64_t{UINT32_MAX}+1-later_body->first_owner->value ||
        !later_body->omission_refusal ||
        !IsOmittablePhasedRefusal(*later_body->omission_refusal))) return false;
    if (root != context.Target() || parent.has_value() != creation_pc.has_value() ||
        (!parent && method != root)) return false;
    return std::visit([&](const auto& proof) {
      if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedControlFailure>) {
        return IsOmittablePhasedControl(proof);
      } else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, analysis::ExceptionInputFailure>)
        return proof.kind == analysis::ExceptionInputError::kInternalValue && proof.node && proof.value;
      else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedFlowFailure>) {
        if (context.Constructor() || proof.method != method ||
            working_pc != proof.working_pc || !IsOmittablePhasedFrame(proof)) return false;
        if (!later_body) return true;
        const auto* earlier = std::get_if<PhasedFlowFailure>(later_body->omission_refusal.get());
        return earlier && earlier->method == method && earlier->pc == proof.pc &&
            earlier->working_pc == proof.working_pc &&
            earlier->renewal->frame_join->phase == proof.renewal->frame_join->phase &&
            earlier->renewal->frame_join->frames == proof.renewal->frame_join->frames;
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, MethodTimeout> ||
                         std::is_same_v<std::decay_t<decltype(proof)>, CallPlanFailure>) return false;
      else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, analysis::SemanticFailure>)
        return !context.Constructor() && !later_body && working_pc && (method != root) == parent.has_value() &&
            proof.kind == analysis::SemanticError::kUnnormalizedGeneratorEntry;
      else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, CompletionError>) return false;
      else return proof.kind == analysis::SemanticProofError::kInternalValue;
    }, failure);
  }
};
// Field bodies and omission diagnostics are large and usually absent. Keep a single owner
// and preserve read-only access through a const ClassTree after publication.
template <class T>
class ClassFieldStorage {
 public:
  explicit operator bool() const { return bool(body_); }
  bool has_value() const { return bool(body_); }
  T& operator*() { return *body_; }
  const T& operator*() const { return *body_; }
  T* operator->() { return body_.get(); }
  const T* operator->() const { return body_.get(); }
  template <class... Args>
  void emplace(Args&&... args) {
    body_ = std::make_unique<T>(std::forward<Args>(args)...);
  }
  void reset() { body_.reset(); }
 private:
  std::unique_ptr<T> body_;
};

struct ClassDefinitionTree {
  ClassDefinitionSite site;
  std::array<std::optional<PreparedFamily>, 2> bodies;
  // Successful accessors retain no diagnostic payload. Allocate only
  // for a verified gap, preserving independent getter/setter evidence.
  std::array<ClassFieldStorage<ClassMemberOmission>, 2> omissions;
};
struct SendableTypeSpelling {
  std::uint32_t field;
  ExprId assignment, constructor;
  SymbolId imported;
  ModuleSymbol binding;
  std::uint32_t depth;
  bool operator==(const SendableTypeSpelling&) const = default;
};
struct ClassTreeInitialization {
  std::shared_ptr<const ClassInnerScopeProof> certificate;
  ClassInnerBinding binding;
  std::vector<ClassSelfPort> ports;
  std::vector<ClassSelfCleanup> cleanup;
  std::optional<analysis::DispatchTarget> exception;
  FunctionOwnerId first_owner;
  std::uint64_t owner_end;
  // Lexical destinations of ordinary initializer captures. These are checked
  // at THIS ClassExpr's source scope, never copied or marked initialized.
  std::vector<CapturedSymbol> outer;
};
// Original installation identities, sealed by the combined private corridor.
// The creator verifier recomputes this inventory from the unchanged graph.
struct ClassInstallationOrder {
  ClassInitializerCall initializer;
  std::vector<analysis::OpId> definitions;
  bool operator==(const ClassInstallationOrder&) const = default;
};
struct ClassTree {
  std::optional<PhasedClassPoint> phase_point;
  std::optional<PhasedClassBinding> phase_binding;
  std::optional<ClassInstallationOrder> installation_order;
  std::optional<ClassTreeInitialization> class_self;
  RouteInputIdentity identity;
  ClassConstructorSite creation;
  analysis::OpId operation{}; // Actual creation in the unchanged owner graph.
  std::u16string name;
  // Constructor context and literal occurrences are resolved before the parent
  // AST. Body preparation fills this same construction-owned object only while
  // no consumers run; publication/printing requires every occurrence below.
  CallableKind callable = CallableKind::kMethod;
  std::shared_ptr<const analysis::IndexedSendableLiteral> sendable;
  bool sendable_needs_name = false;
  // The original module storage is represented by this class's outer name.
  // Set only after checking the entry tree's declaration owner.
  bool sendable_module_declaration = false;
  std::vector<analysis::ClassSiteId> member_sites;
  // Literal members precede private templates in members. Template slots
  // belong to the installation, never to the literal property index.
  struct InstalledMethods {
    std::shared_ptr<const PrivateTemplateTable> table;
    analysis::OpId operation;
    abc::CodeOffset pc;
  };
  std::optional<InstalledMethods> installed_methods;
  std::vector<SendableTypeSpelling> sendable_types;
  std::optional<ClassInitializerCall> initializer_site;
  std::optional<PreparedFamily> constructor;
  std::vector<std::optional<PreparedFamily>> members;
  std::vector<ClassMemberOmission> omissions; // Ordered by original property.
  std::vector<ClassDefinitionTree> definitions;
  ClassFieldStorage<ClassStaticFields> initializer;
  ClassFieldStorage<ClassInstanceFields> instance_fields;
  [[nodiscard]] bool BodiesPrepared() const;
  [[nodiscard]] bool DraftPrepared() const;
};
enum class ClassTreeError : std::uint8_t { kCreation, kMember, kName, kResourceLimit, kWorkLimit };
// Diagnostic summary only. Phased emission requires the actual creator's
// capture binding and enclosure proof even when this summary is independent.
[[nodiscard]] bool IsClassParentIndependent(const ClassTree&);
using ClassTreeFailure = std::variant<SendableFailure, ClassTreeError, ClassContextFailure, FamilyPrepareFailure,
    abc::MetadataError, abc::LiteralFailure, abc::ClassBufferError, ClassInitializerReadFailure,
    SyntaxResolutionFailure, EvaluationFailure, ControlError, ControlFailure, FunctionTreeFailure, ModuleAliasFailure, ModuleAliasTreeError, ArrayInitializationError, CaptureCellFailure>;
// Resolve the actual creation and member inventory without preparing bodies.
// This construction-only object may enter the parent's AST, but cannot print.
[[nodiscard]] std::variant<ClassTree, ClassTreeFailure> BuildClassLayout(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::ClassMethodSites&, ClassCreator, analysis::OpId,
    RouteInputIdentity,
    const ClassInitializerCall* = nullptr,
    std::span<const ClassDefinitionSite> = {},
    const ClassProjection* shared_projection = nullptr);
// Bodies' residual inputs are prepared in the original emission order. No
// syntax owners/names are allocated here; member count reserves the same range.
struct ClassPreparation {
  // Retain the diagnostic only for omitted members. Its nested cause is
  // substantially larger than a successful preparation.
  using Omission = std::unique_ptr<const FamilyPrepareFailure>;
  using Body = std::variant<FamilyPreparation, Omission>;
  enum class InstanceBody : std::uint8_t { kAbsent, kDirect, kFamily };
  ClassTree layout;
  std::vector<Body> bodies;
  RecoveryMode recovery = RecoveryMode::kCompleteOnly;
  std::uint64_t next_owner = 0;
  std::size_t initializer_owners = 0;
  bool static_field_family = false;
  InstanceBody instance_body = InstanceBody::kAbsent;
  // This occurrence's creator retains these inputs.
  // The final class consumes them only after sealing the original class scope.
  ClassSelfDeferred* shared_members = nullptr;
  std::span<Body> MemberBodies();
  std::span<const Body> MemberBodies() const;
  std::uint64_t InstanceFieldOwners() const;
};
// A surrounding class proof needs the captures and writes of field bodies
// even when they have no children. Retain their inputs through finishing.
enum class ClassFieldInput { kAutomatic, kFamily };
[[nodiscard]] std::variant<ClassPreparation, ClassTreeFailure> PrepareClassTree(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const analysis::ClassMethodSites&,
    ClassCreator, analysis::OpId, RouteInputIdentity, const GlobalScope*, const ClassInitializerCall*,
    std::span<const ClassDefinitionSite>, FunctionOwnerId, RecoveryMode,
    const CaptureStorage* creator_storage = nullptr,
    ClassRootBinding root_binding = ClassRootBinding::kBind,
    const ClassProjection* shared_projection = nullptr,
    FamilyModuleInput record_modules = {}, FamilyClassMode class_mode = FamilyClassMode::kReject,
    const ClassPrivateInstallation* private_class = nullptr,
    ClassFieldInput field_input = ClassFieldInput::kAutomatic);
// Fresh unchanged caller and same-file indexes are admitted by the caller.
// Constructor and every member use the shared family pipeline. Refusal of any
// member refuses this creation by default. Explicit AllowPartial may retain a
// supported prefix/issue tree; no old writer or fabricated body substitutes.
// Definition sites are actual occurrences for this class. Their common CFG
// positions order native members, independently of physical bytecode layout. The enclosing
// evaluation must independently prove their projection before publication.
[[nodiscard]] std::variant<ClassTree, ClassTreeFailure> BuildClassTree(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const analysis::MethodRoleIndex&,
    const analysis::FunctionCreationSites&, const analysis::ClassMethodSites&,
    ClassCreator creator, analysis::OpId creation, RouteInputIdentity,
    const GlobalScope* globals = nullptr,
    const ClassInitializerCall* initializer = nullptr,
    std::span<const ClassDefinitionSite> definitions = {},
    RecoveryMode recovery = RecoveryMode::kCompleteOnly,
    FunctionOwnerId first_owner = {}, const CaptureTree* parent = nullptr,
    ClassPreparation* preparation = nullptr,
    const CaptureStorage* creator_storage = nullptr,
    ClassStaticFields* certified_initializer = nullptr,
    const ClassPrivateInstallation* private_class = nullptr);
struct PrintedClassTree {
  // Each member's positions remain relative to its own byte offset, preserving
  // the existing family source maps without expanding their origin graphs.
  struct Member { std::size_t offset; PrintedFamilyDraft positions; };
  std::vector<Member> members; // Constructor first.
  std::optional<PrintedFunction> initializer;
  std::optional<PrintedFunction> instance_fields;
  std::size_t bytes = 0;
  bool incomplete = false;
  bool approximate = false;
  bool arkts = false;
  bool javascript_only = false;
};
// The caller supplies the unchanged built tree and discards partial output on failure.
[[nodiscard]] std::variant<PrintedClassTree, TreePrintFailure, FamilyPrepareFailure> PrintClassTree(
    const ClassTree&, std::ostream&,
    const GlobalScope* globals = nullptr, std::size_t indent = 0);
}
#endif
