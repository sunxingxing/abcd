// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "environment_carry_placement.h"

#include <algorithm>
#include <bit>

#include "original_flow.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = CarryPlacementError;

void Need(bool condition, Error error,
          std::optional<ExceptionNodeId> phase = {}) {
  if (!condition) throw CarryPlacementFailure{error, phase};
}
Error Limit(TreeStructureError error) {
  return error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
         error == TreeStructureError::kWorkLimit ? Error::kWorkLimit :
                                                 Error::kOwner;
}
Error Limit(EnvironmentRenewalError error) {
  return error == EnvironmentRenewalError::kResourceLimit ? Error::kResourceLimit :
         error == EnvironmentRenewalError::kWorkLimit ? Error::kWorkLimit :
                                                       Error::kInput;
}
using EntryMask = std::uint8_t;
constexpr EntryMask kInitial = static_cast<EntryMask>(CarryEntryKind::kInitial);
constexpr EntryMask kRestored = static_cast<EntryMask>(CarryEntryKind::kRestored);
constexpr EntryMask kEither = static_cast<EntryMask>(CarryEntryKind::kEither);

class PlacementBuilder {
 public:
  PlacementBuilder(const EnvironmentRenewalEvidence& renewal,
                   EnvironmentId family, ExceptionNodeId header, const CarryCreationInput* creations)
      : flow_(*renewal.flow), ssa_(*renewal.ssa), proof_(renewal.proof),
        result_{family, header}, creations_(creations) {}

  CarryLoopPlacement Run() {
    const auto family = result_.family;
    const auto header = result_.header;
    Need(family.value < proof_.families.size() &&
             proof_.families[family.value] == family &&
             header.value < flow_.nodes.size() && proof_.current[header.value],
         Error::kInput);
    const auto by_family = [](const auto& carry, auto id) {
      return carry.family < id;
    };
    const auto begin = std::lower_bound(proof_.carries.begin(),
                                        proof_.carries.end(), family, by_family);
    const auto end = std::upper_bound(begin, proof_.carries.end(), family,
                                     [](auto id, const auto& carry) {
                                       return id < carry.family;
                                     });
    Need(begin != end, Error::kInput);
    carries_ = std::span(begin, end);
    IndexEdges();
    Origins();
    CheckPendingPaths();
    CheckHeaderEntries();
    Transfers();
    return std::move(result_);
  }

 private:
  struct Exit {
    bool allowed = false;
    EntryMask begins = 0;
  };
  using Edges = std::array<Exit, kMaxNormalSuccessors>;

  template <class T>
  void Reserve(std::vector<T>& items, std::size_t count) {
    items.reserve(count);
  }

  const SemanticOperation& Op(ExceptionNodeId node) const {
    return flow_.instructions[flow_.nodes[node.value].instruction.value].operation;
  }

  std::uint32_t Depth(ExceptionNodeId node) const {
    return proof_.tokens[proof_.current[node.value]->value].depth;
  }

