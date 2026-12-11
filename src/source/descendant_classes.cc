// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "descendant_classes.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include "class_family_inputs.h"
#include "module_aliases.h"
namespace abcd::source {
std::variant<std::vector<DeferredCellInitialization>, FamilyTreeError>
CollectRecordEntryDeferredCells(const FileFamily* family, const CreatorClasses& classes,
                                analysis::SemanticBudget budget) try {
  using E = FamilyTreeError;
  const auto step = [&] {
    if (!budget.work) throw E::kWorkLimit;
    --budget.work;
  };
  const auto visit = [&](const auto& use) {
    if (family && !family->members.empty()) for (const auto& child : family->members.front().children) {
      step();
      if (child.child.value <= family->first_owner.value) throw E::kContext;
      const auto index = child.child.value - family->first_owner.value;
      if (index >= family->members.size()) throw E::kContext;
      const auto& incoming = family->members[index].incoming;
      if (!incoming || incoming->parent != FileFamily::kRoot) throw E::kContext;
      use(incoming->cells.deferred);
    }
    for (const auto& task : classes.tasks) {
      step();
      if (!task.preparation) throw E::kContext;
      if (const auto* shared = task.preparation->shared_members)
        if (const auto& capture = shared->initializer_family.root_capture)
          use(capture->deferred);
      for (const auto& body : task.preparation->MemberBodies()) {
        step();
        if (const auto* prepared = std::get_if<FamilyPreparation>(&body))
          if (const auto* captures = prepared->RootCapture()) use(captures->deferred);
      }
    }
  };
  std::vector<DeferredCellInitialization> result;
  const auto limit = budget.bytes / sizeof(DeferredCellInitialization);
  std::size_t count = 0;
  visit([&](std::span<const DeferredCellInitialization> rows) {
    if (rows.size() > limit - count) throw E::kResourceLimit;
    count += rows.size();
  });
  if (!count) return result;
  result.reserve(count);
  if (result.capacity() > limit) return E::kResourceLimit;
  if (count > budget.work) return E::kWorkLimit;
  budget.work -= count;
  visit([&](std::span<const DeferredCellInitialization> rows) {
    result.insert(result.end(), rows.begin(), rows.end());
  });
  return result;
} catch (FamilyTreeError error) { return error;
} catch (const std::bad_alloc&) { return FamilyTreeError::kResourceLimit;
} catch (const std::length_error&) { return FamilyTreeError::kResourceLimit; }

namespace {
class Preparation {
 public:
  Preparation(const corpus::AbcFile& f,const abc::Header& h,const abc::MetadataIndex& i,
      const abc::MethodLookup& l,const FileFamily& family,const GlobalScope* globals,
      RecoveryMode recovery,analysis::SemanticBudget budget)
      : file(f),header(h),index(i),lookup(l),family(family),globals(globals),recovery(recovery),initial(budget),left(budget) {}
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
  void Step(std::uint64_t n=1) {if(n>left.work)throw FamilyTreeFailure{owner,FamilyTreeError::kWorkLimit};left.work-=n;}
  void Admit(std::size_t n,std::size_t w=1) {if(n>left.bytes/w)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};left.bytes-=n*w;}
  template<class T> void Reserve(std::vector<T>& v,std::size_t n){Admit(n,sizeof(T));v.reserve(n);Admit(v.capacity()-n,sizeof(T));}
  template<class T> void Account(const T& v){Admit(v.allocated_bytes);Step(v.work);}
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
  void Reference(DescendantClasses& result,std::u16string_view name) {
    Step(name.size()+1);
    if(result.references.size()==result.references.capacity()){
      const auto n=result.references.size();if(n>SIZE_MAX/2)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
      Reserve(result.references,n?2*n:1);
    }
    Admit(name.size()+1,sizeof(char16_t));
    result.references.push_back({std::u16string(name),family.Owner(owner)});
    Admit(result.references.back().name.capacity()-name.size(),sizeof(char16_t));
  }
  // A class-family free name is reserved in its real creator's subtree. Owner
  // identity is not borrowed from an unrelated class's source namespace.
  void References(DescendantClasses& result,const FileFamily& input,const FunctionContext& root) {
    for(std::size_t m=0;m<input.members.size();++m){
      Step();const auto& member=input.members[m];const auto& function=member.function;
      const auto& context=m?*member.context:root;
      const auto* phase=function.Phase();
      auto syntax=Take<ResolvedSyntax>(ResolveFunctionSyntax(file,header,index,context,
          phase?phase->OriginalBody():function.Body(),function.Graph(),input.Owner({static_cast<std::uint32_t>(m)}),left,
          function.Defaults()?function.Defaults()->SignatureConstants():std::span<const SignatureConstant>{},function.Cells(),
          phase?phase->Phases().CellEnvironments():(function.Normal().values.environments?&*function.Normal().values.environments:nullptr)));
      Account(syntax);
      const auto& graph=function.Graph();
      for(std::size_t o=0;o<graph.ops.size();++o){Step();if(graph.ops[o].life!=analysis::ValueLife::kLive ||
          !std::holds_alternative<analysis::ValueGlobalRead>(graph.ops[o].operation))continue;
        Require(o<syntax.operations.size() && std::holds_alternative<NameId>(syntax.operations[o]),FamilyCreationCheck::kClassPreparationInput);
        const auto id=std::get<NameId>(syntax.operations[o]);Require(id.value<syntax.syntax.names.size(),FamilyCreationCheck::kClassPreparationInput);
        Reference(result,syntax.syntax.names[id.value]);
      }
      const auto* aliases=phase?phase->Phases().Modules():nullptr;
      std::optional<ModuleAliases> normal;
      if(!phase && !function.Normal().values.modules.pairs.empty()){
        Require(globals && globals->module_enclosure,FamilyCreationCheck::kClassPreparationInput);
        const auto& enclosure=*globals->module_enclosure;
        normal=Take<ModuleAliases>(BindModuleAliases(file,header,index,function.Normal().input,function.Normal().values,
            enclosure.Context(),enclosure.Owner(),{},left,ModuleAccess::kMutable));Account(*normal);aliases=&*normal;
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
    Admit(1, sizeof(std::vector<std::u16string>) + sizeof(std::shared_ptr<const std::vector<std::u16string>>) +
        alignof(std::max_align_t));
    auto names = std::make_shared<std::vector<std::u16string>>();
    Reserve(*names, references.size());
    for (const auto& reference : references) {
      Step(reference.name.size() + 1);
      Admit(reference.name.size() + 1, sizeof(char16_t));
      names->push_back(reference.name);
      Admit(names->back().capacity() - reference.name.size(), sizeof(char16_t));
    }
    const auto compare = [&](const auto& a, const auto& b) {
      Step(std::min(a.size(), b.size()) + 1); return a.compare(b);
    };
    std::sort(names->begin(), names->end(), [&](const auto& a, const auto& b) { return compare(a, b) < 0; });
    names->erase(std::unique(names->begin(), names->end(), [&](const auto& a, const auto& b) {
      return compare(a, b) == 0;
    }), names->end());
    return names;
  }
  CreatorClassCost SharedMembers(DescendantClasses& result, ClassSelfDeferred& shared) {
    const auto first = result.references.size();
    for (const auto& body : shared.members.bodies) {
      Step();
      References(result, std::get<FamilyPreparation>(body));
    }
    for (const auto& root : shared.nested.roots) {
      Step();
      References(result, root.family, root.context);
    }
    if (!shared.nested.roots.empty())
      shared.member_names = AmbientNames(std::span{result.references}.subspan(first));
    return {initial.bytes - left.bytes, initial.work - left.work};
  }
  void PrepareMembers(DescendantClasses& result, ClassPreparation& preparation) {
    if (auto* shared = preparation.shared_members) {
      SharedMembers(result, *shared);
      return;
    }
    bool nested_members = false;
    for (const auto& body : preparation.bodies) {
      Step();
      if (const auto* member = std::get_if<FamilyPreparation>(&body))
        for (const auto& input : member->Input().members) {
          Step(); nested_members |= !input.classes.empty();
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
          *family.class_functions, *family.class_sites, {}, left, failed, globals, recovery);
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
        Step();
        const auto start = families[i].family.first_owner.value + extra;
        if (start > UINT32_MAX || nested.owner_counts[i] > std::uint64_t{UINT32_MAX} + 1 - start)
          throw FamilyTreeFailure{owner, FamilyTreeError::kResourceLimit};
        starts.push_back(FunctionOwnerId{static_cast<std::uint32_t>(start)});
        extra += nested.owner_counts[i] - families[i].family.members.size();
      }
      if (extra > std::uint64_t{UINT32_MAX} + 1 - preparation.next_owner)
        throw FamilyTreeFailure{owner, FamilyTreeError::kResourceLimit};
      auto placements = PlaceNestedClassOwners(families, nested, starts, {}, left, failed, names);
      for (std::size_t i = 0; i < direct; ++i) {
        Step();
        auto& placed = placements[i];
        Require(placed.first && placed.next == placed.classes.owner_end, FamilyCreationCheck::kClassNestedPreparation);
        Account(Take<FamilyCellCost>(inputs.Preparations()[i]->PlaceClassOwners(*placed.first,
            std::move(placed.classes), {}, left)));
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
    for(std::size_t i=entry?1:0;i<family.members.size();++i){Step();count+=!family.members[i].classes.empty();}
    result.owner_end=std::max(family.next_class_owner,std::uint64_t{family.first_owner.value}+family.members.size());
    if(!count){result.work=initial.work-left.work;return result;}
    Reserve(result.creators,family.members.size());result.creators.resize(family.members.size());
    // FileFamily's explicit DFS has already fixed all ordinary occurrences.
    // The work stack retains creator identities; no recursive class discovery.
    std::vector<FamilyId> pending;Reserve(pending,count);
    for(std::size_t i=family.members.size();i-->(entry?1u:0u);){Step();if(!family.members[i].classes.empty())pending.push_back({static_cast<std::uint32_t>(i)});}
    std::uint64_t next=std::max(family.next_class_owner,std::uint64_t{family.first_owner.value}+family.members.size());
    while(!pending.empty()){
      owner=pending.back();pending.pop_back();Step();operation=family.members[owner.value].classes.front().creation;const auto input=Input();
      auto plan=Take<CreatorClasses>(DiscoverCreatorClasses(input,left));Account(plan);
      Account(Take<CreatorClassCost>(VerifyCreatorClasses(input,plan,left)));
      for(const auto& task:plan.tasks){Step();operation=task.operation;
      }
      if(next>UINT32_MAX)throw FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};
      // Read each class's direct roots first, then visit their class edges on
      // the same explicit worklist used by static initialization.
      auto task_start = next;
      for (auto& task : plan.tasks) {
        Step(); operation = task.operation;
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
            input.identity, globals, left, task.initializer, task.definitions,
            {static_cast<std::uint32_t>(task_start)}, recovery, input.storage, ClassRootBinding::kRequirements,
            projection,
            {.lexical_bindings = family.lexical_bindings, .sendable_slots = slots},
            FamilyClassMode::kRetainDescendants));
        Account(prepared);
        PrepareMembers(result, prepared);
        task.owners = ClassOwnerRange{task_start, prepared.next_owner};
        task_start = prepared.next_owner;
        task.preparation.emplace(std::move(prepared));
      }
      Account(Take<CreatorClassCost>(CollectCreatorClassDemands(input, plan, owner, demands, left)));
      Account(Take<CreatorClassCost>(VerifyCreatorClassOwners(plan,{static_cast<std::uint32_t>(next)},left)));
      if(!plan.tasks.empty())next=plan.tasks.back().owners->end;
      result.creators[owner.value].emplace(std::move(plan));
    }
    result.owner_end=next;
    result.allocated_bytes=initial.bytes-left.bytes;result.work=initial.work-left.work;return result;
  }
  CreatorClassCost Bind(DescendantClasses& classes) {
    for (std::size_t i = 0; i < classes.creators.size(); ++i) {
      Step();
      auto& plan = classes.creators[i];
      if (!plan) continue;
      owner = FamilyId{static_cast<std::uint32_t>(i)};
      operation.reset();
      const auto input = Input();
      auto binding = BindCreatorClasses(file, header, index, lookup, input.creator, input.storage, *plan, left);
      if (const auto* error = std::get_if<CreatorClassFailure>(&binding)) {
        Resources(*error);
        if (error->operation) operation = error->operation;
        for (const auto& task : plan->tasks) {
          Step();
          if (task.operation != operation) continue;
          for (const auto& body : task.preparation->MemberBodies()) {
            Step();
            if (const auto* member = std::get_if<FamilyPreparation>(&body);
                member && !member->RootUses().empty())
              Fail(FamilyCreationCheck::kClassCaptureRequirements);
          }
          break;
        }
        Error(*error);
      }
      Account(std::get<CreatorClassCost>(binding));
    }
    return {initial.bytes - left.bytes, initial.work - left.work};
  }
  CreatorClassCost Finish(FamilyId id,CreatorClasses& plan,const CaptureTree& parent){
    owner=id;const auto input=Input();Require(!plan.tasks.empty() && plan.tasks.front().owners,FamilyCreationCheck::kClassCompletion);
    const auto first=plan.tasks.front().owners->begin;Require(first<=UINT32_MAX,FamilyCreationCheck::kClassCompletion);
    return Take<CreatorClassCost>(FinishCreatorClasses(input,plan,globals,{static_cast<std::uint32_t>(first)},&parent,recovery,left));
  }
 private:
  const corpus::AbcFile& file;const abc::Header& header;const abc::MetadataIndex& index;const abc::MethodLookup& lookup;
  const FileFamily& family;const GlobalScope* globals;RecoveryMode recovery;analysis::SemanticBudget initial,left;
};
}
std::variant<DescendantClasses,FamilyTreeFailure> PrepareDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,bool entry,const GlobalScope* globals,
    RecoveryMode recovery,std::vector<FamilyCellDemand>& demands,analysis::SemanticBudget budget){
  try{return Preparation(f,h,i,l,family,globals,recovery,budget).Build(entry,demands);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
}
std::variant<CreatorClassCost,FamilyTreeFailure> BindDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,DescendantClasses& classes,
    analysis::SemanticBudget budget){
  try{return Preparation(f,h,i,l,family,nullptr,RecoveryMode::kCompleteOnly,budget).Bind(classes);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};}
}
std::variant<CreatorClassCost,FamilyTreeFailure> FinishDescendantClasses(const corpus::AbcFile& f,const abc::Header& h,
    const abc::MetadataIndex& i,const abc::MethodLookup& l,const FileFamily& family,FamilyId owner,CreatorClasses& plan,
    const GlobalScope* globals,const CaptureTree& parent,RecoveryMode recovery,analysis::SemanticBudget budget){
  if(owner.value>=family.members.size())return FamilyTreeFailure{owner,FamilyTreeError::kParent};
  try{return Preparation(f,h,i,l,family,globals,recovery,budget).Finish(owner,plan,parent);}
  catch(const FamilyTreeFailure& e){return e;}catch(const std::bad_alloc&){return FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};}
  catch(const std::length_error&){return FamilyTreeFailure{owner,FamilyTreeError::kResourceLimit};}
}
std::variant<CreatorClassCost, FamilyTreeFailure> PrepareClassSelfMemberNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, ClassSelfDeferred& shared, const GlobalScope* globals,
    analysis::SemanticBudget budget) {
  if (shared.nested.roots.empty()) return CreatorClassCost{};
  try {
    DescendantClasses names;
    return Preparation(file, header, index, lookup, shared.initializer_family, globals,
        RecoveryMode::kCompleteOnly, budget).SharedMembers(names, shared);
  } catch (const FamilyTreeFailure& error) {
    return error;
  } catch (const std::bad_alloc&) {
    return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) {
    return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  }
}
}
