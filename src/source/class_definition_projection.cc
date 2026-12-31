// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_plan.h"
#include <algorithm>
#include <new>
#include <set>
#include <stdexcept>

#include "../analysis/value_edits.h"
#include "../analysis/copy_observations.h"
#include "../analysis/guarded_reads.h"
#include "../analysis/value_phi.h"
#include <tuple>
#include "call_plan.h"
#include "cell_evaluation.h"
#include "class_definitions.h"
#include "accessor_key_call.h"
#include "class_key_evaluations.h"
#include "class_prototype.h"
#include "class_self_order.h"
#include "effect_order.h"
namespace abcd::source {
namespace {
struct ClassInstallationRequest {
  analysis::OpId creation;
  const ClassInitializerCalls* initializers;
  std::vector<ClassDefinitionSite>& sites;
};
std::variant<MemberDefinitionProjection, MemberDefinitionError>
ProjectDefinitions(const analysis::ValueProgram& graph,
                        std::span<const ClassDefinitionSite> requested,
                        const ClassSelfOrder* self_order,
                        std::span<const analysis::OpId> home_consumers,
                        DefinitionReceiver receiver, EffectOrder* retained_order,
                        std::span<const analysis::GuardedRead> guarded = {},
                        const ClassInstallationRequest* installations = nullptr,
                        const ClassInitializerCalls* checked_initializers = nullptr) {
  using namespace analysis;
  using Error = ClassDefinitionError;
  try {
    const auto require = [](bool ok, Error error = Error::kInput) { if (!ok) throw error; };
    ClassDefinitionProjection result;
    if (!installations && requested.empty()) return result;
    EffectOrder order;
    auto discovered = receiver == DefinitionReceiver::kClass
        ? FindClassDefinitions(graph,
            installations ? installations->initializers : checked_initializers, &order)
        : FindMemberDefinitions(graph, receiver, &order);
    if (const auto* error = std::get_if<Error>(&discovered)) return *error;
    auto& candidates = std::get<ClassDefinitionSites>(discovered);

    if (installations) {
      // The raw proof needs the complete fresh inventory, including when
      // another class in the same graph is still awaiting its own proof.
      std::erase_if(candidates.sites, [&](const auto& site) {
        return site.creation != installations->creation;
      });
      requested = candidates.sites;
      if (requested.empty()) {
        installations->sites.clear();
        *retained_order = std::move(order);
        return result;
      }
    }
    require(!candidates.sites.empty());
    // Private member installations form a predecessor chain rooted at
    // creation. Object field operands may branch between installations.
    // Their effects remain on the graph for literal and source verification.
    // Regression: class_initializers_test, class_accessor_tree_source_test.
    struct Corridor { std::optional<OpId> last; std::optional<OpId> tail; };
    std::vector<Corridor> corridors(graph.ops.size());
    std::vector<std::uint8_t> successors(graph.ops.size());
    result.owners.resize(graph.ops.size());
    result.prototypes.reserve(requested.size());
    std::size_t next = 0;
    std::optional<OpId> previous;
    for (const auto& site : requested) {
      require(!previous || *previous < site.definition); previous = site.definition;
      while (next < candidates.sites.size() && candidates.sites[next].definition < site.definition) { ++next; }
      require(next < candidates.sites.size() && candidates.sites[next] == site); ++next;
      auto& corridor = corridors[site.creation.value];
      if (!corridor.last || order->position[corridor.last->value] < site.order.value) corridor.last = site.definition;
      const auto claim = [&](OpId id, bool shared = false) {
        const auto& op = graph.ops[id.value]; const auto& definition = graph.ops[site.definition.value];
        require(order.Before(graph, site.creation, op.block, op.order) &&
            (id == site.definition || order.Before(graph, id, definition.block, definition.order)), Error::kFlow);
        if (result.owners[id.value]) {
          require(shared && result.owners[id.value] == site.creation); return;
        }
        result.owners[id.value] = site.creation;
        if (shared) result.prototypes.push_back(id);
      };
      claim(site.definition);
      for (const auto& method : site.Methods()) if (method.operation) claim(*method.operation);
      if (site.prototype) claim(*site.prototype, true);
      // An accessor definition returns its home object. Until alias correspondence is
      // established, even a later use must not disappear with the definition.
      // The single exception: the home operand of a stored instance initializer
      // (sorted home_consumers), which the caller then projects into this class.
      const auto value = graph.ops[site.definition.value].result;
      if (value) for (auto use = graph.values[value->value].first_use; use; use = graph.uses[use->value].next) {
        const auto& occurrence = graph.uses[use->value];
        const auto* consumer = std::get_if<OpId>(&occurrence.owner);
        require(consumer && occurrence.role == OperandRole::kHomeObject &&
            std::binary_search(home_consumers.begin(), home_consumers.end(), *consumer), Error::kFlow);
      }
    }
    // es2abc reads `prototype` before installing static-only accessors and
    // drops the result. That read is the class's own fixed internal accessor
    // (see the initializer projection's finish step): it runs no user code and
    // belongs to the installation corridor it precedes, not to the caller.
    // The shared read analysis follows phased copy roots as well. Availability
    // and the private effect chain below still prove placement; the source
    // boundary must independently resolve the immutable prototype key.
    if (receiver == DefinitionReceiver::kClass) {
      auto reads = FindClassPrototypeReads(graph);
      if (const auto* error = std::get_if<ClassPrototypeError>(&reads)) {
        if (*error == ClassPrototypeError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ClassPrototypeError::kWorkLimit) return Error::kWorkLimit;
      }
      static const ClassPrototypeReads none{};
      const auto& prototypes = std::holds_alternative<ClassPrototypeReads>(reads)
          ? std::get<ClassPrototypeReads>(reads) : none;

      // Candidate reads must lie inside the construction corridor. The shared
      // observation census below follows pure copies and either proves the
      // value unobserved or retains a later live read. A direct first_use test
      // would mistake retained register copies for language observations.
      const auto inside = [&](const ClassPrototypeRead& read) {
        const auto& op = graph.ops[read.read.value];
        if (read.creation.value >= corridors.size() || !corridors[read.creation.value].last ||
            result.owners[read.read.value] || !op.result) return false;
        const auto& last = graph.ops[corridors[read.creation.value].last->value];
        return order.Before(graph, read.creation, op.block, op.order) &&
            order.Before(graph, read.read, last.block, last.order);
      };
      std::size_t extra = 0;
      for (const auto& read : prototypes.reads) { extra += inside(read); }
      if (extra) {
        const auto capacity = result.prototypes.size() + extra;
        result.prototypes.reserve(capacity);
      }
      for (const auto& read : prototypes.reads) {
        if (!inside(read)) continue;
        result.owners[read.read.value] = read.creation;
        result.prototypes.push_back(read.read);
      }
    }
    std::vector<std::optional<OpId>> private_stores;
    // Phased self orders carry the class's own cell stores without
    // installations; those stores are private to the creation as well.
    if (self_order && (!self_order->Installations(graph).empty() || !self_order->Stores(graph).empty())) {
      private_stores.resize(graph.ops.size());
      for (const auto& store : self_order->Stores(graph)) {
        require(store.creation.value < corridors.size() &&
                store.store.value < graph.ops.size());
        const auto end = corridors[store.creation.value].last;
        if (end && order.Before(graph, store.store, graph.ops[end->value].block,
                                graph.ops[end->value].order))
          private_stores[store.store.value] = store.creation;
      }
    }
    // The class value's own environment store (`stlexvar` of the creation,
    // emitted when a member reads the class binding) runs no user code, and
    // neither do the installations it may precede; their relative order is
    // unobservable. It is private to the corridor exactly like a self-order
    // store, and remains an ordinary emitted store (it is never owned here).
    for (std::size_t i = 0; receiver == DefinitionReceiver::kClass && i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive || !std::holds_alternative<ValueLexicalStore>(op.operation) ||
          op.use_count != 1 || op.first_use.value >= graph.uses.size()) continue;
      const auto& use = graph.uses[op.first_use.value];
      const auto* stored = std::get_if<ValueId>(&use.operand);
      if (use.role != OperandRole::kStoredValue || !stored) continue;
      const auto root = CopyRoot(graph, *stored);
      const auto* origin = std::get_if<OpResult>(&graph.values[root.value].origin);
      if (!origin || origin->op.value >= corridors.size() || !corridors[origin->op.value].last ||
          graph.ops[origin->op.value].result != root ||
          !std::holds_alternative<ValueClassCreation>(graph.ops[origin->op.value].operation)) continue;
      const auto& last = graph.ops[corridors[origin->op.value].last->value];
      if (!order.Before(graph, OpId{static_cast<std::uint32_t>(i)}, last.block, last.order)) continue;
      if (private_stores.empty()) {
        private_stores.resize(graph.ops.size());
      }
      if (!private_stores[i]) private_stores[i] = origin->op;
    }
    // A private own data definition overwritten by a later method has
    // no surviving value/descriptor. Do not infer compiler overload syntax:
    // prove storage identity, successful overwrite, and unchanged key order.
    // The shared corridor and escape census below still own every observation.
    if (receiver == DefinitionReceiver::kClass && !requested.empty()) {
      auto identified = AnalyzeValueIdentities(graph);
      if (const auto* error = std::get_if<ValueSimplifyError>(&identified)) {
        if (*error == ValueSimplifyError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ValueSimplifyError::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      const auto& identities = std::get<ValueIdentities>(identified);

      struct Home { ValueId value; OpId creation; abc::ClassPlacement placement; };
      struct Definition {
        OpId operation, creation;
        ValueId home;
        abc::ClassPlacement placement;
        abc::PoolIndex key;
        bool retained, method, removed = false;
      };
      struct KeyOrder {
        OpId creation;
        abc::ClassPlacement placement;
        std::uint32_t original, projected;
        std::size_t rank;
      };
      const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t n) {
        values.reserve(n);
      };
      std::vector<Home> homes; reserve(homes, requested.size());
      std::vector<Definition> entries; reserve(entries, requested.size() + graph.ops.size());
      struct ComputedHomes {
        std::optional<std::uint32_t> prototype, constructor;
      };
      std::vector<ComputedHomes> computed_homes;
      for (const auto& site : requested) {
        const auto home = identities.canonical[site.home.value];
        const auto placement = site.prototype ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic;
        homes.push_back({home, site.creation, placement});
        if (const auto* key = std::get_if<abc::PoolIndex>(&site.key)) {
          entries.push_back({site.definition, site.creation, home, placement, *key, true,
                             std::holds_alternative<ClassMethodDefinition>(site.members)});
        } else {
          if (computed_homes.empty()) {
            reserve(computed_homes, graph.ops.size());
            computed_homes.resize(graph.ops.size());
          }
          auto& computed = computed_homes[site.creation.value];
          auto& last = site.prototype ? computed.prototype : computed.constructor;
          const auto position = order->position[site.definition.value];
          if (!last || *last < position) last = position;
        }
      }
      std::sort(homes.begin(), homes.end(), [&](const auto& a, const auto& b) {
        return a.value < b.value;
      });
      homes.erase(std::unique(homes.begin(), homes.end(), [&](const auto& a, const auto& b) {
        if (a.value == b.value) require(a.creation == b.creation && a.placement == b.placement);
        return a.value == b.value;
      }), homes.end());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        const auto* write = std::get_if<ValueOwnWrite>(&op.operation);
        if (op.life != ValueLife::kLive || result.owners[i] || !write ||
            write->kind != OwnWriteKind::kStore || write->name_setting != PropertyNameSetting::kNone ||
            op.result || op.use_count != 2) continue;
        const auto& base = graph.uses[op.first_use.value];
        const auto& stored = graph.uses[op.first_use.value + 1];
        const auto* value = std::get_if<ValueId>(&base.operand);
        const auto* rhs = std::get_if<ValueId>(&stored.operand);
        if (!value || base.role != OperandRole::kBase || stored.role != OperandRole::kStoredValue ||
            (rhs && !graph.values[rhs->value].domain.IsLanguage())) continue;
        const auto home = identities.canonical[value->value];
        const auto found = std::lower_bound(homes.begin(), homes.end(), home,
            [&](const auto& a, auto b) { return a.value < b; });
        if (found == homes.end() || found->value != home) continue;
        // A computed prefix may already own any subset of the named keys.
        // The first-key order check below is invariant under deleting that
        // subset. Never move a first definition across a computed member,
        // including one installed through another read of the same prototype.
        // The corridor below proves the actual execution order.
        if (!computed_homes.empty()) {
          const auto& computed = computed_homes[found->creation.value];
          const auto last = found->placement == abc::ClassPlacement::kPrototype
              ? computed.prototype : computed.constructor;
          if (last && order->position[i] <= *last) continue;
        }
        entries.push_back({OpId{static_cast<std::uint32_t>(i)}, found->creation,
                           home, found->placement, write->name, false, false});
      }
      std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
        return std::tuple(a.creation, a.placement, a.key.value, order->position[a.operation.value]) <
                       std::tuple(b.creation, b.placement, b.key.value, order->position[b.operation.value]);
      });
      std::vector<KeyOrder> keys; reserve(keys, entries.size());
      for (std::size_t begin = 0; begin < entries.size();) {
        std::size_t end = begin;
        std::optional<OpId> overwrite;
        while (end < entries.size() && entries[end].creation == entries[begin].creation &&
               entries[end].placement == entries[begin].placement &&
               entries[end].key == entries[begin].key) {
          if (entries[end].method) overwrite = entries[end].operation;
          ++end;
        }
        std::optional<std::uint32_t> projected;
        for (std::size_t at = begin; at < end; ++at) {
          auto& entry = entries[at];
          if (!entry.retained && overwrite) {
            const auto& last = graph.ops[overwrite->value];
            const auto& op = graph.ops[entry.operation.value];
            // The same pinned StoreOwn descriptor operation is non-observing
            // on this fresh, unescaped home. This remains conditional on the
            // independent DefinedMemberContext key proof: static prototype,
            // name and length (and constructor) cannot publish as members.
            // A matching pool key therefore cannot conceal a builtin overwrite.
            entry.removed = op.normal == last.normal && op.before_throw == last.before_throw &&
                op.exceptional == last.exceptional &&
                order.Before(graph, entry.operation, last.block, last.order);
          }
          if (!entry.removed && !projected) projected = order->position[entry.operation.value];
        }
        require(projected.has_value());
        keys.push_back({entries[begin].creation, entries[begin].placement,
                       order->position[entries[begin].operation.value], *projected, 0});
        begin = end;
      }
      // Compare complete first-definition orders, rather than requiring adjacent
      // writes or a fixed number of overloads. Equality also preserves order
      // after removing any keys already installed by the class buffer.
      std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
        return std::tuple(a.creation, a.placement, a.original) < std::tuple(b.creation, b.placement, b.original);
      });
      for (std::size_t i = 0; i < keys.size(); ++i) { keys[i].rank = i; }
      std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
        return std::tuple(a.creation, a.placement, a.projected) < std::tuple(b.creation, b.placement, b.projected);
      });
      for (std::size_t i = 0; i < keys.size(); ++i) { require(keys[i].rank == i, Error::kFlow); }
      for (const auto& entry : entries) {
        if (entry.removed) result.owners[entry.operation.value] = entry.creation;
      }
      if (!computed_homes.empty()) {
        auto proved = ProveClassKeyEvaluations(graph, requested, identities.canonical, order);
        if (const auto* error = std::get_if<Error>(&proved)) return *error;
        result.key_evaluations = std::get<std::vector<ClassKeyEvaluation>>(std::move(proved));
      }
    }
    const auto owner = [&](std::size_t i) {
      return result.owners[i]         ? result.owners[i]
             : private_stores.empty() ? std::optional<OpId>{}
                                      : private_stores[i];
    };
    // A prototype accessor may consume a later invocation. Its call remains
    // an independent source statement until publication proves the precise
    // statement sequence. Only count it for the private effect corridor.
    std::vector<std::optional<OpId>> key_calls;
    if (receiver == DefinitionReceiver::kClass) for (const auto& site : requested) {
      const auto* key = std::get_if<ComputedMemberKey>(&site.key);
      const auto* accessor = std::get_if<AccessorDefinition>(&site.members);
      if (!key || !accessor || !site.prototype) continue;
      const auto call = AccessorKeyCall(graph, key->use);
      if (!call) continue;
      require(!installations && !owner(call->value) &&
          accessor->getter.has_value() != accessor->setter.has_value(), Error::kFlow);
      const auto method = accessor->getter ? *accessor->getter : *accessor->setter;
      const auto& invoke = graph.ops[call->value];
      const auto& creation = graph.ops[site.creation.value];
      require(invoke.block == creation.block && graph.ops[site.definition.value].block == creation.block &&
          graph.ops[method.value].block == creation.block &&
          order->before[method.value] == EffectPredecessor{*call} &&
          order->before[site.definition.value] == EffectPredecessor{method}, Error::kFlow);
      if (std::get<ValueInvoke>(invoke.operation).receiver == InvokeReceiver::kUndefined) {
        if (key_calls.empty()) key_calls.resize(graph.ops.size());
        const auto claim = [&](OpId id) {
          require(!owner(id.value) && !key_calls[id.value] &&
              graph.ops[id.value].block == creation.block &&
              order.Before(graph, site.creation, invoke.block, graph.ops[id.value].order), Error::kFlow);
          key_calls[id.value] = site.creation;
        };
        for (std::uint32_t i = 0; i < invoke.use_count; ++i) {
          const auto* id = std::get_if<ValueId>(&graph.uses[invoke.first_use.value + i].operand);
          if (!id) continue;
          const auto source = std::get<OpResult>(graph.values[id->value].origin).op;
          claim(source);
          if (i) continue;
          const auto guard = order->after[source.value];
          require(guard && std::holds_alternative<ValueGuard>(graph.ops[guard->value].operation) &&
              graph.ops[guard->value].use_count == 1 &&
              graph.uses[graph.ops[guard->value].first_use.value].operand == ValueOperand{*id}, Error::kFlow);
          claim(*guard);
        }
        claim(*call);
        continue;
      }
      for (std::size_t i = 0; i < 2; ++i) {
        const auto value = std::get<ValueId>(graph.uses[invoke.first_use.value + i].operand);
        const auto* result = std::get_if<OpResult>(&graph.values[value.value].origin);
        require(result && result->op.value < graph.ops.size() &&
            order.Before(graph, result->op, creation.block, creation.order), Error::kFlow);
      }
      if (key_calls.empty()) key_calls.resize(graph.ops.size());
      require(!key_calls[call->value], Error::kFlow);
      key_calls[call->value] = site.creation;
    }
    const auto corridor_owner = [&](std::size_t i) {
      return !key_calls.empty() && key_calls[i] ? key_calls[i] : owner(i);
    };
    const auto observe = [&](ValueId root, auto&& visitor) {
      const auto checked = VisitCopyObservations(graph, root, visitor);
      if (const auto* error = std::get_if<ValueSimplifyError>(&checked)) {
        if (*error == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kFlow;
      }
    };
    const auto data_definition = [](const ValueOp& op) {
      if (IsComputedDataDefinition(op.operation)) return !op.result && op.use_count == 3;
      const auto* mutation = std::get_if<ValueCopyProperties>(&op.operation);
      return op.use_count == 2 &&
          ((!op.result && std::holds_alternative<ValueOwnWrite>(op.operation)) ||
           (op.result && mutation));
    };
    EffectOrder operand_order;
    const auto* predecessors = &order->before;
    // One-based indexes keep lookup constant time. Store the extent once
    // per nested operand and reset only occupied slots on a new order.
    struct ObjectOperand { OpId child, end, consumer; };
    std::vector<ObjectOperand> operands;
    std::vector<std::uint32_t> object_operands, operand_entries;
    const auto entry = [&](OpId id) {
      const auto slot = operand_entries.empty() ? 0 : operand_entries[id.value];
      return slot ? operands[slot - 1].child : id;
    };
    if (receiver == DefinitionReceiver::kObject) {
      // Data properties, spreads and prototype setters can connect member
      // events on the same fresh object. Follow the existing effect chain.
      // Keep these mutations and their inputs in LiteralPlan so it still owns
      // their operand, allocation, effect order and exception verification.
      std::size_t fields = 0;
      bool joined_operands = false, deferred_join = false;
      std::vector<std::optional<OpId>> data_receivers;
      const auto data_receiver = [&](OpId id) -> std::optional<OpId> {
        const auto& field = graph.ops[id.value];
        if (!data_definition(field)) return {};
        const auto& base = graph.uses[field.first_use.value];
        const auto* value = std::get_if<ValueId>(&base.operand);
        if (base.role != OperandRole::kBase || !value) return {};
        const auto* origin = std::get_if<OpResult>(&graph.values[value->value].origin);
        if (!origin) return {};
        const auto& producer = graph.ops[origin->op.value];
        if (std::holds_alternative<ValueObjectAllocation>(producer.operation)) return origin->op;
        if (!std::holds_alternative<ValueCopy>(producer.operation)) return {};
        // Index effects reached through phased register copies once. Each copy
        // belongs to just one allocation's def-use tree.
        if (data_receivers.empty()) {
          data_receivers.resize(graph.ops.size());
          for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
            const auto& allocation = graph.ops[i];
            if (allocation.life != ValueLife::kLive || !allocation.result ||
                !std::holds_alternative<ValueObjectAllocation>(allocation.operation)) continue;
            observe(*allocation.result, [&](UseId, const OperandUse& use) {
              const auto* consumer = std::get_if<OpId>(&use.owner);
              if (consumer && use.role == OperandRole::kBase && data_definition(graph.ops[consumer->value]))
                data_receivers[consumer->value] = OpId{i};
            });
          }
        }
        return data_receivers[id.value];
      };
      struct OperandTask { OpId current, allocation; };
      std::vector<OperandTask> pending_operands;
      // A lookup can reach the invocation through pure SSA copies. Record
      // the original property while visiting its already checked consumers,
      // before walking back to the receiver. Evaluation still verifies call
      // placement, receiver identity and effect order independently.
      std::vector<std::optional<OpId>> callee_properties;
      const auto record_store = [&](OpId id, OpId allocation) {
        if (private_stores.empty()) private_stores.resize(graph.ops.size());
        private_stores[id.value] = allocation;
        fields += corridors[allocation.value].last && data_definition(graph.ops[id.value]);
      };
      const auto pair_for = [&](OpId read) -> const GuardedRead* {
        if (guarded.empty()) return nullptr;
        const auto pair = std::lower_bound(guarded.begin(), guarded.end(), read,
            [&](const auto& row, OpId id) { return row.read < id; });
        return pair != guarded.end() && pair->read == read ? &*pair : nullptr;
      };
      // Only an original guard operand counts, including through the
      // effect-free copies traversed by VisitCopyObservations.
      const auto guard_use = [&](const OperandUse& use) -> const OpId* {
        const auto* target = std::get_if<OpId>(&use.owner);
        return target && use.purpose == ReadPurpose::kOperand && use.role == OperandRole::kGuardValue &&
            std::holds_alternative<ValueGuard>(graph.ops[target->value].operation) ? target : nullptr;
      };
      const auto connect = [&](OpId current, OpId allocation, std::optional<UseId> computed_key) {
        if (!HasOrderedEffect(graph.ops[current.value])) return;
        bool key_expression = false;
        std::set<OpId> pending_guards;
        while (const auto* predecessor = std::get_if<OpId>(&(*predecessors)[entry(current).value])) {
          if (*predecessor == allocation) break;
          const auto& op = graph.ops[predecessor->value];
          require(order.Before(graph, allocation, op.block, op.order), Error::kFlow);
          const auto claimed = owner(predecessor->value);
          if (claimed == allocation) break;
          const auto operand_owner = claimed ? claimed : data_receiver(*predecessor);
          if (operand_owner && *operand_owner != allocation) {
            // Keep the operand object's installation chain independent. Its
            // closed extent, sole consumer and enclosing predecessor are
            // checked below against the same effect order and def-use graph.
            const auto child = *operand_owner;
            const auto& start = graph.ops[child.value];
            require(order.Before(graph, allocation, start.block, start.order) &&
                order.Before(graph, child, op.block, op.order), Error::kFlow);
            if (object_operands.empty()) {
              object_operands.resize(graph.ops.size());
              operand_entries.resize(graph.ops.size());
            }
            require(!object_operands[child.value], Error::kFlow);
            operands.push_back({child, *predecessor, current});
            const auto slot = static_cast<std::uint32_t>(operands.size());
            object_operands[child.value] = slot;
            operand_entries[current.value] = slot;
            if (!claimed) {
              record_store(*predecessor, child);
              pending_operands.push_back({*predecessor, child});
            }
            continue;
          }
          if (data_definition(op)) {
            require(operand_owner == allocation, Error::kFlow);
            key_expression = false;
          } else if (std::holds_alternative<ValueLexicalStore>(op.operation)) {
            // Lexical writes do not publish the fresh object (completed checks
            // every escape). Literal evaluation still owns their placement.
            require(!op.result && op.use_count == 1 && op.first_use.value < graph.uses.size() &&
                graph.uses[op.first_use.value].role == OperandRole::kStoredValue, Error::kFlow);
          } else if (!op.result) {
            // The guard has no result of its own. Attach it to the proved
            // read. The next iteration still checks the read's real operand
            // consumer before either event can join the corridor.
            const auto* read = std::get_if<OpId>(&order->before[predecessor->value]);
            const auto* pair = read && std::holds_alternative<ValueGuard>(op.operation) ? pair_for(*read) : nullptr;
            if (pair && pair->guard == *predecessor) {
              result.guarded_operands = true;
            } else {
              // GuardedReads owns phased lexical and sendable cells.
              // Module checks are verified by module evaluation on both
              // graph kinds. Keep the guard and await its actual producer.
              require(std::holds_alternative<ValueGuard>(op.operation) &&
                  op.use_count == 1, Error::kFlow);
              pending_guards.insert(*predecessor);
            }
          } else {
            std::optional<OpId> consumer, receiver_property;
            bool base = false, selection_input = false, outside = false, shared = false;
            observe(*op.result, [&](UseId id, const OperandUse& use) {
              const auto* target = std::get_if<OpId>(&use.owner);
              // Match the actual read through copies. A check alone never
              // supplies the separate field or computed-key consumer.
              if (guard_use(use) && !private_stores.empty() && private_stores[target->value] == allocation) {
                // A guard use is not the field consumer. Claim the exact
                // dependency without granting permission to drop the check.
                if (!graph.phases.empty())
                  require(order->before[target->value] == EffectPredecessor{*predecessor}, Error::kFlow);
                if (std::holds_alternative<ValueModuleRead>(op.operation)) {
                  require(pending_guards.erase(*target), Error::kFlow);
                } else if (graph.phases.empty()) {
                  require(std::holds_alternative<ValueLexicalLoad>(op.operation) &&
                      pending_guards.erase(*target), Error::kFlow);
                } else {
                  const auto* pair = pair_for(*predecessor);
                  require(pair && pair->guard == *target, Error::kFlow);
                }
                return;
              }
              const bool key = id == computed_key && use.role == OperandRole::kKey;
              const bool operand = target && !private_stores.empty() && private_stores[target->value] == allocation &&
                  (use.role != OperandRole::kBase || key_expression || !data_definition(graph.ops[target->value])) &&
                  use.role != OperandRole::kHomeObject;
              if (!target || !(key || operand)) {
                selection_input |= std::holds_alternative<ValueId>(use.owner) ||
                    (target && std::holds_alternative<ValueBranch>(graph.ops[target->value].operation));
                outside = true;
                return;
              }
              if (use.role == OperandRole::kCallee && use.operand != ValueOperand{*op.result} &&
                  (IsValueOperation<ValueNamedRead>(op.operation) ||
                   IsValueOperation<ValuePropertyRead>(op.operation))) {
                const auto& call = graph.ops[target->value];
                const auto* invoke = std::get_if<ValueInvoke>(&call.operation);
                if (invoke && invoke->receiver == InvokeReceiver::kExplicit && call.first_use == id) {
                  if (callee_properties.empty()) callee_properties.resize(graph.ops.size());
                  callee_properties[target->value] = *predecessor;
                }
              }
              // A method reference observes the same value as lookup base
              // and invocation receiver. Require both observations to belong
              // to that reference, independently of their visitation order.
              if (use.role == OperandRole::kReceiver) {
                require(!receiver_property, Error::kFlow);
                receiver_property = MemberProperty(graph, *target);
                if (!receiver_property && !callee_properties.empty())
                  receiver_property = callee_properties[target->value];
                require(receiver_property.has_value(), Error::kFlow);
                return;
              }
              // Multiple observations can stay inside one field (old value
              // and update). Only a unique base can pair with a receiver.
              shared |= consumer.has_value();
              consumer = *target;
              base = use.role == OperandRole::kBase;
              key_expression |= key;
            });
            // A short-circuit field can join values without joining effects.
            // Its read may feed both the predicate and a phi edge. Defer to
            // the same field dependency projection as an effect join, then
            // require a fresh corridor proof under the projected order.
            if (selection_input && predecessors == &order->before) {
              deferred_join = joined_operands = true;
              return;
            }
            require(!outside && consumer && (!receiver_property || (!shared && base && receiver_property == consumer)), Error::kFlow);
          }
          record_store(*predecessor, allocation);
          current = *predecessor;
        }
        require(pending_guards.empty(), Error::kFlow);
        joined_operands |= std::holds_alternative<EffectJoin>((*predecessors)[entry(current).value]);
      };
      const auto connect_members = [&] {
        for (const auto& site : requested) {
          const auto* computed = std::get_if<ComputedMemberKey>(&site.key);
          const auto key = computed ? std::optional{computed->use} : std::nullopt;
          connect(site.definition, site.creation, key);
          for (const auto& method : site.Methods()) if (method.operation) connect(*method.operation, site.creation, key);
        }
        for (std::size_t i = 0; i < pending_operands.size(); ++i) {
          const auto task = pending_operands[i];
          connect(task.current, task.allocation, {});
        }
        pending_operands.clear();
      };
      connect_members();
      if (joined_operands) {
        // A branch may compute a field operand before rejoining at its write.
        // The exact SSA dependencies remain for literal/effect verification.
        // Only the installation sequence is projected here.
        const auto reserve = [&]<class T>(std::vector<T>& rows, std::size_t count) {
          rows.reserve(count);
        };
        std::vector<std::optional<UseId>> phi_inputs, next_input;
        reserve(phi_inputs, graph.values.size());
        reserve(next_input, graph.uses.size());
        phi_inputs.resize(graph.values.size());
        next_input.resize(graph.uses.size());
        for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
          const auto& use = graph.uses[i];
          const auto* phi = std::get_if<ValueId>(&use.owner);
          if (!phi || use.life != ValueLife::kLive) continue;
          next_input[i] = phi_inputs[phi->value];
          phi_inputs[phi->value] = UseId{i};
        }
        std::vector<OpId> operand_destinations;
        reserve(operand_destinations, graph.ops.size());
        for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
          operand_destinations.push_back(OpId{i});
        }
        // Schedule each live SSA value at most once across all fields, including
        // shared operands and loop-carried phis. Must-reach order below checks
        // the candidate destination even when other consumers share the value.
        std::vector<std::uint8_t> seen;
        std::vector<ValueId> pending;
        reserve(seen, graph.values.size()); seen.resize(graph.values.size());
        reserve(pending, graph.values.size());
        const auto add = [&](const ValueOperand& operand) {
          if (const auto* value = std::get_if<ValueId>(&operand); value && !seen[value->value]) {
            seen[value->value] = 1;
            pending.push_back(*value);
          }
        };
        // A phi selects by control as well as by value. Walk each incoming
        // dominator path through the join's immediate dominator. Compress
        // consumed paths so overlapping selections share predicate discovery.
        const auto& tree = order->Dominators();
        std::vector<std::optional<BlockId>> skip(tree.nodes.size());
        bool visited_entry = false;
        const auto predicates = [&](BlockId at, BlockId root, OpId allocation) {
          const auto start = at;
          while (tree.Dominates(root, at)) {
            if (skip[at.value]) {
              at = *skip[at.value];
              continue;
            }
            const auto parent = tree.nodes[at.value].parent;
            const bool entry = !parent || *parent == at;
            if (entry && visited_entry) break;
            visited_entry |= entry;
            // Phased flow branches at Commit, while its predicate is
            // evaluated by the corresponding operation before Commit.
            auto evaluation = at.value;
            if (!graph.phases.empty()) {
              const auto& phase = graph.phases[at.value];
              if (phase.phase == ExceptionPhase::kCommit && phase.operation)
                evaluation = graph.ops[phase.operation->value].block.value;
            }
            const auto& block = graph.blocks[evaluation];
            for (std::uint32_t j = 0; j < block.op_count; ++j) {
              const auto& op = graph.ops[block.first_op.value + j];
              if (!std::holds_alternative<ValueBranch>(op.operation) ||
                  !order.Before(graph, allocation, op.block, op.order)) continue;
              for (std::uint32_t u = 0; u < op.use_count; ++u)
                add(graph.uses[op.first_use.value + u].operand);
            }
            if (entry) break;
            skip[at.value] = parent;
            at = *parent;
          }
          for (auto node = start; node != at && skip[node.value];) {
            const auto next = *skip[node.value];
            skip[node.value] = at;
            node = next;
          }
        };
        bool projected = false;
        for (std::uint32_t i = 0; i < corridors.size(); ++i) {
          if (!corridors[i].last) continue;
          const OpId allocation{i};
          const auto& end = graph.ops[corridors[i].last->value];
          observe(*graph.ops[i].result, [&](UseId, const OperandUse& use) {
            const auto* field = std::get_if<OpId>(&use.owner);
            if (!field || use.role != OperandRole::kBase) return;
            const auto& mutation = graph.ops[field->value];
            if (!data_definition(mutation) || result.owners[field->value] ||
                !order.Before(graph, *field, end.block, end.order)) return;
            const auto& stored = graph.uses[mutation.first_use.value + mutation.use_count - 1];
            require(stored.role == OperandRole::kStoredValue && stored.purpose == ReadPurpose::kOperand);
            pending.clear();
            if (IsComputedDataDefinition(mutation.operation)) {
              const auto& key = graph.uses[mutation.first_use.value + 1];
              require(key.role == OperandRole::kKey && key.purpose == ReadPurpose::kOperand);
              add(key.operand);
            }
            add(stored.operand);
            for (std::size_t next = 0; next < pending.size(); ++next) {
              const auto value = pending[next];
              const auto& definition = graph.values[value.value];
              if (const auto* phi = std::get_if<PhiDefinition>(&definition.origin)) {
                const auto root = tree.nodes[phi->block.value].parent;
                for (auto input = phi_inputs[value.value]; input; input = next_input[input->value]) {
                  const auto& use = graph.uses[input->value];
                  add(use.operand);
                  if (!root || !use.incoming) continue;
                  if (const auto* edge = std::get_if<EdgeId>(&*use.incoming))
                    predicates(BlockId{graph.edges[edge->value].source.value}, *root, allocation);
                }
                continue;
              }
              const auto* producer = std::get_if<OpResult>(&definition.origin);
              if (!producer) continue;
              const auto id = producer->op;
              const auto& op = graph.ops[id.value];
              if (id == allocation || result.owners[id.value] || data_definition(op) ||
                  !order.Before(graph, allocation, op.block, op.order)) continue;
              if (HasOrderedEffect(op)) {
                operand_destinations[id.value] = *field;
                projected = true;
                // The projected field owns the guard only when the same
                // read supplies it and every normal path executes the pair.
                // Module and lexical evaluation still verify the actual read
                // and TDZ. Phased lexical reads require the checked pair below.
                if (const auto guard = order->after[id.value];
                    guard && (std::holds_alternative<ValueModuleRead>(op.operation) ||
                              (graph.phases.empty() && std::holds_alternative<ValueLexicalLoad>(op.operation))) &&
                    std::holds_alternative<ValueGuard>(graph.ops[guard->value].operation) &&
                    order->before[guard->value] == EffectPredecessor{id}) {
                  observe(value, [&](UseId, const OperandUse& use) {
                    if (const auto* target = guard_use(use); target && *target == *guard)
                      operand_destinations[guard->value] = *field;
                  });
                } else if (const auto* pair = pair_for(id);
                    pair && order->before[pair->guard.value] == EffectPredecessor{id}) {
                  operand_destinations[pair->guard.value] = *field;
                  result.guarded_operands = true;
                }
              }
              for (std::uint32_t u = 0; u < op.use_count; ++u) {
                const auto& input = graph.uses[op.first_use.value + u];
                if (input.purpose == ReadPurpose::kOperand && input.role != OperandRole::kHomeObject)
                  add(input.operand);
              }
            }
          });
        }
        require(!deferred_join || projected, Error::kFlow);
        if (projected) {
          auto built = BuildEffectOrder(graph, operand_destinations);
          if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
            if (*error == ValueAvailabilityError::kResourceLimit) throw Error::kResourceLimit;
            if (*error == ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
            throw Error::kFlow;
          }
          operand_order = std::get<EffectOrder>(std::move(built));
          // Each skipped effect must lead to its actual consuming write on
          // every normal path before another retained event. In particular,
          // the projected order cannot conceal an operand of another field
          // across this object's member installations.
          for (std::uint32_t i = 0; i < operand_destinations.size(); ++i) {
            if (const auto field = operand_destinations[i]; field != OpId{i})
              require(operand_order->after[i] == field, Error::kFlow);
          }
          predecessors = &operand_order->before;
          std::fill(private_stores.begin(), private_stores.end(), std::nullopt);
          for (const auto& operand : operands) {
            object_operands[operand.child.value] = 0;
            operand_entries[operand.consumer.value] = 0;
          }
          operands.clear();
          fields = 0;
          connect_members();
        }
      }
      if (fields) {
        result.data_definitions.reserve(fields);
        for (std::size_t i = 0; i < private_stores.size(); ++i) {
          if (private_stores[i] && corridors[private_stores[i]->value].last && data_definition(graph.ops[i]))
            result.data_definitions.push_back({*private_stores[i], {static_cast<std::uint32_t>(i)}, {order->position[i]}});
        }
        require(result.data_definitions.size() == fields, Error::kFlow);
      }
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!corridor_owner(i) || !HasOrderedEffect(graph.ops[i])) continue;
      const auto creation = *corridor_owner(i);
      const auto anchor = entry(OpId{static_cast<std::uint32_t>(i)});
      const auto* predecessor = std::get_if<OpId>(&(*predecessors)[anchor.value]);
      require(predecessor && (*predecessor == creation ||
                              corridor_owner(predecessor->value) == creation),
              Error::kFlow);
      require(order.Before(graph, *predecessor, graph.ops[i].block, graph.ops[i].order), Error::kFlow);
      if (order->before[anchor.value] != EffectPredecessor{*predecessor})
        require(operand_order->after[predecessor->value] == anchor, Error::kFlow);
      require(!successors[predecessor->value], Error::kFlow); successors[predecessor->value] = 1;
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!corridor_owner(i) || !HasOrderedEffect(graph.ops[i]) || successors[i])
        continue;
      auto& corridor = corridors[corridor_owner(i)->value];
      require(!corridor.tail, Error::kFlow); corridor.tail = OpId{static_cast<std::uint32_t>(i)};
    }
    std::size_t checked_data_receivers = 0;
    const auto completed = [&](const OperandUse& use, OpId creation, OpId end) -> bool {
      WorkBlockId block; std::uint32_t position;
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        require(owner->value < graph.ops.size(), Error::kFlow);
        if (receiver == DefinitionReceiver::kObject) {
          if (IsPrivateMemberReceiverUse(result.owners, *owner, creation, use.role)) return false;
          if (!private_stores.empty() && private_stores[owner->value] == creation &&
              use.role == OperandRole::kBase &&
              data_definition(graph.ops[owner->value])) {
            checked_data_receivers += corridors[creation.value].last.has_value();
            return false;
          }
        } else if (result.owners[owner->value] == creation ||
            (!private_stores.empty() && private_stores[owner->value] == creation)) return false;
        const auto& observer = graph.ops[owner->value];
        block = observer.block; position = observer.order;
      } else {
        // A phi observes the value on its actual incoming edge, not at the
        // merge's numeric position. Availability includes parallel/back edges.
        require(use.incoming && std::holds_alternative<EdgeId>(*use.incoming), Error::kFlow);
        const auto& edge = graph.edges[std::get<EdgeId>(*use.incoming).value];
        block = edge.source; position = graph.blocks[block.value].op_count;
      }
      require(order.Before(graph, end, block, position), Error::kFlow);
      return true;
    };
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& corridor = corridors[i];
      const auto slot = object_operands.empty() ? 0 : object_operands[i];
      const auto* nested = slot ? &operands[slot - 1] : nullptr;
      auto end = corridor.last;
      if (nested) end = nested->end;
      if (!end) continue;
      const auto& creation = graph.ops[i];
      require(corridor.tail == end && HasOrderedEffect(creation), Error::kFlow);
      require(creation.result.has_value());
      bool observed = false;
      observe(*creation.result, [&](UseId, const OperandUse& use) {
        const bool external = completed(use, OpId{static_cast<std::uint32_t>(i)}, *end);
        if (!nested || !external) return;
        const auto* consumer = std::get_if<OpId>(&use.owner);
        require(!observed && consumer && *consumer == nested->consumer &&
            use.purpose == ReadPurpose::kOperand, Error::kFlow);
        observed = true;
      });
      require(!nested || observed, Error::kFlow);
    }
    require(checked_data_receivers == result.data_definitions.size(), Error::kFlow);
    for (const auto prototype : result.prototypes) {
      const auto& op = graph.ops[prototype.value]; require(op.result.has_value());
      const auto creation = result.owners[prototype.value]; require(creation.has_value());
      const auto end = *corridors[creation->value].last;
      bool retain = false;
      observe(*op.result, [&](UseId, const OperandUse& use) {
        const auto* owner = std::get_if<OpId>(&use.owner);
        if (owner && result.owners[owner->value] == creation) return;
        completed(use, *creation, end);
        retain = true;
      });
      // A later ordinary method may share this prototype. Keep its actual read
      // and SSA identity rather than erase a live value or duplicate the class.
      // The adapter still proves the fresh class's builtin prototype property.
      if (retain) result.owners[prototype.value].reset();
    }
    // Literal key/name-flag leaves with no remaining consumer belong to the
    // same projection. Keep shared/external leaves; never erase an evaluation
    // merely because its member definition no longer has a source statement.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive || !op.result || !CanErasePureOp(op)) continue;
      const bool literal_copy = std::holds_alternative<ValueCopy>(op.operation) && op.use_count == 1 &&
          std::holds_alternative<SpecialValue>(graph.uses[op.first_use.value].operand);
      if (!literal_copy && !std::holds_alternative<ValueString>(op.operation)) continue;
      std::optional<OpId> creation; bool exclusively_owned = true;
      for (auto use = graph.values[op.result->value].first_use; use; use = graph.uses[use->value].next) {
        const auto* owner = std::get_if<OpId>(&graph.uses[use->value].owner);
        if (!owner || !result.owners[owner->value] || (creation && creation != result.owners[owner->value])) {
          exclusively_owned = false; break;
        }
        creation = result.owners[owner->value];
      }
      if (exclusively_owned && creation) result.owners[i] = creation;
    }
    // Discovery, dominance and corridor scratch all expire here.
    if (installations) {
      installations->sites = std::move(candidates.sites);
    }
    if (retained_order) *retained_order = std::move(order);
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<ClassDefinitionProjection, ClassDefinitionError>
ProjectClassInstallations(const analysis::ValueProgram& graph, analysis::OpId creation,
                          const ClassInitializerCalls* initializers, const ClassSelfOrder* self_order,
                          std::span<const analysis::OpId> home_consumers,
                          std::vector<ClassDefinitionSite>& sites, EffectOrder& order) {
  const ClassInstallationRequest request{creation, initializers, sites};
  return ProjectDefinitions(graph, {}, self_order, home_consumers,
                            DefinitionReceiver::kClass, &order, {}, &request);
}
std::variant<ClassDefinitionProjection, ClassDefinitionError>
ProjectClassDefinitions(const analysis::ValueProgram& graph,
                        std::span<const ClassDefinitionSite> requested,
                        const ClassSelfOrder* self_order,
                        std::span<const analysis::OpId> home_consumers, EffectOrder* retained_order,
                        const ClassInitializerCalls* checked_initializers) {
  return ProjectDefinitions(graph, requested, self_order, home_consumers,
                            DefinitionReceiver::kClass, retained_order, {}, nullptr, checked_initializers);
}
std::variant<MemberDefinitionProjection, MemberDefinitionError>
ProjectObjectDefinitions(const analysis::ValueProgram& graph,
                         std::span<const MemberDefinitionSite> requested,
                         std::span<const analysis::GuardedRead> guarded) {
  return ProjectDefinitions(graph, requested, nullptr, {},
                            DefinitionReceiver::kObject, nullptr, guarded);
}

}