  void IndexEdges() {
    const auto size = flow_.nodes.size();
    edges_.resize(size);
    incoming_.resize(size + 1);
    std::size_t excluded = 0;
    for (std::uint32_t i = 0; i < size; ++i) {
      const auto& node = flow_.nodes[i];
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        const auto target = node.successors[e].target;
        if (excluded < proof_.excluded.size() &&
            proof_.excluded[excluded].source.value == i &&
            proof_.excluded[excluded].target == target &&
            node.successors[e].kind == ExceptionArcKind::kException) {
          ++excluded;
          continue;
        }
        if (!proof_.current[i]) continue;
        // The verified renewal proof can forget the frame in a closed suffix
        // that only uses it for the remaining pops. The original flow still
        // executes the suffix, but no path from it can observe a generation.
        if (target.value < proof_.unobserved.size() && proof_.unobserved[target.value]) continue;
        Need(proof_.current[target.value].has_value(), Error::kInput,
             ExceptionNodeId{i});
        edges_[i][e].allowed = true;
        ++incoming_[target.value + 1];
      }
    }
    Need(excluded == proof_.excluded.size(), Error::kInput);
    std::vector<std::size_t> offsets;
    offsets.resize(size);
    for (std::size_t n = 0; n < size; ++n) {
      offsets[n] = incoming_[n];
      incoming_[n + 1] += incoming_[n];
    }
    predecessors_.resize(incoming_.back());
    for (std::uint32_t i = 0; i < size; ++i)
      for (std::uint8_t e = 0; e < flow_.nodes[i].successor_count; ++e) {
        if (!edges_[i][e].allowed) continue;
        const auto target = flow_.nodes[i].successors[e].target.value;
        predecessors_[offsets[target]++] = {{i}, e};
      }
  }

  void Origins() {
    allocations_.resize(flow_.nodes.size());
    std::vector<std::uint8_t> replacement;
    replacement.resize(proof_.allocations.size());
    for (const auto& event : proof_.events) {
      if (event.old_environment != result_.family) continue;
      replacement[event.new_environment.value] = true;
    }
    Reserve(result_.first_allocations, proof_.allocations.size());
    std::optional<std::uint32_t> depth;
    for (const auto& allocation : proof_.allocations) {
      if (proof_.families[allocation.environment.value] != result_.family) continue;
      const ExceptionNodeId node{allocation.instruction};
      const auto d = Depth(node) + 1;  // Allocation Commit installs its child.
      Need(!depth || *depth == d, Error::kActivation, node);
      depth = d;
      allocations_[node.value] = true;
      if (replacement[allocation.environment.value]) continue;
      result_.first_allocations.push_back(node);
      const auto& phase = flow_.nodes[node.value];
      for (std::uint8_t e = 0; e < phase.successor_count; ++e) {
        if (edges_[node.value][e].allowed)
          edges_[node.value][e].begins = kInitial;
      }
    }
    Need(!result_.first_allocations.empty() && depth, Error::kActivation);
    depth_ = *depth;
    Need(Depth(result_.header) >= depth_, Error::kHeader, result_.header);
    Reserve(result_.restores, proof_.restore_frontiers.size());
    for (std::uint32_t i = 0; i < proof_.restore_frontiers.size(); ++i) {
      const auto& restore = proof_.restore_frontiers[i];
      const auto& event = proof_.events[restore.event];
      if (event.old_environment != result_.family) continue;
      const auto slots = proof_.definitions[event.new_environment.value].allocation.slots;
      Need(restore.restored_slots == slots, Error::kRestore, restore.source);
      result_.restores.push_back(i);
      if (!restore.successor) continue;
      auto& edge = edges_[restore.source.value][*restore.successor];
      if (!edge.allowed) continue;
      Need(edge.begins == 0, Error::kActivation, restore.source);
      edge.begins = kRestored;
    }
    Need(!result_.restores.empty(), Error::kRestore);
  }

  std::optional<std::uint16_t> CarriedSlot(ExceptionNodeId node) {
    const auto& op = Op(node);
    const LexicalAddress* address = nullptr;
    if (const auto* load = std::get_if<LexicalLoad>(&op)) address = &load->address;
    if (const auto* store = std::get_if<LexicalStore>(&op)) address = &store->address;
    if (address && Depth(node) - depth_ == address->depth.value) {
      const auto it = std::lower_bound(carries_.begin(), carries_.end(),
                                       address->slot.value, [](auto carry, auto slot) {
                                         return carry.slot < slot;
                                       });
      if (it != carries_.end() && it->slot == address->slot.value) return it->slot;
    }
    return {};
  }

  bool IndependentCreation(ExceptionNodeId node) const {
    if (!creations_) return false;
    const auto& graph = creations_->graph;
    const auto site = flow_.nodes[node.value].instruction;
    if (site.value >= graph.input.sites.size()) return false;
    const auto id = graph.input.sites[site.value];
    if (!id || id->value >= graph.ops.size()) return false;
    const auto& working = graph.ops[id->value];
    if (working.life != ValueLife::kLive || working.block.value >= graph.phases.size()) return false;
    const auto& phase = graph.phases[working.block.value];
    if (phase.input != node || phase.operation != id || phase.phase != ExceptionPhase::kBefore ||
        phase.instruction.value != site.value || phase.reachability != PhaseReachability::kReachable)
      return false;
    // Buffered arrays admitted by the family reader contain only static
    // atoms. Final operand checking still binds the actual pool contents.
    if (const auto* array = std::get_if<BufferedArrayCreation>(&Op(node))) {
      const auto* value = std::get_if<ValueArrayAllocation>(&working.operation);
      return value && value->literal == array->literal;
    }
    const auto* function = std::get_if<FunctionCreation>(&Op(node));
    if (!function || id->value >= creations_->captures.size()) return false;
    const auto& uses = creations_->captures[id->value];
    const auto* value = std::get_if<ValueFunctionCreation>(&working.operation);
    return uses.resolved && !uses.carried && value &&
        *value == ValueFunctionCreation{function->kind, function->method, function->length.value,
                                        function->home_object, function->cache_slot};
  }

  bool Observes(ExceptionNodeId node) const {
    const auto& op = Op(node);
    // Direct environment values and closures can make the current generation
    // observable, even when the actual read happens outside this function.
    return std::holds_alternative<CurrentEnvironment>(op) ||
           std::holds_alternative<DebuggerOperation>(op) ||
           std::holds_alternative<FunctionCreation>(op) ||
           std::holds_alternative<ClassCreation>(op) ||
           std::holds_alternative<BufferedObjectCreation>(op) ||
           std::holds_alternative<BufferedArrayCreation>(op);
  }

  void CheckPendingPaths() {
    before_header_.resize(flow_.nodes.size());
    struct Visit {
      ExceptionNodeId node;
      EntryMask added;
      bool first;
    };
    std::vector<Visit> pending;
    // Each phase can acquire the first-generation and restored bits once.
    Reserve(pending, 2 * flow_.nodes.size());
    const auto enter = [&](ExceptionNodeId node, EntryMask kind) {
      if (node == result_.header || Depth(node) < depth_) return;
      auto& seen = before_header_[node.value];
      const EntryMask added = kind & ~seen;
      if (!added) return;
      pending.push_back({node, added, !seen});
      seen |= added;
    };
    for (std::uint32_t i = 0; i < flow_.nodes.size(); ++i)
      for (std::uint8_t e = 0; e < flow_.nodes[i].successor_count; ++e) {
        if (const auto kind = edges_[i][e].begins)
          enter(flow_.nodes[i].successors[e].target, kind);
      }
    std::size_t access_count = 0;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto [node, kind, first] = pending[i];
      Need(!allocations_[node.value], Error::kActivation, node);
      const auto& phase = flow_.nodes[node.value];
      if (phase.phase == ExceptionPhase::kBefore) {
        Need(!Observes(node) || IndependentCreation(node), Error::kObservation, node);
        if (CarriedSlot(node)) {
          const auto& instruction = flow_.instructions[phase.instruction.value];
          Need(proof_.coverage[phase.instruction.value] == EnvironmentRenewalRole::kOrdinary &&
                   instruction.effects.exceptional == ExceptionalCompletion::kImpossible,
               Error::kObservation, node);
          access_count += first;
        }
      }
      for (std::uint8_t e = 0; e < phase.successor_count; ++e) {
        if (!edges_[node.value][e].allowed) continue;
        Need(edges_[node.value][e].begins == 0,
             Error::kActivation, node);
        enter(phase.successors[e].target, kind);
      }
    }
    if (!access_count) return;
    Reserve(result_.pending_accesses, access_count);
    for (std::uint32_t n = 0; n < flow_.nodes.size(); ++n) {
      if (!before_header_[n] || flow_.nodes[n].phase != ExceptionPhase::kBefore) continue;
      if (const auto slot = CarriedSlot({n})) result_.pending_accesses.push_back({{n}, *slot});
    }
    Need(result_.pending_accesses.size() == access_count, Error::kInput);
  }

  void CheckHeaderEntries() {
    const auto header = result_.header;
    Reserve(result_.entries, incoming_[header.value + 1] - incoming_[header.value]);
    std::vector<ExceptionNodeId> pending;
    std::vector<std::uint8_t> checked;
    Reserve(pending, flow_.nodes.size());
    checked.resize(flow_.nodes.size());
    checked[header.value] = 1;
    pending.push_back(header);
    bool initial = false, restored = false;
    std::size_t i = 0;
    const auto check_predecessors = [&] {
      for (; i < pending.size(); ++i) {
        const auto node = pending[i];
        Need(node.value != 0, Error::kActivation, node);
        for (auto at = incoming_[node.value]; at < incoming_[node.value + 1]; ++at) {
          const auto edge = predecessors_[at];
          const auto starts = edges_[edge.source.value][edge.successor].begins;
          if (node == header) {
            const auto kind = starts ? starts : before_header_[edge.source.value];
            Need(kind && kind <= kEither, Error::kActivation, edge.source);
            result_.entries.push_back({edge, static_cast<CarryEntryKind>(kind)});
          }
          switch (starts) {
            case kInitial: initial = true; break;
            case kRestored: restored = true; break;
            case 0:
              Need(edge.source != header && before_header_[edge.source.value],
                   Error::kActivation, edge.source);
              if (!checked[edge.source.value]) {
                checked[edge.source.value] = 1;
                pending.push_back(edge.source);
              }
              break;
          }
        }
      }
    };
    check_predecessors();
    Need(initial && restored, Error::kHeader, header);
    // Reaching an access from an activation is only a may fact. Reuse the
    // reverse closure to exclude paths from an already installed generation,
    // including accesses on exceptional paths that never reach the header.
    for (const auto& access : result_.pending_accesses) {
      if (checked[access.before.value]) continue;
      checked[access.before.value] = 1;
      pending.push_back(access.before);
    }
    check_predecessors();
  }

  void Transfers() {
    std::vector<std::optional<ExceptionNodeId>> commits;
    commits.resize(flow_.instructions.size());
    for (std::uint32_t n = 0; n < flow_.nodes.size(); ++n) {
      const auto& node = flow_.nodes[n];
      if (node.phase == ExceptionPhase::kCommit)
        commits[node.instruction.value] = ExceptionNodeId{n};
    }
    const auto events = static_cast<std::size_t>(std::count_if(
        proof_.events.begin(), proof_.events.end(), [&](const auto& event) {
          return event.old_environment == result_.family;
        }));
    Need(events && carries_.size() <= proof_.transfers.size() / events,
         Error::kTransport);
    Reserve(result_.transfers, events * carries_.size());
    for (std::uint32_t i = 0; i < proof_.transfers.size(); ++i) {
      const auto& t = proof_.transfers[i];
      if (proof_.events[t.event].old_environment != result_.family) continue;
      const auto carry = std::lower_bound(carries_.begin(), carries_.end(),
          t.old_slot, [](const auto& item, auto slot) { return item.slot < slot; });
      if (carry == carries_.end() || carry->slot != t.old_slot) continue;
      const auto read = flow_.nodes[t.read.value].instruction;
      const auto store = flow_.nodes[t.store.value].instruction;
      Need(t.old_slot == t.new_slot && commits[read.value] && commits[store.value],
           Error::kTransport, t.store);
      // The owner already proves the copy equations and the successful
      // restore. Retain the exact definition and its store operand here.
      const auto snapshot = ssa_.Write(*commits[read.value]);
      const auto saved = ssa_.Reads(t.store);
      Need(snapshot && saved.size() == 1 && saved.front().value == t.saved,
           Error::kTransport, t.store);
      result_.transfers.push_back({t.event, i, t.old_slot, t.read,
          *commits[read.value], *snapshot, t.store, *commits[store.value],
          t.saved, saved.front().ordinal});
    }
    std::sort(result_.transfers.begin(), result_.transfers.end(),
        [&](const auto& a, const auto& b) {
          return std::pair{a.event, a.slot} < std::pair{b.event, b.slot};
        });
    std::size_t at = 0;
    for (std::uint32_t event = 0; event < proof_.events.size(); ++event) {
      if (proof_.events[event].old_environment != result_.family) continue;
      for (const auto& carry : carries_) {
        Need(at < result_.transfers.size() &&
                 result_.transfers[at].event == event &&
                 result_.transfers[at].slot == carry.slot,
             Error::kTransport, proof_.events[event].allocation);
        ++at;
      }
    }
    Need(at == result_.transfers.size(), Error::kTransport);
  }

  const ExceptionFlow& flow_;
  const ExceptionSsa& ssa_;
  const EnvironmentRenewal& proof_;
  CarryLoopPlacement result_;
  const CarryCreationInput* creations_;
  std::span<const EnvironmentCarry> carries_;
  std::uint32_t depth_ = 0;
  std::vector<Edges> edges_;
  std::vector<std::size_t> incoming_;
  std::vector<CarryPlacementEdge> predecessors_;
  std::vector<std::uint8_t> allocations_, before_header_;
};

