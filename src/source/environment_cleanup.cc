// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "environment_cleanup.h"

#include "instance_initialization.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <ranges>
#include <stdexcept>
#include <tuple>
#include <type_traits>

#include "abcd/source/capture_preservation.h"
#include "abcd/analysis/exception_value_flow.h"
#include "abcd/analysis/detail/register_identities.h"
#include "abcd/analysis/detail/register_transport.h"
#include "flow_cycles.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = CleanupError;
void Require(bool condition, Error error) { if (!condition) throw error; }
template<class T, class... U> T Take(std::variant<U...>&& result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  return std::visit([](const auto& error) -> T {
    if constexpr (!std::is_same_v<T,std::decay_t<decltype(error)>>) throw CleanupFailure{error};
    else throw CleanupFailure{Error::kHandler};
  },result);
}


abc::CodeOffset FrameAllocationSite(const ExceptionFlow& flow, const EnvironmentFrames& frames,
    EnvironmentFrameId frame) {
  const auto& push = std::get<EnvironmentFramePush>(frames.Definition(frame));
  return flow.instructions[flow.nodes[push.phase.value].instruction.value].pc;
}

bool UsesPrivateWindow(std::span<const PrivateSlotUse> accesses, std::optional<abc::CodeOffset> allocation,
    const PrivateNameWindow& window) {
  const auto end = std::size_t{window.first.value} + window.fields + window.methods + window.instance_brand.has_value();
  const auto use = std::ranges::lower_bound(accesses, PrivateSlotUse{allocation, window.first.value});
  return use != accesses.end() && use->first == allocation && use->second < end;
}

