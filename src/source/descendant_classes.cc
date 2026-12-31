// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "descendant_classes.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include "class_family_inputs.h"
#include "module_aliases.h"
#include "tree_constants.h"
namespace abcd::source {
std::variant<std::vector<DeferredCellInitialization>, FamilyTreeError>
CollectRecordEntryDeferredCells(const FileFamily* family, const CreatorClasses& classes) try {
  using E = FamilyTreeError;
  std::vector<DeferredCellInitialization> result;
  const auto use = [&](std::span<const DeferredCellInitialization> rows) {
    result.insert(result.end(), rows.begin(), rows.end());
  };
  if (family && !family->members.empty()) for (const auto& child : family->members.front().children) {
    if (child.child.value <= family->first_owner.value) throw E::kContext;
    const auto index = child.child.value - family->first_owner.value;
    if (index >= family->members.size()) throw E::kContext;
    const auto& incoming = family->members[index].incoming;
    if (!incoming || incoming->parent != FileFamily::kRoot) throw E::kContext;
    use(incoming->cells.deferred);
  }
  for (const auto& task : classes.tasks) {
    if (!task.preparation) throw E::kContext;
    if (const auto* shared = task.preparation->shared_members)
      if (const auto& capture = shared->initializer_family.root_capture)
        use(capture->deferred);
    for (const auto& body : task.preparation->MemberBodies()) {
      if (const auto* prepared = std::get_if<FamilyPreparation>(&body))
        if (const auto* captures = prepared->RootCapture()) use(captures->deferred);
    }
  }
  return result;
} catch (FamilyTreeError error) { return error;
} catch (const std::bad_alloc&) { return FamilyTreeError::kResourceLimit;
} catch (const std::length_error&) { return FamilyTreeError::kResourceLimit; }

namespace {
class Preparation {
 public:
  Preparation(const corpus::AbcFile& f,const abc::Header& h,const abc::MetadataIndex& i,
      const abc::MethodLookup& l,const FileFamily& family,const GlobalScope* globals,
      RecoveryMode recovery)
      : file(f),header(h),index(i),lookup(l),family(family),globals(globals),recovery(recovery) {}
  FamilyId owner{};
  std::optional<analysis::OpId> operation;
  [[noreturn]] void Fail(FamilyCreationCheck check,
                        decltype(FamilyFileFailure::creation_cause) leaf = {},
                        const FunctionInputFailure* input = nullptr) const {
    const auto& function=family.members[owner.value].function;
    FamilyFileFailure cause{FamilyFileError::kCreation,function.Method()};
    FamilyCreationEvidence evidence{check,operation ? OperationLocation(function.Graph(),*operation,function.Method()):TreeLocation{}};
    evidence.location.method=function.Method(); evidence.occurrence=FamilyOccurrenceId{owner.value};
    evidence.root=family.members.front().function.Method();evidence.projected_class=operation;
    if(operation && operation->value<function.Graph().ops.size()){
      const auto& op=function.Graph().ops[operation->value];
      if(op.origin.value<function.Graph().origins.size())evidence.instruction=analysis::InstructionId{function.Graph().origins[op.origin.value].site.value};
      if(const auto* created=std::get_if<analysis::ValueClassCreation>(&op.operation)){
        evidence.kind=FamilyCreationKind::kClass;evidence.constructor=created->constructor;evidence.literal=created->literal;
      }
    }
    if(const auto& incoming=family.members[owner.value].incoming;incoming){
      const auto& creator=family.members[incoming->parent.value].function;
      const auto& graph=creator.Graph();
      if(incoming->site.value<graph.input.sites.size() && graph.input.sites[incoming->site.value])
        evidence.descendant_source=OperationLocation(graph,*graph.input.sites[incoming->site.value],creator.Method());
    }
    cause.family_creation=evidence;cause.root=evidence.root;cause.creation_pc=evidence.location.pc;
    cause.creation_cause=std::move(leaf);
    if (input) {
      // The existing file-error carrier owns the rejected input. Keep its
      // method separate from the creator and its slot witness unchanged.
      cause.cause = FunctionFileFailure{*input};
      cause.method = input->method;
      cause.parent = evidence.location.method;
    }
    throw FamilyTreeFailure{owner,std::move(cause)};
  }
  void Require(bool b,FamilyCreationCheck c) const {if(!b)Fail(c);}
  template<class T> void Reserve(std::vector<T>& v,std::size_t n){v.reserve(n);}
  template<class E> [[noreturn]] void Error(const E& e) {
    if constexpr(std::is_same_v<E,FamilyTreeFailure>) throw e;
    else if constexpr(std::is_same_v<E,CreatorClassFailure>){if(e.operation) operation=e.operation;Error(e.cause);}
    else if constexpr(requires{std::variant_size<E>::value;}) std::visit([&](const auto& x){Error(x);},e);
    else if constexpr(std::is_same_v<E,FamilyPrepareFailure>) Error(e.cause);
    else if constexpr(std::is_constructible_v<decltype(FamilyTreeFailure::cause),E>) throw FamilyTreeFailure{owner,e};
    else if constexpr(std::is_constructible_v<decltype(FamilyFileFailure::cause),E>)
      throw FamilyTreeFailure{owner,FamilyFileFailure{e,family.members[owner.value].function.Method()}};
    else if constexpr(std::is_same_v<E,SendableFailure>) Fail(FamilyCreationCheck::kClassPreparationInput, e);
    else if constexpr(std::is_same_v<E,FunctionInputFailure>){
      Resources(e);
      Fail(FamilyCreationCheck::kClassPreparationInput, {}, &e);
    }
    else if constexpr(requires{e.error;})Error(e.error);
    else if constexpr(requires{e.cause;})Error(e.cause);
    else {
      if constexpr(std::is_enum_v<E>) {
        if constexpr(requires{E::kResourceLimit;})if(e==E::kResourceLimit)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
        if constexpr(requires{E::kWorkLimit;})if(e==E::kWorkLimit)throw FamilyTreeFailure{owner,FamilyTreeError::kWorkLimit};
      }
      if constexpr (std::is_constructible_v<decltype(FamilyFileFailure::creation_cause), E>)
        Fail(FamilyCreationCheck::kClassPreparationInput, e);
      else Fail(FamilyCreationCheck::kClassPreparationInput);
    }
    std::terminate();
  }
  template<class E> void Resources(const E& error) const {
    if constexpr(std::is_enum_v<E>){
      if constexpr(requires{E::kResourceLimit;})if(error==E::kResourceLimit)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
      if constexpr(requires{E::kWorkLimit;})if(error==E::kWorkLimit)throw FamilyTreeFailure{owner,FamilyTreeError::kWorkLimit};
    }else if constexpr(requires{std::variant_size<E>::value;})std::visit([&](const auto& e){Resources(e);},error);
    else {
      if constexpr(requires{error.kind;})Resources(error.kind);
      if constexpr(requires{error.cause;})Resources(error.cause);
      if constexpr(requires{error.error;})Resources(error.error);
    }
  }
  template<class T,class E>T Take(std::variant<T,E> v){if(auto* e=std::get_if<E>(&v))Error(*e);return std::get<T>(std::move(v));}
  CreatorClassInput Input() const {
    const auto& function=family.members[owner.value].function;
    Require(family.class_roles && family.class_functions && family.class_sites,
            FamilyCreationCheck::kClassPreparationInput);
    return {file,
            header,
            index,
            lookup,
            *family.class_roles,
            *family.class_functions,
            *family.class_sites,
            function.Phase() ? ClassCreator{*function.Phase()}
                             : ClassCreator{function.Normal()},
            function.Identity(),
            {family.members.front().function.Method(),
             family.first_owner,
             {owner.value}},
            function.Storage()};
  }
  void Reference(DescendantClasses& result,std::u16string name) {
    if(result.references.size()==result.references.capacity()){
      const auto n=result.references.size();if(n>SIZE_MAX/2)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
      Reserve(result.references,n?2*n:1);
    }
    result.references.push_back({std::move(name),family.Owner(owner)});
  }
  // A class-family free name is reserved in its real creator's subtree. Owner
  // identity is not borrowed from an unrelated class's source namespace.
  void References(DescendantClasses& result,const FileFamily& input,const FunctionContext& root) {
    for(std::size_t m=0;m<input.members.size();++m){
      const auto& member=input.members[m];const auto& function=member.function;
      const auto* phase=function.Phase();
      // The final family builder resolves and verifies full member syntax
      // once, with the real descriptors, captures and parameter bindings.
      const auto& context = m ? *member.context : root;
      Require(context.Target() == function.Method() && context.Identity() == function.Identity(),
              FamilyCreationCheck::kClassPreparationInput);
      if (const auto* plan = function.Dynamic()) {
        // The dynamic body owns its nested closures too. Reserve every
        // external name in their real creator's namespace before naming it.
        Require(plan->MatchesOwner(context), FamilyCreationCheck::kClassPreparationInput);
        for (const auto& name : plan->FreeNames()) Reference(result, name);
        continue;
      }
      auto names = ResolveGlobalReadNames(file, header, index, function.Method(), function.Graph());
      if (const auto* error = std::get_if<TreeConstantError>(&names)) Error(SyntaxResolutionFailure{*error});
      if (const auto* error = std::get_if<abc::MetadataError>(&names)) Error(SyntaxResolutionFailure{*error});
      for (auto& name : std::get<std::vector<std::u16string>>(names)) Reference(result, std::move(name));
      const auto* aliases=phase?phase->Phases().Modules():nullptr;
      std::optional<ModuleAliases> normal;
      if(!phase && !function.Normal().values.modules.pairs.empty()){
        Require(globals && globals->module_enclosure,FamilyCreationCheck::kClassPreparationInput);
        const auto& enclosure=*globals->module_enclosure;
        normal=Take<ModuleAliases>(BindModuleAliases(file,header,index,function.Normal().input,function.Normal().values,
            enclosure.Context(),enclosure.Owner(),{},ModuleAccess::kMutable));aliases=&*normal;
      }
      if(aliases) for(const auto& name:aliases->names)Reference(result,name);
    }
  }
  void References(DescendantClasses& result,const FamilyPreparation& prepared) {
    References(result, prepared.Input(), prepared.Context());
  }
  std::shared_ptr<const std::vector<std::u16string>> AmbientNames(std::span<const NameReference> references) {
    if (references.empty()) return {};
    // Share the reserved names through the complete nested owner subtree.
    auto names = std::make_shared<std::vector<std::u16string>>();
    Reserve(*names, references.size());
    for (const auto& reference : references) {
      names->push_back(reference.name);
    }
    const auto compare = [&](const auto& a, const auto& b) {
      return a.compare(b);
    };
    std::sort(names->begin(), names->end(), [&](const auto& a, const auto& b) { return compare(a, b) < 0; });
    names->erase(std::unique(names->begin(), names->end(), [&](const auto& a, const auto& b) {
      return compare(a, b) == 0;
    }), names->end());
    return names;
  }
  std::monostate SharedMembers(DescendantClasses& result, ClassSelfDeferred& shared) {
    const auto first = result.references.size();
    for (const auto& body : shared.members.bodies) {
      References(result, std::get<FamilyPreparation>(body));
    }
    for (const auto& root : shared.nested.roots) {
      References(result, root.family, root.context);
    }
    if (!shared.nested.roots.empty())
      shared.member_names = AmbientNames(std::span{result.references}.subspan(first));
    return {};
  }
  void PrepareMembers(DescendantClasses& result, ClassPreparation& preparation) {
    if (auto* shared = preparation.shared_members) {
      SharedMembers(result, *shared);
      return;
    }
    bool nested_members = false;
    for (const auto& body : preparation.bodies) {
      if (const auto* member = std::get_if<FamilyPreparation>(&body))
        for (const auto& input : member->Input().members) {
          nested_members |= !input.classes.empty();
        }
    }
    if (!nested_members) {
      for (const auto& body : preparation.bodies)
        if (const auto* member = std::get_if<FamilyPreparation>(&body)) References(result, *member);
      return;
    }
    ClassSelfInitializationFailure failed{ClassSelfInitializationError::kScope};
    try {
      ClassFamilyInputs inputs(file, header, index, lookup, *family.class_roles,
          *family.class_functions, *family.class_sites, {}, failed, globals, recovery);
      const auto families = inputs.ReadMembers(preparation);
      auto nested = inputs.BindNested();
      const auto direct = inputs.DirectRoots();
      Require(direct < families.size() && nested.owner_counts.size() == families.size(),
          FamilyCreationCheck::kClassNestedPreparation);
      const auto first_name = result.references.size();
      for (const auto* member : inputs.Preparations()) References(result, *member);
      const auto names = AmbientNames(std::span{result.references}.subspan(first_name));
      std::vector<std::optional<FunctionOwnerId>> starts;
      Reserve(starts, direct);
      std::uint64_t extra = 0;
      for (std::size_t i = 0; i < direct; ++i) {
        const auto start = families[i].family.first_owner.value + extra;
        if (start > UINT32_MAX || nested.owner_counts[i] > std::uint64_t{UINT32_MAX} + 1 - start)
          throw FamilyTreeFailure{owner, FamilyTreeError::kResourceLimit};
        starts.push_back(FunctionOwnerId{static_cast<std::uint32_t>(start)});
        extra += nested.owner_counts[i] - families[i].family.members.size();
      }
      if (extra > std::uint64_t{UINT32_MAX} + 1 - preparation.next_owner)
        throw FamilyTreeFailure{owner, FamilyTreeError::kResourceLimit};
      auto placements = PlaceNestedClassOwners(families, nested, starts, {}, failed, names);
      for (std::size_t i = 0; i < direct; ++i) {
        auto& placed = placements[i];
        Require(placed.first && placed.next == placed.classes.owner_end, FamilyCreationCheck::kClassNestedPreparation);
        Take<std::monostate>(inputs.Preparations()[i]->PlaceClassOwners(*placed.first,
            std::move(placed.classes), {}));
      }
      preparation.next_owner += extra;
    } catch (const ClassSelfInitializationFailure& error) {
      Resources(error);
      const auto root = family.members[owner.value].function.Method();
      FamilyFileFailure cause{FamilyFileError::kCreation, error.location.method.value_or(root)};
      cause.root = root;
      cause.creation_pc = error.location.pc;
      cause.family_creation = FamilyCreationEvidence{FamilyCreationCheck::kClassNestedPreparation, error.location};
      throw FamilyTreeFailure{owner, std::move(cause)};
    }
  }
  DescendantClasses Build(bool entry, std::vector<FamilyCellDemand>& demands){
    DescendantClasses result;
    std::size_t count=0;
    for(std::size_t i=entry?1:0;i<family.members.size();++i){count+=!family.members[i].classes.empty();}
    result.owner_end=std::max(family.next_class_owner,std::uint64_t{family.first_owner.value}+family.members.size());
    if (!count) return result;
    Reserve(result.creators,family.members.size());result.creators.resize(family.members.size());
    // FileFamily's explicit DFS has already fixed all ordinary occurrences.
    // The work stack retains creator identities; no recursive class discovery.
    std::vector<FamilyId> pending;Reserve(pending,count);
    for(std::size_t i=family.members.size();i-->(entry?1u:0u);){if(!family.members[i].classes.empty())pending.push_back({static_cast<std::uint32_t>(i)});}
    std::uint64_t next=std::max(family.next_class_owner,std::uint64_t{family.first_owner.value}+family.members.size());
    while(!pending.empty()){
      owner=pending.back();pending.pop_back();operation=family.members[owner.value].classes.front().creation;const auto input=Input();
      auto plan=Take<CreatorClasses>(DiscoverCreatorClasses(input));
      Take<std::monostate>(VerifyCreatorClasses(input,plan));
      for(const auto& task:plan.tasks){operation=task.operation;
      }
      if(next>UINT32_MAX)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
      // Read each class's direct roots first, then visit their class edges on
      // the same explicit worklist used by static initialization.
      auto task_start = next;
      for (auto& task : plan.tasks) {
        operation = task.operation;
        if (task_start > UINT32_MAX) throw FamilyTreeFailure{owner, FamilyTreeError::kResourceLimit};
        const auto& member = family.members[owner.value];
        const auto* projection = plan.initialization_projection ? &*plan.initialization_projection : nullptr;
        if (owner == FileFamily::kRoot && family.sendable_slots && member.class_projection)
          projection = &*member.class_projection;
        const auto slots = family.sendable_slots &&
            (family.sendable_slots->class_storage || member.module_sendable_head)
            ? family.sendable_slots : std::nullopt;
        auto prepared = Take<ClassPreparation>(PrepareClassTree(file, header, index, lookup,
            input.roles, input.functions, input.classes, input.creator, task.operation,
            input.identity, globals, task.initializer, task.definitions,
            {static_cast<std::uint32_t>(task_start)}, recovery, input.storage, ClassRootBinding::kRequirements,
            projection,
            {.lexical_bindings = family.lexical_bindings, .sendable_slots = slots},
            FamilyClassMode::kRetainDescendants, input.creator.PrivateClassAt(task.operation)));
        PrepareMembers(result, prepared);
        task.owners = ClassOwnerRange{task_start, prepared.next_owner};
        task_start = prepared.next_owner;
        task.preparation.emplace(std::move(prepared));
      }
      // Layout validation has consumed the creator-wide projection. Member
      // evaluation keeps its own checked plan, not this discovery scratch.
      plan.initialization_projection.reset();
      Take<std::monostate>(CollectCreatorClassDemands(input, plan, owner, demands));
      Take<std::monostate>(VerifyCreatorClassOwners(plan,{static_cast<std::uint32_t>(next)}));
      if(!plan.tasks.empty())next=plan.tasks.back().owners->end;
      result.creators[owner.value].emplace(std::move(plan));
    }
    result.owner_end=next;
    return result;
  }
  std::monostate Bind(DescendantClasses& classes) {
    for (std::size_t i = 0; i < classes.creators.size(); ++i) {
      auto& plan = classes.creators[i];
      if (!plan) continue;
      owner = FamilyId{static_cast<std::uint32_t>(i)};
      operation.reset();
      const auto input = Input();
      auto binding = BindCreatorClasses(file, header, index, lookup, input.creator, input.storage, *plan);
      if (const auto* error = std::get_if<CreatorClassFailure>(&binding)) {
        Resources(*error);
        if (error->operation) operation = error->operation;
        for (const auto& task : plan->tasks) {
          if (task.operation != operation) continue;
          for (const auto& body : task.preparation->MemberBodies()) {
            if (const auto* member = std::get_if<FamilyPreparation>(&body);
                member && !member->RootUses().empty())
              Fail(FamilyCreationCheck::kClassCaptureRequirements);
          }
          break;
        }
        Error(*error);
      }
    }
    return {};
  }
  std::monostate Finish(FamilyId id,CreatorClasses& plan,const CaptureTree& parent){
    owner=id;const auto input=Input();Require(!plan.tasks.empty() && plan.tasks.front().owners,FamilyCreationCheck::kClassCompletion);
    const auto first=plan.tasks.front().owners->begin;Require(first<=UINT32_MAX,FamilyCreationCheck::kClassCompletion);
    return Take<std::monostate>(FinishCreatorClasses(input,plan,globals,{static_cast<std::uint32_t>(first)},&parent,recovery));
  }
 private:
  const corpus::AbcFile& file;const abc::Header& header;const abc::MetadataIndex& index;const abc::MethodLookup& lookup;
  const FileFamily& family;const GlobalScope* globals;RecoveryMode recovery;
};
}
std::variant<DescendantClasses,FamilyTreeFailure> PrepareDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,bool entry,const GlobalScope* globals,
    RecoveryMode recovery,std::vector<FamilyCellDemand>& demands){
  try{return Preparation(f,h,i,l,family,globals,recovery).Build(entry,demands);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
}
std::variant<std::monostate,FamilyTreeFailure> BindDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,DescendantClasses& classes){
  try{return Preparation(f,h,i,l,family,nullptr,RecoveryMode::kCompleteOnly).Bind(classes);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
}
std::variant<std::monostate,FamilyTreeFailure> FinishDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,FamilyId owner,CreatorClasses& plan,
    const GlobalScope* globals,const CaptureTree& parent,RecoveryMode recovery){
  if(owner.value>=family.members.size())return FamilyTreeFailure{owner,FamilyTreeError::kParent};
  try{return Preparation(f,h,i,l,family,globals,recovery).Finish(owner,plan,parent);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};}
}
std::variant<std::monostate, FamilyTreeFailure> PrepareClassSelfMemberNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, ClassSelfDeferred& shared, const GlobalScope* globals) {
  if (shared.nested.roots.empty()) return std::monostate{};
  try {
    DescendantClasses names;
    return Preparation(file, header, index, lookup, shared.initializer_family, globals,
        RecoveryMode::kCompleteOnly).SharedMembers(names, shared);
  } catch (const FamilyTreeFailure& error) {
    return error;
  } catch (const std::bad_alloc&) {
    return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) {
    return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  }
}
}
