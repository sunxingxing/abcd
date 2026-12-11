// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_FAMILY_INPUTS_H_
#define ABCD_SOURCE_CLASS_FAMILY_INPUTS_H_

#include <algorithm>
#include <set>

#include "class_self_deferred.h"
#include "class_self_resource.h"
#include "descendant_classes.h"
#include "family_route_failure.h"
#include "method_timing.h"

namespace abcd::source {
namespace class_family_detail {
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
      analysis::SemanticBudget& budget, ClassSelfInitializationFailure& failure,
      const GlobalScope* globals = nullptr, RecoveryMode recovery = RecoveryMode::kCompleteOnly)
      : file_(file), header_(header), index_(index), lookup_(lookup), roles_(roles), functions_(functions),
        classes_(classes), modules_(modules), budget_(budget), failure_(failure),
        globals_(globals), recovery_(recovery) {}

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
    return ReadFamilies(members.next_owner, &initializer);
  }

  std::span<const ClassSelfFamilyInput> ReadMembers(ClassPreparation& members) {
    for (auto& body : members.bodies) {
      Step();
      if (auto* member = std::get_if<FamilyPreparation>(&body)) Add(*member, {});
    }
    return ReadFamilies(members.next_owner);
  }

  std::span<FamilyPreparation* const> Preparations() const { return preparations_; }
  std::size_t DirectRoots() const { return direct_roots_; }

 private:
  std::span<const ClassSelfFamilyInput> ReadFamilies(std::uint64_t first_owner, FileFamily* initializer = nullptr) {
    next_owner_ = first_owner;
    direct_roots_ = inputs_.size();
    struct Frame { std::uint32_t family; std::size_t first, end; bool entered = false; };
    std::vector<Frame> stack;
    std::set<std::uint32_t, std::less<>, class_family_detail::DeferredAllocator<std::uint32_t>> active(
        std::less<>{}, class_family_detail::DeferredAllocator<std::uint32_t>{budget_});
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
            Require(preparations_[id] || (id == 0 && initializer), Error::kOccurrence);
            auto result = preparations_[id] ? preparations_[id]->RebindRequirements(
                file_, header_, index_, lookup_, demands, budget_) :
                RebindFamilyCellDemands(file_, header_, index_, lookup_, *initializer, demands, budget_);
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

 public:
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
    if (const auto* error = std::get_if<E>(&result)) {
      auto failure = failure_;
      failure.kind = ClassSelfResource(result).value_or(Error::kScope);
      failure.input_failure = ClassSelfInputCause(*error);
      throw failure;
    }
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
      Require(next_owner_ <= UINT32_MAX, Error::kResourceLimit);
      auto prepared = Take<CreatorClassCost>(PrepareCreatorClasses(input, discovered, globals_,
          {static_cast<std::uint32_t>(next_owner_)}, recovery_, budget_,
          ClassRootBinding::kRequirements, modules_, FamilyClassMode::kRetainDescendants,
          StaticFieldInput::kFamily));
      Admit(prepared.allocated_bytes, 1); Step(prepared.work);
      Admit(1, sizeof(CreatorClasses));
      auto plan = std::make_unique<CreatorClasses>(std::move(discovered));
      Append(creators_, ClassSelfNestedCreator{family_id, static_cast<std::uint32_t>(m), graph, *plan, inputs_.size()});
      for (auto& task : plan->tasks) {
        Step(); next_owner_ = task.owners->end;
        // Only a retained body participates in the enclosing write census.
        // A separately certified initializer has its own family numbering.
        Require(task.preparation && (!task.initializer || task.preparation->static_field_family),
                Error::kScope);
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
  const GlobalScope* globals_;
  RecoveryMode recovery_;
  std::vector<std::unique_ptr<CreatorClasses>> plans_;
  std::vector<ClassSelfNestedCreator> creators_;
  std::vector<ClassSelfFamilyInput> inputs_;
  std::vector<FamilyPreparation*> preparations_;
  std::size_t direct_roots_ = 0;
  std::uint64_t next_owner_ = 0;
};

struct ClassFamilyPlacement {
  std::optional<FunctionOwnerId> first;
  std::uint64_t next = 0;
  DescendantClasses classes;
};

// Reserve contiguous owner ranges once, then attach child plans before
// their creators. A missing direct start leaves that family's owners to its
// separate source enclosure.
inline std::vector<ClassFamilyPlacement> PlaceNestedClassOwners(
    std::span<const ClassSelfFamilyInput> families, ClassSelfNestedFamilies& nested,
    std::span<const std::optional<FunctionOwnerId>> starts, std::span<const std::uint8_t> inner,
    analysis::SemanticBudget& budget, ClassSelfInitializationFailure failure,
    const std::shared_ptr<const std::vector<std::u16string>>& ambient = {}) {
  using Error = ClassSelfInitializationError;
  const auto require = [&](bool ok, Error error) {
    if (!ok) { failure.kind = error; throw failure; }
  };
  const auto step = [&](std::uint64_t cost = 1) {
    MethodTiming::Poll();
    require(cost <= budget.work, Error::kWorkLimit);
    budget.work -= cost;
  };
  const auto admit = [&](std::size_t count, std::size_t width) {
    require(count <= budget.bytes / width, Error::kResourceLimit);
    budget.bytes -= count * width;
  };
  const auto size = [&](auto& values, std::size_t count) {
    using Element = typename std::decay_t<decltype(values)>::value_type;
    admit(count, sizeof(Element));
    values.resize(count);
    admit(values.capacity() - count, sizeof(Element));
  };
  require(nested.owner_counts.size() == families.size() && starts.size() <= families.size() &&
      (inner.empty() || inner.size() == families.size()), Error::kScope);
  std::vector<ClassFamilyPlacement> placements;
  size(placements, families.size());
  const auto place = [&](std::size_t family, std::uint64_t begin) {
    const auto count = nested.owner_counts[family];
    require(begin <= UINT32_MAX && count <= std::uint64_t{UINT32_MAX} + 1 - begin,
              Error::kResourceLimit);
    const auto own = families[family].family.members.size();
    require(own && own <= count, Error::kScope);
    auto& entry = placements[family];
    entry.first = FunctionOwnerId{static_cast<std::uint32_t>(begin)};
    entry.next = begin + own;
    entry.classes.owner_end = begin + count;
    entry.classes.ambient_names = ambient;
  };
  for (std::size_t root = 0; root < starts.size(); ++root) {
    step();
    if (starts[root]) place(root, starts[root]->value);
  }
  const auto direct = starts.size();
  for (std::size_t child = direct; child < families.size(); ++child) {
    step();
    const auto& parent = families[child].parent;
    require(parent && parent->family < child, Error::kScope);
    auto& enclosing = placements[parent->family];
    if (!enclosing.first) continue;
    place(child, enclosing.next);
    enclosing.next = placements[child].classes.owner_end;
    require(enclosing.next <= enclosing.classes.owner_end, Error::kScope);
  }

  // The sizing pass uses original families, and the attachment pass works
  // from leaves to roots. No completed subtree is searched for its owners.
  for (auto it = nested.creators.rbegin(); it != nested.creators.rend(); ++it) {
    step();
    auto& creator = *it;
    const auto [family, member] = creator.Key();
    require(family < placements.size(), Error::kScope);
    auto& enclosing = placements[family];
    if (!enclosing.first) continue;
    auto& plan = creator.Plan();
    plan.occurrence.first_owner = *enclosing.first;
    plan.enclosing_owner_check = true;
    auto child = creator.FirstRoot();
    for (auto& task : plan.tasks) {
      step();
      require(task.preparation && (!task.initializer || task.preparation->static_field_family) &&
                  child < placements.size() && placements[child].first, Error::kScope);
      const auto begin = placements[child].first->value;
      auto next = std::uint64_t{begin};
      for (auto& body : task.preparation->bodies) {
        step();
        require(child >= direct && child < placements.size() && placements[child].first &&
                      placements[child].first->value == next, Error::kScope);
        const auto& original = families[child];
        auto* prepared = std::get_if<FamilyPreparation>(&body);
        require(prepared && &prepared->Input() == &original.family && original.parent &&
                      original.parent->family == family && original.parent->member == member &&
                      original.parent->owner == task.operation, Error::kScope);
        auto& entry = placements[child];
        require(entry.next == entry.classes.owner_end && child <= UINT32_MAX, Error::kScope);
        next = entry.classes.owner_end;
        const auto inherited = !inner.empty() && inner[child] ? std::optional{static_cast<std::uint32_t>(child)}
                                                  : std::nullopt;
        const auto placed = prepared->PlaceClassOwners(*entry.first,
            std::move(entry.classes), inherited, budget);
        const auto* cost = std::get_if<FamilyCellCost>(&placed);
        require(cost, ClassSelfResource(placed).value_or(Error::kScope));
        admit(cost->allocated_bytes, 1);
        step(cost->work);
        ++child;
      }
      task.owners = ClassOwnerRange{begin, next};
      task.preparation->next_owner = next;
    }
    auto& plans = enclosing.classes.creators;
    if (plans.empty()) {
      size(plans, families[family].family.members.size());
    }
    require(member < plans.size() && !plans[member], Error::kScope);
    plans[member].emplace(std::move(plan));
  }
  return placements;
}
}  // namespace abcd::source
#endif