struct PrivateClassUses {
  struct KeyStore { ExceptionNodeId store; EnvironmentSlotCheck load; };
  std::vector<KeyStore> keys;
  std::vector<ExceptionNodeId> language_stores;
  std::vector<PrivateNameClassObservation> observations;
  std::vector<ExceptionNodeId> class_module_stores;
  std::vector<ExceptionNodeId> base_constructors;
  std::vector<PrivateClassDirectUse> unresolved;
  std::vector<PrivateMemberCreation> members;
  struct MemberStore {
    using Identity = std::tuple<ExceptionNodeId,std::uint16_t,ExceptionNodeId>;
    ExceptionNodeId klass;
    ExceptionNodeId commit;
    LexicalSlot slot;
    ExceptionNodeId creation;
    CapturedDepth class_depth;
    Identity Key() const { return {klass,slot.value,commit}; }
  };
  struct PrototypeUse {
    abc::CodeOffset read;
    abc::CodeOffset class_site;
    std::optional<abc::CodeOffset> observer;
    std::optional<MemberStore> retained;
  };
  std::vector<MemberStore> stored_members;
  std::vector<PrototypeUse> unresolved_prototype_uses;
};
PrivateClassUses FindClassUses(
    const ExceptionFlow& flow, const EnvironmentFrames& frames,
    std::span<const std::optional<ExceptionNodeId>> before, bool stable_captures) {
  Require(flow.frame.has_value(),Error::kOwnership);
  auto built = ExceptionSsa::Build(flow,flow.frame->registers);
  auto* ssa = std::get_if<ExceptionSsa>(&built);
  if (!ssa) {
    throw std::visit([](const auto& item) {
      using T = std::decay_t<decltype(item)>;
      if constexpr (requires { T::kResourceLimit; T::kWorkLimit; }) {
        if (item == T::kResourceLimit) return Error::kResourceLimit;
        if (item == T::kWorkLimit) return Error::kWorkLimit;
      } else if constexpr (std::is_same_v<T,RegisterUseFailure>) {
        if (item.kind == RegisterUseError::kResourceLimit) return Error::kResourceLimit;
        if (item.kind == RegisterUseError::kWorkLimit) return Error::kWorkLimit;
      }
      return Error::kOwnership;
    },built);
  }
  const auto reads = ssa->AllReads();
  const auto values = ssa->Values();
  const auto commit_of = [&](ExceptionNodeId event) -> std::optional<ExceptionNodeId> {
    for (const auto& arc : std::span(flow.nodes[event.value].successors)
        .first(flow.nodes[event.value].successor_count)) {
      if (arc.kind!=ExceptionArcKind::kNormal) continue;
      const auto& next = flow.nodes[arc.target.value];
      Require(next.phase==ExceptionPhase::kCommit &&
          next.instruction==flow.nodes[event.value].instruction,Error::kOwnership);
      return arc.target;
    }
    return {};
  };
  const auto write_of = [&](ExceptionNodeId event) -> std::optional<SsaValueId> {
    const auto commit = commit_of(event);
    if (!commit) return {};
    return ssa->Write(*commit);
  };
  std::vector<std::optional<SsaValueId>> copies;
  copies.resize(values.size());
  const auto roots = analysis::detail::IndexRegisterIdentities(*ssa, [&](const auto& add) {
    for (const auto& read : reads) {
      const auto& node = flow.nodes[read.instruction.value];
      const auto& op = flow.instructions[node.instruction.value].operation;
      if (read.ordinal || node.phase != ExceptionPhase::kBefore || !analysis::detail::RegisterTransport(op)) continue;
      const auto write = write_of(ExceptionNodeId{read.instruction.value});
      Require(write.has_value(),Error::kOwnership);
      copies[write->value] = read.value;
      add(read.value,*write);
    }
  });
  const auto defining_commit = [&](SsaValueId value) -> std::optional<ExceptionNodeId> {
    const auto* def = std::get_if<InstructionValue>(&values[value.value].origin);
    if (!def || flow.nodes[def->instruction.value].phase != ExceptionPhase::kCommit) return {};
    return ExceptionNodeId{def->instruction.value};
  };
  const auto instruction = [&](ExceptionNodeId phase) -> const SemanticInstruction& {
    return flow.instructions[flow.nodes[phase.value].instruction.value];
  };
  const auto value_origin = [&](SsaValueId value) -> const SemanticInstruction* {
    const auto root = roots.roots[value.value];
    const auto producer = root ? defining_commit(*root) : std::nullopt;
    return producer ? &instruction(*producer) : nullptr;
  };
  const auto string_key = [&](SsaValueId value) -> std::optional<abc::PoolIndex> {
    const auto* origin = value_origin(value);
    const auto* text = origin ? std::get_if<StringLoad>(&origin->operation) : nullptr;
    return text && text->kind == PoolTextKind::kString ? std::optional{text->value} : std::nullopt;
  };
  const auto class_commit = [&](SsaValueId value) -> std::optional<ExceptionNodeId> {
    const auto commit = defining_commit(value);
    return commit && std::holds_alternative<ClassCreation>(instruction(*commit).operation) ? commit : std::nullopt;
  };
  struct PrototypeRead {
    ExceptionNodeId read;
    abc::PoolIndex key;
  };
  struct ClassHome {
    ExceptionNodeId klass;
    std::optional<ExceptionNodeId> allocation;
    std::optional<PrototypeRead> prototype;
  };
  std::vector<std::optional<ClassHome>> receivers;
  PrivateClassUses result;
  std::vector<SsaValueId> mixed;
  std::vector<std::uint8_t> marked;
  const auto demand_mixed = [&](SsaValueId value) {
    if (marked.empty()) {
      marked.resize(values.size());
      mixed.reserve(values.size());
    }
    if (marked[value.value]) return;
    marked[value.value] = 1;
    mixed.push_back(value);
  };
  const auto producer_before = [&](SsaValueId value) -> std::optional<ExceptionNodeId> {
    const auto root = roots.roots[value.value];
    const auto producer = root ? defining_commit(*root) : std::nullopt;
    return producer ? before[flow.nodes[producer->value].instruction.value] : std::nullopt;
  };
  for (const auto& read : reads) {
    const ExceptionNodeId observer{read.instruction.value};
    const auto& op = instruction(observer).operation;
    if (analysis::detail::RegisterTransport(op)) continue;
    if (stable_captures && !read.ordinal && std::holds_alternative<LexicalStore>(op)) {
      const auto conversion = producer_before(read.value);
      const auto* scalar = conversion ? std::get_if<ScalarAssignment>(&instruction(*conversion).operation) : nullptr;
      const auto* unary = scalar ? std::get_if<UnaryExpression>(&scalar->expression) : nullptr;
      if (unary && unary->op == UnaryOperator::kToPropertyKey && ssa->Reads(*conversion).size() == 1) {
        const auto input = producer_before(ssa->Reads(*conversion).front().value);
        const auto* load = input ? std::get_if<LexicalLoad>(&instruction(*input).operation) : nullptr;
        const auto store = commit_of(observer);
        if (store && load)
          result.keys.push_back({*store, {*input, {load->address.depth.value}, load->address.slot}});
      }
    }
    const auto root = roots.roots[read.value.value];
    if (const auto* klass = std::get_if<ClassCreation>(&op);
        klass && klass->kind == abc::ClassKind::kOrdinary && !read.ordinal && root) {
      // The VM distinguishes absent heritage (Hole) from an explicit null.
      const auto producer = defining_commit(*root);
      if (producer && std::holds_alternative<LoadHole>(instruction(*producer).operation)) {
        const auto commit = commit_of(observer);
        Require(commit.has_value(),Error::kOwnership);
        result.base_constructors.push_back(*commit);
      }
    }
    if (!root) {
      demand_mixed(read.value);
      continue;
    }
    const auto commit = class_commit(*root);
    if (!commit) continue;
    const auto ordinary = std::get<ClassCreation>(instruction(*commit).operation).kind == abc::ClassKind::kOrdinary;
    if (ordinary) {
      if (receivers.empty()) receivers.resize(values.size());
      if (!receivers[root->value])
        receivers[root->value] = ClassHome{*commit,frames.AllocationBefore(*commit),{}};
    }
    const auto lookup = [&]() -> std::optional<abc::PoolIndex> {
      if (read.ordinal || !ordinary) return {};
      if (const auto* named = std::get_if<NamedRead>(&op); named && named->lookup == PropertyLookup::kObject)
        return named->name;
      const auto* scalar = std::get_if<ScalarAssignment>(&op);
      const auto* property = scalar ? std::get_if<PropertyRead>(&scalar->expression) : nullptr;
      if (!property || property->lookup != PropertyLookup::kObject) return {};
      const auto operands = ssa->Reads(observer);
      if (operands.size()!=2) return {};
      return string_key(operands[1].value);
    };
    result.observations.push_back(PrivateNameClassObservation{*commit,observer});
    if (std::holds_alternative<ModuleStore>(op))
      result.class_module_stores.push_back(observer);
    const auto key = lookup();
    // File resolution still has to prove the candidate key is "prototype".
    result.unresolved.push_back(PrivateClassDirectUse{instruction(*commit).pc,instruction(observer).pc,key});
    if (key) {
      const auto write = write_of(observer);
      Require(write.has_value(),Error::kOwnership);
      receivers[write->value] = ClassHome{*commit,receivers[root->value]->allocation,PrototypeRead{observer,*key}};
    }
  }
  // A property-key conversion requires a language input. Reuse the original
  // exception SSA to identify eligible stores without assuming that a lexical
  // read, a guard, or the conversion itself excludes private VM markers.
  if (!result.keys.empty()) {
    const auto domains = ExceptionValueFlow::Build(flow,*ssa,{});
    if (const auto* failure = std::get_if<ValueFlowFailure>(&domains)) {
      if (failure->kind == ValueFlowError::kResourceLimit) throw Error::kResourceLimit;
      if (failure->kind == ValueFlowError::kWorkLimit) throw Error::kWorkLimit;
      result.keys.clear();
    } else {
      const auto facts = std::get<ExceptionValueFlow>(domains).Facts();
      for (const auto& read : reads) {
        const ExceptionNodeId phase{read.instruction.value};
        if (!read.ordinal && std::holds_alternative<LexicalStore>(instruction(phase).operation) &&
            facts[read.value.value].IsLanguage()) {
          if (const auto commit = commit_of(phase)) result.language_stores.push_back(*commit);
        }
      }
    }
  }
  const auto add_home_use = [&](const ClassHome& receiver, std::optional<ExceptionNodeId> observer,
                                     std::optional<PrivateClassUses::MemberStore> retained = {}) {
    const auto pc = observer ? std::optional{instruction(*observer).pc} : std::nullopt;
    if (receiver.prototype) {
      result.unresolved_prototype_uses.push_back(PrivateClassUses::PrototypeUse{
          instruction(receiver.prototype->read).pc,instruction(receiver.klass).pc,pc,retained});
    }
    if (retained) result.stored_members.push_back(*retained);
    if (observer) result.observations.push_back(PrivateNameClassObservation{receiver.klass,*observer});
  };
  enum class HomeKind : std::uint8_t { kUnseen, kUnknown, kReceiver, kMethod, kNestedMethod };
  struct ClassCapture {
    ExceptionNodeId creation;
    CapturedDepth depth;
  };
  struct HomeValue {
    SsaValueId seed{};
    HomeKind kind = HomeKind::kUnseen;
    std::optional<ClassCapture> capture;
  };
  struct HomeLink {
    SsaValueId value;
    std::optional<ExceptionNodeId> method_creation;
  };
  std::vector<HomeValue> homes;
  std::vector<HomeLink> pending;
  const auto defines_method = [](const SemanticOperation& op) {
    const auto* method = std::get_if<FunctionCreation>(&op);
    return method && method->kind==CreationKind::kMethod && method->home_object==HomeObjectInput::kAccumulator;
  };
  // Follow the original SSA home operand once per value. Either the class
  // constructor or its prototype can anchor a chain of methods. Deriving
  // class ownership does not turn a function home into either object.
  const auto home_of = [&](SsaValueId value) {
    if (receivers.empty()) return HomeValue{{},HomeKind::kUnknown};
    pending.clear();
    HomeValue home;
    for (;;) {
      if (receivers[value.value]) {
        home = {value,HomeKind::kReceiver};
        break;
      }
      auto& cached = homes[value.value];
      if (cached.kind != HomeKind::kUnseen) {
        home = cached;
        break;
      }
      cached.kind = HomeKind::kUnknown;
      home = cached;
      const auto commit = defining_commit(value);
      if (!commit) break;
      const auto& op = instruction(*commit).operation;
      const bool method = defines_method(op);
      if (!method && !std::holds_alternative<DefineAccessor>(op)) break;
      const auto event = before[flow.nodes[commit->value].instruction.value];
      Require(event.has_value(),Error::kOwnership);
      const auto args = ssa->Reads(*event);
      Require(!args.empty() && args.front().ordinal==0,Error::kOwnership);
      const auto base = roots.roots[args.front().value.value];
      if (!base) break;
      pending.push_back(HomeLink{value,method ? event : std::nullopt});
      value = *base;
    }
    for (const auto& link : pending | std::views::reverse) {
      if (link.method_creation && home.kind != HomeKind::kUnknown) {
        home.kind = home.kind==HomeKind::kReceiver ? HomeKind::kMethod : HomeKind::kNestedMethod;
        const auto allocation = receivers[home.seed.value]->allocation;
        const auto depth = allocation ? frames.DistanceToAllocation(*link.method_creation,*allocation) : std::nullopt;
        home.capture = depth ? std::optional{ClassCapture{*link.method_creation,*depth}} : std::nullopt;
      }
      homes[link.value.value] = home;
    }
    return home;
  };
  if (!receivers.empty()) {
    homes.resize(values.size());
    struct MemberOperands { std::uint8_t first, count, arity; bool allow_absent; };
    const auto descriptor = [](const SemanticOperation& op) -> std::optional<MemberOperands> {
      if (std::holds_alternative<DefineAccessor>(op)) return MemberOperands{2,2,5,true};
      if (const auto* named = std::get_if<OwnWrite>(&op); named && named->kind==OwnWriteKind::kStore)
        return MemberOperands{1,1,2,false};
      if (const auto* indexed = std::get_if<IndexedWrite>(&op); indexed && indexed->kind==IndexedDefinition::kOwnStore)
        return MemberOperands{1,1,2,false};
      if (const auto* computed = std::get_if<ComputedOwnWrite>(&op); computed && computed->kind==OwnWriteKind::kStore)
        return MemberOperands{2,1,3,false};
      return {};
    };
    const auto same_receiver = [](const ClassHome& a, const ClassHome& b) {
      if (a.klass != b.klass || a.prototype.has_value() != b.prototype.has_value()) return false;
      return !a.prototype || a.prototype->key == b.prototype->key;
    };
    const auto absent_accessor = [&](SsaValueId root) {
      const auto commit = defining_commit(root);
      if (!commit) return false;
      const auto* scalar = std::get_if<ScalarAssignment>(&instruction(*commit).operation);
      const auto* input = scalar ? std::get_if<ScalarValue>(&scalar->expression) : nullptr;
      const auto* literal = input ? std::get_if<SpecialValue>(input) : nullptr;
      return literal && *literal==SpecialValue::kUndefined;
    };
    // Lexical storage may retain a member for the constructor without letting
    // this invocation read it back. Capturing closures are separate observers.
    // Index only frame observations already resolved by EnvironmentFrames.
    using CellRead = std::pair<std::uint16_t,std::optional<ExceptionNodeId>>;
    std::optional<std::vector<CellRead>> cell_reads;
    bool exposes_frame = false;
    const auto by_cell = [&](const CellRead& a, const CellRead& b) {
      return a < b;
    };
    const auto local_allocation = [&](EnvironmentFrameAncestor ancestor) -> std::optional<ExceptionNodeId> {
      if (ancestor.depth.value) return {};
      const auto* push = std::get_if<EnvironmentFramePush>(&frames.Definition(ancestor.frame));
      return push ? std::optional{push->phase} : std::nullopt;
    };
    const auto member_storage = [&](const ClassHome& receiver, ExceptionNodeId phase) -> std::optional<LexicalSlot> {
      const auto observations = frames.Observations();
      const auto written = std::ranges::lower_bound(observations,phase,{},&EnvironmentFrameObservation::phase);
      if (written==observations.end() || written->phase!=phase) return {};
      const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&written->operation);
      if (!cell || cell->kind!=EnvironmentFrameAccessKind::kWrite) return {};
      const auto retained = local_allocation(written->ancestor);
      if (!retained || receiver.allocation!=retained) return {};
      if (!cell_reads) {
        cell_reads.emplace();
        for (const auto& observation : observations) {
          const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observation.operation);
          if (access && access->kind!=EnvironmentFrameAccessKind::kWrite)
            cell_reads->push_back(CellRead{access->address.slot.value,local_allocation(observation.ancestor)});
          if (const auto* kind = std::get_if<EnvironmentFrameObserver>(&observation.operation))
            exposes_frame |= *kind==EnvironmentFrameObserver::kCurrentEnvironment ||
                             *kind==EnvironmentFrameObserver::kDebugger;
        }
        std::sort(cell_reads->begin(),cell_reads->end(),by_cell);
      }
      const auto slot = cell->address.slot.value;
      if (exposes_frame ||
          std::binary_search(cell_reads->begin(),cell_reads->end(),CellRead{slot,{}},by_cell) ||
          std::binary_search(cell_reads->begin(),cell_reads->end(),CellRead{slot,retained},by_cell)) return {};
      return cell->address.slot;
    };
    for (const auto& read : reads) {
      const auto root = roots.roots[read.value.value];
      if (!root) continue;
      const ExceptionNodeId observer{read.instruction.value};
      const auto& op = instruction(observer).operation;
      if (analysis::detail::RegisterTransport(op)) continue;
      const auto home = home_of(*root);
      if (home.kind==HomeKind::kUnknown) continue;
      const auto& receiver = *receivers[home.seed.value];
      if (!read.ordinal && defines_method(op)) {
        const auto result = write_of(observer);
        if (result && home_of(*result).capture) continue;
        add_home_use(receiver,observer);
        continue;
      }
      const auto installation = [&] {
        const auto members = descriptor(op);
        if (!members) return false;
        const auto args = ssa->Reads(observer);
        if (args.size()!=members->arity) return false;
        const auto slots = args.subspan(members->first,members->count);
        const auto compatible_members = [&] {
          return std::ranges::all_of(slots,[&](const auto& member) {
            const auto id = roots.roots[member.value.value];
            if (!id) return false;
            const auto origin = home_of(*id);
            return (origin.kind==HomeKind::kMethod && origin.capture &&
                    same_receiver(receiver,*receivers[origin.seed.value])) ||
                   (members->allow_absent && absent_accessor(*id));
          });
        };
        if (home.kind==HomeKind::kReceiver) return !read.ordinal && compatible_members();
        if (home.kind!=HomeKind::kMethod || !home.capture || read.ordinal<members->first ||
            read.ordinal>=members->first+members->count) return false;
        const auto base = roots.roots[args.front().value.value];
        if (!base) return false;
        const auto origin = home_of(*base);
        if (origin.kind!=HomeKind::kReceiver || !same_receiver(receiver,*receivers[origin.seed.value]))
          return false;
        const auto* named = std::get_if<OwnWrite>(&op);
        const auto accessor = std::holds_alternative<DefineAccessor>(op);
        const auto kind = !accessor ? abc::ClassMethodKind::kOrdinary :
            read.ordinal == members->first ? abc::ClassMethodKind::kGetter : abc::ClassMethodKind::kSetter;
        // The computed input belongs to this actual installation even when
        // its evaluation cannot be kept in the partial entry. Names are only
        // taken from the installation, never from its target method template.
        std::variant<std::monostate, abc::PoolIndex, ComputedPrivateMemberKey> key;
        if (named) key = named->name;
        else if ((accessor && compatible_members()) || std::holds_alternative<ComputedOwnWrite>(op)) {
          const auto* origin = value_origin(args[1].value);
          const auto* text = origin ? std::get_if<StringLoad>(&origin->operation) : nullptr;
          if (text && text->kind == PoolTextKind::kString) {
            key = text->value;
          } else {
            const auto* scalar = origin ? std::get_if<ScalarAssignment>(&origin->operation) : nullptr;
            const auto* unary = scalar ? std::get_if<UnaryExpression>(&scalar->expression) : nullptr;
            key = ComputedPrivateMemberKey{
                unary && unary->op == UnaryOperator::kToPropertyKey ? std::optional{origin->pc} : std::nullopt};
          }
        }
        result.members.push_back(PrivateMemberCreation{instruction(receiver.klass).pc,
            instruction(home.capture->creation).pc,home.capture->depth,
            receiver.prototype ? std::optional{receiver.prototype->key} : std::nullopt,
            instruction(observer).pc,key,kind});
        return true;
      };
      if (installation()) continue;
      const auto storage = home.capture && std::holds_alternative<LexicalStore>(op)
          ? member_storage(receiver,observer) : std::nullopt;
      if (storage) {
        const auto commit = commit_of(observer);
        Require(commit.has_value(),Error::kOwnership);
        add_home_use(receiver,observer,PrivateClassUses::MemberStore{
            receiver.klass,*commit,*storage,home.capture->creation,home.capture->depth});
      } else {
        add_home_use(receiver,observer);
      }
    }
  }
  // A mixed Phi can transmit a class or a value that retains its prototype.
  // Walk each demanded operand once
  // over the existing Phi and copy relations, without crossing other effects.
  for (std::size_t n=0; n<mixed.size(); ++n) {
    const auto id = mixed[n];
    if (const auto root = roots.roots[id.value]) {
      const auto home = home_of(*root);
      if (home.kind!=HomeKind::kUnknown && !class_commit(*root) &&
          (!marked[root->value] || id==*root)) {
        const auto& receiver = *receivers[home.seed.value];
        if (receiver.prototype) add_home_use(receiver,{});
        else result.unresolved.push_back(PrivateClassDirectUse{instruction(receiver.klass).pc,{},{}});
        marked[root->value] = 1;
      }
      if (const auto commit = class_commit(*root)) {
        if (!marked[root->value] || id==*root)
          result.unresolved.push_back(PrivateClassDirectUse{instruction(*commit).pc,{},{}});
        marked[root->value] = 1;
      }
    } else if (copies[id.value]) {
      demand_mixed(*copies[id.value]);
    } else if (std::holds_alternative<PhiValue>(values[id.value].origin)) {
      for (const auto& input : ssa->Inputs(id)) demand_mixed(input.value);
    }
  }
  if (!result.observations.empty()) {
    auto analyzed = AnalyzeFlowCycles(flow);
    const auto* cycles = std::get_if<FlowCycles>(&analyzed);
    if (!cycles) {
      const auto error = std::get<TreeStructureError>(analyzed);
      throw error==TreeStructureError::kWorkLimit ? Error::kWorkLimit :
          error==TreeStructureError::kResourceLimit ? Error::kResourceLimit : Error::kOwnership;
    }
    std::erase_if(result.observations,[&](const auto& site) {return cycles->cyclic[site.class_commit.value];});
  }
  const auto by_observer = [&](const auto& a, const auto& b) {
    return std::pair(a.observer,a.class_commit) < std::pair(b.observer,b.class_commit);
  };
  std::sort(result.observations.begin(),result.observations.end(),by_observer);
  result.observations.erase(std::unique(result.observations.begin(),result.observations.end(),
      [&](const auto& a, const auto& b) {
        return a.observer==b.observer && a.class_commit==b.class_commit;
      }),result.observations.end());
  std::sort(result.class_module_stores.begin(),result.class_module_stores.end(),
      [&](auto a, auto b) { return a < b; });
  return result;
}

