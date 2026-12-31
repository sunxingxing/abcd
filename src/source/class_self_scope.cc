// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_self_scope.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/abc/string_entity.h"
#include "capture_requirement.h"
#include "class_prototype.h"
#include "class_self_resource.h"
#include "effect_order.h"
#include "family_file.h"
#include "../analysis/copy_observations.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ClassSelfInitializationError;
class Check {
 public:
  Check(const ClassSelfInitializationInput& input)
      {
    failure.creator = input.creator.Method();
    failure.creation = input.call.creation;
    failure.location = OperationLocation(input.creator.Graph(),
                                         input.call.call, failure.creator);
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

  ClassSelfInitializationFailure failure{Error::kCorrespondence};
};
using Address = std::tuple<std::uint32_t, std::uint16_t>;
Address Key(IncomingCell cell) { return {cell.depth.value, cell.slot.value}; }
ClassSelfScope Derive(const ClassSelfInitializationInput& input,
                      const ClassSelfInitialization& raw, Check& q) {
  // The raw seal is not a builder flag. Re-derive original storage, guard,
  // descendant and cleanup correspondence before interpreting a single read.
  ClassSelfInstallations installs;
  auto verified = VerifyClassSelfInitialization(input, raw, &installs);
  if (const auto* f = std::get_if<ClassSelfInitializationFailure>(&verified))
    throw *f;
  q.failure.initializer = raw.initializer;
  q.failure.allocation = raw.allocation;
  q.failure.store = raw.store;
  q.failure.slot = raw.slot;
  ClassSelfScope scope{
      {raw.occurrence, raw.call.creation, raw.allocation, raw.slot}};
  q.Reserve(scope.ranges, input.families.size());
  q.Reserve(scope.owners, raw.owners.size());
  q.Reserve(scope.requirements, raw.captures.size());
  q.Reserve(scope.references, raw.reads.size());
  q.Reserve(scope.cleanup, raw.cleanup.size());
  std::uint64_t first = 0;
  for (std::size_t f = 0; f < input.families.size(); ++f) {
    const auto& family = input.families[f].family;
    q.Require(f <= UINT32_MAX && first <= UINT32_MAX &&
                  family.members.size() <= UINT32_MAX - first,
              Error::kScope);
    scope.ranges.push_back({static_cast<std::uint32_t>(f),
                            static_cast<std::uint32_t>(first),
                            static_cast<std::uint32_t>(family.members.size())});
    for (std::size_t m = 0; m < family.members.size(); ++m) {
      const auto& function = family.members[m].function;
      const auto capture = function.Capture();
      scope.owners.push_back({static_cast<std::uint32_t>(f),
                              static_cast<std::uint32_t>(m), function.Method(),
                              capture.Revision(),
                              capture.Cfg()});
    }
    first += family.members.size();
  }
  q.Require(scope.owners == raw.owners, Error::kScope);
  const auto owner = [&](std::uint32_t f,
                         std::uint32_t m) -> const ClassSelfFamilyStamp& {
    q.Require(f < scope.ranges.size() && m < scope.ranges[f].count,
              Error::kScope);
    return scope.owners[scope.ranges[f].first + m];
  };
  // Join each occurrence's real requirements once. Domain forwarding remains
  // the ordinary Guarded/SourceAccess/Language lattice; an initialized self
  // reference is not permission to strengthen any other outer cell.
  std::size_t next = 0;
  for (const auto& stamp : scope.owners) {
    const auto& function =
        input.families[stamp.family].family.members[stamp.member].function;
    const auto uses = function.Capture().Input().Captures();
    std::vector<std::pair<Address, CaptureDomain>> domains;
    q.Reserve(domains, uses.size());
    for (const auto& use : uses) {
      domains.emplace_back(Key({use.cell.depth, use.cell.slot}), use.domain);
    }
    std::sort(domains.begin(), domains.end(),
              [&](const auto& a, const auto& b) {
                return a.first < b.first;
              });
    std::size_t count = 0;
    for (const auto& item : domains) {
      if (count && domains[count - 1].first == item.first)
        domains[count - 1].second =
            JoinCaptureRequirement(domains[count - 1].second, item.second);
      else
        domains[count++] = item;
    }
    domains.resize(count);
    while (next < raw.captures.size() &&
           raw.captures[next].family == stamp.family &&
           raw.captures[next].member == stamp.member) {
      const auto& capture = raw.captures[next++];
      const auto key = Key(capture.incoming);
      const auto found = std::lower_bound(domains.begin(), domains.end(), key,
                                          [&](const auto& a, auto k) {
                                            return a.first < k;
                                          });
      // A pure forwarding cell need not have an original instruction access;
      // its requirement is carried by the child's already verified storage.
      q.Require(found != domains.end() && found->first == key, Error::kScope);
      scope.requirements.push_back({stamp, capture.incoming, capture.creation,
                                    capture.self
                                        ? ClassSelfRequirementKind::kClassInner
                                        : ClassSelfRequirementKind::kOuter,
                                    found->second});
    }
  }
  q.Require(next == raw.captures.size(), Error::kScope);
  // Resolve read -> incoming address in THAT owner's plan, then join on the
  // address and occurrence. No numeric CellId crosses an owner boundary.
  std::vector<const ClassSelfRequirement*> requirements;
  q.Reserve(requirements, scope.requirements.size());
  for (const auto& r : scope.requirements) {
    requirements.push_back(&r);
  }
  const auto key = [](const ClassSelfRequirement& r) {
    return std::tuple{r.owner.family, r.owner.member, Key(r.incoming)};
  };
  std::sort(requirements.begin(), requirements.end(), [&](auto a, auto b) {
    return key(*a) < key(*b);
  });
  for (const auto& read : raw.reads) {
    const auto& stamp = owner(read.family, read.member);
    const auto& function =
        input.families[read.family].family.members[read.member].function;
    const auto* cells = function.Cells();
    q.Require(cells && !function.Dynamic(), Error::kStorage);
    q.failure.location =
        OperationLocation(function.Graph(), read.read, stamp.method);
    q.failure.read = read.read;
    q.failure.guard = read.guard;
    q.Require(cells && read.read.value < cells->operations.size() &&
                  cells->operations[read.read.value],
              Error::kStorage);
    const auto id = *cells->operations[read.read.value];
    q.Require(id.value < cells->cells.size(), Error::kStorage);
    const auto* address =
        std::get_if<IncomingCell>(&cells->cells[id.value].storage);
    q.Require(address, Error::kStorage);
    const auto at = std::tuple{read.family, read.member, Key(*address)};
    const auto found =
        std::lower_bound(requirements.begin(), requirements.end(), at,
                         [&](const auto* r, auto k) {
                           return key(*r) < k;
                         });
    q.Require(found != requirements.end() && key(**found) == at &&
                  (*found)->kind == ClassSelfRequirementKind::kClassInner,
              Error::kScope);
    scope.references.push_back(
        {stamp, *address, read.read, read.guard, read.value, read.exception});
  }
  std::sort(scope.references.begin(), scope.references.end(),
            [&](const auto& a, const auto& b) {
              return std::tuple{a.owner.family, a.owner.member, a.read} <
                     std::tuple{b.owner.family, b.owner.member, b.read};
            });
  const auto& graph = input.creator.Graph();
  q.failure.location = OperationLocation(graph, raw.call.call, raw.creator);
  q.failure.read.reset();
  q.failure.guard.reset();
  const auto& order = installs.order;
  const auto& definitions = installs.definitions;
  // DEFINECLASSWITHBUFFER clones/installs bodies; it never invokes them
  // (interpreter-inl.cpp:5178; runtime_stubs-inl.h:1004). No observable
  // escape/invocation may precede the inner Commit. Must-reach effect order
  // permits copies and pure block splits, not an opcode adjacency template.
  const bool member_reads = std::any_of(scope.references.begin(), scope.references.end(),
      [&](const auto& ref) { return ref.owner.family || ref.owner.member; });
  if (member_reads) {
    q.Require(raw.call.creation.value < order->after.size() &&
              order->after[raw.call.creation.value] == raw.store, Error::kOrder);
  }
  q.Reserve(scope.installations, definitions.size());
  std::vector<bool> corridor;
  q.Reserve(corridor, graph.ops.size());
  corridor.resize(graph.ops.size());
  std::size_t required = 0;
  const auto include = [&](OpId id) {
    q.Require(
        id.value < graph.ops.size() && HasOrderedEffect(graph.ops[id.value]),
        Error::kOrder);
    if (!corridor[id.value]) {
      corridor[id.value] = true;
      ++required;
    }
  };
  include(raw.call.method);
  include(raw.call.call);
  // This proof owns the key of the prototype read only. Materializing
  // every array and object in the enclosing method here repeats their
  // expansion for every self scope and every verification pass.
  const auto require_prototype = [&](const ClassPrototypeRead& read) {
    const auto id = read.key.value_or(read.read);
    q.Require(id.value < graph.ops.size() && graph.ops[id.value].life == ValueLife::kLive,
              Error::kName);
    const auto& op = graph.ops[id.value].operation;
    const auto* literal = std::get_if<ValueString>(&op);
    const auto* named = std::get_if<ValueNamedRead>(&op);
    q.Require(read.key ? literal && literal->kind == PoolTextKind::kString : named != nullptr,
              Error::kName);
    const auto slot = read.key ? literal->string : named->name;
    const auto resolved = ResolvePrototypeKey(input.file, input.header, input.index, raw.creator, slot);
    const auto* valid = std::get_if<bool>(&resolved);
    q.Require(valid && *valid, ClassSelfResource(resolved).value_or(Error::kName));
  };
  for (const auto& definition : definitions) {
    q.failure.location =
        OperationLocation(graph, definition.definition, raw.creator);
    q.Require(order.Before(graph, raw.store,
                           graph.ops[definition.definition.value].block,
                           graph.ops[definition.definition.value].order) &&
                  order.Before(graph, definition.definition,
                               graph.ops[raw.call.call.value].block,
                               graph.ops[raw.call.call.value].order),
              Error::kOrder);
    include(definition.definition);
    for (const auto& method : definition.Methods()) {
      if (method.operation) include(*method.operation);
    }
    if (definition.prototype) {
      require_prototype({*definition.prototype, raw.call.creation, {}});
      include(*definition.prototype);
    }
    scope.installations.push_back(definition.definition);
  }
  if (const auto* fields = input.creator.PrivateClassAt(raw.call.creation)) {
    q.Require(fields->Matches(graph) && fields->Creation() == raw.call.creation, Error::kOrder);
    include(fields->Installation());
  }
  // The stored instance initializer is installed between the class store and
  // the static initializer; no user code runs in that closure creation.
  for (const auto& instance : InstanceInitializersAt(input.creator.Instances(), raw.call.creation)) {
    include(instance.method);
    include(instance.store);
  }
  // The shared projection also owns data writes privately overwritten by
  // methods. It proves key order and absence of observations. The scope
  // must still place each effect between the self store and initializer.
  for (std::uint32_t i = 0; i < installs.owners.size(); ++i) {
    if (installs.OwnsWrite(graph, raw.call.creation, OpId{i}))
      include(OpId{i});
  }
  auto read_prototypes = FindClassPrototypeReads(graph);
  const auto* prototypes = std::get_if<ClassPrototypeReads>(&read_prototypes);
  q.Require(
      prototypes,
      ClassSelfResource(read_prototypes).value_or(Error::kCorrespondence));
  for (const auto& read : prototypes->reads) {
    if (read.creation != raw.call.creation) continue;
    const auto& op = graph.ops[read.read.value];
    if (order.Before(graph, raw.call.call, op.block, op.order)) continue;
    q.Require(order.Before(graph, raw.store, op.block, op.order),
              Error::kOrder);
    require_prototype(read);
    q.Require(op.result.has_value(), Error::kCorrespondence);
    q.failure.location = OperationLocation(graph, read.read, raw.creator);
    const auto uses = VisitCopyObservations(graph, *op.result,
        [&](UseId id, const OperandUse& use) {
          const auto* consumer = std::get_if<OpId>(&use.owner);
          if (consumer && corridor[consumer->value]) return;
          if (consumer) q.failure.location = OperationLocation(graph, *consumer, raw.creator);
          q.failure.use = id;
          q.Require(false, Error::kOrder);
        });
    q.Require(std::holds_alternative<std::monostate>(uses), ClassSelfResource(uses).value_or(Error::kOrder));
    include(read.read);
  }
  // Pinned RuntimeDefineGetterSetterByValue installs descriptors without
  // invoking their functions. Constant keys + fresh home + this must-reach
  // corridor prove methods installed before the first initializer observation.
  // This is not generic permission to move a definition past a user effect.
  auto current = raw.call.call;
  std::size_t seen = 0;
  while (current != raw.store) {
    q.Require(current.value < corridor.size() && corridor[current.value],
              Error::kOrder);
    corridor[current.value] = false;
    ++seen;
    const auto* prior = std::get_if<OpId>(&order->before[current.value]);
    q.Require(prior && order->after[prior->value] == current, Error::kOrder);
    current = *prior;
  }
  q.Require(seen == required, Error::kOrder);
  // The internal slot is initialized before the initializer; the public
  // binding is not. Preserve original use identities for every publication.
  q.Require(graph.uses.size() <= UINT32_MAX - 4, Error::kResourceLimit);
  q.Reserve(scope.ports, 4 + graph.uses.size());
  const auto port = [&](ClassSelfPortKind kind, OpId op,
                        std::optional<UseId> use = {},
                        std::optional<ValueId> value = {}) {
    q.Require(op.value < graph.ops.size(), Error::kCorrespondence);
    scope.ports.push_back({kind, op, graph.ops[op.value].origin, use, value});
  };
  port(ClassSelfPortKind::kClassAvailable, raw.call.creation, {},
       raw.call.receiver);
  const auto& store = graph.ops[raw.store.value];
  q.Require(store.use_count == 1, Error::kStorage);
  // The store's own operand: a phased graph stores a register copy.
  const auto* stored = std::get_if<ValueId>(&graph.uses[store.first_use.value].operand);
  q.Require(stored, Error::kStorage);
  port(ClassSelfPortKind::kInternalCommit, raw.store, store.first_use, *stored);
  port(ClassSelfPortKind::kInitializerBefore, raw.call.call);
  port(ClassSelfPortKind::kInitializerCommit, raw.call.call);
  std::vector<bool> values;
  q.Reserve(values, graph.values.size());
  values.resize(graph.values.size());
  values[raw.call.receiver.value] = true;
  const auto cell = FindCell(*input.creator.Cells(),
                             AllocatedCell{raw.allocation, raw.slot});
  q.Require(cell.has_value(), Error::kStorage);
  const auto& local = input.creator.Cells()->cells[cell->value];
  for (std::uint32_t a = 0; a < local.count; ++a) {
    const auto& access = input.creator.Cells()->accesses[local.first + a];
    if (access.kind != CellAccessKind::kLoad) continue;
    const auto& op = graph.ops[access.operation.value];
    q.Require(
        op.result && order.Before(graph, raw.call.call, op.block, op.order),
        Error::kOrder);
    values[op.result->value] = true;
  }
  // A phased graph keeps pure register copies of the class value: they are
  // the same value, and no copy is itself a publication.
  if (const auto& created = graph.ops[raw.call.creation.value].result; created)
    values[created->value] = true;
  std::vector<bool> copies;
  q.Reserve(copies, graph.ops.size());
  copies.resize(graph.ops.size());
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive || !op.result ||
        !std::holds_alternative<ValueCopy>(op.operation) || !op.use_count)
      continue;
    const auto* input = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    if (!input || !values[input->value]) continue;
    values[op.result->value] = true;
    copies[i] = true;
  }
  for (std::uint32_t u = 0; u < graph.uses.size(); ++u) {
    const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive || use.role != OperandRole::kStoredValue)
      continue;
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (!value || !values[value->value]) continue;
    const auto* op = std::get_if<OpId>(&use.owner);
    q.Require(op, Error::kCorrespondence);
    if (*op == raw.store || installs.OwnsWrite(graph, raw.call.creation, *op)) continue;
    const auto& write = graph.ops[op->value];
    q.failure.location = OperationLocation(graph, *op, raw.creator);
    q.failure.use = UseId{u};
    q.Require(order.Before(graph, raw.call.call, write.block, write.order),
              Error::kOrder);
    port(ClassSelfPortKind::kPublicCommit, *op, UseId{u}, *value);
  }
  // A creator need not publish the class itself (it may export a method's
  // result). Preserve each use of the retained class, rather than inventing a
  // class-valued publication from that different result. Existing public-store
  // certificates keep their original port inventory.
  bool published = false;
  for (const auto& p : scope.ports) {
    published |= p.kind == ClassSelfPortKind::kPublicCommit;
  }
  if (!published) for (std::uint32_t u = 0; u < graph.uses.size(); ++u) {
    const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive) continue;
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (!value || !values[value->value]) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    q.Require(owner, Error::kCorrespondence);
    const auto& op = graph.ops[owner->value];
    // Installation and the initializer's own receiver are already certified
    // before/at StaticInitialize. Only successful continuation uses belong to
    // CompletedClass; a use on neither side of the call remains unproved.
    if (*owner == raw.call.call || copies[owner->value] ||
        order.Before(graph, *owner, graph.ops[raw.call.call.value].block,
                     graph.ops[raw.call.call.value].order)) continue;
    q.failure.location = OperationLocation(graph, *owner, raw.creator);
    q.failure.use = UseId{u};
    q.Require(order.Before(graph, raw.call.call, op.block, op.order),
              Error::kOrder);
    port(ClassSelfPortKind::kCompletedClass, *owner, UseId{u}, *value);
  }
  for (const auto& cleanup : raw.cleanup) {
    scope.cleanup.push_back(cleanup);
  }
  scope.initializer_exception = raw.initializer_exception;
  return scope;
}
}  // namespace
const ClassInnerReference* ClassSelfScopeProof::FindReference(
    const ClassSelfFamilyStamp& owner, analysis::OpId read) const {
  const auto key = std::tuple{owner.family, owner.member, read};
  const auto found = std::lower_bound(
      evidence_.references.begin(), evidence_.references.end(), key,
      [](const auto& ref, auto at) {
        return std::tuple{ref.owner.family, ref.owner.member, ref.read} < at;
      });
  if (found == evidence_.references.end() || found->owner != owner ||
      found->read != read)
    return nullptr;
  return &*found;
}
std::variant<ClassSelfScopeProof, ClassSelfInitializationFailure>
ClassSelfScopeProof::Build(const ClassSelfInitializationInput& input,
                           const ClassSelfInitialization& raw) {
  Check q(input);
  try {
    ClassSelfScopeProof result;
    result.evidence_ = Derive(input, raw, q);
    return result;
  } catch (const ClassSelfInitializationFailure& f) {
    return f;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
std::variant<std::monostate, ClassSelfInitializationFailure>
VerifyClassSelfScope(const ClassSelfInitializationInput& input,
                     const ClassSelfInitialization& raw,
                     const ClassSelfScope& proposed) {
  Check q(input);
  try {
    auto fresh = Derive(input, raw, q);
    q.Require(fresh.binding == proposed.binding, Error::kStorage);
    q.Require(fresh.ranges == proposed.ranges &&
                  fresh.owners == proposed.owners &&
                  fresh.requirements == proposed.requirements,
              Error::kScope);
    q.Require(fresh.references == proposed.references, Error::kGuard);
    q.Require(fresh.ports == proposed.ports, Error::kOrder);
    q.Require(fresh.installations == proposed.installations, Error::kOrder);
    q.Require(fresh.cleanup == proposed.cleanup &&
                  fresh.initializer_exception == proposed.initializer_exception,
              Error::kCatchState);
    return std::monostate{};
  } catch (const ClassSelfInitializationFailure& f) {
    return f;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
}  // namespace abcd::source