template <class Graph>
bool MatchesPhase(const Graph& original, const ExceptionFlow& raw,
                  WorkBlockId work, ExceptionNodeId input) {
  if (work.value >= original.phases.size() || input.value >= raw.nodes.size())
    return false;
  const auto& phase = original.phases[work.value];
  const auto& node = raw.nodes[input.value];
  return phase.input == input && phase.reachability == PhaseReachability::kReachable &&
         phase.phase == node.phase && phase.instruction.value == node.instruction.value;
}

// The builder and the independent OriginalFlow check share use identity and
// definition checks. They resolve phase coordinates through different owners.
template <class Use>
struct WorkingTransportView {
  std::span<const ValueDefinition> values;
  std::span<const Use> uses;
  std::span<const ValuePhaseSite> phases;
};
template <class Op, class Use>
bool SavedDefinition(WorkingTransportView<Use> view, std::span<const Op> operations,
                     const EnvironmentRenewalEvidence& renewal,
                     SsaValueId raw_id, ValueId value) {
  if (raw_id.value >= renewal.ssa->Values().size() || value.value >= view.values.size())
    return false;
  const auto& raw = *renewal.flow;
  const auto& expected = renewal.ssa->Values()[raw_id.value].origin;
  const auto& actual = view.values[value.value];
  if (actual.life != ValueLife::kLive) return false;
  if (const auto* instruction = std::get_if<InstructionValue>(&expected)) {
    const auto* op = std::get_if<OpResult>(&actual.origin);
    return op && op->commit && op->op.value < operations.size() &&
           MatchesPhase(view, raw, *op->commit, {instruction->instruction.value}) &&
           view.phases[op->commit->value].operation == op->op &&
           operations[op->op.value].result == value;
  }
  const auto* input = std::get_if<PhiValue>(&expected);
  const auto* output = std::get_if<PhiDefinition>(&actual.origin);
  return input && output && MatchesPhase(view, raw, output->block, {input->block.value});
}