std::vector<PrivateNamePreparation> PreparePrivateNames(const ExceptionFlow& flow,
    const EnvironmentFrames& frames, std::span<const std::optional<ExceptionNodeId>> before,
    std::size_t creation_count,
    std::vector<PrivateClassDirectUse>& direct_uses, PrivateNameDirectEffects& direct_effects,
    std::vector<PrivateMemberCreation>& members, std::span<const ResolvedCaptureRead> captures,
    std::vector<CaptureInitialization>& capture_initializations, bool stable_captures) {
  struct Site { ExceptionNodeId before; abc::CodeOffset allocation; const PushEnvironment* frame; };
  std::vector<Site> sites;
  std::vector<EnvironmentFrameId> tracked_frames;
  sites.reserve(creation_count);
  tracked_frames.reserve(creation_count);
  std::size_t slot_count = 0;
  for (const auto& observation : frames.Observations()) {
    const auto* observer = std::get_if<EnvironmentFrameObserver>(&observation.operation);
    if (!observer || *observer != EnvironmentFrameObserver::kCreatePrivateNames) continue;
    const auto allocation = frames.AllocationBefore(observation.phase);
    if (!allocation) continue;
    const auto& push = flow.nodes[allocation->value];
    const auto* frame = std::get_if<PushEnvironment>(&flow.instructions[push.instruction.value].operation);
    Require(push.phase == ExceptionPhase::kCommit && frame,Error::kOwnership);
    if (!frame->slots) continue;
    Require(frame->slots <= std::numeric_limits<std::size_t>::max() - slot_count,Error::kResourceLimit);
    slot_count += frame->slots;
    Require(sites.size() < creation_count,Error::kOwnership);
    sites.push_back({observation.phase,flow.instructions[push.instruction.value].pc,frame});
    const auto owner = frames.After(*allocation);
    Require(owner.has_value(),Error::kOwnership);
    tracked_frames.push_back(*owner);
  }
  if (sites.empty()) return {};
  std::vector<EnvironmentSlotCheck> checks;
  checks.reserve(slot_count);
  for (const auto& site : sites)
    for (std::uint16_t slot = 0; slot < site.frame->slots; ++slot)
      checks.push_back({site.before,CapturedDepth{0},LexicalSlot{slot}});
  const auto ordered = [&](const auto& a, const auto& b) { return a < b; };
  std::ranges::sort(tracked_frames,ordered);
  bool has_class = false;
  // Ordinary accesses ask the same slot solve whether a private installation
  // may already have occurred in the selected instance. Unknown selectors
  // supply no fresh-generation fact, even if their raw slot number is known.
  for (const auto& observation : frames.Observations()) {
    if (!has_class) {
      // The slot proof pairs class and installation in the same physical
      // frame. Unrelated class creators do not need a register-identity solve.
      const auto* kind = std::get_if<EnvironmentFrameObserver>(&observation.operation);
      if (kind && *kind == EnvironmentFrameObserver::kCreateClass && !observation.ancestor.depth.value)
        has_class = std::binary_search(tracked_frames.begin(), tracked_frames.end(), observation.ancestor.frame, ordered);
    }
    const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observation.operation);
    if (!access || access->kind == EnvironmentFrameAccessKind::kPrivateName) continue;
    const auto owner = observation.ancestor;
    const auto& identity = frames.Definition(owner.frame);
    if (std::holds_alternative<EnvironmentFrameEntry>(identity)) continue;
    if (owner.depth.value || !std::holds_alternative<EnvironmentFramePush>(identity)) {
      direct_effects.accesses.push_back(PrivateSlotUse{{},access->address.slot.value});
    } else if (std::binary_search(tracked_frames.begin(),tracked_frames.end(),owner.frame,ordered)) {
      checks.push_back(EnvironmentSlotCheck{observation.phase,{access->address.depth.value},access->address.slot});
    }
  }
  // Captures, direct reads, and private installation checks ask the same
  // sparse slot solver about the same original phases and frame instances.
  for (const auto& capture : captures) {
    if (!capture.storage.first) continue;
    checks.push_back(EnvironmentSlotCheck{capture.before,capture.depth,{capture.storage.second}});
  }
  auto class_uses = has_class ? FindClassUses(flow,frames,before,stable_captures) : PrivateClassUses{};
  for (const auto& key : class_uses.keys) checks.push_back(key.load);
  using MemberStore = PrivateClassUses::MemberStore;
  auto& stored_members = class_uses.stored_members;
  std::sort(class_uses.base_constructors.begin(),class_uses.base_constructors.end(),ordered);
  std::ranges::sort(stored_members,ordered,&MemberStore::Key);
  if (!stored_members.empty())
    for (auto& observation : class_uses.observations) {
      const auto matches = std::ranges::equal_range(stored_members,observation.class_commit,ordered,&MemberStore::klass);
      // The existing constructor route consumes one hidden initializer slot.
      // Multiple candidate cells need a separate ownership decision first.
      if (!matches.empty() && matches.front().slot==matches.back().slot)
        observation.retained_slot = matches.front().slot;
    }
  auto writes = Take<EnvironmentSlotWrites>(
      AnalyzeEnvironmentSlotWrites(flow,frames,{},{},checks,{},class_uses.observations));
  // The slot solver orders its checks by phase and physical slot. Equal
  // demands share one result even when the creation has multiple consumers.
  std::optional<std::tuple<ExceptionNodeId,EnvironmentFrameId,std::uint16_t>> previous_check;
  for (const auto& use : writes.uses) {
    if (use.use != EnvironmentSlotUse::kCheck) continue;
    const auto check = std::tuple(use.phase,use.frame,use.slot.value);
    if (check == previous_check) continue;
    previous_check = check;
    const auto& instruction = flow.instructions[flow.nodes[use.phase.value].instruction.value];
    if (PrivateInstallation(instruction.operation)) {
      // Installation writes only the current frame. The same observation
      // can also read outer slots captured by the materialized methods.
      const auto allocation = frames.AllocationBefore(use.phase);
      if (!allocation) continue;
      if (frames.After(*allocation) == use.frame) {
        if (!use.fresh_private_state && !use.slot.value)
          direct_effects.reinstalled_frames.push_back(FrameAllocationSite(flow,frames,use.frame));
        continue;
      }
    } else if (std::holds_alternative<LexicalLoad>(instruction.operation) ||
               std::holds_alternative<LexicalStore>(instruction.operation)) {
      if (!use.fresh_private_state)
        direct_effects.accesses.push_back(PrivateSlotUse{FrameAllocationSite(flow,frames,use.frame),use.slot.value});
      continue;
    }
    if (use.fresh_private_state && use.unique_write) {
      const auto allocation = FrameAllocationSite(flow,frames,use.frame);
      const auto same_slot = std::ranges::equal_range(captures,
          std::pair{PrivateSlotUse{allocation,use.slot.value},instruction.pc},ordered,
          [](const ResolvedCaptureRead& capture) { return std::pair{capture.storage,capture.creation}; });
      const auto store = flow.instructions[flow.nodes[use.unique_write->value].instruction.value].pc;
      for (const auto& capture : same_slot) {
        capture_initializations.push_back(CaptureInitialization{
            capture.creation,{capture.depth,use.slot},allocation,store});
      }
    }
  }
  const auto order_unique = [&](auto& facts) {
    std::ranges::sort(facts,ordered);
    const auto duplicates = std::ranges::unique(facts,[&](const auto& a,const auto& b) { return a == b; });
    facts.erase(duplicates.begin(),duplicates.end());
  };
  // Never reuse a stored value across a closure write or an unresolved
  // selector. Both the input read and the key store must be fresh and unique.
  std::vector<ExceptionNodeId> key_stores;
  if (direct_effects.accesses.empty() && !class_uses.keys.empty()) {
    std::ranges::sort(class_uses.language_stores,ordered);
    std::vector<ExceptionNodeId> language_loads;
    for (const auto& use : writes.uses) {
      if (use.use == EnvironmentSlotUse::kCheck && use.fresh_private_state && use.unique_write &&
          std::holds_alternative<LexicalLoad>(flow.instructions[flow.nodes[use.phase.value].instruction.value].operation) &&
          std::ranges::binary_search(class_uses.language_stores,*use.unique_write,ordered))
        language_loads.push_back(use.phase);
    }
    for (const auto& key : class_uses.keys)
      if (std::ranges::binary_search(language_loads,key.load.before,ordered)) key_stores.push_back(key.store);
    std::ranges::sort(key_stores,ordered);
  }
  order_unique(direct_effects.accesses);
  order_unique(direct_effects.reinstalled_frames);
  const auto capture_key = [](const CaptureInitialization& capture) {
    return std::tuple(capture.creation,capture.address.depth.value,capture.address.slot.value,
                      capture.allocation,capture.store);
  };
  std::ranges::sort(capture_initializations,ordered,capture_key);
  const auto duplicate_captures = std::ranges::unique(capture_initializations,
      [&](const auto& a,const auto& b) { return a == b; },capture_key);
  capture_initializations.erase(duplicate_captures.begin(),duplicate_captures.end());
  struct ClassObservation {
    ExceptionNodeId installation;
    abc::CodeOffset pc;
    std::optional<LexicalSlot> retained_slot;
    std::optional<ExceptionNodeId> retained_write;
    bool publishes_class;
  };
  std::vector<ClassObservation> observations;
  std::vector<std::pair<abc::CodeOffset,abc::CodeOffset>> covered;
  covered.reserve(writes.observed_installations.size());
  for (const auto& event : writes.observed_installations) {
    const auto phase = before[flow.nodes[event.commit.value].instruction.value];
    if (!phase) continue;
    const auto origin = std::lower_bound(writes.private_classes.begin(),writes.private_classes.end(),*phase,
        [&](const auto& site, ExceptionNodeId id) { return site.installation < id; });
    if (origin == writes.private_classes.end() || origin->installation != *phase ||
        origin->frame != event.frame || origin->class_commit != event.observation.class_commit) continue;
    const auto& observer = flow.instructions[flow.nodes[event.observation.observer.value].instruction.value];
    const auto& klass = flow.instructions[flow.nodes[event.observation.class_commit.value].instruction.value];
    covered.emplace_back(klass.pc,observer.pc);
    const bool publishes_class = std::holds_alternative<ModuleStore>(observer.operation) &&
        std::binary_search(class_uses.class_module_stores.begin(),class_uses.class_module_stores.end(),
            event.observation.observer,ordered);
    // A prototype or member can supply the class indirectly. Reuse the slot
    // write at every covered observer, regardless of how it reaches the class.
    if (publishes_class || event.observation.retained_slot)
      observations.push_back(ClassObservation{*phase,observer.pc,event.observation.retained_slot,
          event.retained_write,publishes_class});
  }
  std::sort(covered.begin(),covered.end(),[&](const auto& a, const auto& b) { return a < b; });
  const auto is_covered = [&](abc::CodeOffset klass, abc::CodeOffset observer) {
    return std::binary_search(covered.begin(),covered.end(),std::pair(klass,observer),
        [&](const auto& a, const auto& b) { return a < b; });
  };
  std::sort(observations.begin(),observations.end(),[&](const auto& a, const auto& b) {
    return std::pair(a.installation,a.pc) < std::pair(b.installation,b.pc);
  });
  std::vector<PrivateNamePreparation> result;
  result.reserve(sites.size());
  // The frame observations and the slot solver's results are in phase order.
  // Join them once for all installations, including multiple classes in a method.
  auto site = sites.begin();
  auto use = writes.uses.begin();
  auto observation = observations.begin();
  std::vector<ExceptionNodeId> installations;
  std::vector<MemberStore::Identity> reaching_stores;
  if (!stored_members.empty()) installations.reserve(writes.private_classes.size());
  for (const auto& candidate : writes.private_classes) {
    while (site != sites.end() && site->before < candidate.installation) {
      ++site;
    }
    Require(site != sites.end() && site->before == candidate.installation,Error::kOwnership);
    const auto& installation = flow.instructions[flow.nodes[site->before.value].instruction.value];
    const auto* creation = PrivateInstallation(installation.operation);
    Require(creation != nullptr,Error::kOwnership);
    const auto& class_site = flow.instructions[flow.nodes[candidate.class_commit.value].instruction.value];
    auto& prepared = result.emplace_back(PrivateNamePreparation{
        installation.pc,*creation,*site->frame,{},class_site.pc,site->allocation,{},{}});
    if (std::binary_search(class_uses.base_constructors.begin(),class_uses.base_constructors.end(),
            candidate.class_commit,ordered)) {
      prepared.base_class = std::get<ClassCreation>(class_site.operation);
    }
    std::optional<LexicalSlot> observed_slot;
    std::optional<ExceptionNodeId> observed_write;
    if (observation != observations.end() && observation->installation == candidate.installation) {
      observed_slot = observation->retained_slot;
      observed_write = observation->retained_write;
    }
    for (; observation != observations.end() && observation->installation == candidate.installation; ++observation) {
      if (observation->publishes_class) prepared.module_stores.push_back(observation->pc);
      Require(observation->retained_slot==observed_slot,Error::kOwnership);
      if (observation->retained_write!=observed_write) observed_write.reset();
    }
    prepared.direct_domains.reserve(site->frame->slots);
    // These domains describe direct effects only. Calling a closure that
    // can write the frame would invalidate the installation premise.
    prepared.direct_domains.resize(site->frame->slots,ValueKinds::Unknown());
    if (!stored_members.empty()) installations.push_back(candidate.class_commit);
    while (use != writes.uses.end() && use->phase <= candidate.installation) {
      if (use->phase == candidate.installation && use->frame == candidate.frame &&
          use->use == EnvironmentSlotUse::kCheck) {
        if (use->writer == EnvironmentSlotWriter::kAllocation)
          prepared.direct_domains[use->slot.value] = ValueKinds::Hole();
        else if (use->fresh_private_state && use->unique_write &&
                 std::ranges::binary_search(key_stores,*use->unique_write,ordered))
          prepared.direct_domains[use->slot.value] = ValueKinds::Language();
        if (!stored_members.empty() && use->unique_write) {
          const MemberStore::Identity key{candidate.class_commit,use->slot.value,*use->unique_write};
          const auto stored = std::ranges::lower_bound(stored_members,key,ordered,&MemberStore::Key);
          if (stored!=stored_members.end() && stored->Key()==key &&
              (observed_slot!=use->slot || observed_write==use->unique_write)) {
            reaching_stores.push_back(key);
            // A reachable class observer can be a construction, member
            // lookup, call or export. The same captured store must reach it.
            if (observed_slot==use->slot) {
              const auto& member = flow.instructions[flow.nodes[stored->creation.value].instruction.value];
              const auto& store = flow.instructions[flow.nodes[stored->commit.value].instruction.value];
              prepared.retained_member = RetainedPrivateClassMember{use->slot,member.pc,store.pc,
                  stored->class_depth,std::get<FunctionCreation>(member.operation).method};
            }
          }
        }
      }
      ++use;
    }
  }
  // A retained member reaches every matched installation of this class.
  // The same numeric slot or a different write in that frame grants no fact.
  std::sort(installations.begin(),installations.end(),ordered);
  std::sort(reaching_stores.begin(),reaching_stores.end(),ordered);
  const auto reaches_installations = [&](const PrivateClassUses::MemberStore& storage) {
    const auto matches = std::equal_range(reaching_stores.begin(),reaching_stores.end(),storage.Key(),ordered);
    if (matches.first == matches.second) return false;
    const auto owning = std::equal_range(installations.begin(),installations.end(),storage.klass,ordered);
    return matches.second-matches.first == owning.second-owning.first;
  };
  std::vector<abc::CodeOffset> unresolved_prototypes;
  for (const auto& use : class_uses.unresolved_prototype_uses) {
    const bool observed_after_installation = use.observer && is_covered(use.class_site,*use.observer);
    if (!observed_after_installation && (!use.retained || !reaches_installations(*use.retained)))
      unresolved_prototypes.push_back(use.read);
  }
  std::sort(unresolved_prototypes.begin(),unresolved_prototypes.end(),[&](auto a, auto b) {
    return a < b;
  });
  std::erase_if(class_uses.unresolved,[&](const auto& item) {
    return item.observer && is_covered(item.class_site,*item.observer);
  });
  for (auto& use : class_uses.unresolved) {
    if (!use.prototype_key || !use.observer) continue;
    use.prototype_receivers_closed = !std::binary_search(unresolved_prototypes.begin(),unresolved_prototypes.end(),
        *use.observer,[&](auto a, auto b) { return a < b; });
  }
  std::sort(class_uses.unresolved.begin(),class_uses.unresolved.end(),[&](const auto& a, const auto& b) {
    return std::tuple(a.class_site,a.prototype_key,a.observer) < std::tuple(b.class_site,b.prototype_key,b.observer);
  });
  // Retain only unresolved uses. Keep the larger intermediate vector local
  // so the cleanup proof does not retain storage for covered observations.
  direct_uses.reserve(class_uses.unresolved.size());
  direct_uses.assign(class_uses.unresolved.begin(),class_uses.unresolved.end());
  const auto member_key = [](const auto& member) {
    return std::tuple(member.class_site,member.prototype_key,member.creation,member.installation,
        member.kind,member.class_depth.value);
  };
  std::ranges::sort(class_uses.members,ordered,member_key);
  const auto repeated_members = std::ranges::unique(class_uses.members,
      [&](const auto& a,const auto& b) { return a == b; },member_key);
  class_uses.members.erase(repeated_members.begin(),repeated_members.end());
  members = std::move(class_uses.members);
  std::sort(result.begin(),result.end(),[&](const auto& a, const auto& b) {
    return a.installation.value < b.installation.value;
  });
  return result;
}
}  // namespace

