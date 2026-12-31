// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/module_initialization.h"
#include "class_inner_scope.h"
#include "family_writes.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/abc/profile_capabilities.h"
#include "class_tree.h"
#include "class_initializer_file.h"
#include "environment_renewal_binding.h"
#include "lexical_stores.h"
#include "phased_parameter_defaults.h"
#include "parameter_expression_tree.h"

namespace abcd::source {
namespace {
using Error = FamilyWriteError;
// kMethodObject: a literal object site whose METHOD entries are each one
// child edge; methods_ counts the edges still owed at that site.
enum class Barrier : std::uint8_t { kMissing, kFunction, kPrimitiveObject, kPrimitiveArray, kClass, kConsumed, kMethodObject, kDescriptorObject };
using Inputs = std::variant<const FileFamily*, std::span<const FamilyWriteInput>>;
class WriteCheck {
 public:
  WriteCheck(const abc::MetadataIndex& index, Inputs inputs,
      const std::vector<FamilyMember>& trees, const CaptureCells* root_capture, const abc::MethodLookup* lookup = nullptr,
      const ClassRootWriteInput* external = nullptr, const ClassInitializerFamilyRoot* initializer = nullptr)
      : index_(index), inputs_(inputs), members_(trees), root_capture_(root_capture), lookup_(lookup), external_(external), initializer_(initializer) {}
  FamilyWrites Run(const ConstructedFamily& family) {
    Require(family.root == FileFamily::kRoot && family.parents.size() == members_.size(), Error::kOwner);
    parents_ = family.parents;
    Prepare();
    const auto count = offsets_.size();
    Require(members_.size() == count, Error::kOwner);
    for (std::size_t i = 0; i < count; ++i) VerifyOwner(i);
    VerifyRoot();
    for (std::size_t i = 0; i < count; ++i) VerifyMember(i);
    for (std::size_t i = 0; i < count; ++i) VerifyBarriers(i);
    CheckCoverage();
    return {facts_};
  }
  void Prepare(bool incremental = false) {
    const auto count = std::visit([](auto input) -> std::size_t {
      if constexpr (std::is_same_v<decltype(input), const FileFamily*>) return input->members.size();
      else return input.size();
    }, inputs_);
    Require(count && count <= std::numeric_limits<std::uint32_t>::max(), Error::kOwner);
    if (const auto* family = std::get_if<const FileFamily*>(&inputs_))
      Require(count - 1 <= std::numeric_limits<std::uint32_t>::max() - (*family)->first_owner.value, Error::kOwner);
    offsets_.resize(count);
    std::size_t sites = 0;
    for (std::size_t i = 0; i < count; ++i) {
      member_ = {static_cast<std::uint32_t>(i)};
      offsets_[i] = sites;
      // A sealed dynamic plan owns all its internal sites. If attached to
      // a parent, its incoming edge still consumes that parent's barrier.
      if (DynamicMember(i)) continue;
      const auto size = Instructions(Member(i)).size();
      Require(size <= std::numeric_limits<std::size_t>::max() - sites, Error::kResourceLimit);
      sites += size;
    }
    barriers_.resize(sites); signature_.resize(sites); methods_.resize(sites);
    if (incremental) closed_.resize(count);
  }
  void VerifyOwner(std::size_t i) {
    member_ = {static_cast<std::uint32_t>(i)};
    if (const auto* leaf = DynamicMember(i)) {
      const auto& plan = *leaf->function.Dynamic();
      const auto& target = members_[i];
      const auto& tree = target.tree;
      const auto& file = *std::get<const FileFamily*>(inputs_);
      const bool owner = i ? leaf->context && plan.MatchesOwner(*leaf->context) &&
                                 tree.callable == CallableKind::kAsyncArrow
                           : file.members.size() == 1 && !leaf->context &&
                                 (tree.callable == CallableKind::kMethod || tree.callable == CallableKind::kDerivedConstructor) &&
                                 tree.home_object == HomeObjectBinding::kClass &&
                                 tree.strictness == Strictness::kStrict;
      Require(owner && plan.Covers(tree) &&
          target.dynamic.get() == &plan && target.record == plan.Record() &&
          tree.owner == file.Owner(member_) && tree.identity == plan.Identity() &&
          tree.identity.contract == SourceContract::kLanguageSourceV10 &&
          tree.method == plan.Method() &&
          tree.value_revision == plan.Revision() && target.flow.value_revision == plan.Revision() &&
          tree.cfg_revision == plan.Cfg() && target.flow.cfg_revision == plan.Cfg(), Error::kOwner);
      Require(!leaf->function.Storage() && !leaf->function.Defaults() && leaf->children.empty() &&
          leaf->objects.empty() && leaf->classes.empty() && leaf->arrays.empty() &&
          !leaf->class_projection && !leaf->phase_creations && !leaf->object_descriptors &&
          !leaf->object_contexts && !tree.sendable && !tree.concurrent && !tree.phased_defaults &&
          tree.signature.empty() && tree.captures.empty() && tree.closure_captures.empty() &&
          target.carried.empty() && target.source_carried.empty(), Error::kCoverage);
      for (const auto& alias : tree.modules)
        Require(!alias.local && alias.access == ModuleAccess::kReadOnly, Error::kDomain);
      return;
    }
    Require(!members_[i].dynamic, Error::kOwner);
    const auto source = Member(i);
    const auto& graph = Graph(source);
    const auto& tree = members_[i].tree;
    const auto& flow = members_[i].flow;
    const auto end = i + 1 < offsets_.size() ? offsets_[i + 1] : barriers_.size();
    Require(Instructions(source).size() == end - offsets_[i], Error::kOwner);
    std::visit([&](auto input) { Owner(input, tree); }, source.function);
    const auto owner = std::visit([&](auto input) -> FunctionOwnerId {
      if constexpr (std::is_same_v<decltype(input), const FileFamily*>) return input->Owner(member_);
      else return {static_cast<std::uint32_t>(i)};
    }, inputs_);
    Require(tree.owner == owner && tree.value_revision == graph.revision && tree.cfg_revision == graph.cfg_revision &&
        flow.value_revision == graph.revision && flow.cfg_revision == graph.cfg_revision, Error::kOwner);
    CarriedRenewalInput(flow, graph);
  }
  void VerifyRoot() {
    member_ = FileFamily::kRoot; pc_.reset();
    if (const auto* leaf = DynamicMember(0)) {
      const auto& file = *std::get<const FileFamily*>(inputs_);
      Require(!initializer_ && !leaf->incoming && !members_[0].incoming &&
          (parents_.empty() || !parents_[0]) &&
          (!file.root_capture || (root_capture_ && file.root_capture->targets.empty())) &&
          (!root_capture_ || root_capture_->targets.empty()), Error::kCapture);
      if (external_)
        Require(leaf->function.Dynamic()->MatchesOwner(external_->owner), Error::kOwner);
      // Even a binding with no targets certifies its actual class creation.
      if (root_capture_) VerifyRootBinding(leaf->function.Capture());
      return;
    }
    const auto root = Member(0);
    Require(!root.incoming && !members_[0].incoming && (parents_.empty() || !parents_[0]), Error::kCapture);
    if (root_capture_) VerifyRootBinding(Child(root));
    else Require(members_[0].carried.empty() && members_[0].source_carried.empty(), Error::kCapture);
    std::visit([&](auto input) { ClosedRoot(input); }, root.function);
  }
  void VerifyRootBinding(CaptureChild child) {
    Require(external_ && std::holds_alternative<const FileFamily*>(inputs_), Error::kCapture);
    const auto& cells = *root_capture_;
    const auto checked = VerifyClassRootCaptureCells(external_->file, external_->header, index_, external_->lookup,
        external_->creator, child, external_->owner, cells, external_->creator_storage);
    if (const auto* error = std::get_if<CaptureCellFailure>(&checked))
      Fail(*error == CaptureCellError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureCellError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    const auto* file_family = std::get<const FileFamily*>(inputs_);
    if (file_family->root_capture && &*file_family->root_capture != root_capture_) {
      const auto original = VerifyClassRootCaptureCells(external_->file, external_->header, index_, external_->lookup,
          external_->creator, child, external_->owner, *file_family->root_capture, external_->creator_storage);
      if (const auto* error = std::get_if<CaptureCellFailure>(&original))
        Fail(*error == CaptureCellError::kResourceLimit ? Error::kResourceLimit :
            *error == CaptureCellError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    }
    const ClassCaptureAnchor anchor{external_->parent.creation, external_->owner};
    const auto& outside = external_->parent.tree;
    CarriedRenewalInput(outside.flow, external_->creator.Graph());
    const auto& member = members_[0];
    const CaptureTree destination{member.tree, member.flow, member.carried, member.source_carried};
    const auto aliases = VerifyCaptureTree(cells, outside, destination, &anchor);
    if (const auto* error = std::get_if<CaptureTreeError>(&aliases))
      Fail(*error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    CarriedEdge(cells, outside, destination, &anchor);
  }
  void VerifyMember(std::size_t i) {
    member_ = {static_cast<std::uint32_t>(i)}; pc_.reset();
    if (const auto* leaf = DynamicMember(i)) {
      if (i) VerifyLeafCreation(i, *leaf);
      return;
    }
    const auto source = Member(i);
    const auto& target = members_[i];
    const auto instructions = Instructions(source);
    if (i != 0) {
      Require(source.incoming && target.incoming && source.incoming->parent.value < i &&
          (parents_.empty() || (parents_[i] && parents_[i]->function == source.incoming->parent)), Error::kCapture);
      const auto& edge = *source.incoming;
      const auto p = edge.parent.value;
      const auto parent = Member(p);
      const auto child = Child(source);
      const auto checked = std::visit([&](const auto& occurrence) {
        return Capture(parent, child, occurrence, *target.incoming, p);
      }, edge.occurrence);
      if (const auto* normal_child = std::get_if<CaptureFunction>(&source.function);
          normal_child && (!normal_child->input.InitializedModuleReads().empty() || normal_child->input.HasInheritedModules())) {
        const auto* normal_parent = std::get_if<CaptureFunction>(&parent.function);
        const auto* normal_edge = std::get_if<NormalWriteEdge>(&edge.occurrence);
        const auto modules = normal_parent && normal_edge
            ? VerifyInitializedModuleReads(normal_parent->input, normal_edge->site, normal_child->input)
            : Inherited(parent, edge.occurrence, normal_child->input.EntryModules(), normal_child->input.InitializedModuleReads());
        if (const auto* error = std::get_if<FunctionInputError>(&modules))
          Fail(*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit :
              *error == FunctionInputError::kResourceLimit ? Error::kResourceLimit : Error::kOwner);
      }
      if (const auto* phase_child = std::get_if<PhasedFamilyInput>(&source.function);
          phase_child && phase_child->owner && (!phase_child->owner->InitializedModuleReads().empty() ||
              !phase_child->owner->EntryModules().Empty())) {
        const auto* normal_parent = std::get_if<CaptureFunction>(&parent.function);
        const auto* normal_edge = std::get_if<NormalWriteEdge>(&edge.occurrence);
        const auto modules = normal_parent && normal_edge
            ? VerifyInitializedModuleReads(normal_parent->input, normal_edge->site, *phase_child->owner)
            : Inherited(parent, edge.occurrence, phase_child->owner->EntryModules(), phase_child->owner->InitializedModuleReads());
        if (const auto* error = std::get_if<FunctionInputError>(&modules))
          Fail(*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit : Error::kOwner);
      }
      if (const auto* error = std::get_if<CaptureCellFailure>(&checked))
        Fail(*error == CaptureCellError::kResourceLimit ? Error::kResourceLimit :
            *error == CaptureCellError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
      VerifyEdgeTrees(p, target);
    }
    for (const auto& object : source.objects) {
      std::uint32_t methods = 0; bool descriptors = false;
      for (std::size_t key = 0; key < object.buffer.keys.size(); ++key) {
        descriptors |= IsBufferAccessor(object.buffer, key);
        methods += IsBufferMethod(object.buffer, key);
      }
      // Pinned NewAccessorData initializes both slots to undefined: the seed
      // hides no closure. Installed functions still owe their own capture
      // edges; this census does not prove descriptor/source correspondence.
      Require(!descriptors || abc::HasPinnedRuntimeSemantics(target.tree.identity.profile), Error::kCoverage);
      Mark(i, object.site, methods ? Barrier::kMethodObject :
          descriptors ? Barrier::kDescriptorObject : Barrier::kPrimitiveObject);
      methods_[offsets_[i] + object.site.value] = methods;
      const auto* actual = std::get_if<analysis::BufferedObjectCreation>(&instructions[object.site.value].operation);
      Require(actual && actual->literal == object.creation.literal, Error::kCoverage);
      // The retained ReadObjectBuffer result validated every data value; each
      // method entry must be discharged by exactly one child creation edge.
      // It is consumed unchanged, not permission to erase this allocation.
      if (descriptors) ++facts_.descriptor_objects;
      else ++facts_.primitive_objects;
    }
    for (const auto& array : source.arrays) {
      Mark(i, array.site, Barrier::kPrimitiveArray);
      const auto* actual = std::get_if<analysis::BufferedArrayCreation>(&instructions[array.site.value].operation);
      Require(actual && actual->literal == array.creation.literal, Error::kCoverage);
      // The unchanged file reader excludes callable/unsupported elements;
      // independent tree semantics still checks every array constant.
      ++facts_.primitive_arrays;
    }
    { VerifyPhasedDefaultInput(Graph(source), target.tree); }
    if (target.tree.phased_defaults) {
      for (const auto& d : target.tree.phased_defaults->Evidence().defaults)
        for (const auto& commit : d.captures) {
          Require(commit.store.value < instructions.size(), Error::kStore);
          signature_[offsets_[i] + commit.store.value] = 1;
        }
    }
    consumed_.clear();
    Classes(i, source);
    const auto& expressions = target.tree.parameter_expressions;
    if (expressions)
      Require(expressions->Certificate().events.size() == target.tree.signature.size(), Error::kStore);
    for (std::size_t n = 0; n < target.tree.signature.size(); ++n) {
      const auto& placement = target.tree.signature[n];
      Require(std::holds_alternative<CaptureFunction>(source.function), Error::kStore);
      Require(placement.origin.value < target.tree.origins.size(), Error::kStore);
      const auto* origin = std::get_if<OriginalSite>(&target.tree.origins[placement.origin.value]);
      Require(origin && origin->site.value < instructions.size(), Error::kStore);
      // A projected jump or rematerialized literal can share its source
      // instruction with another signature event. Preserve operation identity
      // from the checked certificate, and keep lexical write ownership unique.
      if (expressions) {
        const auto& event = expressions->Certificate().events[n];
        const auto& graph = expressions->Input();
        Require(event.operation == placement.operation && event.parameter == placement.parameter.value &&
            event.operation.value < graph.ops.size(), Error::kStore);
        const auto& op = graph.ops[event.operation.value];
        Require(op.origin.value == placement.origin.value && op.origin.value < graph.origins.size() &&
            graph.origins[op.origin.value].site == origin->site, Error::kStore);
        if (!std::holds_alternative<analysis::LexicalStore>(instructions[origin->site.value].operation) &&
            op.normal == analysis::LanguageEffect::kNone && op.before_throw == analysis::LanguageEffect::kNone &&
            op.exceptional == analysis::ExceptionalCompletion::kImpossible) continue;
      }
      Require(!signature_[offsets_[i] + origin->site.value], Error::kStore);
      signature_[offsets_[i] + origin->site.value] = 1;
    }
    Stores(i);
  }
  void VerifyBarriers(std::size_t i) {
    member_ = {static_cast<std::uint32_t>(i)}; pc_.reset();
    if (!DynamicMember(i)) {
      const auto source = Member(i);
      std::visit([&](auto input) { Barriers(input, i); }, source.function);
    }
    if (!closed_.empty()) closed_[i] = 1;
  }
  void CheckCoverage() {
    for (const auto barrier : barriers_) {
      Require(barrier == Barrier::kMissing || barrier == Barrier::kConsumed, Error::kCoverage);
    }
  }
  std::size_t Count() const { return offsets_.size(); }
  std::size_t Built() const { return members_.size(); }
  template<class Check> void WithScratch(Check check) {
    try {
      check();
    } catch (TreeStructureError error) {
      Fail(error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
          error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    }
    std::vector<analysis::OpId>().swap(consumed_);
  }
  FamilyWriteFacts Facts() const { return facts_; }
 private:
  const FileFamilyMember* DynamicMember(std::size_t i) const {
    const auto* file = std::get_if<const FileFamily*>(&inputs_);
    if (!file) return nullptr;
    Require(i < (*file)->members.size() && (closed_.empty() || !closed_[i]), Error::kOwner);
    const auto& source = (*file)->members[i];
    return source.function.Dynamic() ? &source : nullptr;
  }
  void VerifyEdgeTrees(std::size_t parent, const FamilyMember& target) {
    const auto& outer = members_[parent];
    const CaptureTree parent_tree{outer.tree, outer.flow, outer.carried, outer.source_carried};
    const CaptureTree child_tree{target.tree, target.flow, target.carried, target.source_carried};
    const auto captured = VerifyCaptureTree(*target.incoming, parent_tree, child_tree);
    if (const auto* error = std::get_if<CaptureTreeError>(&captured))
      Fail(*error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    CarriedEdge(*target.incoming, parent_tree, child_tree);
    ++facts_.creations;
  }
  void VerifyLeafCreation(std::size_t i, const FileFamilyMember& source) {
    const auto& target = members_[i];
    Require(source.incoming && source.context && target.incoming, Error::kCapture);
    const auto& edge = *source.incoming;
    const auto p = edge.parent.value;
    const auto* site = source.context->CreationSite();
    const auto& cells = *target.incoming;
    Require(p < i && (parents_.empty() || (parents_[i] && parents_[i]->function == edge.parent)) &&
        site && site->creator == members_[p].tree.method && site->target == target.tree.method &&
        site->pc == cells.original_pc.value_or(edge.creation.offset) &&
        site->resolved.position == edge.creation.target.position && site->creation == edge.creation.creation &&
        site->property == analysis::kNoLiteralProperty && edge.creation.property == site->property &&
        cells.input.bindings.empty() && cells.targets.empty() && cells.deferred.empty() &&
        cells.guarded_slots.empty(), Error::kCapture);
    const auto parent = Member(p);
    const auto child = source.function.Capture();
    const auto checked = edge.phase_operation
        ? Capture(parent, child, PhasedWriteEdge{{*edge.phase_operation, edge.site, edge.creation},
                                               *source.context}, cells, p)
        : Capture(parent, child, NormalWriteEdge{edge.site, edge.creation}, cells, p);
    if (const auto* error = std::get_if<CaptureCellFailure>(&checked))
      Fail(*error == CaptureCellError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureCellError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    VerifyEdgeTrees(p, target);
  }
  void Classes(std::size_t owner, const FamilyWriteInput& source) {
    if (source.classes.empty()) return;
    Require(owner < members_.size(), Error::kCoverage);
    const auto& graph = Graph(source);
    const auto& target = members_[owner];
    // Build one operation-owner index from actual composed ClassExpr bodies.
    // No per-method scan over all class definitions and no detached class receipt.
    std::vector<std::optional<analysis::OpId>> owners;
    owners.resize(graph.ops.size());
    for (const auto& obligation : source.classes) {
      if (obligation.operation != obligation.creation) continue;
      // Rebuild the private capture from the creator proof, independently of the claim.
      const auto creation = obligation.creation;
      Require(creation.value < graph.ops.size() && creation.value < target.flow.expressions.size() &&
          target.flow.expressions[creation.value], Error::kCoverage);
      const auto expression = *target.flow.expressions[creation.value];
      Require(expression.value < target.tree.expressions.size(), Error::kCoverage);
      const auto* node = std::get_if<ClassExpr>(&target.tree.expressions[expression.value].expression);
      Require(node && node->definition, Error::kCoverage);
      const auto& definition = *node->definition;
      if (const auto* phased =
              std::get_if<PhasedFamilyInput>(&source.function)) {
        Require(phased->owner && definition.phase_binding &&
                    definition.phase_point ==
                        ClassCreator{*phased->owner}.Point(creation) &&
                    definition.phase_binding->Matches(*phased->owner, creation),
                Error::kCoverage);
      }
      // This scan certifies the original class barrier, not member bodies.
      // A marked omission never discharges class-internal writes or publication.
      Require(definition.DraftPrepared() && definition.identity == target.tree.identity && definition.creation.creator == target.tree.method &&
          definition.creation.pc == graph.origins[graph.ops[creation.value].origin.value].pc &&
          std::holds_alternative<analysis::ValueClassCreation>(graph.ops[creation.value].operation), Error::kCoverage);
      Require(!owners[creation.value], Error::kCoverage); owners[creation.value] = creation;
      if (const auto* phase = std::get_if<PhasedFamilyInput>(&source.function); phase && phase->owner) {
        if (const auto* proof = ClassCreator{*phase->owner}.PrivateClassAt(creation)) {
          const auto event = proof->Installation().value;
          Require(proof->Matches(graph) && event < owners.size() && !owners[event] &&
              std::holds_alternative<analysis::CreatePrivateNames>(graph.ops[event].operation), Error::kCoverage);
          owners[event] = creation;
        }
      }
      if (definition.initializer) {
        const auto& initializer = *definition.initializer;
        const auto& call = initializer.call;
        Require(definition.initializer_site == call && call.creation == creation &&
            call.method.value < owners.size() && !owners[call.method.value], Error::kCoverage);
        const auto* site = initializer.context.CreationSite();
        // The prepared same-file initializer owns its original method barrier,
        // just as a defined member does. Invocation/body projection is proved
        // by the shared evaluation/tree pipeline, never inferred from layout.
        Require(MatchesInitializerCreation(graph, call.method, target.tree.method, site) &&
            initializer.context.Identity() == target.tree.identity && initializer.Tree().identity == target.tree.identity &&
            initializer.Tree().method == initializer.context.Target(), Error::kCoverage);
        owners[call.method.value] = creation;
      }
      // The stored instance initializer is printed as native fields of this
      // class (class_tree.cc refuses rather than drop it), so it owns its
      // DEFINEMETHOD barrier like the static initializer above.
      if (definition.instance_fields) {
        const auto method = definition.instance_fields->site.method;
        Require(definition.instance_fields->site.creation == creation && method.value < owners.size() &&
            !owners[method.value] && std::holds_alternative<analysis::ValueFunctionCreation>(graph.ops[method.value].operation),
            Error::kCoverage);
        owners[method.value] = creation;
        // Its environment store is consumed by that native syntax, not printed.
        const auto store = definition.instance_fields->site.store;
        Require(store.value < graph.ops.size() && graph.ops[store.value].life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::ValueLexicalStore>(graph.ops[store.value].operation), Error::kStore);
        consumed_.push_back(store);
      }
      for (const auto& member : definition.definitions) {
        Require(member.site.creation == creation, Error::kCoverage);
        const auto methods = member.site.Methods();
        for (std::size_t k = 0; k < methods.size(); ++k) {
          if (!methods[k].operation) continue;
          const auto operation = *methods[k].operation;
          Require(operation.value < owners.size() && !owners[operation.value] &&
              (member.bodies[k] || member.omissions[k]), Error::kCoverage);
          owners[operation.value] = creation;
        }
      }
    }
    for (const auto& obligation : source.classes) {
      Require(obligation.site.value < graph.input.sites.size() &&
          graph.input.sites[obligation.site.value] == obligation.operation &&
          obligation.operation.value < owners.size() && owners[obligation.operation.value] == obligation.creation,
          Error::kCoverage);
      if (obligation.operation != obligation.creation) {
        const auto* method = std::get_if<analysis::ValueFunctionCreation>(&graph.ops[obligation.operation.value].operation);
        Require((method && method->kind == analysis::CreationKind::kMethod) ||
            std::holds_alternative<analysis::CreatePrivateNames>(graph.ops[obligation.operation.value].operation),
            Error::kCoverage);
      }
      Mark(owner, obligation.site, Barrier::kClass);
    }
  }
  // A phased parent certifies only its own creation-time slot set; the child
  // must carry exactly that set and premises naming this creation.
  std::variant<std::uint64_t, FunctionInputError> Inherited(const FamilyWriteInput& parent,
      const std::variant<NormalWriteEdge, PhasedWriteEdge>& occurrence,
      const ModuleSlotSet& child_entry, std::span<const InputModuleRead> premises) {
    const auto* phased = std::get_if<PhasedFamilyInput>(&parent.function);
    const auto* edge = std::get_if<PhasedWriteEdge>(&occurrence);
    Require(phased && phased->owner && edge, Error::kOwner);
    // Original creation identity comes from the actual edge context (async
    // bodies are normalized; working offsets are not original PCs).
    const auto [creator, pc] = InheritedModuleInput::Origin(edge->owner);
    Require(creator == phased->function.Target(), Error::kOwner);
    return VerifyInheritedModuleReads(phased->owner->InitializedModulesBefore(edge->creation.instruction),
        creator, pc, child_entry, premises);
  }
  FamilyWriteInput Member(std::size_t i) const {
    Require(closed_.empty() || (i < closed_.size() && !closed_[i]), Error::kOwner);
    if (const auto* file = std::get_if<const FileFamily*>(&inputs_)) {
      const auto& member = (*file)->members[i];
      Require(!member.function.Dynamic(), Error::kOwner);
      std::optional<FamilyWriteEdge> edge;
      if (member.incoming) {
        const auto& incoming = *member.incoming;
        if (incoming.phase_operation) {
          Require(member.context.has_value(), Error::kOwner);
          edge.emplace(FamilyWriteEdge{incoming.parent, PhasedWriteEdge{
              {*incoming.phase_operation, incoming.site, incoming.creation}, *member.context}});
        } else edge.emplace(FamilyWriteEdge{incoming.parent, NormalWriteEdge{incoming.site, incoming.creation}});
      }
      if (const auto* phase = member.function.Phase()) {
        Require(lookup_ != nullptr, Error::kOwner);
        return {
            PhasedFamilyInput{phase->Phases(), phase->Body(), phase->Locals(),
                              *lookup_, phase, member.function.Storage()},
            edge, member.objects, member.classes, member.arrays};
      }
      return {member.function.NormalCapture(), edge, member.objects, member.classes, member.arrays};
    }
    return std::get<std::span<const FamilyWriteInput>>(inputs_)[i];
  }
  static std::span<const analysis::SemanticInstruction> Instructions(const FamilyWriteInput& source) {
    return std::visit([](auto input) -> std::span<const analysis::SemanticInstruction> {
      if constexpr (std::is_same_v<decltype(input), CaptureFunction>) return input.input.Input().instructions;
      else return input.function.TreeInput(input.body).input.flow.instructions;
    }, source.function);
  }
  static const analysis::ValueProgram& Graph(const FamilyWriteInput& source) {
    return std::visit([](auto input) -> const analysis::ValueProgram& {
      if constexpr (std::is_same_v<decltype(input), CaptureFunction>) return input.values.graph;
      else return input.function.Graph();
    }, source.function);
  }
  void Owner(CaptureFunction source, const FunctionTree& tree) {
    const auto& input = source.input; const auto& values = source.values;
    Require(input.Mode() == InputCaptureMode::kConditional && values.identity == input.Identity() &&
        values.capture_mode == input.Mode() && values.record == input.Record() &&
        tree.identity == input.Identity() && values.method == input.Method() && tree.method == input.Method(), Error::kOwner);
    Require(input.Proof().closure_writes == analysis::ClosureWrites::kLanguage, Error::kDomain);
    SendableFunction(input.SendableFunction(), tree);
  }
  void Owner(PhasedFamilyInput source, const FunctionTree& tree) {
    if (source.function.Graph().environment_renewal) {
      VerifyRenewalTopologyInput(source.function.Graph());
    }
    Require(tree.identity == source.function.Identity() && tree.method == source.function.Target(), Error::kOwner);
    Require(source.locals.writes == analysis::ClosureWrites::kLanguage, Error::kDomain);
    SendableFunction(source.owner ? source.owner->SendableFunction() : std::nullopt, tree);
  }
  void SendableFunction(const std::optional<SendableDirective>& expected, const FunctionTree& tree) {
    const auto actual = tree.sendable && !tree.sendable->literal ? tree.sendable : std::nullopt;
    Require(actual == expected, Error::kOwner);
  }
  void InheritedModules(ClassCreator creator, const FunctionContext& owner,
                        const ModuleSlotSet& entry, std::span<const InputModuleRead> reads) {
    Require(creator.Phase(), Error::kOwner);
    const auto [method, pc] = InheritedModuleInput::Origin(owner);
    Require(method == creator.Method(), Error::kOwner);
    const auto site = creator.Site(owner);
    Require(site.has_value(), Error::kOwner);
    const auto checked =
        VerifyInheritedModuleReads(creator.Phase()->InitializedModulesBefore(*site),
                                   method, pc, entry, reads);
    if (const auto* error = std::get_if<FunctionInputError>(&checked))
      Fail(*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit
                                                    : Error::kOwner);
  }
  void InitializerRoot(abc::EntityOffset method) {
    const auto& root = members_.front().tree;
    Require(root.class_scope.get() == &initializer_->scope &&
        initializer_->scope.Owner().family == 0 && initializer_->scope.Owner().member == 0 &&
        initializer_->context.Target() == method &&
        initializer_->scope.Creator() == initializer_->creator.Method(), Error::kCapture);
    VerifyClassInnerScope(root);

  }
  void ClosedRoot(CaptureFunction source) {
    if (initializer_) InitializerRoot(source.input.Method());
    else Require(root_capture_ || CaptureChild(source).Input().Captures().empty(), Error::kCapture);
    if (const auto* family = std::get_if<const FileFamily*>(&inputs_); family && (*family)->root_modules) {
      const auto& parent = *(*family)->root_modules;
      const auto check = VerifyInitializedModuleReads(parent.parent, parent.creation, source.input);
      if (const auto* error = std::get_if<FunctionInputError>(&check))
        Fail(*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit : Error::kOwner);
    } else if (external_ && external_->creator.Phase()) {
      InheritedModules(external_->creator, external_->owner, source.input.EntryModules(),
                       source.input.InitializedModuleReads());
    } else if (initializer_ && initializer_->creator.Phase()) {
      InheritedModules(initializer_->creator, initializer_->context, source.input.EntryModules(),
                       source.input.InitializedModuleReads());
    } else
      Require(source.input.InitializedModuleReads().empty() &&
                  !source.input.HasInheritedModules(),
              Error::kOwner);
  }
  void ClosedRoot(PhasedFamilyInput source) {
    if (initializer_) {
      Require(source.owner && source.owner->MatchesOwner(initializer_->context), Error::kOwner);
      InitializerRoot(source.function.Target());
    }
    if (const auto* family = std::get_if<const FileFamily*>(&inputs_); family && (*family)->root_modules) {
      Require(source.owner != nullptr, Error::kOwner);
      const auto& parent = *(*family)->root_modules;
      const auto check = VerifyInitializedModuleReads(parent.parent, parent.creation, *source.owner);
      if (const auto* error = std::get_if<FunctionInputError>(&check))
        Fail(*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit : Error::kOwner);
    } else if (external_ && external_->creator.Phase()) {
      Require(source.owner != nullptr, Error::kOwner);
      InheritedModules(external_->creator, external_->owner, source.owner->EntryModules(),
                       source.owner->InitializedModuleReads());
    } else if (initializer_ && initializer_->creator.Phase()) {
      InheritedModules(initializer_->creator, initializer_->context, source.owner->EntryModules(),
                       source.owner->InitializedModuleReads());
    } else if (source.owner && source.owner->IsModuleEntry()) {
      // The module entry proves its own local-load premises over its exception
      // flow. Recompute them independently and require the exact same facts.
      const auto& input = source.function.TreeInput(source.body).input;
      auto proved = analysis::ProveEntryModuleLoads(input.flow);
      if (const auto* error = std::get_if<analysis::ModuleInitializationError>(&proved))
        Fail(*error == analysis::ModuleInitializationError::kWorkLimit ? Error::kWorkLimit :
             *error == analysis::ModuleInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kOwner);
      const auto& facts = std::get<std::vector<analysis::LanguageLoadFact>>(proved);
      const auto& premises = input.proof.initialized_modules;
      Require(facts.size() == premises.size() && source.owner->InitializedModuleReads().empty() &&
          source.owner->EntryModules().Empty(), Error::kOwner);
      for (std::size_t i = 0; i < facts.size(); ++i) {
        Require(facts[i].instruction == premises[i].instruction, Error::kOwner);
      }
    } else
      Require(source.function.TreeInput(source.body)
                      .input.proof.initialized_modules.empty() &&
                  (!source.owner ||
                   (source.owner->InitializedModuleReads().empty() &&
                    source.owner->EntryModules().Empty())),
              Error::kOwner);
    if (initializer_) return;  // Its incoming cells were checked by the sealed initializer scope.
    if (source.storage) Require(root_capture_ || source.storage->uses.empty(), Error::kCapture);
    for (const auto& binding : source.function.TreeInput(source.body).input.environments.bindings) {
      Require(root_capture_ || !std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment), Error::kCapture);
    }
  }
  CaptureChild Child(const FamilyWriteInput& source) const {
    if (const auto* normal = std::get_if<CaptureFunction>(&source.function)) return *normal;
    const auto& phase = std::get<PhasedFamilyInput>(source.function);
    Require(phase.owner && &phase.owner->Phases() == &phase.function &&
        &phase.owner->Body() == &phase.body && &phase.owner->Locals() == &phase.locals, Error::kOwner);
    return CaptureChild{*phase.owner, phase.storage};
  }
  std::variant<std::uint64_t, CaptureCellFailure> Capture(const FamilyWriteInput& source, CaptureChild child,
      const NormalWriteEdge& edge, const CaptureCells& cells, std::size_t parent) {
    const auto* normal = std::get_if<CaptureFunction>(&source.function);
    Require(normal != nullptr, Error::kCapture);
    if (edge.creation.property != analysis::kNoLiteralProperty) MarkMethod(parent, edge.site);
    else Mark(parent, edge.site, Barrier::kFunction);
    return VerifyCaptureCells(index_, *normal, child, edge.site, edge.creation, cells);
  }
  std::variant<std::uint64_t, CaptureCellFailure> Capture(const FamilyWriteInput& source, CaptureChild child,
      const PhasedWriteEdge& edge, const CaptureCells& cells, std::size_t parent) {
    const auto* phase = std::get_if<PhasedFamilyInput>(&source.function);
    Require(phase != nullptr, Error::kCapture);
    if (edge.creation.binding.property != analysis::kNoLiteralProperty) MarkMethod(parent, edge.creation.instruction);
    else Mark(parent, edge.creation.instruction, Barrier::kFunction);
    return VerifyPhasedCaptureCells(index_, phase->lookup, phase->function, phase->body,
        phase->locals, edge.creation, child, edge.owner, cells, phase->storage ? &phase->storage->cells : nullptr);
  }
  void Consume(std::size_t owner, analysis::InstructionId site) {
    const auto instructions = Instructions(Member(owner));
    Require(site.value < instructions.size(), Error::kCoverage); pc_ = instructions[site.value].pc;
    auto& barrier = barriers_[offsets_[owner] + site.value];
    Require(barrier == Barrier::kFunction || barrier == Barrier::kPrimitiveObject ||
        barrier == Barrier::kPrimitiveArray || barrier == Barrier::kClass || barrier == Barrier::kDescriptorObject ||
        (barrier == Barrier::kMethodObject && methods_[offsets_[owner] + site.value] == 0), Error::kCoverage);
    barrier = Barrier::kConsumed;
  }
  void Barriers(CaptureFunction source, std::size_t owner) {
    for (const auto site : source.input.Children()) Consume(owner, site);
  }
  void Barriers(PhasedFamilyInput source, std::size_t owner) {
    // Recheck coverage on the same immutable reachability as family discovery.
    const auto& graph = source.function.Graph();
    for (std::uint32_t i = 0; i < graph.input.sites.size(); ++i) {
      if (IsPhasedCreationBarrier(graph, {i})) Consume(owner, {i});
    }
  }
  void CarriedRenewalInput(const TreeFlow& flow, const analysis::ValueProgram& graph) const {
    const auto* original = flow.original ? flow.original->environment_renewal.get() : nullptr;
    const auto* input = graph.environment_renewal.get();
    if ((input && !input->proof.carries.empty()) ||
        (original && !original->proof.carries.empty()))
      Require(flow.original && input && original == input &&
          flow.original->carried_slots.size() == input->proof.carries.size(), Error::kCapture);
  }
  void CarriedEdge(const CaptureCells& cells, CaptureTree parent, CaptureTree child,
                   const ClassCaptureAnchor* anchor = nullptr) {
    const auto checked = VerifyCarriedCaptures(cells, parent, child, anchor);
    if (const auto* error = std::get_if<CaptureTreeError>(&checked))
      Fail(*error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit : Error::kCapture);
    const auto& cost = std::get<TreeStorage>(checked);
  }
  // Discovery's cell plan may precede descendant demands. The store verifier
  // joins it to the final tree by original operation and lexical storage;
  // never substitute a plan-local CellId for the final binding identity.
  void Stores(std::size_t owner) {
    const auto source = Member(owner);
    const auto& target = members_[owner];
    const auto signature = std::span<const std::uint8_t>(signature_).subspan(
        offsets_[owner], Instructions(source).size());
    std::sort(consumed_.begin(), consumed_.end(), [](auto a, auto b) { return a.value < b.value; });
    for (std::size_t k = 1; k < consumed_.size(); ++k) Require(consumed_[k - 1].value != consumed_[k].value, Error::kStore);
    const auto checked = std::visit([&](auto input) {
      if constexpr (std::is_same_v<decltype(input), CaptureFunction>)
        return VerifyLexicalStores(NormalStoreInput{input.input}, input.values.graph,
            input.values.cells ? &*input.values.cells : nullptr, {target.tree, target.flow}, signature, consumed_);
      else return VerifyLexicalStores(PhasedStoreInput{input.function, input.body}, input.function.Graph(),
          input.function.Cells(), {target.tree, target.flow}, signature, consumed_);
    }, source.function);
    if (const auto* error = std::get_if<LexicalStoreFailure>(&checked)) {
      pc_ = error->pc;
      switch (error->kind) {
        case LexicalStoreError::kOwner: Fail(Error::kOwner);
        case LexicalStoreError::kCoverage: Fail(Error::kCoverage);
        case LexicalStoreError::kDomain: Fail(Error::kDomain);
        case LexicalStoreError::kStore: Fail(Error::kStore);
        case LexicalStoreError::kResourceLimit: Fail(Error::kResourceLimit);
        case LexicalStoreError::kWorkLimit: Fail(Error::kWorkLimit);
      }
    }
    const auto& stores = std::get<LexicalStores>(checked);

    facts_.stores += stores.stores; facts_.captured_stores += stores.captured;
    facts_.signature_stores += stores.signature;
  }
  void Mark(std::size_t owner, analysis::InstructionId site, Barrier proof) {
    pc_.reset(); const auto instructions = Instructions(Member(owner));
    Require(site.value < instructions.size(), Error::kCoverage);
    pc_ = instructions[site.value].pc;
    auto& slot = barriers_[offsets_[owner] + site.value];
    Require(slot == Barrier::kMissing, Error::kCoverage); slot = proof;
  }
  void MarkMethod(std::size_t owner, analysis::InstructionId site) {
    pc_.reset(); const auto instructions = Instructions(Member(owner));
    Require(site.value < instructions.size(), Error::kCoverage);
    pc_ = instructions[site.value].pc;
    const auto at = offsets_[owner] + site.value;
    Require(barriers_[at] == Barrier::kMethodObject && methods_[at] > 0, Error::kCoverage);
    --methods_[at];
  }
  [[noreturn]] void Fail(Error error) const { throw FamilyWriteFailure{error, member_, pc_}; }
  void Require(bool ok, Error error) const { if (!ok) Fail(error); }
  const abc::MetadataIndex& index_;
  Inputs inputs_;
  const std::vector<FamilyMember>& members_;
  const CaptureCells* root_capture_;
  std::span<const std::optional<FamilyParent>> parents_;

  const abc::MethodLookup* lookup_;
  const ClassRootWriteInput* external_;
  const ClassInitializerFamilyRoot* initializer_;
  FamilyId member_{0};
  std::optional<abc::CodeOffset> pc_;
  FamilyWriteFacts facts_;
  std::vector<std::size_t> offsets_;
  std::vector<Barrier> barriers_;
  std::vector<std::uint32_t> methods_;
  std::vector<std::uint8_t> signature_;
  std::vector<std::uint8_t> closed_;
  std::vector<analysis::OpId> consumed_;  // Current member's class-consumed stores.
};
}  // namespace
struct FamilyWriteCheck::State {
  WriteCheck writes;
  std::size_t checked = 0;
  std::size_t closed = 0;
};
FamilyWriteCheck::FamilyWriteCheck(const abc::MetadataIndex& index, const FileFamily& family,
    const std::vector<FamilyMember>& members,
    const abc::MethodLookup* lookup, const ClassRootWriteInput* external) {

  state_.reset(new State{WriteCheck(index, &family, members,
      family.root_capture ? &*family.root_capture : nullptr, lookup, external)});
  state_->writes.Prepare(true);
}
FamilyWriteCheck::~FamilyWriteCheck() {
  state_.reset();
}
void FamilyWriteCheck::Check(FamilyId id) {
  auto& writes = state_->writes;
  if (id.value != state_->checked || id.value >= writes.Built() || id.value >= writes.Count())
    throw FamilyWriteFailure{Error::kOwner, id, {}};
  writes.WithScratch([&] {
    writes.VerifyOwner(id.value);
    if (id == FileFamily::kRoot) writes.VerifyRoot();
    writes.VerifyMember(id.value);
  });
  ++state_->checked;
}
void FamilyWriteCheck::Close(FamilyId id) {
  if (id.value >= state_->checked) throw FamilyWriteFailure{Error::kOwner, id, {}};
  auto& writes = state_->writes;
  writes.WithScratch([&] { writes.VerifyBarriers(id.value); });
  ++state_->closed;
}
FamilyWriteFacts FamilyWriteCheck::Finish() {
  if (state_->closed != state_->writes.Count())
    throw FamilyWriteFailure{Error::kCoverage, FileFamily::kRoot, {}};
  auto& writes = state_->writes;
  writes.WithScratch([&] { writes.CheckCoverage(); });
  return writes.Facts();
}
std::variant<FamilyWrites, FamilyWriteFailure> VerifyFamilyWrites(
    const abc::MetadataIndex& index, const FileFamily& inputs,
    const ConstructedFamily& trees, const abc::MethodLookup* lookup,
    const ClassRootWriteInput* external, const ClassInitializerFamilyRoot* initializer) {
  try {
    if (inputs.root_capture && !trees.root_capture) return FamilyWriteFailure{Error::kCapture, FileFamily::kRoot, {}};
    return WriteCheck(index, &inputs, trees.members, trees.root_capture ? &*trees.root_capture : nullptr, lookup, external, initializer).Run(trees);
  } catch (const FamilyWriteFailure& failure) { return failure;
  } catch (TreeStructureError error) {
    return FamilyWriteFailure{error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
        error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kCapture, FileFamily::kRoot, {}};
  } catch (const std::bad_alloc&) { return FamilyWriteFailure{Error::kResourceLimit, {0}, {}};
  } catch (const std::length_error&) { return FamilyWriteFailure{Error::kResourceLimit, {0}, {}}; }
}
std::variant<FamilyWrites, FamilyWriteFailure> VerifyFamilyWrites(
    const abc::MetadataIndex& index, std::span<const FamilyWriteInput> inputs,
    const ConstructedFamily& trees) {
  try { return WriteCheck(index, inputs, trees.members, trees.root_capture ? &*trees.root_capture : nullptr).Run(trees);
  } catch (const FamilyWriteFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyWriteFailure{Error::kResourceLimit, {0}, {}};
  } catch (const std::length_error&) { return FamilyWriteFailure{Error::kResourceLimit, {0}, {}}; }
}
}  // namespace abcd::source