template <class Op, class Use>
UseId RestoreOperand(WorkingTransportView<Use> view, const Op& store, const ExceptionFlow& raw,
                     const CarryLoopTransfer& t, OpId op, ValueId saved) {
  const auto site = raw.nodes[t.restore_before.value].instruction;
  Need(store.first_use.value <= view.uses.size() &&
           store.use_count <= view.uses.size() - store.first_use.value,
       Error::kTransport, t.restore_before);
  std::optional<UseId> found;
  for (std::uint32_t i = 0; i < store.use_count; ++i) {
    const UseId id{store.first_use.value + i};
    const auto& use = [&]() -> decltype(auto) {
      if constexpr (std::is_same_v<Use, OriginalUse>) return view.uses[id.value].Expand();
      else return view.uses[id.value];
    }();
    if (!use.input || use.input->site.value != site.value ||
        use.input->ordinal != t.saved_ordinal) continue;
    const auto* value = std::get_if<ValueId>(&use.operand);
    Need(!found && use.owner == decltype(use.owner){op} &&
             use.life == ValueLife::kLive && use.role == OperandRole::kStoredValue &&
             use.purpose == ReadPurpose::kOperand && !use.incoming && value && *value == saved,
         Error::kTransport, t.restore_before);
    found = id;
  }
  Need(found.has_value(), Error::kTransport, t.restore_before);
  return *found;
}