std::variant<EnvironmentCleanup, CleanupFailure> EnvironmentCleanup::Build(
    const abc::MethodBody& body, abc::ProfileId profile, const abc::FrameLayout& frame, const CleanupCaptureContext* captures, HandlerUse handlers,
    analysis::LexicalAllocationFailures lexical_allocations) {
  try {
    Require(body.tries.empty() == body.handlers.empty(),Error::kNoRegions);
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(body.instructions.size() <= kMaxId && body.handlers.size() <= kMaxId,Error::kResourceLimit);
    // Cleanup proves the handler, not the protected operation's source
    // spelling. An unbound private name keeps its real throw edge here.
    EnvironmentCleanup result{profile,frame};
    auto flow = Take<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers,{},&frame,{},{},
        PrivateNameUse::kObserve,&result.dispatch_,{},{},lexical_allocations));
    std::vector<std::optional<ExceptionNodeId>> before;
    std::vector<std::optional<HandlerId>> owners;
    std::vector<std::optional<InstructionId>> allocations;
    std::vector<std::uint8_t> referenced;
    before.resize(flow.instructions.size()); owners.resize(flow.instructions.size());
    referenced.resize(body.handlers.size());
    std::size_t private_creations = 0;
    for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
      const auto& node = flow.nodes[i];
      if (node.phase != ExceptionPhase::kBefore) continue;
      Require(node.instruction.value < before.size() && !before[node.instruction.value],Error::kHandler);
      before[node.instruction.value] = ExceptionNodeId{static_cast<std::uint32_t>(i)};
      const auto& op = flow.instructions[node.instruction.value].operation;
      private_creations += PrivateInstallation(op) != nullptr;
    }
    Require(!body.tries.empty() || private_creations,Error::kNoRegions);
    std::optional<EnvironmentFrames> frames;
    std::optional<EnvironmentFlow> environments;
    if (private_creations) {
      // Private installations and cleanup pops both consume physical frame
      // identity. Keep the same frame SSA and original exception edges.
      frames.emplace(Take<EnvironmentFrames>(EnvironmentFrames::Build(flow)));
    } else {
      environments.emplace(Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(
          flow, ExceptionEnvironmentUse::kExact)));
      allocations.resize(environments->environments.Size());
      for (const auto& allocation : environments->allocations) {
        Require(allocation.environment.value < allocations.size() && allocation.instruction < flow.nodes.size(),Error::kOwnership);
        const auto& node = flow.nodes[allocation.instruction];
        Require(node.phase == ExceptionPhase::kCommit &&
            std::holds_alternative<PushEnvironment>(flow.instructions[node.instruction.value].operation),Error::kOwnership);
        allocations[allocation.environment.value] = node.instruction;
      }
    }
    const auto prepare_private = [&] {
      if (!frames) return;
      if (captures) {
        const CleanupCaptureContext context{captures->constants, captures->methods,
            private_creations ? captures->initializers : nullptr};
        result.PrepareCapturedAccesses(body, flow, *frames, context);
      }
      result.private_names_ = PreparePrivateNames(flow,*frames,before,private_creations,
          result.direct_class_uses_,result.direct_effects_,result.private_members_,result.captured_reads_,
          result.capture_initializations_, !captures || (result.captured_writes_ && result.captured_writes_->empty()));
    };
    // Phased callers keep the complete handler graph, including user catch bodies.
    if (handlers == HandlerUse::kRetain) {
      prepare_private();
      return result;
    }
    const auto allocation_for_pop = [&](ExceptionNodeId phase) -> InstructionId {
      if (frames) {
        const auto allocation = frames->AllocationBefore(phase);
        Require(allocation.has_value(),Error::kOwnership);
        const auto& node = flow.nodes[allocation->value];
        Require(node.phase == ExceptionPhase::kCommit &&
            std::holds_alternative<PushEnvironment>(flow.instructions[node.instruction.value].operation),Error::kOwnership);
        return node.instruction;
      }
      const auto& state = environments->before[phase.value];
      const auto* local = state ? std::get_if<EnvironmentId>(&*state) : nullptr;
      Require(local && local->value < allocations.size() && allocations[local->value],Error::kOwnership);
      return *allocations[local->value];
    };
    for (const auto& region : body.tries) {
      Require(region.handler_count == 1 && region.first_handler < referenced.size(),Error::kHandler);
      referenced[region.first_handler] = 1;
    }
    const auto boundary = [&](std::uint64_t pc) {
      return std::lower_bound(flow.instructions.begin(),flow.instructions.end(),pc,
          [&](const auto& instruction, auto value) { return instruction.pc.value < value; });
    };
    result.handlers_.reserve(body.handlers.size()); result.pops_.reserve(body.instructions.size());
    result.moves_.reserve(body.instructions.size());
    for (std::size_t h = 0; h < body.handlers.size(); ++h) {
      const auto& handler = body.handlers[h];
      Require(referenced[h] && !handler.type,Error::kHandler);
      const auto start = boundary(handler.offset.value);
      Require(start != flow.instructions.end() && start->pc == handler.offset,Error::kHandler);
      const auto first = static_cast<std::size_t>(start-flow.instructions.begin());
      std::size_t last;
      if (handler.length != 0) {
        const auto end = boundary(std::uint64_t(handler.offset.value) + handler.length);
        Require(start != end,Error::kHandler);
        last = static_cast<std::size_t>(end-flow.instructions.begin())-1;
      } else {
        // es2abc may record code_size 0; the pinned interpreter uses only the
        // start. The handler then extends linearly to its first THROW.
        last = first;
        while (last < flow.instructions.size() &&
               !std::holds_alternative<ThrowOperation>(flow.instructions[last].operation)) { ++last; }
        Require(last < flow.instructions.size(),Error::kHandler);
      }
      std::vector<std::uint64_t> stored;
      stored.reserve(last - first + 1);
      const auto first_pop = static_cast<std::uint32_t>(result.pops_.size());
      for (auto i = first; i <= last; ++i) {
        const auto& instruction = flow.instructions[i];
        Require(!owners[i] && before[i],Error::kHandler); owners[i] = HandlerId{static_cast<std::uint32_t>(h)};
        const auto& node = flow.nodes[before[i]->value];
        if (i == last) {
          const auto* rethrow = std::get_if<ThrowOperation>(&instruction.operation);
          Require(rethrow && rethrow->kind==ThrowKind::kValue && std::holds_alternative<Accumulator>(rethrow->value) && node.exception &&
              !node.exception->target && instruction.effects.exceptional == ExceptionalCompletion::kAlwaysThrow,
              Error::kRethrow);
          continue;
        }
        if (const auto* move = std::get_if<ScalarAssignment>(&instruction.operation)) {
          // `sta vR` saves the pending exception; `lda vR` restores it from a
          // register saved here. Neither throws nor has effects; THROW leaves
          // the method below, so the registers are dead afterwards.
          const auto* from = std::get_if<ScalarValue>(&move->expression);
          Require(from && move->completion == CompletionEffect::kNormal &&
              instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
              instruction.effects.normal == LanguageEffect::kNone &&
              instruction.effects.before_throw == LanguageEffect::kNone,Error::kHandler);
          if (const auto* reg = std::get_if<abc::RegisterId>(&move->destination)) {
            Require(std::holds_alternative<Accumulator>(*from),Error::kHandler);
            stored.push_back(reg->value);
          } else {
            const auto* source = std::get_if<abc::RegisterId>(&*from);
            Require(source && std::find(stored.begin(),stored.end(),source->value) != stored.end(),Error::kHandler);
          }
          result.moves_.push_back(InstructionId{static_cast<std::uint32_t>(i)});
          continue;
        }
        Require(std::holds_alternative<PopEnvironment>(instruction.operation) &&
            !instruction.effects.normal_registers.write &&
            instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
            instruction.effects.before_throw == LanguageEffect::kNone &&
            instruction.effects.normal == (LanguageEffect::kEnvironmentRead | LanguageEffect::kEnvironmentWrite),Error::kHandler);
        result.pops_.push_back({InstructionId{static_cast<std::uint32_t>(i)},allocation_for_pop(*before[i])});
      }
      Require(result.pops_.size() > first_pop,Error::kHandler);
      result.handlers_.push_back({HandlerId{static_cast<std::uint32_t>(h)},
          InstructionId{static_cast<std::uint32_t>(last)},first_pop,
          static_cast<std::uint32_t>(result.pops_.size()-first_pop)});
    }
    // Catch installs the pending exception in acc. Only linear POPLEXENV nodes
    // may precede THROW acc; a normal jump into the same bytes bypasses Catch
    // and must not be mistaken for a transparent exceptional path.
    for (const auto& node : flow.nodes) {
      for (std::uint8_t i = 0; i < node.successor_count; ++i) {
        const auto& arc = node.successors[i]; const auto& target = flow.nodes[arc.target.value];
        const auto owner = owners[target.instruction.value];
        if (!owner || target.phase == ExceptionPhase::kCatch) continue;
        Require(owners[node.instruction.value] == owner && arc.kind != ExceptionArcKind::kException,Error::kEntry);
      }
    }
    prepare_private();
    return result;
  } catch (const CleanupFailure& failure) { return failure;
  } catch (Error error) { return CleanupFailure{error};
  } catch (const std::bad_alloc&) { return CleanupFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return CleanupFailure{Error::kResourceLimit}; }
}
void EnvironmentCleanup::PrepareCapturedAccesses(const abc::MethodBody& body,
    const ExceptionFlow& flow, const EnvironmentFrames& frames,
    const CleanupCaptureContext& captures) {
  std::vector<CapturedBaseInitializer> initializers;
  auto preserve = captures.initializers
      ? ProveCapturePreservation(body, captures.constants, &captures.methods,
                                CaptureDetail::kPrivateAccesses, initializers)
      : ProveCapturePreservation(body, captures.constants, &captures.methods,
                                CaptureDetail::kPrivateAccesses);
  auto* summary = std::get_if<CapturePreservations>(&preserve);
  if (!summary) return;
  try {
    std::vector<PrivateSlotUse> writes;
    std::vector<ResolvedCaptureRead> reads;
    for (const auto& observation : frames.Observations()) {
      const auto* kind = std::get_if<EnvironmentFrameObserver>(&observation.operation);
      if (!kind) continue;
      if (std::holds_alternative<EnvironmentFrameEntry>(frames.Definition(observation.ancestor.frame))) continue;
      switch (*kind) {
        case EnvironmentFrameObserver::kAwait:
        case EnvironmentFrameObserver::kYield: continue;
        case EnvironmentFrameObserver::kCurrentEnvironment:
        case EnvironmentFrameObserver::kDebugger: return;
        case EnvironmentFrameObserver::kCreateFunction:
        case EnvironmentFrameObserver::kCreateClass:
        case EnvironmentFrameObserver::kCreateObject:
        case EnvironmentFrameObserver::kCreateArray:
        case EnvironmentFrameObserver::kCreatePrivateNames: break;
      }
      const auto pc = flow.instructions[flow.nodes[observation.phase.value].instruction.value].pc;
      const auto effect = std::ranges::lower_bound(summary->sites, pc, {}, &CapturePreservation::pc);
      if (effect == summary->sites.end() || effect->pc != pc) return;
      const auto select = [&](CapturedSlot cell) -> std::optional<PrivateSlotUse> {
        const auto selected = frames.ResolveCell(observation.ancestor, cell.depth, cell.slot);
        const auto* owner = std::get_if<EnvironmentFrameAncestor>(&selected);
        if (!owner) throw Error::kOwnership;
        const auto& identity = frames.Definition(owner->frame);
        if (std::holds_alternative<EnvironmentFrameEntry>(identity)) return {};
        std::optional<abc::CodeOffset> allocation;
        if (!owner->depth.value && std::holds_alternative<EnvironmentFramePush>(identity))
          allocation = FrameAllocationSite(flow,frames,owner->frame);
        return PrivateSlotUse{allocation,cell.slot.value};
      };
      for (const auto& write : effect->writes)
        if (const auto slot = select(write)) writes.push_back(*slot);
      const auto captures = std::ranges::equal_range(summary->lexical_reads,pc,{},&CapturedLexicalRead::creation);
      for (const auto& read : captures)
        if (const auto slot = select(read.cell))
          reads.push_back(ResolvedCaptureRead{*slot,pc,read.cell.depth,observation.phase,read.private_key});
    }
    const auto order_unique = [&](auto& uses) {
      std::ranges::sort(uses, [&](const auto& a,const auto& b) { return a < b; });
      const auto duplicates = std::ranges::unique(uses,
          [&](const auto& a,const auto& b) { return a == b; });
      uses.erase(duplicates.begin(), duplicates.end());
    };
    order_unique(writes);
    const auto read_key = [](const ResolvedCaptureRead& read) { return std::tuple(read.storage,read.creation,read.depth.value,read.private_key); };
    std::ranges::sort(reads,[&](const auto& a,const auto& b) { return a < b; },read_key);
    const auto duplicate_reads = std::ranges::unique(reads,
        [&](const auto& a,const auto& b) { return a == b; },read_key);
    reads.erase(duplicate_reads.begin(),duplicate_reads.end());
    captured_writes_.emplace(std::move(writes));
    captured_reads_ = std::move(reads);
    private_targets_ = std::move(summary->private_targets);
    private_accesses_ = std::move(summary->private_accesses);
    buffered_members_ = std::move(summary->buffered_members);
    if (captures.initializers) *captures.initializers = std::move(initializers);
  } catch (Error) {
    // This evidence is optional for an incomplete prefix.
  }
}

