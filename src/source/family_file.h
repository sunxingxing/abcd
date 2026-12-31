// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FAMILY_FILE_H_
#define ABCD_SOURCE_FAMILY_FILE_H_

#include "capture_evaluation.h"
#include "class_creator.h"
#include "class_initializer_file.h"
#include "creation_tree_context.h"
#include "family_function.h"
#include "function_family.h"
#include "function_file.h"
#include "object_buffer.h"
#include "object_descriptor_file.h"
#include "phased_creations.h"
#include "record_array.h"
#include "abcd/source/sendable_failure.h"

namespace abcd::source {
[[nodiscard]] IteratorSurface SelectIteratorSurface(const GlobalScope*);
enum class ClassTreeError : std::uint8_t;
// Record-owned analysis input. Native source placement still needs a checked
// destination enclosure.
struct FamilyModuleInput {
  const RecordModuleContext* context = nullptr;
  ModuleOwnerId owner{};
  FamilySourceDestination destination = FamilySourceDestination::kUnspecified;
  IteratorSurface iterator_surface = IteratorSurface::kNative;
  LexicalBindingMode lexical_bindings = LexicalBindingMode::kStrict;
  std::optional<SendableModuleSlots> sendable_slots;
};
[[nodiscard]] FamilyModuleInput FamilyReadInput(const GlobalScope*, FamilyModuleInput = {});
struct FamilyCreation {
  FamilyId parent;
  analysis::InstructionId site;
  analysis::CreationBinding creation;
  CaptureCells cells;
  std::optional<analysis::OpId> phase_operation;
};
struct FamilyObject {
  analysis::InstructionId site;
  analysis::BufferedObjectCreation creation;
  // Typed literal evidence, not permission to erase allocation or its input
  // barrier. Accessor seeds hide no closures under the pinned runtime, but
  // still require the descriptor plan and later source/action correspondence;
  // their write-domain census never treats them as primitive source data.
  ObjectBuffer buffer;
};
struct FamilyArray {
  analysis::InstructionId site;
  analysis::BufferedArrayCreation creation;
  // Retain primitive-only evidence without removing the allocation/barrier.
  BufferedArray buffer;
};
// An original class barrier delegated to the class tree, not a discharged
// closure edge. Unprepared creators retain them up to the typed preparation
// gate; only complete ClassTree/barrier evidence can discharge publication.
struct FamilyClassObligation {
  analysis::InstructionId site;
  analysis::OpId operation;
  analysis::OpId creation;
};
enum class ClassRootBinding : std::uint8_t { kBind, kRequirements };
enum class FamilyClassMode : std::uint8_t { kReject, kRetainRoot, kRetainDescendants };
struct FileFamilyMember {
  FamilyFunction function;
  // The root context is owned by PreparedFamily; input retains its occurrence
  // stamp when supplied. Children own their actual occurrence context here.
  std::optional<FunctionContext> context;
  std::optional<FamilyCreation> incoming;
  std::vector<FunctionBinding> children;
  std::vector<FamilyObject> objects;
  std::optional<PhasedCreations> phase_creations;
  std::optional<ClassProjection> class_projection;
  std::vector<FamilyClassObligation> classes;
  std::vector<FamilyArray> arrays;
  // One method-local object installation/descriptor plan. It prepares method
  // occurrences only; source constants and barrier publication remain checked.
  std::optional<ObjectDescriptorPlan> object_descriptors;
  std::optional<ObjectCreationContexts> object_contexts;
  // This occurrence keeps the module record or a clone with its Sendable head.
  bool module_sendable_head = false;
  // Physical bounds at invocation, inherited only through checked capture edges.
  analysis::EntryFrameCount entry_frames;
};
struct FileFamily {
  // Preorder, root at kRoot. FamilyId indexes occurrences; syntax owners live
  // in a caller-reserved contiguous namespace, never a method-entity namespace.
  static constexpr FamilyId kRoot{0};
  std::vector<FileFamilyMember> members;
  // External class/function creator is borrowed through immediate tree/write
  // verification only. PreparedFamily never retains this reference.
  std::optional<ParentModuleInput> root_modules;
  FunctionOwnerId first_owner{};
  // Borrowed same-file indexes survive synchronous family preparation/build.
  const analysis::MethodRoleIndex* class_roles = nullptr;
  const analysis::FunctionCreationSites* class_functions = nullptr;
  const analysis::ClassMethodSites* class_sites = nullptr;
  std::uint64_t next_class_owner = 0;
  // External root binding owns its cell evidence. It is not an intra-family
  // FunctionExpr edge and does not discharge source visibility or write checks.
  std::optional<CaptureCells> root_capture;
  FamilySourceDestination destination = FamilySourceDestination::kUnspecified;
  LexicalBindingMode lexical_bindings = LexicalBindingMode::kStrict;
  // Owned proof for this family and class families born from its actual sites.
  std::optional<SendableModuleSlots> sendable_slots;
  // Reader/tree/write entry points verify the complete range before mapping.
  [[nodiscard]] FunctionOwnerId Owner(FamilyId member) const {
    return {first_owner.value + member.value};
  }
};
enum class FamilyFileError : std::uint8_t {
  kMethod, kCreation, kOccurrence, kRecursiveCreation, kResourceLimit, kWorkLimit, kUnsupportedFlow
};
struct FamilyTreeFailure;
struct FamilyFileFailure {
  std::variant<FamilyFileError, FunctionFileFailure, CreationContextFailure,
      CaptureCellFailure, CaptureEvaluationFailure, BodyEmitFailure, PhasedFileFailure, PhasedCreationFailure,
      ClassInitializerError, BufferedArrayError, abc::MetadataError, abc::LiteralFailure,
      ClassInitializerReadFailure, ClassSelfError, ClassSelfOrderError, ObjectDescriptorReadFailure> cause;
  std::optional<abc::EntityOffset> method;
  std::optional<abc::EntityOffset> parent;
  std::optional<abc::CodeOffset> creation_pc;
  // Requested root, retained while method/parent follow actual DFS occurrences.
  // This binds a descendant input refusal to its containing family; it grants
  // neither a child body nor permission to ignore other failure categories.
  std::optional<abc::EntityOffset> root;
  std::optional<FamilyCreationEvidence> family_creation;
  std::optional<ClassSelfInitializationDiagnostic> class_self_initialization;
  std::variant<std::monostate, analysis::CreationError, analysis::CreationBindingError,
      abc::MethodTargetError, abc::MetadataError, abc::MethodAttributeError,
      ClassContextError, abc::LiteralFailure, abc::ClassBufferError, ClassTreeError, SendableFailure> creation_cause;
  std::shared_ptr<const FamilyTreeFailure> later_body;

};
// Reads the complete supported creation family, using an explicit DFS stack
// and active-method index. No C++ recursion, per-edge metadata scan, guessed
// child, ignored failed body, or sharing of mutable state between occurrences.
// A template cycle is a typed refusal pending shared-template/SCC lowering;
// runtime recursion through captured values is not such a cycle.
// File, indexes and context are borrowed. Discovery passes legacy limits to
// each child independently. No capacity census runs at the family handoff.
// Optional root owner is checked and stamped before input verification. Each
// child's context is resolved before its input. Ownerless diagnostic callers
// do not gain initialized receiver or publication permissions.
// Phase roots require an actual owner; phase descendants retain their own
// original/working owners. Descendant storage demand forwards through members
// with no direct lexical access. A class root can bind those cells only when
// its genuine normal root_creator is supplied; absent/outward owners refuse.
// Root capture evidence is owned, not a fictional intra-family creation edge.
// Tree/write consumers still require external AST and visibility integration.
// Result remains conditional: no root enclosure, transitive-write certificate,
// complete AST, source text or executable receipt is produced here.
// The record loader can supply its verified module entry separately when the
// root is read by the normal path without a phased FunctionContext.
[[nodiscard]] std::variant<FileFamily, FamilyFileFailure> ReadFunctionFamily(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, abc::MethodPosition root,
    RouteInputIdentity identity,
    const RecordModuleContext* modules = nullptr,
    const FunctionContext* owner = nullptr, ModuleOwnerId module_owner = {},
    FamilyClassMode classes = FamilyClassMode::kReject,
    const ParentModuleInput* root_modules = nullptr,
    FunctionOwnerId first_owner = {}, ClassCreator root_creator = nullptr,
    const analysis::ClassMethodSites* class_sites = nullptr,
    const CaptureStorage* root_storage = nullptr,
    ClassRootBinding root_binding = ClassRootBinding::kBind,
    FamilySourceDestination destination = FamilySourceDestination::kUnspecified,
    IteratorSurface iterator_surface = IteratorSurface::kNative,
    LexicalBindingMode lexical_bindings = LexicalBindingMode::kStrict,
    const SendableModuleSlots* sendable_slots = nullptr,
    const ClassPrivateInstallation* private_class = nullptr,
    PrivateEntryAttempt* private_entry = nullptr,
    std::optional<abc::MethodPosition> module_entry = {},
    const ClassPrivateFieldSites* template_fields = {}, EntryFrameAttempt* entry_frame = nullptr);
}  // namespace abcd::source
#endif