class WorkingTransport {
 public:
  WorkingTransport(const OriginalFlow& original, const CarryLoopPlacement& placement)
      : original_(original), renewal_(*original.environment_renewal),
        placement_(placement) {}

  CarryWorkingTransport Run() {
    const auto& raw = *renewal_.flow;
    const WorkingTransportView<OriginalUse> view{original_.values, original_.uses, original_.phases};
    // The phased importer verifies a stable SSA ValueId for every original
    // SSA value. Retention keeps those definitions and the exact InputRead
    // occurrences; source expression folding cannot replace either identity.
    Need(original_.values.size() == renewal_.ssa->Values().size(), Error::kTransport);
    phases_.resize(raw.nodes.size());
    std::vector<std::uint8_t> needed;
    needed.resize(raw.nodes.size());
    for (const auto& transfer : placement_.transfers) {
      needed[transfer.snapshot_before.value] = 1;
      needed[transfer.snapshot_commit.value] = 1;
      needed[transfer.restore_before.value] = 1;
      needed[transfer.restore_commit.value] = 1;
    }
    for (std::uint32_t b = 0; b < original_.phases.size(); ++b) {
      const auto& phase = original_.phases[b];
      if (phase.input.value >= needed.size() || !needed[phase.input.value] ||
          phase.reachability != PhaseReachability::kReachable || !phase.operation)
        continue;
      auto& mapped = phases_[phase.input.value];
      Need(!mapped && MatchesPhase(original_, raw, {b}, phase.input),
           Error::kTransport, phase.input);
      mapped = WorkBlockId{b};
    }
    CarryWorkingTransport result;
    result.transfers.resize(placement_.transfers.size());
    for (std::size_t i = 0; i < result.transfers.size(); ++i) {
      const auto& t = placement_.transfers[i];
      const auto [snapshot_op, snapshot_commit] = Operation(t.snapshot_before, t.snapshot_commit);
      const auto [restore_op, restore_commit] = Operation(t.restore_before, t.restore_commit);
      const ValueId snapshot{t.snapshot.value}, saved{t.saved.value};
      const auto* output = std::get_if<OpResult>(&original_.values[snapshot.value].origin);
      Need(output && output->op == snapshot_op && output->commit == snapshot_commit &&
               original_.operations[snapshot_op.value].result == snapshot &&
               original_.values[snapshot.value].life == ValueLife::kLive &&
               SavedDefinition(view, std::span(original_.operations), renewal_, t.saved, saved),
           Error::kTransport, t.restore_before);
      const auto use = RestoreOperand(view, original_.operations[restore_op.value],
                                     raw, t, restore_op, saved);
      result.transfers[i] = {t.event, t.slot, snapshot_op, snapshot_commit, snapshot,
                            restore_op, restore_commit, use, saved};
    }
    return result;
  }