bool EnvironmentCleanup::CapturesPreserve(const PrivateNamePreparation& site, const PrivateNameWindow& window) const {
  if (!captured_writes_ || PrivateNamesAt(site.installation) != &site) return false;
  const auto writes_to = [&](std::optional<abc::CodeOffset> allocation) {
    return UsesPrivateWindow(*captured_writes_,allocation,window) ||
        (site.retained_member && std::ranges::binary_search(*captured_writes_,
            PrivateSlotUse{allocation, site.retained_member->slot.value}));
  };
  return !writes_to({}) && !writes_to(site.allocation_site);
}

bool EnvironmentCleanup::CapturesKeepNamesPrivate(const PrivateNamePreparation& site,
    const PrivateNameWindow& window, PrivateReadPurpose purpose) const {
  if (!captured_writes_ || PrivateNamesAt(site.installation) != &site) return false;
  const auto end = std::size_t{window.first.value} + window.fields + window.methods + window.instance_brand.has_value();
  const auto can_observe = [&](std::optional<abc::CodeOffset> allocation) {
    const auto observed = [&](std::uint16_t first, std::size_t limit) {
      const auto read = std::ranges::lower_bound(captured_reads_,PrivateSlotUse{allocation,first},
          {},&ResolvedCaptureRead::storage);
      return read != captured_reads_.end() && read->storage.first == allocation &&
          read->storage.second < limit;
    };
    // Reading a materialized method does not disclose a field or brand
    // symbol. This permits signatures only, never erasure of a slot load.
    if (purpose == PrivateReadPurpose::kSignature && allocation) {
      if (observed(window.first.value, std::size_t{window.first.value} + window.fields) ||
          (window.instance_brand && observed(window.instance_brand->value, end))) return true;
    } else if (allocation && window.instance_brand) {
      // A checked method read observes a callable after the instance brand
      // test. Never grant that premise to a raw read or an unresolved frame.
      const auto first_method = std::size_t{window.first.value} + window.fields;
      auto read = std::ranges::lower_bound(captured_reads_,PrivateSlotUse{allocation,window.first.value},
          {},&ResolvedCaptureRead::storage);
      for (; read != captured_reads_.end() && read->storage.first == allocation &&
             read->storage.second < end; ++read) {
        if (read->storage.second < first_method || read->storage.second >= first_method + window.methods ||
            read->private_key != window.instance_brand->value) return true;
      }
    } else if (observed(window.first.value, end)) return true;
    if (!site.retained_member) return false;
    const auto initializer = std::ranges::equal_range(captured_reads_,
        PrivateSlotUse{allocation,site.retained_member->slot.value},{},&ResolvedCaptureRead::storage);
    // Class-buffer callables cannot be reached before the checked class or
    // one of its members is exposed. An unresolved frame cannot use this
    // exemption. Other closures have no proven first invocation here.
    return std::ranges::any_of(initializer,[&](const auto& read) {
      return !allocation || read.creation != site.class_site;
    });
  };
  return !can_observe({}) && !can_observe(site.allocation_site);
}

