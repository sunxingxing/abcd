// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_self_initialization.h"
#include "../analysis/value_edits.h"
#include "../analysis/method_analysis_context.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/abc/profile_capabilities.h"
#include "class_self_resource.h"
#include "class_tree.h"
#include "creator_classes.h"
#include "effect_order.h"
#include "family_file.h"
#include "function_captures.h"
#include "phased_capture_cells.h"
#include "tree_constants.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ClassSelfInitializationError;
class Check {
 public:
  explicit Check(const ClassSelfInitializationInput& input)
      : input(input) {
    failure.creator = input.creator.Method();
    failure.location = OperationLocation(input.creator.Graph(),
                                         input.call.call, failure.creator);
    failure.creation = input.call.creation;
  }
  void Require(bool ok, Error error) const {
    if (!ok) {
      auto f = failure;
      f.kind = error;
      throw f;
    }
  }
  template <class T>
  void Reserve(std::vector<T>& v, std::size_t n) {
    v.reserve(n);
  }
  template <class T>
  void Append(std::vector<T>& v, T value) {
    if (v.size() == v.capacity()) {
      Require(v.size() <= UINT32_MAX / 2, Error::kResourceLimit);
      Reserve(v, v.empty() ? 1 : 2 * v.size());
    }
    v.push_back(std::move(value));
  }
  template <class T, class... E>
  const T* Get(const std::variant<E...>& result, Error error) const {
    const auto* value = std::get_if<T>(&result);
    Require(value, ClassSelfResource(result).value_or(error));
    return value;
  }
  const ClassSelfInitializationInput& input;

  ClassSelfInitializationFailure failure{Error::kCorrespondence};
};
// Cell IDs are used only inside their owning plan. Crossing the occurrence
// boundary resolves an address through the real environment ancestry instead.
bool SelfAt(ClassCreator parent, const CellPlan& cells, OpId creation,
            IncomingCell incoming, OpId allocation, LexicalSlot slot,
            Check& q) {
  q.Require(parent.Environments() &&
                creation.value < parent.Environments()->flow.before.size(),
            Error::kStorage);
  const auto& env = *parent.Environments();
  q.Require(env.flow.before[creation.value].has_value(), Error::kStorage);
  const auto bound = env.flow.environments.ResolveCapture(
      *env.flow.before[creation.value], incoming.depth, incoming.slot);
  const auto* binding = std::get_if<LexicalBinding>(&bound);
  q.Require(binding, Error::kStorage);
  const auto* local = std::get_if<EnvironmentId>(&binding->environment);
  if (!local) return false;
  q.Require(local->value < cells.allocations.size(), Error::kStorage);
  return cells.allocations[local->value] == allocation &&
         binding->slot.value == slot.value;
}
enum class RootRole : std::uint8_t {
  kStaticInitializer,
  kInstanceInitializer,
  kConstructor,
  kLiteralMember,
  kPrivateTemplate,
  kDefinedMember
};
using RootKey =
    std::tuple<RootRole, std::uint32_t, std::uint32_t, std::uint32_t>;
using NestedRootKey = std::tuple<std::uint32_t, std::uint32_t, OpId, RootKey>;
ClassCreator Owner(const FamilyFunction& function) {
  return function.Phase() ? ClassCreator{*function.Phase()} : ClassCreator{function.Normal()};
}
// Re-resolve the nested body's exact template and occurrence. An external
// class root uses its creator's working graph, never the outer class's graph.
NestedRootKey NestedRoot(const ClassSelfFamilyInput& root, std::size_t id,
                         const ClassSelfInitializationInput& input, Check& q) {
  const auto& edge = *root.parent;
  q.Require(edge.family < id && edge.member < input.families[edge.family].family.members.size(), Error::kOccurrence);
  q.Require(!input.families[edge.family].family.members[edge.member].function.Dynamic(), Error::kOccurrence);
  const auto creator = Owner(input.families[edge.family].family.members[edge.member].function);
  const auto site = creator.Site(root.context);
  const auto& graph = creator.Graph();
  q.Require(site && site->value < graph.input.sites.size() && graph.input.sites[site->value] == edge.creation,
            Error::kOccurrence);
  const auto target = root.context.Target().value;
  if (const auto& initializer = root.context.InitializerSite()) {
    const auto* occurrence = root.context.CreationSite();
    q.Require(initializer->creation == edge.owner && initializer->method == edge.creation &&
                  occurrence && occurrence->creator == creator.Method() &&
                  root.context.Callable() == CallableKind::kMethod && !root.context.Frame().parameters,
              Error::kOccurrence);
    const auto role = initializer->kind == ClassInitializerKind::kStatic ?
        RootRole::kStaticInitializer : RootRole::kInstanceInitializer;
    return {edge.family, edge.member, edge.owner, {role, edge.creation.value, target, 0}};
  }
  if (const auto* c = root.context.ConstructorSite()) {
    q.Require(c->creator == creator.Method() && edge.creation == edge.owner, Error::kOccurrence);
    return {edge.family, edge.member, edge.owner, {RootRole::kConstructor, edge.creation.value, target, 0}};
  }
  if (const auto* m = root.context.ClassSite()) {
    q.Require(m->creator == creator.Method() && edge.creation == edge.owner, Error::kOccurrence);
    return {edge.family, edge.member, edge.owner, {RootRole::kLiteralMember, edge.creation.value, target, m->property}};
  }
  const auto* context = root.context.ClassContext();
  const auto* d = context ? context->DefinedMember() : nullptr;
  q.Require(d && d->function.creator == creator.Method(), Error::kOccurrence);
  return {edge.family, edge.member, edge.owner,
      {RootRole::kDefinedMember, edge.creation.value, target, static_cast<std::uint32_t>(d->kind)}};
}

