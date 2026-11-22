#include "class_self_initialization_file.h"

#include <algorithm>
#include <new>
#include <set>
#include <stdexcept>

#include "class_self_deferred.h"
#include "class_self_resource.h"
#include "class_self_scope.h"
#include "class_tree.h"
#include "creator_classes.h"
#include "method_timing.h"
#include "phased_function_file.h"
namespace abcd::source {
namespace {
template <class T>
struct DeferredAllocator {
  using value_type = T;
  analysis::SemanticBudget* budget;
  template <class U>
  DeferredAllocator(const DeferredAllocator<U>& other) : budget(other.budget) {}
  explicit DeferredAllocator(analysis::SemanticBudget& left) : budget(&left) {}
  T* allocate(std::size_t n) {
    if (n > budget->bytes / sizeof(T)) throw std::bad_alloc{};
    budget->bytes -= n * sizeof(T);
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, std::size_t n) { std::allocator<T>{}.deallocate(p, n); }
  template <class U>
  bool operator==(const DeferredAllocator<U>& other) const {
    return budget == other.budget;
  }
};
}  // namespace

// An explicit occurrence walk over the already read ordinary families and
// their class-member edges. Visit members before returning their free-cell
// requirements to the creator. Retain the same prepared graphs for enclosure.
class ClassFamilyInputs {
 public:
  ClassFamilyInputs(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& functions,
      const analysis::ClassMethodSites& classes, FamilyModuleInput modules,
      analysis::SemanticBudget& budget, ClassSelfInitializationFailure& failure)
      : file_(file), header_(header), index_(index), lookup_(lookup), roles_(roles), functions_(functions),
        classes_(classes), modules_(modules), budget_(budget), failure_(failure) {}

