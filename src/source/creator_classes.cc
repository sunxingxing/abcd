// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "creator_classes.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "class_self_deferred.h"
#include "descendant_classes.h"

namespace abcd::source {
struct CreatorClassBindingAccess {
  static PhasedClassBinding Make(ClassCreator creator,
                                 const PhasedClassPoint& point) {
    return PhasedClassBinding(creator, point);
  }
};
namespace {
using Error = ClassTreeError;
class CreatorChecks {
 public:

  std::optional<analysis::OpId> operation;
  [[noreturn]] void Fail(Error error) const { throw CreatorClassFailure{error, operation}; }
  void Require(bool ok, Error error) const { if (!ok) Fail(error); }
  template<class T> void Reserve(std::vector<T>& values, std::size_t count) {
    values.reserve(count);
  }
  template<class T> T Take(std::variant<T, ClassTreeFailure> result) {
    if (auto* error = std::get_if<ClassTreeFailure>(&result)) throw CreatorClassFailure{*error, operation};
    return std::get<T>(std::move(result));
  }
  template<class T> T Take(std::variant<T, ClassInitializerError> result) {
    if (auto* error = std::get_if<ClassInitializerError>(&result))
      throw CreatorClassFailure{ClassTreeFailure{ClassInitializerReadFailure{*error}}, operation};
    return std::get<T>(std::move(result));
  }
 private:

};
template<class F> auto Run(F&& body)
    -> std::variant<decltype(body(std::declval<CreatorChecks&>())), CreatorClassFailure> {
  CreatorChecks q;
  try { return body(q); }
  catch (const CreatorClassFailure& error) { return error; }
  catch (const std::bad_alloc&) { return CreatorClassFailure{Error::kResourceLimit,q.operation}; }
  catch (const std::length_error&) { return CreatorClassFailure{Error::kResourceLimit,q.operation}; }
}
}
bool ValidClassOwnerRange(ClassOwnerRange range, std::uint64_t expected) {
  constexpr auto end = std::uint64_t{UINT32_MAX} + 1;
  return range.begin == expected && range.begin < range.end && range.end <= end;
}
static std::span<const ClassPrivateInstallation> PrivateClassSites(const ClassPrivateInstallations* installations) {
  return installations ? std::span<const ClassPrivateInstallation>(installations->sites)
                       : std::span<const ClassPrivateInstallation>{};
}
std::variant<CreatorClasses, CreatorClassFailure> DiscoverCreatorClasses(
    const CreatorClassInput& input) {
  return Run([&](CreatorChecks& q) {
    CreatorClasses result;
    const auto creator = input.creator;
    result.occurrence=input.occurrence;result.identity=input.identity;
    result.creator = input.creator.Method();
    result.value_revision = creator.Graph().revision;
    result.cfg_revision = creator.Graph().cfg_revision;
    q.Reserve(result.definitions, creator.Definitions().size());
    result.definitions.insert(result.definitions.end(),
                              creator.Definitions().begin(),
                              creator.Definitions().end());
    std::sort(result.definitions.begin(), result.definitions.end(), [&](const auto& a, const auto& b) {
      return a.creation != b.creation ? a.creation < b.creation : a.definition < b.definition;
    });
    // Indexed once per creator. No per-class scan through all initialization calls.
    std::vector<const ClassInitializerCall*> initializers;
    q.Reserve(initializers, creator.Graph().ops.size());
    initializers.resize(creator.Graph().ops.size());
    for (const auto& call : creator.Initializers()) {
      q.operation=call.creation; q.Require(call.creation.value < initializers.size() && !initializers[call.creation.value], Error::kCreation);
      initializers[call.creation.value] = &call;
    }
    if (!creator.Initializers().empty() && !creator.Definitions().empty()) {
      auto proof = q.Take<ClassProjection>(ProjectClassMembers(
          creator.Graph(), creator.Initializers(),
          creator.Definitions(), creator.SelfOrder(), {}, creator.SendableEnvironments(),
          ClassStorageSource::kExplicit, creator.InitializerFacts(), PrivateClassSites(creator.PrivateInstallations())));
      result.initialization_projection.emplace(std::move(proof));
    }
    q.Reserve(result.tasks, creator.Classes().size());
    // The family reader supplies the explicit creator DFS stack. This worklist
    // visits this creator's class occurrences in existing emission order only;
    // it never recursively reads member families during discovery.
    for (const auto& occurrence : creator.Classes()) {
      q.operation = occurrence.operation;
      q.Require(occurrence.operation.value < initializers.size(), Error::kCreation);
      const auto first = std::lower_bound(result.definitions.begin(), result.definitions.end(), occurrence.operation,
          [](const auto& site, auto id) { return site.creation < id; });
      const auto last = std::upper_bound(first, result.definitions.end(), occurrence.operation,
          [](auto id, const auto& site) { return id < site.creation; });
      auto layout = q.Take<ClassTree>(BuildClassLayout(input.file, input.header, input.index,
          input.lookup, input.roles, input.classes, input.creator, occurrence.operation, input.identity, initializers[occurrence.operation.value], std::span(first,last),
          result.initialization_projection ? &*result.initialization_projection : nullptr));
      auto tree = std::make_shared<ClassTree>(std::move(layout));
      result.tasks.push_back({occurrence.operation,std::move(tree),std::span(first,last),initializers[occurrence.operation.value]});
    }
    return result;
  });
}
std::variant<std::monostate, CreatorClassFailure> VerifyCreatorClasses(
    const CreatorClassInput& input, const CreatorClasses& plan) {
  return Run([&](CreatorChecks& q) {
    const auto& graph = input.creator.Graph();
    q.Require(plan.occurrence == input.occurrence &&
                  plan.identity == input.identity &&
                  plan.creator == input.creator.Method() &&
                  plan.value_revision == graph.revision &&
                  plan.cfg_revision == graph.cfg_revision &&
                  plan.tasks.size() == input.creator.Classes().size(),
              Error::kCreation);
    std::vector<ClassDefinitionSite> definitions;
    q.Reserve(definitions, input.creator.Definitions().size());
    definitions.insert(definitions.end(), input.creator.Definitions().begin(),
                       input.creator.Definitions().end());
    std::sort(definitions.begin(),definitions.end(),[&](const auto& a,const auto& b){
      return a.creation!=b.creation?a.creation<b.creation:a.definition<b.definition;
    });
    q.Require(definitions == plan.definitions, Error::kCreation);
    std::vector<const ClassInitializerCall*> initializers;
    q.Reserve(initializers,graph.ops.size());
    initializers.resize(graph.ops.size());
    for (const auto& call : input.creator.Initializers()) {
      q.operation = call.creation;
      q.Require(call.creation.value < initializers.size() &&
                    !initializers[call.creation.value],
                Error::kCreation);
      initializers[call.creation.value]=&call;
    }
    std::optional<ClassProjection> projection;
    if (!input.creator.Initializers().empty() &&
        !input.creator.Definitions().empty()) {
      projection.emplace(q.Take<ClassProjection>(ProjectClassMembers(
          graph, input.creator.Initializers(),
          input.creator.Definitions(), input.creator.SelfOrder(), {}, input.creator.SendableEnvironments(),
          ClassStorageSource::kExplicit, input.creator.InitializerFacts(), PrivateClassSites(input.creator.PrivateInstallations()))));
    }
    q.Require(projection.has_value() == plan.initialization_projection.has_value(), Error::kCreation);
    if (projection) {
      q.Require(projection->owners == plan.initialization_projection->owners &&
          projection->prototypes == plan.initialization_projection->prototypes &&
          projection->key_evaluations == plan.initialization_projection->key_evaluations &&
          projection->sendable_stores == plan.initialization_projection->sendable_stores, Error::kCreation);
    }
    std::vector<analysis::OpId> seen;
    q.Reserve(seen, plan.tasks.size());
    for (std::size_t i=0;i<plan.tasks.size();++i) {
      const auto& task = plan.tasks[i];
      q.operation = task.operation;
      q.Require(
          task.operation == input.creator.Classes()[i].operation && task.tree,
          Error::kCreation);
      const auto& tree=*task.tree;
      q.Require(tree.phase_point == input.creator.Point(task.operation),
                Error::kCreation);
      q.Require(!task.preparation && !task.owners && !tree.constructor && tree.members.empty() &&
          tree.omissions.empty() && !tree.initializer,Error::kCreation);
      q.Require(tree.identity == input.identity &&
                    tree.operation == task.operation &&
                    tree.creation.creator == input.creator.Method() &&
                    task.operation.value < graph.ops.size(),
                Error::kCreation);
      const auto first=std::lower_bound(definitions.begin(),definitions.end(),task.operation,
          [](const auto& site,auto id){return site.creation<id;});
      const auto last=std::upper_bound(first,definitions.end(),task.operation,
          [](auto id,const auto& site){return id<site.creation;});
      q.Require(task.definitions.size()==static_cast<std::size_t>(last-first) &&
          std::equal(first,last,task.definitions.begin()) && task.initializer==initializers[task.operation.value],Error::kCreation);
      auto expected=q.Take<ClassTree>(BuildClassLayout(input.file,input.header,input.index,input.lookup,
          input.roles,input.classes,input.creator,task.operation,input.identity,initializers[task.operation.value],std::span(first,last),
          projection ? &*projection : nullptr));
      q.Require(
          tree.creation.target == expected.creation.target &&
              tree.creation.pc == expected.creation.pc &&
              tree.creation.creation == expected.creation.creation &&
              tree.creation.original_pc == expected.creation.original_pc &&
              tree.member_sites == expected.member_sites &&
              tree.installed_methods.has_value() == expected.installed_methods.has_value() &&
              (!tree.installed_methods ||
               (tree.installed_methods->table == expected.installed_methods->table &&
                tree.installed_methods->operation == expected.installed_methods->operation &&
                tree.installed_methods->pc == expected.installed_methods->pc)) &&
              tree.callable == expected.callable &&
              tree.name == expected.name && tree.sendable == expected.sendable,
          Error::kCreation);
      q.Require(tree.initializer_site==expected.initializer_site && tree.installation_order==expected.installation_order && tree.definitions.size()==expected.definitions.size(),Error::kCreation);
      for(std::size_t d=0;d<tree.definitions.size();++d) {
        const auto& definition = tree.definitions[d];
        q.Require(definition.site==expected.definitions[d].site && !definition.bodies[0] &&
            !definition.bodies[1] && !definition.omissions[0] && !definition.omissions[1],Error::kCreation);
      }
      seen.push_back(task.operation);
    }
    std::sort(seen.begin(),seen.end(),[&](auto a,auto b){return a<b;});
    for (std::size_t i=1;i<seen.size();++i) {
      q.Require(seen[i - 1] != seen[i], Error::kCreation);
    }
    // Coverage is re-derived from live original-corresponding value operations,
    // not just agreement between two potentially shortened occurrence lists.
    std::size_t next=0;
    for(std::size_t i=0;i<graph.ops.size();++i) {
      const auto& op = graph.ops[i];
      if(op.life!=analysis::ValueLife::kLive || !std::holds_alternative<analysis::ValueClassCreation>(op.operation))
        continue;
      q.operation=analysis::OpId{static_cast<std::uint32_t>(i)};
      q.Require(next<seen.size() && seen[next++]==*q.operation,Error::kCreation);
    }
    q.Require(next==seen.size(),Error::kCreation);
    return std::monostate{};
  });
}
static void BindClassSelfInitializer(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, ClassCreator creator,
    const CaptureStorage* storage, ClassSelfDeferred& self, CreatorChecks& q) {
  auto& root = self.initializer_family.root_capture;
  if (root) return;
  const auto child = self.initializer_family.members.front().function.Capture();
  if (child.Input().Captures().empty()) return;
  // Capture storage is fixed before building the parent tree. Its original
  // store requests must reach that tree before its TDZ declarations freeze.
  if (creator.Phase() && std::none_of(self.scope.Evidence().requirements.begin(),
      self.scope.Evidence().requirements.end(), [&](const auto& requirement) {
        return !requirement.owner.family && !requirement.owner.member &&
            requirement.kind == ClassSelfRequirementKind::kOuter;
      })) return;
  auto bound = BindClassRootCaptureCells(file, header, index, lookup,
      creator, child, self.context, storage);
  if (const auto* error = std::get_if<CaptureCellFailure>(&bound))
    throw CreatorClassFailure{ClassTreeFailure{*error}, q.operation};
  auto cells = std::get<CaptureCells>(std::move(bound));
  root = std::move(cells);
}

std::variant<std::monostate, CreatorClassFailure> PrepareCreatorClasses(
    const CreatorClassInput& input, CreatorClasses& plan, const GlobalScope* globals,
    FunctionOwnerId first_owner, RecoveryMode recovery,
    ClassRootBinding root_binding, FamilyModuleInput modules, FamilyClassMode class_mode,
    ClassFieldInput field_input) {
  return Run([&](CreatorChecks& q) {
    std::uint64_t next=first_owner.value;
    for (auto& task:plan.tasks) {
      q.operation=task.operation; q.Require(next<=UINT32_MAX,Error::kResourceLimit);
      q.Require(!task.preparation && !task.owners,Error::kCreation);
      auto prepared=q.Take<ClassPreparation>(PrepareClassTree(input.file,input.header,input.index,input.lookup,
          input.roles,input.functions,input.classes,input.creator,task.operation,input.identity,globals,
          task.initializer,task.definitions,{static_cast<std::uint32_t>(next)},recovery,input.storage,root_binding,
          plan.initialization_projection ? &*plan.initialization_projection : nullptr, modules, class_mode,
          input.creator.PrivateClassAt(task.operation), field_input));
      if (auto* shared = prepared.shared_members) {
        if (root_binding == ClassRootBinding::kBind)
          BindClassSelfInitializer(input.file, input.header, input.index, input.lookup,
              input.creator, input.storage, *shared, q);
        auto names = PrepareClassSelfMemberNames(input.file, input.header, input.index, input.lookup,
            *shared, globals);
        if (const auto* error = std::get_if<FamilyTreeFailure>(&names))
          throw CreatorClassFailure{ClassTreeFailure{FamilyPrepareFailure{*error}}, task.operation};
      }
      const ClassOwnerRange range{next,prepared.next_owner};
      q.Require(ValidClassOwnerRange(range,next),Error::kCreation);
      task.owners=range;next=range.end;task.preparation.emplace(std::move(prepared));
    }
    plan.initialization_projection.reset();
    return std::monostate{};
  });
}
std::variant<std::monostate, CreatorClassFailure> CollectCreatorClassDemands(
    const CreatorClassInput& input, const CreatorClasses& plan, FamilyId creator,
    std::vector<FamilyCellDemand>& demands) {
  return Run([&](CreatorChecks& q) {
    q.Require(plan.occurrence == input.occurrence &&
                  creator.value == input.occurrence.member.value &&
                  plan.identity == input.identity &&
                  plan.creator == input.creator.Method() &&
                  plan.value_revision == input.creator.Graph().revision &&
                  plan.cfg_revision == input.creator.Graph().cfg_revision,
              Error::kCreation);
    const auto visit_captures = [&](const auto& consume) {
      for (const auto& task : plan.tasks) {
        q.operation = task.operation;
        q.Require(task.preparation.has_value(), Error::kCreation);
        if (const auto* shared = task.preparation->shared_members) {
          const auto child = shared->initializer_family.members.front().function.Capture();
          const auto uses = child.Input().Captures();
          if (!uses.empty()) consume(shared->context, uses);
        }
        for (const auto& body : task.preparation->MemberBodies()) {
          if (const auto* family = std::get_if<FamilyPreparation>(&body))
            consume(family->Context(), family->RootUses());
        }
      }
    };
    std::size_t count = 0;
    visit_captures([&](const auto&, auto uses) {
      q.Require(uses.size() <= SIZE_MAX - count, Error::kResourceLimit);
      count += uses.size();
    });
    q.Require(count <= demands.max_size() - demands.size(), Error::kResourceLimit);
    const auto needed = demands.size() + count;
    if (needed > demands.capacity()) {
      const auto doubled = demands.capacity() > demands.max_size() / 2
          ? demands.max_size() : demands.capacity() * 2;
      q.Reserve(demands, std::max(needed, doubled));
    }
    const auto& instructions = input.creator.Instructions();
    const auto& graph = input.creator.Graph();
    visit_captures([&](const FunctionContext& context, auto uses) {
      q.Require(context.HasClassCaptureRoot() && context.Identity() == input.identity, Error::kCreation);
      const auto* constructor = context.ConstructorSite();
      const auto* member = context.ClassSite();
      const auto* function = context.CreationSite();
      // A private method closes over the frame at template installation,
      // not at an ordinary definefunc or a public member creation.
      const auto* klass = context.ClassContext();
      const auto* installed = klass ? klass->TemplateSite() : nullptr;
      q.Require(constructor || member || function || installed, Error::kCreation);
      q.Require((constructor ? constructor->creator
                 : member    ? member->creator
                             : function  ? function->creator
                             : installed->creator) == input.creator.Method(),
                Error::kCreation);
      const auto site = input.creator.Site(context);
      q.Require(site.has_value(), Error::kCreation);
      const auto id = site->value;
      q.Require(id < graph.input.sites.size() && graph.input.sites[id], Error::kCreation);
      for (const auto& use : uses) {
        demands.push_back({creator, {*graph.input.sites[id], use.cell, use.domain,
            use.source ? use.source : std::optional<CaptureOrigin>{{context.Target(), {}, {}}}}});
      }
    });
    return std::monostate{};
  });
}
std::variant<std::monostate, CreatorClassFailure> BindCreatorClasses(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    ClassCreator creator, const CaptureStorage* storage, CreatorClasses& plan) {
  return Run([&](CreatorChecks& q) {
    q.Require(plan.creator == creator.Method() &&
                  plan.value_revision == creator.Graph().revision &&
                  plan.cfg_revision == creator.Graph().cfg_revision,
              Error::kCreation);
    for(auto& task:plan.tasks) {
      q.operation = task.operation;
      q.Require(task.preparation.has_value(), Error::kCreation);
      if (auto* shared = task.preparation->shared_members)
        BindClassSelfInitializer(file, header, index, lookup, creator, storage, *shared, q);
      for(auto& body:task.preparation->MemberBodies())
        if (auto* family = std::get_if<FamilyPreparation>(&body)) {
          auto bound = family->BindCreator(file, header, index, lookup, creator,
                                           storage);
          if (const auto* error = std::get_if<FamilyPrepareFailure>(&bound))
            throw CreatorClassFailure{*error, q.operation};
        }
      if (creator.Phase()) {
        const auto point = creator.Point(task.operation);
        q.Require(
            point.has_value() && task.tree && task.tree->phase_point == point,
            Error::kCreation);
        task.tree->phase_binding =
            CreatorClassBindingAccess::Make(creator, *point);
        task.preparation->layout.phase_binding = task.tree->phase_binding;
      }
    }
    return std::monostate{};
  });
}
std::variant<std::monostate, CreatorClassFailure> VerifyCreatorClassOwners(
    const CreatorClasses& plan, FunctionOwnerId first) {
  return Run([&](CreatorChecks& q) {
    std::uint64_t next=first.value;
    for(const auto& task:plan.tasks) {
      q.operation=task.operation;
      q.Require(task.preparation && task.owners && ValidClassOwnerRange(*task.owners,next),Error::kCreation);
      const auto& prepared=*task.preparation;
      auto family_index = std::size_t{1};
      for(const auto& body:prepared.MemberBodies()) {
        if (const auto* family=std::get_if<FamilyPreparation>(&body)) {
          const auto* shared = prepared.shared_members;
          q.Require(!shared || shared->nested.owner_counts.empty() ||
              family_index < shared->nested.owner_counts.size(), Error::kCreation);
          next += shared ? shared->Owners(family_index, family->MemberCount()) : family->OwnerCount();
        }
        ++family_index;
      }
      q.Require((prepared.initializer_owners != 0 || prepared.static_field_family) ==
          (task.initializer != nullptr), Error::kCreation);
      next += prepared.initializer_owners;
      if (prepared.instance_body == ClassPreparation::InstanceBody::kDirect)
        next += prepared.InstanceFieldOwners();
      q.Require(next==task.owners->end && next==prepared.next_owner,Error::kCreation);
    }
    return std::monostate{};
  });
}
std::variant<std::monostate, CreatorClassFailure> VerifyFinishedClassOwners(
    const CreatorClasses& plan, FunctionOwnerId first) {
  return Run([&](CreatorChecks& q) {
    std::uint64_t next=first.value;
    for(const auto& task:plan.tasks) {
      q.operation=task.operation;
      q.Require(task.tree && task.owners && ValidClassOwnerRange(*task.owners,next) && task.tree->DraftPrepared(),Error::kCreation);
      const auto range=*task.owners;const auto count=range.end-range.begin;
      q.Require(count<=SIZE_MAX,Error::kResourceLimit);
      std::vector<const FunctionTree*> stack;q.Reserve(stack,static_cast<std::size_t>(count));
      enum class OwnerOccupancy : std::uint8_t { kUnused, kTree, kOmission };
      std::vector<OwnerOccupancy> seen;q.Reserve(seen,static_cast<std::size_t>(count));seen.resize(count);
      const auto add_tree=[&](const FunctionTree& tree){
        q.Require(tree.identity==plan.identity && tree.owner.value>=range.begin && tree.owner.value<range.end,Error::kCreation);
        const auto id=tree.owner.value-range.begin;q.Require(seen[id]==OwnerOccupancy::kUnused && stack.size()<count,Error::kCreation);
        seen[id]=OwnerOccupancy::kTree;stack.push_back(&tree);
      };
      const auto add_class=[&](const ClassTree& tree){
        q.Require(tree.DraftPrepared() && tree.identity==plan.identity,Error::kCreation);
        const auto family=[&](const PreparedFamily& p){for(const auto& member:p.Family().members)add_tree(member.tree);};
        family(*tree.constructor);for(const auto& member:tree.members){if(member)family(*member);}
        for(const auto& definition:tree.definitions)for(const auto& member:definition.bodies){if(member)family(*member);}
        const auto omitted=[&](const ClassMemberOmission& gap){
          q.Require(gap.InputGap(),Error::kCreation);
          if(!gap.later_body)return;
          const auto& reserved=*gap.later_body;
          const auto begin=reserved.first_owner->value;
          q.Require(begin>=range.begin && begin<=range.end && reserved.reserved_owners<=range.end-begin,Error::kCreation);
          for(std::size_t i=0;i<reserved.reserved_owners;++i){auto& slot=seen[begin-range.begin+i];q.Require(slot==OwnerOccupancy::kUnused,Error::kCreation);slot=OwnerOccupancy::kOmission;}
        };
        for(const auto& gap:tree.omissions)omitted(gap);
        for(const auto& site:tree.definitions)for(const auto& gap:site.omissions)if(gap)omitted(*gap);
        if (tree.initializer) {
          if (const auto* members = tree.initializer->Family())
            for (const auto& member : members->members) add_tree(member.tree);
          else add_tree(tree.initializer->Tree());
        }
        if (tree.instance_fields) {
          if (const auto* members = tree.instance_fields->Family())
            for (const auto& member : members->members) add_tree(member.tree);
          else add_tree(tree.instance_fields->Tree());
        }
      };
      add_class(*task.tree);
      while(!stack.empty()){
        const auto* tree=stack.back();stack.pop_back();
        for(const auto& node:tree->expressions){if(const auto* created=std::get_if<ClassExpr>(&node.expression)){
          q.Require(created->definition && created->definition->creation.creator==tree->method,Error::kCreation);add_class(*created->definition);
        }}
      }
      for(auto value:seen){q.Require(value!=OwnerOccupancy::kUnused,Error::kCreation);}
      next=range.end;
    }
    return std::monostate{};
  });
}
std::variant<std::monostate, CreatorClassFailure> FinishCreatorClasses(
    const CreatorClassInput& input, CreatorClasses& plan, const GlobalScope* globals,
    FunctionOwnerId first_owner,const CaptureTree* parent,RecoveryMode recovery) {
  return Run([&](CreatorChecks& q) {
    q.Require(plan.occurrence == input.occurrence &&
                  plan.identity == input.identity &&
                  plan.creator == input.creator.Method() &&
                  plan.value_revision == input.creator.Graph().revision &&
                  plan.cfg_revision == input.creator.Graph().cfg_revision,
              Error::kCreation);
    auto checked=VerifyCreatorClassOwners(plan,first_owner);
    if(const auto* failure=std::get_if<CreatorClassFailure>(&checked))
      throw *failure;
    std::uint64_t next=first_owner.value;
    for (auto& task:plan.tasks) {
      q.operation = task.operation;
      q.Require(task.owners && ValidClassOwnerRange(*task.owners,next) && task.preparation,Error::kCreation);
      const auto& preparation = *task.preparation;
      std::optional<ClassStaticFields> certified_initializer;
      std::optional<ClassSelfInitializationDiagnostic> class_diagnostic;
      q.Require(!preparation.shared_members ||
          (parent && preparation.shared_members == input.creator.Self(task.operation)), Error::kCreation);
      if (auto* self = input.creator.Self(task.operation); parent && self) {
        auto& retained = *self;
        q.Require(task.preparation->initializer_owners == retained.InitializerOwners() &&
                      task.preparation->initializer_owners > 0, Error::kCreation);
        const auto trailing = preparation.InstanceFieldOwners();
        const auto count = task.owners->end - next;
        q.Require(trailing <= count && preparation.initializer_owners <= count - trailing,
            Error::kCreation);
        const auto initializer_start = task.owners->end - trailing - preparation.initializer_owners;
        auto diagnostic = BindDeferredClassSelf(
            input.file, input.header, input.index, input.lookup, input.roles,
            input.classes, input.creator, retained,
            *task.tree, {static_cast<std::uint32_t>(initializer_start)},
            *parent, input.storage,
            globals ? globals->module_enclosure : nullptr, globals,
            preparation.shared_members ? std::optional{FunctionOwnerId{static_cast<std::uint32_t>(next)}} : std::nullopt);
        if ((retained.family || (retained.flow && retained.initializer.tree.class_scope)) &&
            diagnostic.recovery &&
            diagnostic.recovery->kind ==
                ClassSelfInitializationError::kRecoveryGate &&
            diagnostic.recovery->projection ==
                ClassSelfInitializationFailure::Projection::
                    kClassInitializationPorts) {
          // Successful binding consumed the last (possibly nested) verification.
          // This path transfers the context and cannot retry the deferred plan.
          retained.evaluation = EvaluationPlan{};
          if (retained.family)
            certified_initializer.emplace(retained.initialization.Evidence().call,
                std::move(retained.context), std::move(*retained.family));
          else
            certified_initializer.emplace(retained.initialization.Evidence().call,
                std::move(retained.context), std::move(retained.initializer.tree),
                retained.initializer_family.members.front().function.Record(), std::move(*retained.flow));
          task.preparation->layout.class_self =
              std::move(task.tree->class_self);
          class_diagnostic = diagnostic;
        } else {
          FamilyFileFailure refused{ClassSelfError::kRecoveryGate};
          refused.method = diagnostic.initializer;
          refused.root = input.occurrence.family_root;
          if (diagnostic.recovery &&
              diagnostic.recovery->kind ==
                  ClassSelfInitializationError::kResourceLimit)
            refused.cause = ClassSelfError::kResourceLimit;
          else if (diagnostic.recovery &&
                   diagnostic.recovery->kind ==
                       ClassSelfInitializationError::kWorkLimit)
            refused.cause = ClassSelfError::kWorkLimit;
          refused.class_self_initialization = std::move(diagnostic);
          throw CreatorClassFailure{
              ClassTreeFailure{FamilyPrepareFailure{std::move(refused)}},
              task.operation};
        }
      }
      const auto* private_class = input.creator.PrivateClassAt(task.operation);
      auto completed = BuildClassTree(
          input.file, input.header, input.index, input.lookup, input.roles,
          input.functions, input.classes, input.creator, task.operation,
          input.identity, globals, task.initializer, task.definitions,
          recovery, {static_cast<std::uint32_t>(next)}, parent,
          &*task.preparation, input.storage,
          certified_initializer ? &*certified_initializer : nullptr, private_class);
      if (class_diagnostic)
        if (const auto* error = std::get_if<ClassTreeFailure>(&completed))
          if (const auto* prepare = std::get_if<FamilyPrepareFailure>(error))
            if (const auto* family =
                    std::get_if<FamilyTreeFailure>(&prepare->cause);
                family && family->abi_lengths && family->method) {
              auto diagnostic = std::move(*class_diagnostic);
              diagnostic.recovery->kind =
                  ClassSelfInitializationError::kRecoveryGate;
              diagnostic.recovery->projection =
                  ClassSelfInitializationFailure::Projection::kMemberAbi;
              diagnostic.recovery->location = {};
              diagnostic.recovery->location.method = *family->method;
              diagnostic.recovery->abi_lengths =
                  ClassSelfInitializationFailure::AbiLengths{
                      *family->method, family->abi_lengths->declared,
                      family->abi_lengths->signature};
              FamilyFileFailure refused{ClassSelfError::kRecoveryGate};
              refused.method = *family->method;
              refused.root = input.occurrence.family_root;
              refused.class_self_initialization = std::move(diagnostic);
              throw CreatorClassFailure{
                  ClassTreeFailure{FamilyPrepareFailure{std::move(refused)}},
                  task.operation};
            }
      auto definition = q.Take<ClassTree>(std::move(completed));
      q.Require(definition.name==task.tree->name && definition.callable==task.tree->callable &&
          definition.member_sites==task.tree->member_sites && definition.DraftPrepared(),Error::kCreation);
      next+=definition.constructor->Family().OwnerCount();
      for(const auto& member:definition.members)
        if (member) next += member->Family().OwnerCount();
      for(const auto& site:definition.definitions)
        for (const auto& member : site.bodies)
          if (member) next += member->Family().OwnerCount();
      for(const auto& gap:definition.omissions)if(gap.later_body)next+=gap.later_body->reserved_owners;
      for(const auto& site:definition.definitions)for(const auto& gap:site.omissions)
        if(gap && gap->later_body)next+=gap->later_body->reserved_owners;
      if (definition.initializer) next += definition.initializer->OwnerCount();
      if (definition.instance_fields) next += definition.instance_fields->OwnerCount();
      q.Require(next==task.owners->end,Error::kCreation);
      *task.tree=std::move(definition);
      task.preparation.reset();
    }
    if (!plan.enclosing_owner_check) {
      const auto owners = VerifyFinishedClassOwners(plan, first_owner);
      if (const auto* failure = std::get_if<CreatorClassFailure>(&owners)) throw *failure;
    }
    return std::monostate{};
  });
}
}