 private:
  std::pair<OpId, WorkBlockId> Operation(ExceptionNodeId before,
                                         ExceptionNodeId commit) const {
    const auto start = phases_[before.value], done = phases_[commit.value];
    Need(start && done, Error::kTransport, before);
    const auto op = original_.phases[start->value].operation;
    Need(op && op->value < original_.operations.size() &&
             op == original_.phases[done->value].operation,
         Error::kTransport, before);
    const auto& working = original_.operations[op->value];
    const auto& raw = *renewal_.flow;
    const auto site = raw.nodes[before.value].instruction;
    const auto& instruction = raw.instructions[site.value];
    Need(working.block == start && working.origin.value < original_.origins.size() &&
             working.life == ValueLife::kLive && working.normal == instruction.effects.normal &&
             working.before_throw == instruction.effects.before_throw &&
             working.exceptional == instruction.effects.exceptional,
         Error::kTransport, before);
    const auto& origin = original_.origins[working.origin.value];
    Need(origin.site.value == site.value && origin.pc == instruction.pc &&
             origin.original == instruction.origin,
         Error::kTransport, before);
    return {*op, *done};
  }

  const OriginalFlow& original_;
  const EnvironmentRenewalEvidence& renewal_;
  const CarryLoopPlacement& placement_;
  std::vector<std::optional<WorkBlockId>> phases_;
};
}  // namespace

