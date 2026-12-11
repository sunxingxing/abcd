// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_initializers.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "class_self_order.h"
#include "effect_order.h"
#include "function_file.h"
#include "tree_checks.h"
#include "abcd/analysis/value_environment.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
bool CanReenterModuleHead(const analysis::ValueProgram& graph, analysis::WorkBlockId allocation,
    analysis::WorkBlockId entry, TreeCheckBudget& budget) {
  using namespace analysis;
  std::vector<WorkBlockId> pending;
  std::vector<std::uint8_t> seen;
  budget.Array(pending, graph.blocks.size());
  budget.Array(seen, graph.blocks.size());
  std::size_t tail = 1;
  pending.front() = allocation;
  seen[allocation.value] = 1;
  bool reentered = false;
  for (std::size_t head = 0; head < tail && !reentered; ++head) {
    budget.Step();
    const auto& block = graph.blocks[pending[head].value];
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      budget.Step();
      const auto target = graph.edges[block.first_edge.value + i].target;
      if (target == entry || target == allocation) { reentered = true; break; }
      if (seen[target.value]) continue;
      seen[target.value] = 1;
      pending[tail++] = target;
    }
  }
  const auto bytes = pending.capacity() * sizeof(WorkBlockId) + seen.capacity();
  std::vector<WorkBlockId>{}.swap(pending);
  std::vector<std::uint8_t>{}.swap(seen);
  budget.Release(bytes);
  return reentered;
}
namespace {
bool MatchesPrivateInstallation(const analysis::ValueProgram& graph,
    const ClassPrivateInstallationInput& request, TreeCheckBudget& budget) {
  using namespace analysis;
  const auto& [klass, store, installation, original, signature, witness, profile, frame] = request;
  const auto& cleanup = original.Proof();
  if (!cleanup.Matches(profile, frame)) return false;
  const auto& body = original.Original();
  budget.Step(std::bit_width(body.instructions.size()) + 1);
  const auto* site = cleanup.PrivateNamesAt(witness.pc);
  if (!site || !site->retained_member || signature.ClassSite() != site->class_site) return false;
  const auto at = [&](OpId id, abc::CodeOffset pc) {
    if (id.value >= graph.ops.size()) return false;
    const auto& op = graph.ops[id.value];
    if (op.life != ValueLife::kLive || op.origin.value >= graph.origins.size()) return false;
    const auto& origin = graph.origins[op.origin.value];
    return origin.site.value < graph.input.sites.size() && graph.input.sites[origin.site.value] == id &&
        origin.original.value_or(origin.pc) == pc;
  };
  const auto& member = *site->retained_member;
  if (std::visit([](const auto& initializer) { return initializer.slot; }, signature.Initializer()) != member.slot)
    return false;
  if (!at(klass, site->class_site) || !at(store, member.store) || !at(installation, witness.pc)) return false;
  const auto* creation = std::get_if<ValueClassCreation>(&graph.ops[klass.value].operation);
  const auto& expected = signature.Creation();
  if (!creation || *creation != ValueClassCreation{expected.constructor, expected.literal,
      expected.length, expected.cache_slot, expected.kind}) return false;
  const auto& saved = graph.ops[store.value];
  const auto* slot = std::get_if<ValueLexicalStore>(&saved.operation);
  if (!slot || slot->address.slot != member.slot || saved.use_count != 1 ||
      saved.first_use.value >= graph.uses.size()) return false;
  const auto& use = graph.uses[saved.first_use.value];
  const auto* value = std::get_if<ValueId>(&use.operand);
  if (use.role != OperandRole::kStoredValue || !value || value->value >= graph.values.size()) return false;
  const auto* producer = std::get_if<OpResult>(&graph.values[value->value].origin);
  if (!producer || !at(producer->op, member.creation)) return false;
  const auto* method = std::get_if<ValueFunctionCreation>(&graph.ops[producer->op.value].operation);
  if (!method || method->method != member.method) return false;
  const auto lift_original = [&](abc::CodeOffset pc) -> InstructionLift {
    budget.Step(std::bit_width(body.instructions.size()) + 1);
    const auto insn = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
    if (insn == body.instructions.end() || insn->offset != pc)
      return SemanticFailure{SemanticError::kMalformedInstruction, pc};
    return LiftSemanticInstruction(*insn, profile, frame.registers, &frame, PrivateNameUse::kObserve);
  };
  const auto stored = lift_original(member.store);
  const auto* raw_store = std::get_if<SemanticInstruction>(&stored);
  const auto* original_slot = raw_store ? std::get_if<LexicalStore>(&raw_store->operation) : nullptr;
  if (!original_slot || original_slot->address.depth != slot->address.depth ||
      original_slot->address.slot != slot->address.slot) return false;
  const auto& event = graph.ops[installation.value];
  const auto* installed = std::get_if<CreatePrivateNames>(&event.operation);
  if (!installed || *installed != witness.operation || event.result || event.use_count) return false;
  const auto lifted = lift_original(witness.pc);
  const auto* raw = std::get_if<SemanticInstruction>(&lifted);
  const auto* raw_install = raw ? PrivateInstallation(raw->operation) : nullptr;
  return raw_install && *raw_install == *installed &&
      raw->effects.normal == event.normal && raw->effects.before_throw == event.before_throw &&
      raw->effects.exceptional == event.exceptional && raw->effects.exception_cause == event.exception_cause;
}

// Use one SSA identity index for the local Sendable writes. The environment
// verifier owns slot addressing, including ancestor slots and Commit state.
// Static initializer ordering is checked separately on the same write facts.
template <class Step, class Admit>
void FindSendableClassStores(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& topology, analysis::SemanticBudget& budget,
    std::vector<SendableClassStore>& stores, const Step& step, const Admit& admit) {
  using namespace analysis;
  using Error = ClassInitializerError;
  std::optional<ValueIdentities> identities;
  for (const auto& site : topology.flow.bindings) {
    step();
    if (site.instruction >= graph.ops.size()) throw Error::kInput;
    const auto& op = graph.ops[site.instruction];
    const auto* environment = std::get_if<EnvironmentId>(&site.binding.environment);
    if (!environment || !std::holds_alternative<SendableStore>(op.operation)) continue;
    if (op.life != ValueLife::kLive || !HasOrderedEffect(op) || op.use_count != 1 ||
        op.first_use.value >= graph.uses.size()) throw Error::kInput;
    const auto& use = graph.uses[op.first_use.value];
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (!value || use.role != OperandRole::kStoredValue ||
        use.owner != decltype(use.owner){OpId{site.instruction}} ||
        value->value >= graph.values.size()) throw Error::kInput;
    if (!identities) {
      auto analyzed = AnalyzeValueIdentities(graph, budget);
      if (const auto* error = std::get_if<ValueSimplifyError>(&analyzed)) {
        if (*error == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kInput;
      }
      identities.emplace(std::get<ValueIdentities>(std::move(analyzed)));
      admit(identities->canonical.capacity(), sizeof(ValueId));
      step(identities->work);
    }
    const auto root = identities->canonical[value->value];
    const auto* result = std::get_if<OpResult>(&graph.values[root.value].origin);
    if (!result) continue;
    const auto& producer = graph.ops[result->op.value];
    const auto* creation = std::get_if<ValueClassCreation>(&producer.operation);
    if (!creation || creation->kind != abc::ClassKind::kSendable) continue;
    if (stores.size() == stores.capacity()) {
      const auto previous = stores.capacity();
      const auto capacity = previous ? previous * 2 : 1;
      if (capacity <= previous) throw Error::kResourceLimit;
      admit(capacity, sizeof(SendableClassStore));
      stores.reserve(capacity);
      admit(stores.capacity() - capacity, sizeof(SendableClassStore));
      budget.bytes += previous * sizeof(SendableClassStore);
    }
    stores.push_back({result->op, OpId{site.instruction}, *environment,
                      site.binding.slot, std::nullopt});
  }
  if (identities) budget.bytes += identities->canonical.capacity() * sizeof(ValueId);
  std::sort(stores.begin(), stores.end(), [&](const auto& a, const auto& b) {
    step(); return a.store < b.store;
  });
}

bool IsSendableTopology(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& topology) {
  return !graph.phases.empty() && topology.space == analysis::ValueEnvironmentSpace::kSendableModule &&
      topology.revision == graph.revision && topology.cfg_revision == graph.cfg_revision &&
      topology.flow.before.size() == graph.ops.size();
}

// The pinned frontend creates the module environment in InitializeLexEnv,
// after its ordinary frame. ClassDefinition initializes the inner name before
// its static initializer; ClassDeclaration binds the completed class after it.
// Allocation/use coverage is independent of register and block layout.
// The family must still verify the named class syntax that owns every store.
std::optional<analysis::OpId> ProveNativeModuleStorage(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& topology, const EffectOrder& order,
    std::span<const SendableClassStore> stores,
    std::span<const ClassInitializerCall> initializers, TreeCheckBudget& budget) {
  using namespace analysis;
  const auto& flow = topology.flow;
  if (flow.allocations.size() != 1 || stores.empty() || flow.bindings.size() != stores.size()) return {};
  const auto& allocation = flow.allocations.front();
  const auto* storage = flow.environments.Find(allocation.environment);
  const OpId push{allocation.instruction};
  if (!storage || storage->allocation.slots != stores.size() ||
      !std::holds_alternative<CapturedDepth>(storage->parent) ||
      push.value >= graph.ops.size()) return {};
  const auto& operation = graph.ops[push.value];
  if (!std::holds_alternative<PushSendableEnvironment>(operation.operation) ||
      !operation.result || graph.values[operation.result->value].first_use ||
      !HasOrderedEffect(operation)) return {};
  if (!order->first || !std::holds_alternative<EntryEffect>(order->before[order->first->value])) return {};
  if (order->first != push) {
    if (!std::holds_alternative<ValueEnvironmentPush>(graph.ops[order->first->value].operation) ||
        order->after[order->first->value] != push ||
        order->before[push.value] != EffectPredecessor{*order->first}) return {};
  }
  for (const auto& exit : graph.exceptional_exits) {
    budget.Step();
    if (exit.handler && (exit.op == push || exit.op == *order->first)) return {};
  }
  // Effect order ignores catch arrivals. A handler or pure backedge must not
  // re-enter the allocation or its prologue.
  if (CanReenterModuleHead(graph, operation.block, graph.ops[order->first->value].block, budget)) return {};
  std::vector<std::uint8_t> slots;
  budget.Array(slots, stores.size());
  const SendableClassStore* previous = nullptr;
  for (const auto& store : stores) {
    budget.Step();
    const auto& creation = graph.ops[store.creation.value];
    // Different slots can carry the same class as part of one native
    // initialization. The family still checks their observable names.
    const auto immediate = previous && previous->creation == store.creation
        ? previous->store : store.creation;
    const auto* predecessor = std::get_if<OpId>(&order->before[store.store.value]);
    if (store.environment != allocation.environment || store.slot.value >= slots.size() ||
        slots[store.slot.value] ||
        !order.Before(graph, push, creation.block, creation.order) ||
        !predecessor || order->after[predecessor->value] != store.store) return {};
    if (*predecessor != immediate) {
      const auto& call = graph.ops[predecessor->value];
      if (!std::holds_alternative<ValueInvoke>(call.operation) || !call.use_count ||
          call.first_use.value >= graph.uses.size()) return {};
      const auto& use = graph.uses[call.first_use.value];
      const auto* callee = std::get_if<ValueId>(&use.operand);
      if (use.role != OperandRole::kCallee || !callee) return {};
      std::uint64_t hops = 0;
      const auto root = CopyRoot(graph, *callee, hops);
      budget.Step(hops);
      const auto* method = root.value < graph.values.size()
          ? std::get_if<OpResult>(&graph.values[root.value].origin) : nullptr;
      if (!method) return {};
      const auto initializer = std::ranges::lower_bound(initializers, method->op, [&](auto a, auto b) {
        budget.Step();
        return a < b;
      }, &ClassInitializerCall::method);
      // The initializer is backed by the checked receiver and closure facts.
      // This only admits its successful continuation as the store's owner.
      // The combined class projection rechecks the installation corridor.
      if (initializer == initializers.end() || initializer->method != method->op ||
          initializer->creation != store.creation || initializer->call != *predecessor ||
          !order.Before(graph, *predecessor, graph.ops[store.store.value].block,
                        graph.ops[store.store.value].order)) return {};
    }
    slots[store.slot.value] = 1;
    previous = &store;
  }
  return push;
}

void BindNativeModuleStorage(const analysis::ValueProgram& graph, analysis::OpId allocation,
    ClassProjection& result, TreeCheckBudget& budget) {
  // Source placement cannot steal a site already owned by a separate
  // projection, even when its underlying Sendable slot was proved earlier.
  if (!result.owners.empty()) for (const auto& store : result.sendable_stores) {
    budget.Step();
    if (result.owners[store.store.value]) return;
  }
  if (result.owners.empty()) budget.Array(result.owners, graph.ops.size());
  for (const auto& store : result.sendable_stores) {
    budget.Step(); result.owners[store.store.value] = store.creation;
  }
  result.sendable_allocation = allocation;
}
}  // namespace

std::variant<NativeModuleClassStorage, ClassInitializerError> NativeModuleClassStorage::Build(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& topology,
    std::span<const ClassInitializerCall> initializers, analysis::SemanticBudget budget) {
  using Error = ClassInitializerError;
  using Availability = analysis::ValueAvailabilityError;
  if (!IsSendableTopology(graph, topology)) return Error::kInput;
  const auto initial_work = budget.work;
  try {
    NativeModuleClassStorage result;
    result.graph_ = &graph;
    result.topology_ = &topology;
    result.revision_ = graph.revision;
    result.cfg_revision_ = graph.cfg_revision;
    const auto step = [&](std::uint64_t work = 1) {
      MethodTiming::Poll();
      if (work > budget.work) throw Error::kWorkLimit;
      budget.work -= work;
    };
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > budget.bytes / width) throw Error::kResourceLimit;
      budget.bytes -= count * width;
    };
    FindSendableClassStores(graph, topology, budget, result.stores_, step, admit);
    if (!result.stores_.empty()) {
      auto built = BuildEffectOrder(graph, budget);
      if (const auto* error = std::get_if<Availability>(&built)) {
        if (*error == Availability::kResourceLimit) return Error::kResourceLimit;
        if (*error == Availability::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      const auto& order = std::get<EffectOrder>(built);
      step(order.work);
      admit(order.allocated_bytes, 1);
      TreeCheckBudget checked(budget);
      result.allocation_ = ProveNativeModuleStorage(
          graph, topology, order, result.stores_, initializers, checked);
      step(checked.Work());
    }
    result.work_ = initial_work - budget.work;
    return result;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

bool NativeModuleClassStorage::Matches(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& topology) const {
  return graph_ == &graph && topology_ == &topology && revision_ == graph.revision &&
      cfg_revision_ == graph.cfg_revision && IsSendableTopology(graph, topology);
}

std::variant<ClassPrivateInstallation, ClassInitializerError> ClassPrivateInstallation::Bind(
    const analysis::ValueProgram& graph, const ClassPrivateInstallationInput& request,
    analysis::SemanticBudget budget) {
  try {
    TreeCheckBudget checked(budget);
    if (!MatchesPrivateInstallation(graph, request, checked)) return ClassInitializerError::kInput;
    ClassPrivateInstallation result;
    result.operations_ = graph.ops;
    result.uses_ = graph.uses;
    result.revision_ = graph.revision;
    result.cfg_revision_ = graph.cfg_revision;
    result.creation_ = request.creation;
    result.store_ = request.initializer_store;
    result.installation_ = request.installation;
    result.constructor_ = request.signature.ConstructorMethod();
    result.constructor_initializer_ = request.signature.Initializer();
    result.work_ = checked.Work();
    return result;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? ClassInitializerError::kWorkLimit :
        ClassInitializerError::kResourceLimit;
  }
}

bool ClassPrivateInstallation::Matches(const analysis::ValueProgram& graph) const {
  return operations_.data() == graph.ops.data() && operations_.size() == graph.ops.size() &&
      uses_.data() == graph.uses.data() && uses_.size() == graph.uses.size() &&
      revision_ == graph.revision && cfg_revision_ == graph.cfg_revision;
}

std::variant<ClassProjection, ClassInitializerError> ProjectClassMembers(
    const analysis::ValueProgram& graph, std::span<const ClassInitializerCall> requested,
    analysis::SemanticBudget budget, std::span<const ClassDefinitionSite> definitions, const ClassSelfOrder* self_order,
    std::span<const ClassPrototypeRead> prototype_reads, const analysis::ValueEnvironments* sendable,
    ClassStorageSource storage, const ClassInitializerCalls* checked_initializers,
    std::span<const ClassPrivateInstallation> private_installations,
    NativeModuleClassStorage* module_storage) {
  using namespace analysis;
  using Error = ClassInitializerError;
  const auto initial = budget;
  try {
    const auto require = [](bool ok, Error error = Error::kInput) { if (!ok) throw error; };
    const auto step = [&](std::size_t n = 1) {
      require(n <= budget.work, Error::kWorkLimit); budget.work -= n;
    };
    const auto admit = [&](std::size_t n, std::size_t width) {
      require(n <= budget.bytes / width, Error::kResourceLimit); budget.bytes -= n * width;
    };
    require(!sendable || IsSendableTopology(graph, *sendable));
    ClassProjection result;
    if (module_storage) {
      require(sendable && storage == ClassStorageSource::kModulePrologue && module_storage->Matches(graph, *sendable));
      admit(module_storage->RetainedBytes(), 1);
      result.sendable_stores = module_storage->TakeStores();
    } else if (sendable) {
      FindSendableClassStores(graph, *sendable, budget, result.sendable_stores, step, admit);
    }
    // Stored instance initializers are discovered from this same graph, so
    // every projection consumer sees them; class syntax must then print them.
    require(!checked_initializers || checked_initializers->Matches(graph));
    std::optional<ClassInitializerCalls> discovered;
    const auto discover = [&] {
      auto scanned = FindClassInitializerCalls(graph, budget);
      if (const auto* error = std::get_if<Error>(&scanned)) throw *error;
      discovered.emplace(std::get<ClassInitializerCalls>(std::move(scanned)));
      admit(discovered->allocated_bytes, 1); step(discovered->work);
      checked_initializers = &*discovered;
    };
    if (graph.phases.empty() && !checked_initializers) discover();
    const std::span<const ClassInstanceInitializer> instances = checked_initializers
        ? std::span<const ClassInstanceInitializer>(checked_initializers->instances)
        : std::span<const ClassInstanceInitializer>{};
    std::vector<OpId> home_consumers;
    admit(instances.size(), sizeof(OpId)); home_consumers.reserve(instances.size());
    for (const auto& instance : instances) { step(); home_consumers.push_back(instance.method); }
    std::sort(home_consumers.begin(), home_consumers.end(), [&](OpId a, OpId b) { step(); return a < b; });
    const bool native_storage = storage == ClassStorageSource::kModulePrologue &&
        !result.sendable_stores.empty();
    const bool combined_order = (native_storage && !module_storage) || !requested.empty() || !instances.empty() ||
        !private_installations.empty();
    EffectOrder order;
    auto member_result = ProjectClassDefinitions(graph, definitions, budget, self_order,
        home_consumers, combined_order ? &order : nullptr);
    if (const auto* error = std::get_if<ClassDefinitionError>(&member_result)) {
      switch (*error) {
        case ClassDefinitionError::kInput: return Error::kInput;
        case ClassDefinitionError::kFlow: return Error::kFlow;
        case ClassDefinitionError::kResourceLimit: return Error::kResourceLimit;
        case ClassDefinitionError::kWorkLimit: return Error::kWorkLimit;
      }
    }
    auto member_projection = std::get<ClassDefinitionProjection>(std::move(member_result));
    admit(member_projection.allocated_bytes, 1); step(member_projection.work);
    result.owners = std::move(member_projection.owners);
    result.prototypes = std::move(member_projection.prototypes);
    result.key_evaluations = std::move(member_projection.key_evaluations);
    const auto finish = [&](const EffectOrder* effects = nullptr) {
      if (!prototype_reads.empty()) {
        auto discovered = FindClassPrototypeReads(graph, budget);
        if (const auto* error = std::get_if<ClassPrototypeError>(&discovered)) {
          if (*error == ClassPrototypeError::kResourceLimit) throw Error::kResourceLimit;
          if (*error == ClassPrototypeError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kFlow;
        }
        const auto& candidates = std::get<ClassPrototypeReads>(discovered);
        admit(candidates.allocated_bytes, 1); step(candidates.work);
        if (result.owners.empty()) {
          admit(graph.ops.size(), sizeof(std::optional<OpId>)); result.owners.resize(graph.ops.size());
          admit(result.owners.capacity() - result.owners.size(), sizeof(std::optional<OpId>));
        }
        // Fixed own class prototype: class_info_extractor.cpp installs the
        // nonconfigurable readonly internal accessor and ProtoOrHClass before
        // publishing the class; JSFunction::PrototypeGetter returns that object.
        // Pinned v7 runtime f04900cf. No escape, block or effect-corridor premise
        // applies to this unused read. A live result keeps the original read.
        // Regression: class_prototype_test and paired ViewModel modules.
        const auto capacity = result.prototypes.size() + prototype_reads.size();
        if (capacity > result.prototypes.capacity()) {
          admit(capacity, sizeof(OpId)); result.prototypes.reserve(capacity);
          admit(result.prototypes.capacity() - capacity, sizeof(OpId));
        }
        std::size_t next = 0;
        std::optional<OpId> previous;
        for (const auto& site : prototype_reads) {
          step(); require(!previous || *previous < site.read); previous = site.read;
          while (next < candidates.reads.size() && candidates.reads[next].read < site.read) { step(); ++next; }
          require(next < candidates.reads.size() && candidates.reads[next] == site); ++next;
          const auto& read = graph.ops[site.read.value];
          if (graph.values[read.result->value].first_use) continue;
          auto& owner = result.owners[site.read.value];
          if (owner) { require(*owner == site.creation); continue; }
          owner = site.creation; result.prototypes.push_back(site.read);
        }
      }
      if (native_storage && (effects || module_storage)) {
        TreeCheckBudget checked(budget);
        const auto capacity = result.owners.capacity();
        const auto allocation = module_storage ? module_storage->Allocation()
            : ProveNativeModuleStorage(graph, *sendable, *effects, result.sendable_stores, requested, checked);
        if (allocation) BindNativeModuleStorage(graph, *allocation, result, checked);
        step(checked.Work());
        admit(result.owners.capacity() - capacity, sizeof(std::optional<OpId>));
      }
      // The caller keeps only the projected ownership and source evidence.
      // Every temporary arena was admitted against the delegated budget.
      result.allocated_bytes = result.owners.capacity() * sizeof(std::optional<OpId>) +
          result.prototypes.capacity() * sizeof(OpId) +
          result.key_evaluations.capacity() * sizeof(ClassKeyEvaluation) +
          result.sendable_stores.capacity() * sizeof(SendableClassStore);
      result.work = initial.work - budget.work;
      return std::move(result);
    };
    if (!combined_order) return finish();
    // Discovery and the independent installation check left their immutable
    // order on this same graph. The combined corridor must not solve it again.
    if (definitions.empty()) {
      auto available = BuildEffectOrder(graph,budget);
      if (const auto* error = std::get_if<ValueAvailabilityError>(&available)) {
        if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      order = std::get<EffectOrder>(std::move(available));
      step(order.work);
    }
    admit(order.allocated_bytes, 1);
    if (requested.empty() && instances.empty() && private_installations.empty()) return finish(&order);
    if (!checked_initializers) discover();
    const auto& candidates = *checked_initializers;
    // The same effect-predecessor identities used by member definitions prove
    // one private creation-to-call chain. Pure CFG splits are transparent;
    // different histories, repeated calls and early escapes cannot be fused.
    // Regression: class_initializers_test cross-initializer decoded cases.
    admit(graph.ops.size(), sizeof(std::optional<OpId>));
    std::vector<std::optional<OpId>> effects(graph.ops.size());
    admit(effects.capacity() - effects.size(), sizeof(std::optional<OpId>));
    admit(graph.ops.size(), sizeof(std::uint8_t));
    std::vector<std::uint8_t> successors(graph.ops.size());
    admit(successors.capacity() - successors.size(), sizeof(std::uint8_t));
    admit(graph.ops.size(), sizeof(std::uint8_t));
    // Distinguish a construction corridor ending in its static invocation.
    // The ordinary private instance-only corridor still ends at installation.
    enum class ConstructionEnd : std::uint8_t { kNone, kInstance, kStatic, kPrivateStatic };
    std::vector<ConstructionEnd> claimed(graph.ops.size());
    admit(claimed.capacity() - claimed.size(), sizeof(std::uint8_t));
    admit(graph.ops.size(), sizeof(std::optional<OpId>));
    result.owners.resize(graph.ops.size());
    admit(result.owners.capacity() - result.owners.size(), sizeof(std::optional<OpId>));
    admit(graph.ops.size(), sizeof(OpId)); result.prototypes.reserve(graph.ops.size());
    admit(result.prototypes.capacity() - graph.ops.size(), sizeof(OpId));
    std::vector<std::optional<ClassSelfStore>> self_stores;
    if (self_order) {
      const auto stores = self_order->Stores(graph);
      require(!stores.empty(),Error::kInput);
      admit(graph.ops.size(),sizeof(std::optional<ClassSelfStore>)); step(graph.ops.size()); self_stores.resize(graph.ops.size());
      admit(self_stores.capacity()-self_stores.size(),sizeof(std::optional<ClassSelfStore>));
      for (const auto& store : stores) { step(); require(store.store.value < self_stores.size() && !self_stores[store.store.value]); self_stores[store.store.value] = store; }
      // The certified installation corridor is effectful. Reuse the existing
      // definition projection, retaining its original operation identities.
      // No ordinary mixed class gains this path without the scoped seal.
      const auto installations = self_order->Installations(graph);
      if (!installations.empty()) {
        admit(graph.ops.size(), sizeof(std::uint8_t));
        std::vector<std::uint8_t> certified(graph.ops.size());
        admit(certified.capacity() - certified.size(), sizeof(std::uint8_t));
        for (const auto& store : stores) {
          step();
          certified[store.creation.value] = 1;
        }
        for (const auto id : installations) {
          step();
          require(id.value < result.owners.size() && result.owners[id.value] &&
                      certified[result.owners[id.value]->value],
                  Error::kFlow);
        }
      }
    }
    // Independently proved member installations are part of the same private
    // construction corridor, whether or not the class has a self cell. The
    // combined predecessor checks below still require every installation to
    // precede the static invocation without an intervening observation.
    for (std::size_t i = 0; i < result.owners.size(); ++i) {
      step();
      if (result.owners[i] && HasOrderedEffect(graph.ops[i]))
        effects[i] = result.owners[i];
    }
    // Stored instance initializers: the prototype read (if otherwise unused),
    // the method and its single slot store join the creation's private
    // corridor. A store of the class value itself (its own binding slot) is a
    // retained cell write inside that corridor, never projected away.
    std::optional<OpId> last_instance;
    for (const auto& instance : instances) {
      step(); require(!last_instance || *last_instance < instance.method); last_instance = instance.method;
      require(instance.creation.value < graph.ops.size() && instance.prototype.value < graph.ops.size() &&
          instance.method.value < graph.ops.size() && instance.store.value < graph.ops.size());
      const auto& creation = graph.ops[instance.creation.value];
      require(std::holds_alternative<ValueClassCreation>(creation.operation) && creation.result, Error::kInput);
      const auto project = [&](OpId id) {
        const auto& op = graph.ops[id.value];
        require(order.Before(graph, instance.creation, op.block, op.order), Error::kFlow);
        require(!result.owners[id.value] || *result.owners[id.value] == instance.creation, Error::kFlow);
        result.owners[id.value] = instance.creation;
        if (HasOrderedEffect(op)) effects[id.value] = instance.creation;
      };
      const auto& read = graph.ops[instance.prototype.value];
      require(read.result.has_value());
      const auto first = graph.values[read.result->value].first_use;
      if (first && !graph.uses[first->value].next && graph.uses[first->value].owner == decltype(graph.uses[first->value].owner){instance.method}) {
        if (!result.owners[instance.prototype.value]) { project(instance.prototype); result.prototypes.push_back(instance.prototype); }
      }
      project(instance.method); project(instance.store);
      for (auto use = graph.values[creation.result->value].first_use; use; use = graph.uses[use->value].next) {
        step(); const auto* owner = std::get_if<OpId>(&graph.uses[use->value].owner);
        if (!owner || graph.uses[use->value].role != OperandRole::kStoredValue) continue;
        const auto& op = graph.ops[owner->value];
        if (std::holds_alternative<ValueLexicalStore>(op.operation) && !result.owners[owner->value] &&
            !effects[owner->value] && order.Before(graph, instance.creation, op.block, op.order) &&
            order.Before(graph, *owner, graph.ops[instance.store.value].block, graph.ops[instance.store.value].order))
          effects[owner->value] = instance.creation;
      }
      require(HasOrderedEffect(creation), Error::kFlow);
    }
    std::optional<OpId> previous;
    for (const auto& call : requested) {
      step(); require(!previous || *previous < call.method); previous = call.method;
      const auto actual = std::lower_bound(candidates.calls.begin(), candidates.calls.end(), call.method,
          [&](const auto& candidate, auto method) { step(); return candidate.method < method; });
      require(actual != candidates.calls.end() && *actual == call);
      require(claimed[call.creation.value] == ConstructionEnd::kNone);
      claimed[call.creation.value] = ConstructionEnd::kStatic;
      const auto& creation = graph.ops[call.creation.value];
      const auto& invoke = graph.ops[call.call.value];
      if (!private_installations.empty()) {
        const auto attached = std::ranges::lower_bound(private_installations, call.creation, [&](auto a, auto b) {
          step(); return a < b;
        }, &ClassPrivateInstallation::Creation);
        if (attached != private_installations.end() && attached->Creation() == call.creation) {
          require(attached->Matches(graph) &&
              order.Before(graph, attached->Installation(), invoke.block, invoke.order), Error::kFlow);
          claimed[call.creation.value] = ConstructionEnd::kPrivateStatic;
        }
      }
      const auto project = [&](OpId id) {
        const auto& op = graph.ops[id.value];
        require(order.Before(graph, call.creation, op.block, op.order) &&
            (id == call.call || order.Before(graph, id, invoke.block, invoke.order)), Error::kFlow);
        require(!result.owners[id.value]); result.owners[id.value] = call.creation;
        require(HasOrderedEffect(op), Error::kFlow); effects[id.value] = call.creation;
      };
      project(call.method); project(call.call);
      // No use, or (phased graphs) only dead pure register copies of it.
      const auto unobserved = [&](ValueId value) {
        for (std::size_t hops = 0; hops <= graph.ops.size(); ++hops) {
          step(); const auto first = graph.values[value.value].first_use;
          if (!first) return true;
          const auto& use = graph.uses[first->value];
          const auto* copy_id = std::get_if<OpId>(&use.owner);
          if (graph.phases.empty() || use.next || !copy_id) return false;
          const auto& copy = graph.ops[copy_id->value];
          if (copy.life != ValueLife::kLive || !std::holds_alternative<ValueCopy>(copy.operation) ||
              !CanErasePureOp(copy) || !copy.result) return false;
          value = *copy.result;
        }
        return false;
      };
      // Observers of the class value, through pure register copies (phased
      // graphs keep them; normal graphs have none). A copy is no observation;
      // its own uses are. Each copy has one operand, so each use is seen once.
      require(creation.result.has_value());
      std::vector<ValueId> aliases{*creation.result};
      admit(1, sizeof(ValueId));
      for (std::size_t next_alias = 0; next_alias < aliases.size(); ++next_alias)
      for (auto use = graph.values[aliases[next_alias].value].first_use; use; use = graph.uses[use->value].next) {
        step(); const auto& occurrence = graph.uses[use->value];
        const auto* owner = std::get_if<OpId>(&occurrence.owner);
        if (owner && !graph.phases.empty()) {
          const auto& copy = graph.ops[owner->value];
          // Availability was checked above. This use already comes from the
          // class. Follow each pure copy without rewalking its ancestors.
          if (copy.result && copy.use_count == 1 && copy.first_use == *use &&
              std::holds_alternative<ValueCopy>(copy.operation) && CanErasePureOp(copy)) {
            admit(1, sizeof(ValueId)); aliases.push_back(*copy.result); continue;
          }
        }
        if (!owner) {
          require(occurrence.incoming && std::holds_alternative<EdgeId>(*occurrence.incoming), Error::kFlow);
          const auto& edge = graph.edges[std::get<EdgeId>(*occurrence.incoming).value];
          require(order.Before(graph, call.call, edge.source, graph.blocks[edge.source.value].op_count), Error::kFlow);
          continue;
        }
        if (*owner == call.method || *owner == call.call) continue;
        if (result.owners[owner->value] == call.creation &&
            effects[owner->value] == call.creation)
          continue;  // Independently certified member installation, not an
                     // escape.
        const auto& op = graph.ops[owner->value];
        if (!self_stores.empty() && self_stores[owner->value]) {
          const auto& self = *self_stores[owner->value];
          require(self.creation == call.creation && self.initializer == call.call &&
              std::holds_alternative<ValueLexicalStore>(op.operation) && occurrence.role == OperandRole::kStoredValue,Error::kFlow);
          // The same creation's instance-initializer pass may already have
          // certified this store as one of its ordered effects.
          require(order.Before(graph, call.creation, op.block, op.order) &&
              order.Before(graph, *owner, invoke.block, invoke.order) &&
              (!effects[owner->value] || effects[owner->value] == call.creation), Error::kFlow);
          effects[owner->value] = call.creation;
          continue; // Retained cell write, never projected away.
        }
        // Every unowned observation, including a phi's actual incoming edge,
        // must occur after the call on all paths. Numeric placement says nothing
        // about an observer in a bypass arm or an earlier loop iteration.
        if (order.Before(graph, call.call, op.block, op.order)) continue;
        if (sendable && std::holds_alternative<SendableStore>(op.operation) &&
            occurrence.role == OperandRole::kStoredValue &&
            std::get<ValueClassCreation>(creation.operation).kind == abc::ClassKind::kSendable) {
          const auto& head = sendable->flow.before[call.creation.value];
          require(head && head == sendable->flow.before[owner->value], Error::kFlow);
          const auto store = std::lower_bound(result.sendable_stores.begin(),
              result.sendable_stores.end(), *owner, [&](const auto& candidate, OpId id) {
                step(); return candidate.store < id;
              });
          require(store != result.sendable_stores.end() && store->store == *owner &&
              store->creation == call.creation && !store->initializer_call && !effects[owner->value] &&
              order.Before(graph, call.creation, op.block, op.order) &&
              order.Before(graph, *owner, invoke.block, invoke.order), Error::kFlow);
          store->initializer_call = call.call;
          // Preserve the store in the effect chain and outside the projected
          // owners. A static initializer may read this exact module slot.
          effects[owner->value] = call.creation;
          continue;
        }
        require(std::holds_alternative<ValueNamedRead>(op.operation) &&
            std::get<ValueNamedRead>(op.operation).lookup == PropertyLookup::kObject && op.use_count == 1 &&
            occurrence.role == OperandRole::kBase && op.result && unobserved(*op.result), Error::kFlow);
        // Named-read spelling remains an explicit source-level obligation.
        project(*owner); result.prototypes.push_back(*owner);
      }
      require(HasOrderedEffect(creation), Error::kFlow);
    }
    for (const auto& instance : instances) {
      step();
      if (claimed[instance.creation.value] == ConstructionEnd::kNone)
        claimed[instance.creation.value] = ConstructionEnd::kInstance;
    }
    for (const auto& request : private_installations) {
      step();
      require(request.Matches(graph));
      const auto klass = request.Creation();
      const auto store = request.Store();
      const auto installation = request.Installation();
      const auto& event = graph.ops[installation.value];
      // The existing initializer projection must own the stored body. A PC or
      // matching slot number on its own cannot tie the install to this class.
      require(claimed[klass.value] != ConstructionEnd::kNone &&
          result.owners[store.value] == klass && effects[store.value] == klass &&
          !result.owners[installation.value] && !effects[installation.value] && HasOrderedEffect(event) &&
          order.Before(graph, store, event.block, event.order), Error::kFlow);
      result.owners[installation.value] = klass;
      effects[installation.value] = klass;
    }
    // The definitions pass already certified classes with no initializer.
    // Extend that proof only for classes whose initializer is being moved.
    // Their installations, stores and calls still form one effect chain.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      step(); if (!effects[i] || claimed[effects[i]->value] == ConstructionEnd::kNone) continue;
      const auto* predecessor = std::get_if<OpId>(&order->before[i]);
      require(predecessor && (*predecessor == *effects[i] || effects[predecessor->value] == effects[i]), Error::kFlow);
      require(order.Before(graph, *predecessor, graph.ops[i].block, graph.ops[i].order) &&
          order->after[predecessor->value] == OpId{static_cast<std::uint32_t>(i)} &&
          !successors[predecessor->value], Error::kFlow);
      successors[predecessor->value] = 1;
    }
    for (const auto& request : private_installations) {
      step();
      if (claimed[request.Creation().value] != ConstructionEnd::kPrivateStatic)
        require(!successors[request.Installation().value], Error::kFlow);
    }
    if (!private_installations.empty()) {
      for (const auto& call : requested) {
        step();
        if (claimed[call.creation.value] == ConstructionEnd::kPrivateStatic)
          require(!successors[call.call.value], Error::kFlow);
      }
    }
    return finish(&order);
  } catch (TreeStructureError error) {
    if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
    if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
    return Error::kFlow;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}