  std::span<const ClassSelfFamilyInput> Read(FileFamily& initializer, const FunctionContext& context,
      ClassPreparation& members) {
    Append(inputs_, ClassSelfFamilyInput{initializer, context, {}});
    Append(preparations_, static_cast<FamilyPreparation*>(nullptr));
    for (auto& body : members.bodies) {
      Step();
      auto* member = std::get_if<FamilyPreparation>(&body);
      Require(member, Error::kWrite);
      Add(*member, {});
    }
    next_owner_ = members.next_owner;
    direct_roots_ = inputs_.size();
    struct Frame { std::uint32_t family; std::size_t first, end; bool entered = false; };
    std::vector<Frame> stack;
    std::set<std::uint32_t, std::less<>, DeferredAllocator<std::uint32_t>> active(
        std::less<>{}, DeferredAllocator<std::uint32_t>{budget_});
    for (std::size_t root = 0; root < direct_roots_; ++root) {
      Step(); Append(stack, Frame{static_cast<std::uint32_t>(root), 0, 0});
      while (!stack.empty()) {
        Step();
        const auto at = stack.size() - 1;
        const auto id = stack[at].family;
        const auto method = inputs_[id].context.Target().value;
        Step(1 + std::bit_width(active.size()));
        if (!stack[at].entered) {
          Require(active.insert(method).second, Error::kScope);
          const auto first = inputs_.size();
          Discover(id);
          const auto end = inputs_.size();
          stack[at] = {id, first, end, true};
          for (auto child = end; child != first; --child) {
            Step(); Append(stack, Frame{static_cast<std::uint32_t>(child - 1), 0, 0});
          }
        } else {
          std::vector<FamilyCellDemand> demands;
          for (auto child = stack[at].first; child != stack[at].end; ++child) {
            Step();
            const auto& parent = *inputs_[child].parent;
            for (const auto& capture : preparations_[child]->RootUses()) {
              Step(); Append(demands, FamilyCellDemand{{parent.member},
                  {parent.creation, capture.cell, capture.domain, capture.source}});
            }
          }
          if (!demands.empty()) {
            auto result = preparations_[id] ? preparations_[id]->RebindRequirements(
                file_, header_, index_, lookup_, demands, budget_) :
                RebindFamilyCellDemands(file_, header_, index_, lookup_, initializer, demands, budget_);
            const auto cost = Take<FamilyCellCost>(std::move(result));
            Admit(cost.allocated_bytes, 1); Step(cost.work);
          }
          active.erase(method);
          stack.pop_back();
        }
      }
    }
    std::sort(creators_.begin(), creators_.end(), [&](const auto& a, const auto& b) {
      Step(); return a.Key() < b.Key();
    });
    return inputs_;
  }
  std::span<const ClassSelfNestedCreator> Creators() const { return creators_; }
  ClassSelfNestedFamilies BindNested() {
    ClassSelfNestedFamilies nested;
    // Bottom-up demand rebinding is complete. Bind each root in the graph
    // that actually created it, even when the root itself creates classes.
    for (auto& checked : creators_) {
      Step();
      const auto [family, member] = checked.Key();
      const auto& function = inputs_[family].family.members[member].function;
      const auto creator = function.Phase() ? ClassCreator{*function.Phase()}
                                            : ClassCreator{function.Normal()};
      auto& plan = *checked.plan_;
      failure_.location = OperationLocation(checked.Graph(), plan.tasks.front().operation, creator.Method());
      const auto cost = Take<CreatorClassCost>(BindCreatorClasses(
          file_, header_, index_, lookup_, creator, function.Storage(), plan, budget_));
      Admit(cost.allocated_bytes, 1);
      Step(cost.work);
    }
    const auto count = inputs_.size() - direct_roots_;
    Admit(count, sizeof(ClassSelfFamilyInput));
    nested.roots.reserve(count);
    Admit(nested.roots.capacity() - count, sizeof(ClassSelfFamilyInput));
    for (auto i = direct_roots_; i < inputs_.size(); ++i) {
      Step();
      nested.roots.push_back(inputs_[i]);
    }
    if (count) {
      const auto size = inputs_.size();
      Admit(size, sizeof(std::uint64_t));
      nested.owner_counts.resize(size);
      Admit(nested.owner_counts.capacity() - size, sizeof(std::uint64_t));
      // Children are recorded after their creator. Each function consumes
      // one owner, and each child contributes its entire subtree once.
      for (auto i = size; i-- > 0;) {
        Step();
        auto& owners = nested.owner_counts[i];
        owners += inputs_[i].family.members.size();
        Require(owners <= std::uint64_t{UINT32_MAX} + 1, Error::kResourceLimit);
        if (const auto& parent = inputs_[i].parent) {
          Require(parent->family < i, Error::kOccurrence);
          nested.owner_counts[parent->family] += owners;
        }
      }
    }
    nested.plans = std::move(plans_);
    nested.creators = std::move(creators_);
    return nested;
  }