std::variant<CarryLoopPlacement, CarryPlacementFailure> ProveCarryLoopPlacement(
    const EnvironmentRenewalEvidence& renewal, EnvironmentId family,
    ExceptionNodeId header, const CarryCreationInput* creations) {
  try {
    Need(renewal.flow && renewal.ssa, Error::kInput);
    Need(!creations || creations->graph.environment_renewal.get() == &renewal, Error::kInput);
    const auto verified = VerifyEnvironmentRenewal(
        *renewal.flow, *renewal.ssa, renewal.proof);
    if (const auto* failed = std::get_if<EnvironmentRenewalFailure>(&verified))
      return CarryPlacementFailure{Limit(failed->kind), {}};
    return PlacementBuilder(renewal, family, header, creations).Run();
  } catch (const CarryPlacementFailure& failure) {
    return failure;
  } catch (TreeStructureError error) {
    return CarryPlacementFailure{Limit(error), {}};
  } catch (const std::bad_alloc&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  }
}

std::optional<std::pair<OpId, WorkBlockId>> CarriedWorkingOperation(
    const ValueProgram& graph, ExceptionNodeId commit) {
  if (!graph.environment_renewal || !graph.environment_renewal->flow) return {};
  const auto& raw = *graph.environment_renewal->flow;
  if (commit.value >= raw.nodes.size()) return {};
  const auto& raw_commit = raw.nodes[commit.value];
  const auto site = raw_commit.instruction;
  if (raw_commit.phase != ExceptionPhase::kCommit || site.value >= graph.input.sites.size() ||
      site.value >= raw.instructions.size()) return {};
  const auto op = graph.input.sites[site.value];
  if (!op || op->value >= graph.ops.size()) return {};
  const auto& instruction = raw.instructions[site.value];
  const auto& working = graph.ops[op->value];
  const auto before = working.block;
  if (before.value >= graph.blocks.size() || before.value >= graph.phases.size() ||
      working.origin.value >= graph.origins.size() || working.life != ValueLife::kLive ||
      working.normal != instruction.effects.normal ||
      working.before_throw != instruction.effects.before_throw ||
      working.exceptional != instruction.effects.exceptional) return {};
  const auto& origin = graph.origins[working.origin.value];
  const auto& phase = graph.phases[before.value];
  if (origin.site.value != site.value || origin.pc != instruction.pc ||
      origin.original != instruction.origin || phase.phase != ExceptionPhase::kBefore ||
      phase.instruction.value != site.value || phase.operation != op ||
      !MatchesPhase(graph, raw, before, phase.input)) return {};
  const auto& block = graph.blocks[before.value];
  if (block.first_edge.value > graph.edges.size() ||
      block.edge_count > graph.edges.size() - block.first_edge.value) return {};
  std::optional<WorkBlockId> found;
  for (std::uint32_t i = 0; i < block.edge_count; ++i) {
    const auto& edge = graph.edges[block.first_edge.value + i];
    if (edge.kind == FlowEdgeKind::kException || !MatchesPhase(graph, raw, edge.target, commit))
      continue;
    if (edge.source != before || found || graph.phases[edge.target.value].operation != op)
      return {};
    found = edge.target;
  }
  if (!found) return {};
  return std::pair{*op, *found};
}

std::variant<CarryWorkingTransport, CarryPlacementFailure> BindCarryWorkingTransport(
    const ValueProgram& graph, const CarryLoopPlacement& placement) {
  try {
    Need(graph.environment_renewal && graph.environment_renewal->flow &&
         graph.environment_renewal->ssa, Error::kInput);
    const auto& renewal = *graph.environment_renewal;
    const WorkingTransportView<OperandUse> view{graph.values, graph.uses, graph.phases};
    CarryWorkingTransport result;
    result.transfers.resize(placement.transfers.size());
    for (std::size_t i = 0; i < placement.transfers.size(); ++i) {
      const auto& t = placement.transfers[i];
      const auto snapshot = CarriedWorkingOperation(graph, t.snapshot_commit);
      const auto restore = CarriedWorkingOperation(graph, t.restore_commit);
      Need(snapshot && restore && t.snapshot.value < graph.input.values.size() &&
               t.saved.value < graph.input.values.size(), Error::kTransport, t.restore_before);
      const auto [load, load_commit] = *snapshot;
      const auto [store, store_commit] = *restore;
      const auto& load_op = graph.ops[load.value];
      const auto& store_op = graph.ops[store.value];
      const auto value = graph.input.values[t.snapshot.value];
      const auto saved = graph.input.values[t.saved.value];
      Need(graph.phases[load_op.block.value].input == t.snapshot_before &&
               graph.phases[store_op.block.value].input == t.restore_before &&
               std::holds_alternative<ValueLexicalLoad>(load_op.operation) &&
               std::holds_alternative<ValueLexicalStore>(store_op.operation) &&
               load_op.result == value &&
               SavedDefinition(view, std::span(graph.ops), renewal, t.snapshot, value) &&
               SavedDefinition(view, std::span(graph.ops), renewal, t.saved, saved),
           Error::kTransport, t.restore_before);
      const auto use = RestoreOperand(view, store_op, *renewal.flow, t, store, saved);
      result.transfers[i] = {t.event, t.slot, load, load_commit, value,
                             store, store_commit, use, saved};
    }
    return result;
  } catch (const CarryPlacementFailure& failure) {
    return failure;
  } catch (TreeStructureError error) {
    return CarryPlacementFailure{Limit(error), {}};
  } catch (const std::bad_alloc&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  }
}