bool EnvironmentCleanup::EntryPreserves(const PrivateNamePreparation& site, const PrivateNameWindow& window) const {
  return PrivateNamesAt(site.installation) == &site &&
      !std::ranges::binary_search(direct_effects_.reinstalled_frames,site.allocation_site) &&
      !UsesPrivateWindow(direct_effects_.accesses,{},window) &&
      !UsesPrivateWindow(direct_effects_.accesses,site.allocation_site,window);
}

std::span<const PrivateMemberCreation> EnvironmentCleanup::PrivateMemberCreationsAt(abc::CodeOffset klass) const {
  // Only prototype members can be published by the partial-entry route.
  // Static installations sort first and remain available to the full tree.
  const auto members = std::ranges::equal_range(private_members_, klass, {}, &PrivateMemberCreation::class_site);
  return {std::ranges::partition_point(members, [](const auto& member) { return !member.prototype_key; }),
          members.end()};
}

std::span<const PrivateMemberCreation> EnvironmentCleanup::PrivateMemberInstallationAt(
    abc::CodeOffset klass, std::optional<abc::PoolIndex> prototype, abc::CodeOffset creation,
    abc::CodeOffset installation, abc::ClassMethodKind kind) const {
  return std::ranges::equal_range(private_members_, std::tuple(klass, prototype, creation, installation, kind),
      {}, [](const auto& member) {
        return std::tuple(member.class_site, member.prototype_key, member.creation, member.installation, member.kind);
      });
}