 private:
  using Error = ClassSelfInitializationError;
  void Require(bool ok, Error error) const {
    if (!ok) { auto failure = failure_; failure.kind = error; throw failure; }
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= budget_.bytes / width, Error::kResourceLimit);
    budget_.bytes -= count * width;
  }
  void Step(std::uint64_t count = 1) {
    MethodTiming::Poll();
    Require(count <= budget_.work, Error::kWorkLimit);
    budget_.work -= count;
  }
  template <class T> void Append(std::vector<T>& values, T value) {
    if (values.size() == values.capacity()) {
      Require(values.size() <= UINT32_MAX / 2, Error::kResourceLimit);
      const auto next = values.empty() ? 1 : 2 * values.size();
      Admit(next, sizeof(T)); values.reserve(next);
      Admit(values.capacity() - next, sizeof(T));
    }
    values.push_back(std::move(value));
  }
  template <class T, class E> T Take(std::variant<T, E> result) const {
    Require(std::holds_alternative<T>(result), ClassSelfResource(result).value_or(Error::kScope));
    return std::get<T>(std::move(result));
  }
  void Add(FamilyPreparation& preparation, std::optional<ClassSelfFamilyParent> parent) {
    Require(inputs_.size() < UINT32_MAX && preparation.RequirementsOnly(), Error::kScope);
    Append(inputs_, ClassSelfFamilyInput{preparation.Input(), preparation.Context(), parent});
    Append(preparations_, &preparation);
  }
  void Discover(std::uint32_t family_id) {
    const auto& family = inputs_[family_id].family;
    for (std::size_t m = 0; m < family.members.size(); ++m) {
      Step(); const auto& member = family.members[m];
      if (member.classes.empty()) continue;
      const auto& function = member.function;
      const auto creator = function.Phase() ? ClassCreator{*function.Phase()} : ClassCreator{function.Normal()};
      const auto& graph = creator.Graph();
      failure_.location = OperationLocation(graph, member.classes.front().creation, creator.Method());
      const CreatorClassInput input{file_, header_, index_, lookup_, roles_, functions_, classes_,
          creator, creator.Identity(), {family.members.front().function.Method(), family.first_owner,
              {static_cast<std::uint32_t>(m)}}, function.Storage()};
      auto discovered = Take<CreatorClasses>(DiscoverCreatorClasses(input, budget_));
      Admit(discovered.allocated_bytes, 1); Step(discovered.work);
      auto verified = Take<CreatorClassCost>(VerifyCreatorClasses(input, discovered, budget_));
      Admit(verified.allocated_bytes, 1); Step(verified.work);
      for (const auto& task : discovered.tasks) {
        Step();
        // Static bodies have an invoked occurrence of their own. This first
        // consumer cannot certify writes until that edge is part of the census.
        Require(!task.initializer, Error::kScope);
      }
      Require(next_owner_ <= UINT32_MAX, Error::kResourceLimit);
      auto prepared = Take<CreatorClassCost>(PrepareCreatorClasses(input, discovered, nullptr,
          {static_cast<std::uint32_t>(next_owner_)}, RecoveryMode::kCompleteOnly, budget_,
          ClassRootBinding::kRequirements, modules_, FamilyClassMode::kRetainDescendants));
      Admit(prepared.allocated_bytes, 1); Step(prepared.work);
      Admit(1, sizeof(CreatorClasses));
      auto plan = std::make_unique<CreatorClasses>(std::move(discovered));
      Append(creators_, ClassSelfNestedCreator{family_id, static_cast<std::uint32_t>(m), graph, *plan, inputs_.size()});
      for (auto& task : plan->tasks) {
        Step(); next_owner_ = task.owners->end;
        for (auto& body : task.preparation->bodies) {
          Step(); auto* child = std::get_if<FamilyPreparation>(&body);
          Require(child, Error::kWrite);
          Step(1 + std::bit_width(creator.Instructions().size()));
          const auto site = creator.Site(child->Context());
          Require(site && site->value < graph.input.sites.size() && graph.input.sites[site->value], Error::kOccurrence);
          Add(*child, ClassSelfFamilyParent{family_id, static_cast<std::uint32_t>(m),
              *graph.input.sites[site->value], task.operation});
        }
      }
      Append(plans_, std::move(plan));
    }
  }