std::variant<CarryWorkingTransport, CarryPlacementFailure> BindCarryLoopTransport(
    const FunctionTree& tree, const OriginalFlow& original, StmtId loop,
    const CarryLoopPlacement& placement) {
  if (!original.environment_renewal || tree.identity != original.identity ||
      tree.method != original.method || tree.value_revision != original.value_revision ||
      tree.cfg_revision != original.cfg_revision || loop.value >= tree.statements.size())
    return CarryPlacementFailure{Error::kOwner, {}};
  const auto& statement = tree.statements[loop.value];
  const auto* syntax = std::get_if<LoopStmt>(&statement.statement);
  if (!syntax || syntax->body.value >= tree.statements.size() ||
      statement.origin.value >= tree.origins.size() ||
      tree.statements[syntax->body.value].origin != statement.origin ||
      !std::holds_alternative<BlockStmt>(tree.statements[syntax->body.value].statement))
    return CarryPlacementFailure{Error::kOwner, {}};
  const auto* origin = std::get_if<LoopOrigin>(&tree.origins[statement.origin.value]);
  if (!origin || origin->header.value >= original.phases.size() ||
      !original.environment_renewal->flow)
    return CarryPlacementFailure{Error::kOwner, {}};
  const auto& header = original.phases[origin->header.value];
  const auto& raw = *original.environment_renewal->flow;
  if (header.input != placement.header || header.input.value >= raw.nodes.size() ||
      header.reachability != PhaseReachability::kReachable ||
      header.phase != raw.nodes[header.input.value].phase ||
      header.instruction.value != raw.nodes[header.input.value].instruction.value)
    return CarryPlacementFailure{Error::kOwner, {}};
  try {
    const auto checked = ProveCarryLoopPlacement(*original.environment_renewal,
        placement.family, header.input);
    if (const auto* error = std::get_if<CarryPlacementFailure>(&checked)) return *error;
    const auto& actual = std::get<CarryLoopPlacement>(checked);
    const auto retained = [&](const auto& v) {
    };
    retained(actual.first_allocations);
    retained(actual.restores);
    retained(actual.entries);
    retained(actual.pending_accesses);
    retained(actual.transfers);
    Need(actual.first_allocations == placement.first_allocations &&
             actual.restores == placement.restores && actual.entries == placement.entries &&
             actual.pending_accesses == placement.pending_accesses,
         Error::kOwner);
    Need(actual.transfers == placement.transfers, Error::kTransport);
    return WorkingTransport(original, actual).Run();
  } catch (const CarryPlacementFailure& failure) {
    return failure;
  } catch (TreeStructureError error) {
    return CarryPlacementFailure{Limit(error), {}};
  } catch (const std::bad_alloc&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  }
}
std::variant<std::uint64_t, CarryPlacementFailure> VerifyCarryLoopPlacement(
    const FunctionTree& tree, const OriginalFlow& original, StmtId loop,
    const CarryLoopPlacement& placement) {
  const auto result = BindCarryLoopTransport(tree, original, loop, placement);
  if (const auto* error = std::get_if<CarryPlacementFailure>(&result)) return *error;
  return std::uint64_t{0};
}
}  // namespace abcd::source