std::vector<bool> IndexNestedRoots(const ClassSelfInitializationInput& input,
    const FileFamily& family, std::uint32_t f, std::uint32_t m,
    std::vector<NestedRootKey>& expected, std::size_t& next_creator, Check& q) {
  const auto& member = family.members[m];
  if (member.classes.empty()) return {};
  const auto creator = Owner(member.function);
  const auto& graph = creator.Graph();
  q.Require(next_creator < input.nested_creators.size(), Error::kOccurrence);
  const auto& checked = input.nested_creators[next_creator++];
  const auto& plan = checked.Plan();
  q.Require(checked.Key() == std::pair{f, m} && &checked.Graph() == &graph &&
      plan.identity == creator.Identity() && plan.creator == creator.Method() &&
      plan.value_revision == graph.revision && plan.cfg_revision == graph.cfg_revision,
      Error::kOccurrence);
  std::vector<bool> covered;
  q.Reserve(covered, graph.ops.size()); covered.resize(graph.ops.size());
  const auto include = [&](OpId id) {
    q.Require(id.value < covered.size() && !covered[id.value], Error::kOccurrence);
    covered[id.value] = true;
  };
  for (const auto& task : plan.tasks) {
    q.failure.location = OperationLocation(graph, task.operation, creator.Method());
    include(task.operation);
    const auto append = [&](RootKey key) { q.Append(expected, NestedRootKey{f, m, task.operation, key}); };
    append({RootRole::kConstructor, task.operation.value, task.tree->creation.target.value, 0});
    for (const auto id : task.tree->member_sites) {
      const auto* method = input.classes.At(id);
      q.Require(method, Error::kOccurrence);
      append({RootRole::kLiteralMember, task.operation.value, method->target.value, method->property});
    }
    const auto include_method = [&](OpId operation, RootRole role, std::uint32_t kind) {
      include(operation);
      const auto* creation = std::get_if<ValueFunctionCreation>(&graph.ops[operation.value].operation);
      q.Require(creation, Error::kOccurrence);
      const auto resolved = abc::ResolvePoolReference(input.file, input.header, input.index, creator.Method(),
          creation->method, abc::PoolEntityKind::kMethod);
      const auto* target = std::get_if<abc::PoolReference>(&resolved);
      q.Require(target, Error::kOccurrence);
      append({role, operation.value, target->offset.value, kind});
    };
    // The checked creator plan owns the exact static call and receiver. Its
    // closure creation is also a child of this family and owns a distinct body.
    if (task.initializer) {
      q.Require(task.initializer->creation == task.operation, Error::kOccurrence);
      include_method(task.initializer->method, RootRole::kStaticInitializer, 0);
    }
    for (const auto& instance : InstanceInitializersAt(creator.Instances(), task.operation)) {
      // Same verified stored occurrence used when preparing the field family.
      include_method(instance.method, RootRole::kInstanceInitializer, 0);
    }
    for (const auto& definition : task.definitions) for (const auto& method : definition.Methods()) {
      if (method.operation)
        include_method(*method.operation, RootRole::kDefinedMember, static_cast<std::uint32_t>(method.kind));
    }
  }
  return covered;
}
ClassSelfInitialization Derive(const ClassSelfInitializationInput& input,
                               Check& q, ClassSelfInstallations& installs) {
  const ClassCreator parent = input.creator;
  const auto& graph = parent.Graph();
  q.Require(parent.Cells() && parent.Environments() &&
                (!parent.Normal() ||
                 (parent.Normal()->values.method == parent.Method() &&
                  parent.Normal()->values.identity == parent.Identity())),
            Error::kOccurrence);
  auto discovered = FindClassSelfStores(
      graph, *parent.Environments(), *parent.Cells(),
      parent.Initializers());
  if (const auto* e = std::get_if<ClassSelfError>(&discovered)) {
    q.Require(false,
              *e == ClassSelfError::kResourceLimit ? Error::kResourceLimit
              : *e == ClassSelfError::kWorkLimit   ? Error::kWorkLimit
                                                   : Error::kInitialization);
  }
  const auto& stores = std::get<ClassSelfStores>(discovered);
  std::vector<const ClassSelfStore*> indexed;
  q.Reserve(indexed, stores.stores.size());
  for (const auto& store : stores.stores) {
    indexed.push_back(&store);
  }
  std::sort(indexed.begin(), indexed.end(), [&](const auto* a, const auto* b) {
    return a->creation < b->creation;
  });
  const auto found =
      std::lower_bound(indexed.begin(), indexed.end(), input.call.creation,
                       [&](const auto* store, auto id) {
                         return store->creation < id;
                       });
  q.Require(found != indexed.end() &&
                (*found)->creation == input.call.creation &&
                (*found)->initializer == input.call.call,
            Error::kInitialization);
  const auto& store = **found;
  const auto* local = std::get_if<AllocatedCell>(
      &parent.Cells()->cells[store.cell.value].storage);
  q.Require(local && local->allocation == store.allocation, Error::kStorage);
  q.failure.allocation = store.allocation;
  q.failure.store = store.store;
  q.failure.slot = local->slot;
  ClassSelfInitialization result{parent.Identity(),
                                 input.occurrence,
                                 parent.Method(),
                                 {},
                                 graph.revision,
                                 graph.cfg_revision,
                                 input.call,
                                 store.allocation,
                                 store.store,
                                 local->slot};
  const auto& invocation = graph.ops[input.call.call.value];
  // In a phased graph the receiver is a pure register copy of the class,
  // already proved by the initializer-call census.
  q.Require(parent.Phase() ||
                graph.ops[input.call.creation.value].result == input.call.receiver,
            Error::kOccurrence);
  q.Require(invocation.use_count == 2 &&
                std::get_if<ValueInvoke>(&invocation.operation),
            Error::kOccurrence);
  const auto* callee =
      std::get_if<ValueId>(&graph.uses[invocation.first_use.value].operand);
  // Phased graphs keep pure register copies of the callee as well.
  const auto root = callee && parent.Phase()
                        ? std::optional{CopyRoot(graph, *callee)}
                        : callee ? std::optional{*callee} : std::nullopt;
  const auto* source =
      root ? std::get_if<OpResult>(&graph.values[root->value].origin) : nullptr;
  q.Require(source && source->op == input.call.method &&
                std::get_if<ValueId>(
                    &graph.uses[invocation.first_use.value + 1].operand) &&
                std::get<ValueId>(
                    graph.uses[invocation.first_use.value + 1].operand) ==
                    input.call.receiver,
            Error::kOccurrence);
  std::vector<bool> covered;
  q.Reserve(covered, graph.ops.size());
  covered.resize(graph.ops.size());
  covered[input.call.creation.value] = true;
  // The stored instance initializer is a field-owning member of this class;
  // only constructing the class can run it.
  std::vector<OpId> homes;
  const auto instances = InstanceInitializersAt(parent.Instances(), input.call.creation);
  q.Reserve(homes, instances.size());
  for (const auto& instance : instances) {
    covered[instance.method.value] = true;
    homes.push_back(instance.method);
  }
  std::sort(homes.begin(), homes.end(), [&](OpId a, OpId b) { return a < b; });
  auto& owned = installs.definitions;
  auto projected = ProjectClassInstallations(graph, input.call.creation,
      parent.InitializerFacts(), parent.SelfOrder(), homes, owned, installs.order);
  const auto* members = q.Get<ClassDefinitionProjection>(projected, Error::kOrder);
  installs.owners = std::move(std::get<ClassDefinitionProjection>(projected).owners);
  auto layout_result =
      BuildClassLayout(input.file, input.header, input.index, input.lookup,
                       input.roles, input.classes, parent, input.call.creation,
                       parent.Identity(), nullptr, owned);
  const auto* layout = q.Get<ClassTree>(layout_result, Error::kCorrespondence);
  std::vector<RootKey> expected, actual;
  q.Reserve(expected, 2 + layout->member_sites.size() + 2 * owned.size());
  q.Reserve(actual, input.families.size());
  expected.emplace_back(RootRole::kStaticInitializer, input.call.method.value, 0, 0);
  expected.emplace_back(RootRole::kConstructor, input.call.creation.value,
                        layout->creation.target.value, 0);
  for (const auto& instance : instances) {
    const auto& method = graph.ops[instance.method.value];
    const auto* creation = std::get_if<ValueFunctionCreation>(&method.operation);
    q.Require(creation, Error::kOccurrence);
    const auto resolved = abc::ResolvePoolReference(input.file, input.header,
        input.index, parent.Method(), creation->method, abc::PoolEntityKind::kMethod);
    const auto* target = std::get_if<abc::PoolReference>(&resolved);
    q.Require(target, Error::kOccurrence);
    expected.emplace_back(RootRole::kInstanceInitializer, instance.method.value,
                          target->offset.value, 0);
  }
  for (const auto id : layout->member_sites) {
    const auto* member = input.classes.At(id);
    q.Require(member, Error::kOccurrence);
    expected.emplace_back(RootRole::kLiteralMember, input.call.creation.value,
                          member->target.value, member->property);
  }
  // Private templates share an installation operation. Each ordinal
  // contributes its own capture and write obligations to the census.
  if (const auto& installed = layout->installed_methods) {
    for (const auto& method : installed->table->methods) {
      q.Require(method.target.value < input.index.methods.size(), Error::kOccurrence);
      q.Append(expected, RootKey{RootRole::kPrivateTemplate, installed->operation.value,
          input.index.methods[method.target.value].offset.value, method.ordinal});
    }
  }
  std::vector<std::optional<RootKey>> defined_members;
  q.Reserve(defined_members, graph.ops.size());
  defined_members.resize(graph.ops.size());
  for (const auto& definition : owned)
    for (const auto& member : definition.Methods()) {
      if (!member.operation) continue;
      q.Require(member.operation->value < graph.ops.size(), Error::kOccurrence);
      const auto* function = std::get_if<ValueFunctionCreation>(
          &graph.ops[member.operation->value].operation);
      q.Require(function, Error::kOccurrence);
      const auto resolved = abc::ResolvePoolReference(
          input.file, input.header, input.index, parent.Method(),
          function->method, abc::PoolEntityKind::kMethod);
      const auto* target = std::get_if<abc::PoolReference>(&resolved);
      q.Require(target, Error::kOccurrence);
      const RootKey key{RootRole::kDefinedMember, member.operation->value,
                        target->offset.value,
                        static_cast<std::uint32_t>(member.kind)};
      q.Require(!defined_members[member.operation->value], Error::kOccurrence);
      defined_members[member.operation->value] = key;
      expected.push_back(key);
    }
  bool initializer_seen = false;
  bool signature_self_read = false;
  std::size_t next_creator = 0;
  std::vector<NestedRootKey> nested_expected, nested_actual;
  std::vector<std::vector<std::vector<bool>>> self_cells;
  q.Reserve(self_cells, input.families.size()); self_cells.resize(input.families.size());
  for (std::size_t f = 0; f < input.families.size(); ++f) {
    const auto& root = input.families[f];
    const auto& family = root.family;
    q.Require(!family.members.empty() &&
                  root.context.Identity() == parent.Identity() &&
                  family.members.front().function.Identity() ==
                      parent.Identity(),
              Error::kOccurrence);
    const auto creation = [&] {
      if (root.parent) return root.parent->creation;
      // File occurrences use original PCs. The creator owns their
      // correspondence with the working graph after async normalization.
      const auto site = parent.Site(root.context);
      q.Require(site && site->value < graph.input.sites.size() &&
                    graph.input.sites[site->value],
                Error::kOccurrence);
      return *graph.input.sites[site->value];
    }();
    const bool initializer = !root.parent && creation == input.call.method;
    if (root.parent) {
      q.Append(nested_actual, NestedRoot(root, f, input, q));
      q.Append(result.nested_roots, ClassSelfNestedRoot{static_cast<std::uint32_t>(f), *root.parent});
    } else if (initializer) {
      q.Require(!initializer_seen && root.context.CreationSite() &&
                    root.context.Callable() == CallableKind::kMethod &&
                    !root.context.Frame().parameters,
                Error::kOccurrence);
      initializer_seen = true;
      q.failure.initializer = root.context.Target();
      result.initializer = root.context.Target();
      actual.emplace_back(RootRole::kStaticInitializer, creation.value, 0, 0);
    } else if (const auto& field = root.context.InitializerSite()) {
      q.Require(field->kind == ClassInitializerKind::kInstance &&
                    field->creation == input.call.creation && field->method == creation &&
                    root.context.Callable() == CallableKind::kMethod &&
                    root.context.CreationSite() && !root.context.Frame().parameters,
                Error::kOccurrence);
      actual.emplace_back(RootRole::kInstanceInitializer, creation.value,
                          root.context.Target().value, 0);
    } else if (const auto* context = root.context.ClassContext(); context && context->TemplateSite()) {
      const auto& method = *context->TemplateSite();
      const auto& installed = layout->installed_methods;
      q.Require(installed && installed->operation == creation && installed->pc == method.installation &&
          method.creator == parent.Method() && method.target == root.context.Target() &&
          method.class_site == layout->creation.original_pc.value_or(layout->creation.pc), Error::kOccurrence);
      actual.emplace_back(RootRole::kPrivateTemplate, creation.value, method.target.value, method.ordinal);
    } else {
      const auto* c = root.context.ConstructorSite();
      const auto* m = root.context.ClassSite();
      const auto* d = root.context.ClassContext()
                          ? root.context.ClassContext()->DefinedMember()
                          : nullptr;
      bool defined = d && creation.value < defined_members.size() &&
                     defined_members[creation.value] &&
                     d->function.target == root.context.Target() &&
                     std::get<2>(*defined_members[creation.value]) ==
                         root.context.Target().value &&
                     std::get<3>(*defined_members[creation.value]) ==
                         static_cast<std::uint32_t>(d->kind);
      if (defined)
        actual.push_back(*defined_members[creation.value]);
      else if (c)
        actual.emplace_back(RootRole::kConstructor, creation.value,
                            c->target.value, 0);
      else if (m)
        actual.emplace_back(RootRole::kLiteralMember, creation.value,
                            m->target.value, m->property);
      q.Require(defined ||
                    (c && c->creator == parent.Method() &&
                     creation == input.call.creation) ||
                    (m && m->creator == parent.Method() &&
                     creation == input.call.creation),
                Error::kOccurrence);
    }
    q.Require(
        !root.parent && root.context.CreationSite()
            ? root.context.CreationSite()->creator == parent.Method()
            : true,
        Error::kOccurrence);
    if (!root.parent) covered[creation.value] = true;
    using ChildKey = std::pair<std::uint32_t, std::uint32_t>;
    std::vector<ChildKey> required_children, actual_children;
    std::size_t barriers = 0;
    for (const auto& member : family.members) {
      q.Require(member.function.Children().size() <= SIZE_MAX - barriers,
                Error::kResourceLimit);
      barriers += member.function.Children().size();
    }
    q.Reserve(required_children, barriers);
    q.Reserve(actual_children, family.members.size() - 1);
    for (std::size_t m = 0; m < family.members.size(); ++m) {
      const auto& member = family.members[m];
      if (const auto* plan = member.function.Dynamic()) {
        // Only the occurrence and revision cross this boundary. The sealed
        // method cannot implement the initializer or own a class-self cell.
        const bool closed = m ? member.context && member.incoming &&
            member.context->Callable() == CallableKind::kAsyncArrow &&
            plan->MatchesOwner(*member.context)
            : !initializer && !member.context && !member.incoming && family.members.size() == 1 &&
              ((f && root.context.ClassSite() && root.context.Callable() == CallableKind::kMethod) ||
               (!f && root.context.ConstructorSite() &&
                root.context.Callable() == CallableKind::kDerivedConstructor)) && plan->MatchesOwner(root.context);
        q.Require(closed && !member.function.Storage() && !member.function.Defaults() &&
                      member.classes.empty() && member.children.empty() &&
                      member.objects.empty() && member.arrays.empty(),
                  Error::kOccurrence);
      }
      const auto original = member.function.Capture().OriginalInput();
      const auto nested = IndexNestedRoots(input, family, static_cast<std::uint32_t>(f),
          static_cast<std::uint32_t>(m), nested_expected, next_creator, q);
      for (const auto site : member.function.Children()) {
        q.Require(site.value < original.Instructions().size(),
                  Error::kOccurrence);
        const auto& instruction = original.Instructions()[site.value];
        if (!nested.empty()) {
          const auto& working = member.function.Graph();
          q.Require(site.value < working.input.sites.size(), Error::kOccurrence);
          const auto operation = working.input.sites[site.value];
          if (operation && operation->value < nested.size() && nested[operation->value]) continue;
        }
        if (std::holds_alternative<FunctionCreation>(instruction.operation)) {
          required_children.emplace_back(static_cast<std::uint32_t>(m),
                                         site.value);
        } else if (const auto* object = std::get_if<BufferedObjectCreation>(
                       &instruction.operation)) {
          const MethodConstants constants(input.file, input.header, input.index,
                                          member.function.Method());
          auto parsed = ReadObjectBuffer(
              *object, instruction.origin.value_or(instruction.pc), constants, ObjectBufferMode::kDescriptors);
          const auto* buffer = q.Get<ObjectBuffer>(parsed, Error::kWrite);
          // Empty accessor descriptors hide no closure under the pinned
          // runtime. Actual installed methods still owe their own child edge.
          for (std::size_t key = 0; key < buffer->keys.size(); ++key) {
            q.Require(!IsBufferAccessor(*buffer, key) ||
                          abc::HasPinnedRuntimeSemantics(parent.Identity().profile),
                      Error::kWrite);
            if (IsBufferMethod(*buffer, key))
              q.Append(required_children, ChildKey{static_cast<std::uint32_t>(m), site.value});
          }
        } else if (const auto* array = std::get_if<BufferedArrayCreation>(
                       &instruction.operation)) {
          auto parsed = ReadBufferedArray(input.file, input.header, input.index,
                                          member.function.Method(), *array);
          const auto* buffer = q.Get<BufferedArray>(parsed, Error::kWrite);
        } else
          q.Require(false, Error::kScope);  // Nested class ownership is not
                                            // this certificate's scope.
      }
      if (m) {
        q.Require(member.incoming && member.incoming->parent.value < m,
                  Error::kOccurrence);
        actual_children.emplace_back(member.incoming->parent.value,
                                     member.incoming->site.value);
      }
    }
    std::sort(required_children.begin(), required_children.end(),
              [&](const auto& a, const auto& b) {
                return a < b;
              });
    std::sort(actual_children.begin(), actual_children.end(),
              [&](const auto& a, const auto& b) {
                return a < b;
              });
    q.Require(required_children == actual_children, Error::kWrite);
    auto& self = self_cells[f];
    q.Reserve(self, family.members.size());
    self.resize(family.members.size());
    for (std::size_t m = 0; m < family.members.size(); ++m) {
      const auto& member = family.members[m];
      const auto& function = member.function;
      const auto view = function.Capture();
      const auto source_input = view.Input();
      q.Require(function.Identity() == parent.Identity() &&
                    function.Record() == parent.Record(),
                Error::kOccurrence);
      q.Append(result.owners,
               ClassSelfFamilyStamp{
                   static_cast<std::uint32_t>(f), static_cast<std::uint32_t>(m),
                   function.Method(), view.Revision(), view.Cfg()});
      const auto* cells = function.Cells();
      const auto* environments = view.Environments();
      if (m == 0)
        q.Require(source_input.MatchesOwner(root.context) &&
                      root.context.Target() == function.Method(),
                  Error::kOccurrence);
      if (m == 0)
        q.Require(source_input.MatchesOwner(root.context) &&
                      root.context.Target() == function.Method(),
                  Error::kOccurrence);
      else {
        q.Require(member.incoming && member.context &&
                      member.incoming->parent.value < m,
                  Error::kOccurrence);
        const auto& edge = *member.incoming;
        const auto& predecessor = family.members[edge.parent.value].function;
        q.Require(!predecessor.Dynamic(), Error::kOccurrence);
        const auto* phase = predecessor.Phase();
        const auto checked =
            phase ? VerifyPhasedCaptureCells(
                        input.index, input.lookup, phase->Phases(),
                        predecessor.Body(), phase->Locals(),
                        {*edge.phase_operation, edge.site, edge.creation},
                        function.Capture(), *member.context, edge.cells,
                        predecessor.Cells())
                  : VerifyCaptureCells(input.index, predecessor.NormalCapture(),
                                       function.Capture(), edge.site,
                                       edge.creation, edge.cells);
      }
      if (!cells) {
        q.Require(source_input.Captures().empty() && !environments,
                  Error::kStorage);
        continue;
      }
      q.Require(environments, Error::kStorage);
      const auto& g = function.Graph();
      // The plan, captures and effect order all inspect this same immutable member.
      const analysis::EnsureMethodAnalysis member_analysis(g);
      const auto verified =
          function.Phase()
              ? VerifyPhasedCellPlan(g, *environments, *cells)
              : VerifyCellPlan(g, *environments, *cells);
      if (const auto* e = std::get_if<CellError>(&verified))
        q.Require(false, *e == CellError::kResourceLimit ? Error::kResourceLimit
                         : *e == CellError::kWorkLimit   ? Error::kWorkLimit
                                                         : Error::kStorage);
      if (!function.Phase()) {
        const auto& defaults = function.Defaults();
        const auto captures = VerifyFunctionCaptures(function.Normal().input, g,
            *environments, defaults ? &*defaults : nullptr);
      }
      std::vector<const ValueExceptionalExit*> exceptions;
      q.Reserve(exceptions, g.ops.size());
      exceptions.resize(g.ops.size());
      for (const auto& exit : g.exceptional_exits) {
        q.Require(
            exit.op.value < exceptions.size() && !exceptions[exit.op.value],
            Error::kCatchState);
        exceptions[exit.op.value] = &exit;
      }
      std::optional<EffectOrder> read_order;
      q.Reserve(self[m], cells->cells.size());
      self[m].resize(cells->cells.size());
      for (std::size_t c = 0; c < cells->cells.size(); ++c) {
        const auto& cell = cells->cells[c];
        const auto* incoming = std::get_if<IncomingCell>(&cell.storage);
        if (!incoming) continue;
        bool alias = false;
        OpId at = creation;
        if (m == 0 && !root.parent)
          alias = SelfAt(parent, *parent.Cells(), creation, *incoming,
                         store.allocation, local->slot, q);
        else if (m == 0) {
          const auto& edge = *root.parent;
          const auto& predecessor = input.families[edge.family].family.members[edge.member].function;
          const auto* storage = predecessor.Cells();
          const auto* env = predecessor.Capture().Environments();
          q.Require(storage && env, Error::kStorage);
          const auto target = FindDemandCell(predecessor.Graph(), *env, *storage,
              CellDemand{at, {incoming->depth, incoming->slot}});
          q.Require(target && target->value < self_cells[edge.family][edge.member].size(), Error::kStorage);
          alias = self_cells[edge.family][edge.member][target->value];
        }
        else {
          const auto& edge = *member.incoming;
          const auto& predecessor = family.members[edge.parent.value].function;
          const auto& pg = predecessor.Graph();
          q.Require(edge.site.value < pg.input.sites.size() &&
                        pg.input.sites[edge.site.value],
                    Error::kOccurrence);
          at = *pg.input.sites[edge.site.value];
          const auto target = FindDemandCell(
              pg, *predecessor.Capture().Environments(), *predecessor.Cells(),
              CellDemand{at, {incoming->depth, incoming->slot}});
          q.Require(target && target->value < self[edge.parent.value].size(),
                    Error::kStorage);
          alias = self[edge.parent.value][target->value];
        }
        self[m][c] = alias;
        q.Append(result.captures,
                 ClassSelfCapture{static_cast<std::uint32_t>(f),
                                  static_cast<std::uint32_t>(m), *incoming, at,
                                  alias});
        if (!alias) continue;
        for (std::uint32_t a = 0; a < cell.count; ++a) {
          const auto& access = cells->accesses[cell.first + a];
          q.failure.location =
              OperationLocation(g, access.operation, function.Method());
          q.failure.read = access.operation;
          q.failure.guard.reset();
          q.failure.use.reset();
          q.Require(access.kind == CellAccessKind::kLoad, Error::kWrite);
          const auto& read = g.ops[access.operation.value];
          q.Require(read.result.has_value(), Error::kGuard);
          if (const auto* phase = function.Phase()) {
            // The phased input already retains the exact read/guard pair and
            // successful Commit. CaptureDomain describes the binder's input
            // requirement, which can be SourceAccess after coroutine cleanup.
            const auto& guarded = phase->GuardedReads();
            q.Require(guarded.revision == g.revision && guarded.cfg_revision == g.cfg_revision,
                      Error::kCorrespondence);
            const auto pair = std::lower_bound(guarded.reads.begin(), guarded.reads.end(),
                access.operation, [&](const auto& candidate, OpId id) {
                  return candidate.read < id;
                });
            q.Require(pair != guarded.reads.end() && pair->read == access.operation &&
                          pair->value == *read.result,
                      Error::kGuard);
            q.failure.guard = pair->guard;
            q.Append(result.reads,
                     ClassSelfRead{static_cast<std::uint32_t>(f), static_cast<std::uint32_t>(m),
                                   pair->read, pair->guard, pair->value, pair->handler});
            continue;
          }
          // VerifyFunctionCaptures established the exact original load. The
          // input domain is the caller's requirement, while the SSA use and
          // effect order below establish the actual guard for this load.
          std::optional<OpId> guard;
          for (auto u = g.values[read.result->value].first_use; u;
               u = g.uses[u->value].next) {
            q.Require(u->value < g.uses.size(), Error::kGuard);
            const auto& use = g.uses[u->value];
            const auto* owner = std::get_if<OpId>(&use.owner);
            if (owner && std::holds_alternative<ValueGuard>(
                             g.ops[owner->value].operation)) {
              q.Require(!guard, Error::kGuard);
              guard = *owner;
            }
          }
          q.Require(guard.has_value(), Error::kGuard);
          q.failure.guard = guard;
          if (!read_order) {
            auto checked = BuildEffectOrder(g);
            q.Get<EffectOrder>(checked, Error::kOrder);
            read_order.emplace(std::get<EffectOrder>(std::move(checked)));
          }
          q.Require((*read_order)->after[access.operation.value] == guard &&
                        (*read_order)->before[guard->value] ==
                            EffectPredecessor{access.operation},
                    Error::kGuard);
          const auto& guard_op = g.ops[guard->value];
          q.Require(guard_op.life == ValueLife::kLive &&
                        guard_op.origin.value < g.origins.size(),
                    Error::kGuard);
          q.Require(guard_op.use_count == 1 && !guard_op.result &&
                        guard_op.first_use.value < g.uses.size(),
                    Error::kGuard);
          const auto& checked_value = g.uses[guard_op.first_use.value];
          const auto* value = std::get_if<ValueId>(&checked_value.operand);
          q.Require(checked_value.role == OperandRole::kGuardValue && value &&
                        *value == *read.result,
                    Error::kGuard);
          const auto* exception = exceptions[guard->value];
          q.Require(guard_op.exceptional == ExceptionalCompletion::kMayThrow &&
                        exception && !exception->handler &&
                        exception->origin == guard_op.origin &&
                        exception->before_throw == guard_op.before_throw,
                    Error::kCatchState);
          const auto guard_site = g.origins[guard_op.origin.value].site.value;
          q.Require(guard_site < source_input.Instructions().size(), Error::kGuard);
          const auto* named =
              std::get_if<HoleGuard>(&source_input.Instructions()[guard_site].operation);
          q.Require(named && std::holds_alternative<HoleNameSlot>(named->name),
                    Error::kGuard);
          q.Append(
              result.reads,
              ClassSelfRead{static_cast<std::uint32_t>(f),
                            static_cast<std::uint32_t>(m), access.operation,
                            *guard, *read.result, exception->handler});
        }
      }
      if (const auto& defaults = function.Defaults(); defaults && result.reads.empty() && !signature_self_read) {
        for (const auto& capture : defaults->SignatureCaptures()) {
          const auto cell = FindCell(*cells, capture.storage);
          q.Require(cell.has_value(), Error::kStorage);
          if (self[m][cell->value]) {
            signature_self_read = true;
            break;
          }
        }
      }
    }
  }
  const auto by_root = [&](const auto& a, const auto& b) { return a < b; };
  std::sort(nested_expected.begin(), nested_expected.end(), by_root);
  std::sort(nested_actual.begin(), nested_actual.end(), by_root);
  q.Require(next_creator == input.nested_creators.size() && nested_expected == nested_actual, Error::kOccurrence);
  // A projected parameter initializer still reads the same class binding.
  // Its original read and guard are independently checked by the signature.
  q.Require(initializer_seen && (!result.reads.empty() || signature_self_read), Error::kOccurrence);
  // A publication is a different event from filling the private self cell.
  // In particular, a module/outer-cell store cannot precede initialization.
  if (const auto result_value = graph.ops[input.call.creation.value].result) {
    for (auto use = graph.values[result_value->value].first_use; use;
         use = graph.uses[use->value].next) {
      const auto& occurrence = graph.uses[use->value];
      const auto* owner = std::get_if<OpId>(&occurrence.owner);
      if (!owner || *owner == store.store || *owner == input.call.call ||
          *owner == input.call.method)
        continue;
      const auto& op = graph.ops[owner->value];
      if (occurrence.role == OperandRole::kStoredValue) {
        q.failure.location =
            OperationLocation(graph, *owner, parent.Method());
        q.failure.use = use;
        // A private overwrite does not publish the stored class. Scope
        // still checks the entire chain through the initializer call.
        q.Require(installs.OwnsWrite(graph, input.call.creation, *owner) ||
                      installs.order.Before(graph, input.call.call, op.block, op.order),
                  Error::kOrder);
      }
    }
  }
  std::sort(expected.begin(), expected.end(),
            [&](const auto& a, const auto& b) {
              return a < b;
            });
  std::sort(actual.begin(), actual.end(), [&](const auto& a, const auto& b) {
    return a < b;
  });
  q.Require(actual == expected, Error::kOccurrence);
  std::vector<bool> inside;
  const auto& environments = *parent.Environments();
  q.Reserve(inside, environments.flow.environments.Size());
  inside.resize(environments.flow.environments.Size());
  for (std::size_t i = 0; i < inside.size(); ++i) {
    const auto* definition = environments.flow.environments.Find(
        EnvironmentId{static_cast<std::uint32_t>(i)});
    q.Require(definition && i < parent.Cells()->allocations.size(),
              Error::kStorage);
    inside[i] = parent.Cells()->allocations[i] == store.allocation;
    if (const auto* ancestor =
            std::get_if<EnvironmentId>(&definition->parent)) {
      q.Require(ancestor->value < i, Error::kStorage);
      inside[i] = inside[i] || inside[ancestor->value];
    }
  }
  // The creator's capture barriers are a complete inventory, including class
  // literal members. No closure created in the private environment is omitted.
  for (const auto site : parent.Children()) {
    q.Require(
        site.value < graph.input.sites.size() && graph.input.sites[site.value],
        Error::kOccurrence);
    const auto op = *graph.input.sites[site.value];
    if (covered[op.value]) continue;
    // Whether this occurrence captures the private activation is an ancestry
    // query, not a layout interval or a function-name check.
    q.Require(op.value < environments.flow.before.size() &&
                  environments.flow.before[op.value],
              Error::kStorage);
    const auto* active =
        std::get_if<EnvironmentId>(&*environments.flow.before[op.value]);
    if (active && inside[active->value]) {
      q.failure.location = OperationLocation(graph, op, parent.Method());
      q.Require(false, Error::kWrite);
    }
  }
  const auto method = input.lookup.Find(parent.Method());
  q.Require(method && method->value < input.index.methods.size() &&
                input.index.methods[method->value].code,
            Error::kOccurrence);
  // A phased creator keeps its handlers in the source tree: the class's cleanup
  // try is emitted as ordinary control, so there is no separated projection.
  if (!parent.Normal()) return result;
  const auto& normal = *parent.Normal();
  q.Require(!input.index.methods[method->value].code->try_count ||
                normal.cleanup != nullptr,
            Error::kCatchState);
  if (normal.cleanup) {
    const auto& original = normal.cleanup->Original();
    const auto& cleanup = normal.cleanup->Proof();
    q.Require(cleanup.Matches(parent.Identity().profile, normal.frame) &&
                  normal.body.tries.empty() && normal.body.handlers.empty() &&
                  original.instructions.size() == normal.body.instructions.size(),
              Error::kCatchState);
    const auto& invocation_origin = graph.origins[invocation.origin.value];
    q.Require(invocation_origin.site.value < original.instructions.size() &&
                  original.instructions[invocation_origin.site.value].offset == invocation_origin.pc &&
                  normal.body.instructions[invocation_origin.site.value].offset == invocation_origin.pc,
              Error::kCatchState);
    const auto& dispatch = cleanup.Dispatch();
    result.initializer_exception = dispatch.Find(invocation_origin.pc);
    q.Require(result.initializer_exception.has_value(), Error::kCatchState);
    const auto allocation_site =
        graph.origins[graph.ops[store.allocation.value].origin.value].site;
    for (const auto& handler : cleanup.Handlers()) {
      for (std::uint32_t p = 0; p < handler.pop_count; ++p) {
        const auto& pop = cleanup.Pops()[handler.first_pop + p];
        if (pop.allocation == InstructionId{allocation_site.value})
          q.Append(result.cleanup,
                   ClassSelfCleanup{handler.handler, pop.instruction,
                                    handler.rethrow});
      }
    }
    q.Require(!result.cleanup.empty() &&
                  std::any_of(result.cleanup.begin(), result.cleanup.end(),
                              [&](const auto& cleanup) {
                                return cleanup.handler ==
                                       result.initializer_exception->handler;
                              }),
              Error::kCatchState);
  } else
    q.Require(normal.body.tries.empty(), Error::kCatchState);
  return result;
}
}  // namespace
std::variant<ClassSelfInitializationProof, ClassSelfInitializationFailure>
ClassSelfInitializationProof::Build(const ClassSelfInitializationInput& input) {
  Check q(input);
  try {
    ClassSelfInitializationProof result;
    ClassSelfInstallations installs;
    result.evidence_ = Derive(input, q, installs);
    return result;
  } catch (const ClassSelfInitializationFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
std::variant<std::monostate, ClassSelfInitializationFailure>
VerifyClassSelfInitialization(const ClassSelfInitializationInput& input,
                              const ClassSelfInitialization& proposed,
                              ClassSelfInstallations* retained) {
  Check q(input);
  try {
    // Re-derive from original owner inputs. No proposed membership or
    // successful builder flag is read while computing storage, guards, writes
    // or cleanup.
    ClassSelfInstallations installs;
    const auto expected = Derive(input, q, installs);
    q.failure.location = OperationLocation(input.creator.Graph(),
                                           expected.store, expected.creator);
    q.failure.read.reset();
    q.failure.guard.reset();
    q.failure.use.reset();
    q.Require(expected.identity == proposed.identity &&
                  expected.occurrence == proposed.occurrence &&
                  expected.creator == proposed.creator &&
                  expected.initializer == proposed.initializer &&
                  expected.revision == proposed.revision &&
                  expected.control_revision == proposed.control_revision &&
                  expected.call == proposed.call,
              Error::kOccurrence);
    q.Require(expected.allocation == proposed.allocation &&
                  expected.slot.value == proposed.slot.value,
              Error::kStorage);
    q.Require(expected.store == proposed.store, Error::kInitialization);
    const auto locate_read = [&](const ClassSelfRead& read) {
      const auto& member =
          input.families[read.family].family.members[read.member].function;
      q.failure.location =
          OperationLocation(member.Graph(), read.guard, member.Method());
      q.failure.read = read.read;
      q.failure.guard = read.guard;
    };
    if (!expected.reads.empty()) locate_read(expected.reads.front());
    q.Require(expected.reads.size() == proposed.reads.size(), Error::kGuard);
    for (std::size_t i = 0; i < expected.reads.size(); ++i) {
      const auto& a = expected.reads[i];
      const auto& b = proposed.reads[i];
      locate_read(a);
      q.Require(a.family == b.family && a.member == b.member &&
                    a.read == b.read && a.guard == b.guard &&
                    a.value == b.value,
                Error::kGuard);
      q.Require(a.exception == b.exception, Error::kCatchState);
    }
    q.Require(expected.captures == proposed.captures, Error::kStorage);
    q.Require(
        expected.cleanup == proposed.cleanup &&
            expected.initializer_exception == proposed.initializer_exception,
        Error::kCatchState);
    q.Require(expected.owners == proposed.owners, Error::kCorrespondence);
    if (retained) *retained = std::move(installs);
    return std::monostate{};
  } catch (const ClassSelfInitializationFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
}  // namespace abcd::source