  const corpus::AbcFile& file_; const abc::Header& header_; const abc::MetadataIndex& index_;
  const abc::MethodLookup& lookup_; const analysis::MethodRoleIndex& roles_;
  const analysis::FunctionCreationSites& functions_; const analysis::ClassMethodSites& classes_;
  FamilyModuleInput modules_; analysis::SemanticBudget& budget_; ClassSelfInitializationFailure& failure_;
  std::vector<std::unique_ptr<CreatorClasses>> plans_;
  std::vector<ClassSelfNestedCreator> creators_;
  std::vector<ClassSelfFamilyInput> inputs_;
  std::vector<FamilyPreparation*> preparations_;
  std::size_t direct_roots_ = 0;
  std::uint64_t next_owner_ = 0;
};
static ClassSelfInitializationDiagnostic PrepareClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, ClassCreator parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules,
    FileFunction* normal, FilePhasedFunction* phased) {
  const auto initial = budget;
  using Error = ClassSelfInitializationError;
  ClassSelfInitializationDiagnostic result;
  result.creator = parent.Method();
  result.creation = call.creation;
  ClassSelfInitializationFailure failure{Error::kOccurrence};
  failure.creator = result.creator;
  failure.creation = call.creation;
  failure.location =
      OperationLocation(parent.Graph(), call.call, result.creator);
  const auto require = [&](bool ok, Error error) {
    if (!ok) {
      failure.kind = error;
      throw failure;
    }
  };
  const auto admit = [&](std::size_t n, std::size_t width = 1) {
    require(width && n <= budget.bytes / width, Error::kResourceLimit);
    budget.bytes -= n * width;
  };
  const auto step = [&](std::uint64_t n) {
    require(n <= budget.work, Error::kWorkLimit);
    budget.work -= n;
  };
  try {
    admit(sizeof(result) + sizeof(failure));
    // After the Closed route refuses, rebuild storage and effect evidence
    // from all actual occurrences. Only a fresh scope seal can reach recovery.
    auto loaded = ResolveClassInitializerContext(
        file, header, index, lookup, roles, functions, parent, call, budget);
    const auto* initializer = std::get_if<FunctionContext>(&loaded);
    require(initializer,
            ClassSelfResource(loaded).value_or(Error::kOccurrence));
    admit(initializer->AllocatedBytes());
    step(initializer->Work());
    result.initializer = initializer->Target();
    failure.initializer = result.initializer;
    const auto& graph = parent.Graph();
    const auto site =
        graph.origins[graph.ops[call.method.value].origin.value].site;
    std::optional<ParentModuleInput> input_modules;
    if (parent.Normal())
      input_modules.emplace(ParentModuleInput{parent.Normal()->input, {site.value}});
    auto read = ReadFunctionFamily(
        file, header, index, lookup, roles, functions, initializer->Position(),
        parent.Identity(), budget, modules.context, initializer, modules.owner,
        FamilyClassMode::kRetainDescendants, input_modules ? &*input_modules : nullptr, {},
        parent.Phase() ? parent : ClassCreator{nullptr}, &classes,
        nullptr, ClassRootBinding::kRequirements);
    auto* family = std::get_if<FileFamily>(&read);
    require(family, ClassSelfResource(read).value_or(Error::kScope));
    admit(family->allocated_bytes);
    step(family->work);
    std::vector<ClassDefinitionSite> definitions;
    admit(parent.Definitions().size(), sizeof(ClassDefinitionSite));
    definitions.reserve(parent.Definitions().size());
    admit(definitions.capacity() - parent.Definitions().size(),
          sizeof(ClassDefinitionSite));
    for (const auto& definition : parent.Definitions()) {
      step(1);
      if (definition.creation == call.creation)
        definitions.push_back(definition);
    }
    // Member families are read for complete transitive WRITE evidence. This is
    // not admission of mixed accessor/static-field source placement.
    auto prepared = PrepareClassTree(
        file, header, index, lookup, roles, functions, classes, parent,
        call.creation, parent.Identity(), nullptr, budget, nullptr,
        definitions, {static_cast<std::uint32_t>(family->members.size())},
        RecoveryMode::kCompleteOnly, nullptr, ClassRootBinding::kRequirements,
        nullptr, modules, FamilyClassMode::kRetainDescendants);
    auto* members = std::get_if<ClassPreparation>(&prepared);
    require(members, ClassSelfResource(prepared).value_or(Error::kScope));
    admit(members->allocated_bytes);
    step(members->work);
    ClassFamilyInputs owned(file, header, index, lookup, roles, functions, classes, modules, budget, failure);
    const auto families = owned.Read(*family, *initializer, *members);
    const ClassSelfInitializationInput input{file,  header,  index,  lookup,
                                             roles, classes, parent, occurrence,
                                             call,  families, owned.Creators()};
    auto derived = ClassSelfInitializationProof::Build(input, budget);
    if (const auto* error =
            std::get_if<ClassSelfInitializationFailure>(&derived))
      throw *error;
    const auto& proof = std::get<ClassSelfInitializationProof>(derived);
    admit(proof.Cost().bytes);
    step(proof.Cost().work);
    auto verified =
        VerifyClassSelfInitialization(input, proof.Evidence(), budget);
    if (const auto* error =
            std::get_if<ClassSelfInitializationFailure>(&verified))
      throw *error;
    const auto verified_cost = std::get<ClassSelfInitializationCost>(verified);
    admit(verified_cost.bytes);
    step(verified_cost.work);
    const auto& evidence = proof.Evidence();
    require(evidence.reads.size() <= UINT32_MAX &&
                evidence.captures.size() <= UINT32_MAX &&
                evidence.cleanup.size() <= UINT32_MAX &&
                families.size() <= UINT32_MAX,
            Error::kResourceLimit);
    result.status = ClassSelfInitializationStatus::kVerified;
    result.allocation = evidence.allocation;
    result.store = evidence.store;
    result.slot = evidence.slot;
    result.reads = static_cast<std::uint32_t>(evidence.reads.size());
    result.captures = static_cast<std::uint32_t>(evidence.captures.size());
    result.cleanup = static_cast<std::uint32_t>(evidence.cleanup.size());
    result.families = static_cast<std::uint32_t>(families.size());
    // Retain the original Closed refusal. The scope view is a fresh consumer
    // of the raw seal, not permission to retry the reader or fabricate a tree.
    ClassSelfScopeDiagnostic scope;
    try {
      auto scoped = ClassSelfScopeProof::Build(input, evidence, budget);
      if (const auto* error =
              std::get_if<ClassSelfInitializationFailure>(&scoped)) {
        scope.failure = *error;
      } else {
        const auto& view = std::get<ClassSelfScopeProof>(scoped);
        admit(view.Cost().bytes);
        step(view.Cost().work);
        const auto checked =
            VerifyClassSelfScope(input, evidence, view.Evidence(), budget);
        if (const auto* error =
                std::get_if<ClassSelfInitializationFailure>(&checked)) {
          scope.failure = *error;
        } else {
          const auto checked_cost =
              std::get<ClassSelfInitializationCost>(checked);
          admit(checked_cost.bytes);
          step(checked_cost.work);
          const auto& prepared = view.Evidence();
          scope.status = ClassSelfInitializationStatus::kVerified;
          scope.owners = static_cast<std::uint32_t>(prepared.owners.size());
          scope.references =
              static_cast<std::uint32_t>(prepared.references.size());
          for (const auto& requirement : prepared.requirements) {
            step(1);
            if (requirement.kind == ClassSelfRequirementKind::kClassInner)
              ++scope.inner;
            else
              ++scope.outer;
          }
          for (const auto& port : prepared.ports) {
            step(1);
            scope.public_commits +=
                port.kind == ClassSelfPortKind::kPublicCommit;
          }
          if (normal || phased) {
            auto built = BuildClassSelfClassDraft(input, evidence, prepared,
                                                  members->layout, normal,
                                                  budget, modules.context);
            if (const auto* error =
                    std::get_if<ClassSelfInitializationFailure>(&built)) {
              auto recovery = *error;
              if (recovery.kind != Error::kResourceLimit &&
                  recovery.kind != Error::kWorkLimit) {
                recovery.projection =
                    recovery.kind == Error::kName
                        ? ClassSelfInitializationFailure::Projection::
                              kNameResolution
                    : recovery.kind == Error::kGuard
                        ? ClassSelfInitializationFailure::Projection::kGuard
                        : ClassSelfInitializationFailure::Projection::kSyntax;
                recovery.kind = Error::kRecoveryGate;
              }
              result.recovery = recovery;
            } else {
              auto& draft = std::get<ClassSelfClassDraft>(built);
              admit(draft.allocated_bytes);
              step(draft.work);
              const auto& tree = draft.initializer.tree;
              const bool nested = !evidence.nested_roots.empty();
              result.syntax_owners = nested ? 1 : static_cast<std::uint32_t>(members->next_owner);
              for (const auto& expression : tree.expressions) {
                step(1);
                const auto* ref =
                    std::get_if<SymbolExpr>(&expression.expression);
                if (ref && tree.symbols[ref->symbol.value].kind ==
                               BindingKind::kClassInner)
                  ++result.tree_references;
              }
              ClassSelfInitializationFailure recovery{Error::kRecoveryGate};
              recovery.creator = evidence.creator;
              recovery.initializer = evidence.initializer;
              recovery.creation = evidence.call.creation;
              recovery.allocation = evidence.allocation;
              recovery.store = evidence.store;
              recovery.slot = evidence.slot;
              recovery.location = OperationLocation(
                  parent.Graph(), evidence.call.call, evidence.creator);
              for (const auto& reference : prepared.references) {
                step(1);
                if (reference.owner.family || reference.owner.member) continue;
                const auto& function = family->members[0].function;
                recovery.read = reference.read;
                recovery.guard = reference.guard;
                recovery.location = OperationLocation(
                    function.Graph(), reference.guard, function.Method());
                break;
              }
              recovery.projection =
                  tree.capture_requirements.empty()
                      ? ClassSelfInitializationFailure::Projection::
                            kClassInitializationPorts
                      : ClassSelfInitializationFailure::Projection::
                            kCaptureEnclosure;
              if (nested) {
                const auto& edge = evidence.nested_roots.front().parent;
                const auto& function = families[edge.family].family.members[edge.member].function;
                recovery.projection = ClassSelfInitializationFailure::Projection::kClassCompletion;
                recovery.location = OperationLocation(function.Graph(), edge.owner, function.Method());
              }
              result.recovery = recovery;
              // A retained class is available after StaticInitialize even
              // when a different value (e.g. a method result) is exported. The
              // creator's joint recovery must still consume every such port.
              bool completed = false;
              for (const auto& port : prepared.ports) {
                step(1);
                completed |= port.kind == ClassSelfPortKind::kCompletedClass;
              }
              result.scope_view = scope;
              const bool retain = (scope.public_commits || completed) && !parent.Self(call.creation);
              if (retain) {
                auto& self = normal ? normal->class_self : phased->ClassSelf();
                require(call.creation.value < graph.ops.size(), Error::kOccurrence);
                // Deferred proofs belong to creation occurrences, even when
                // two occurrences execute the same static-initializer body.
                if (self.empty()) {
                  using Entry = decltype(normal->class_self)::value_type;
                  admit(graph.ops.size(), sizeof(Entry));
                  step(graph.ops.size());
                  self.resize(graph.ops.size());
                  admit(self.capacity() - self.size(), sizeof(Entry));
                }
                auto nested_families = owned.BindNested();
                auto deferred = std::allocate_shared<ClassSelfDeferred>(
                    DeferredAllocator<ClassSelfDeferred>{budget},
                    std::move(std::get<FunctionContext>(loaded)),
                    std::move(std::get<FileFamily>(read)), std::move(*members),
                    std::move(std::get<ClassSelfInitializationProof>(derived)),
                    std::move(std::get<ClassSelfScopeProof>(scoped)),
                    std::move(draft.initializer), std::move(draft.evaluation),
                    result, std::move(nested_families), std::move(draft.order));
                deferred->allocated_bytes = initial.bytes - budget.bytes;
                deferred->work = initial.work - budget.work;
                self[call.creation.value] = std::move(deferred);
              }
            }
          }
        }
      }
    } catch (const ClassSelfInitializationFailure& error) {
      scope.status = ClassSelfInitializationStatus::kMissing;
      scope.failure = error;
    }
    result.scope_view = scope;
    return result;
  } catch (const ClassSelfInitializationFailure& error) {
    result.failure = error;
    return result;
  } catch (const std::bad_alloc&) {
    failure.kind = Error::kResourceLimit;
    result.failure = failure;
    return result;
  } catch (const std::length_error&) {
    failure.kind = Error::kResourceLimit;
    result.failure = failure;
    return result;
  }
}
ClassSelfInitializationDiagnostic DiagnoseClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, const FileFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, parent, call,
                                        occurrence, budget, modules, nullptr, nullptr);
}
ClassSelfInitializationDiagnostic ConsumeClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, FileFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, parent, call,
                                        occurrence, budget, modules, &parent, nullptr);
}
ClassSelfInitializationDiagnostic ConsumeClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, FilePhasedFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, ClassCreator{parent}, call,
                                        occurrence, budget, modules, nullptr, &parent);
}
}  // namespace abcd::source