std::span<const CaptureInitialization> EnvironmentCleanup::CaptureInitializationsAt(abc::CodeOffset creation) const {
  return std::ranges::equal_range(capture_initializations_,creation,{},&CaptureInitialization::creation);
}

std::span<const PrivateCaptureTarget> EnvironmentCleanup::PrivateTargetsAt(abc::CodeOffset creation) const {
  return std::ranges::equal_range(private_targets_,creation,{},&PrivateCaptureTarget::creation);
}

std::span<const CapturedPrivateAccess> EnvironmentCleanup::PrivateAccessesFor(abc::MethodPosition target) const {
  return std::ranges::equal_range(private_accesses_,target,{},&CapturedPrivateAccess::method);
}

std::span<const BufferedMemberOccurrence> EnvironmentCleanup::BufferedMembersAt(abc::CodeOffset creation) const {
  return std::ranges::equal_range(buffered_members_,creation,{},&BufferedMemberOccurrence::creation);
}

const PrivateNamePreparation* EnvironmentCleanup::PrivateNamesAt(abc::CodeOffset pc) const {
  const auto site = std::lower_bound(private_names_.begin(),private_names_.end(),pc,
      [](const auto& item, abc::CodeOffset value) { return item.installation.value < value.value; });
  return site != private_names_.end() && site->installation == pc ? &*site : nullptr;
}
std::span<const PrivateClassDirectUse> EnvironmentCleanup::PrivateClassUsesAt(abc::CodeOffset pc) const {
  const auto first = std::lower_bound(direct_class_uses_.begin(),direct_class_uses_.end(),pc,
      [](const auto& item, abc::CodeOffset value) { return item.class_site < value; });
  const auto last = std::upper_bound(first,direct_class_uses_.end(),pc,
      [](abc::CodeOffset value, const auto& item) { return value < item.class_site; });
  return {first,last};
}
bool OnlyEnvironmentCleanupHandlers(const abc::MethodBody& body) {
  for (const auto& handler : body.handlers) {
    if (handler.type) return false;
    const auto start = std::lower_bound(body.instructions.begin(), body.instructions.end(), handler.offset,
        [](const auto& instruction, auto offset) { return instruction.offset.value < offset.value; });
    if (start == body.instructions.end() || start->offset != handler.offset) return false;
    const std::uint64_t end = handler.length ? std::uint64_t(handler.offset.value) + handler.length
                                             : std::numeric_limits<std::uint64_t>::max();
    bool popped = false, thrown = false;
    for (auto it = start; it != body.instructions.end() && it->offset.value < end; ++it) {
      const auto opcode = it->decoded.opcode;
      if (opcode == abc::Opcode::kTHROW_PREF_NONE) { thrown = true; break; }
      if (opcode == abc::Opcode::kPOPLEXENV || opcode == abc::Opcode::kDEPRECATED_POPLEXENV_PREF_NONE) {
        popped = true; continue;
      }
      if (opcode != abc::Opcode::kSTA_V8 && opcode != abc::Opcode::kLDA_V8) return false;
    }
    if (!popped || !thrown) return false;
  }
  return true;
}
}  // namespace abcd::source
