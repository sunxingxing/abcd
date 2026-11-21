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
enum class EntryKind : std::uint8_t { kNone, kInitial, kRestore };

class PlacementBuilder {
 public:
  PlacementBuilder(const ExceptionFlow& flow, const EnvironmentRenewal& proof,
                   EnvironmentId family, ExceptionNodeId header,
                   TreeCheckBudget& budget)
      : flow_(flow), proof_(proof), result_{family, header}, budget_(budget) {}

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
    CheckUnobservedPaths();
    CheckHeaderEntries();
    result_.work = budget_.Work();
    return std::move(result_);
  }

 private:
  struct Exit {
    bool allowed = false;
    EntryKind begins = EntryKind::kNone;
  };
  using Edges = std::array<Exit, kMaxNormalSuccessors>;

  template <class T>
  void Reserve(std::vector<T>& items, std::size_t count) {
    budget_.Admit(count, sizeof(T));
    items.reserve(count);
    budget_.Admit(items.capacity() - count, sizeof(T));
  }

  const SemanticOperation& Op(ExceptionNodeId node) const {
    return flow_.instructions[flow_.nodes[node.value].instruction.value].operation;
  }

  std::uint32_t Depth(ExceptionNodeId node) const {
    return proof_.tokens[proof_.current[node.value]->value].depth;
  }

  void IndexEdges() {
    const auto size = flow_.nodes.size();
    budget_.Array(edges_, size);
    budget_.Array(incoming_, size + 1);
    std::size_t excluded = 0;
    for (std::uint32_t i = 0; i < size; ++i) {
      budget_.Step();
      const auto& node = flow_.nodes[i];
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        budget_.Step();
        const auto target = node.successors[e].target;
        if (excluded < proof_.excluded.size() &&
            proof_.excluded[excluded].source.value == i &&
            proof_.excluded[excluded].target == target &&
            node.successors[e].kind == ExceptionArcKind::kException) {
          ++excluded;
          continue;
        }
        if (!proof_.current[i]) continue;
        Need(proof_.current[target.value].has_value(), Error::kInput,
             ExceptionNodeId{i});
        edges_[i][e].allowed = true;
        ++incoming_[target.value + 1];
      }
    }
    Need(excluded == proof_.excluded.size(), Error::kInput);
    std::vector<std::size_t> offsets;
    budget_.Array(offsets, size);
    for (std::size_t n = 0; n < size; ++n) {
      budget_.Step();
      offsets[n] = incoming_[n];
      incoming_[n + 1] += incoming_[n];
    }
    budget_.Array(predecessors_, incoming_.back());
    for (std::uint32_t i = 0; i < size; ++i)
      for (std::uint8_t e = 0; e < flow_.nodes[i].successor_count; ++e) {
        budget_.Step();
        if (!edges_[i][e].allowed) continue;
        const auto target = flow_.nodes[i].successors[e].target.value;
        predecessors_[offsets[target]++] = {{i}, e};
      }
  }

  void Origins() {
    budget_.Array(allocations_, flow_.nodes.size());
    std::vector<std::uint8_t> replacement;
    budget_.Array(replacement, proof_.allocations.size());
    for (const auto& event : proof_.events) {
      budget_.Step();
      if (event.old_environment != result_.family) continue;
      replacement[event.new_environment.value] = true;
    }
    Reserve(result_.first_allocations, proof_.allocations.size());
    std::optional<std::uint32_t> depth;
    for (const auto& allocation : proof_.allocations) {
      budget_.Step();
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
        budget_.Step();
        if (edges_[node.value][e].allowed)
          edges_[node.value][e].begins = EntryKind::kInitial;
      }
    }
    Need(!result_.first_allocations.empty() && depth, Error::kActivation);
    depth_ = *depth;
    Need(Depth(result_.header) >= depth_, Error::kHeader, result_.header);
    Reserve(result_.restores, proof_.restore_frontiers.size());
    for (std::uint32_t i = 0; i < proof_.restore_frontiers.size(); ++i) {
      budget_.Step();
      const auto& restore = proof_.restore_frontiers[i];
      const auto& event = proof_.events[restore.event];
      if (event.old_environment != result_.family) continue;
      const auto slots = proof_.definitions[event.new_environment.value].allocation.slots;
      Need(restore.restored_slots == slots, Error::kRestore, restore.source);
      result_.restores.push_back(i);
      if (!restore.successor) continue;
      auto& edge = edges_[restore.source.value][*restore.successor];
      if (!edge.allowed) continue;
      Need(edge.begins == EntryKind::kNone, Error::kActivation, restore.source);
      edge.begins = EntryKind::kRestore;
    }
    Need(!result_.restores.empty(), Error::kRestore);
  }

  bool Observes(ExceptionNodeId node) {
    if (flow_.nodes[node.value].phase != ExceptionPhase::kBefore) return false;
    const auto& op = Op(node);
    const LexicalAddress* address = nullptr;
    if (const auto* load = std::get_if<LexicalLoad>(&op)) address = &load->address;
    if (const auto* store = std::get_if<LexicalStore>(&op)) address = &store->address;
    if (address) {
      if (Depth(node) - depth_ != address->depth.value) return false;
      budget_.Step(1 + std::bit_width(carries_.size()));
      const auto it = std::lower_bound(carries_.begin(), carries_.end(),
                                       address->slot.value, [](auto carry, auto slot) {
                                         return carry.slot < slot;
                                       });
      return it != carries_.end() && it->slot == address->slot.value;
    }
    // Direct environment values and closures can make the current generation
    // observable, even when the actual read happens outside this function.
    return std::holds_alternative<CurrentEnvironment>(op) ||
           std::holds_alternative<DebuggerOperation>(op) ||
           std::holds_alternative<FunctionCreation>(op) ||
           std::holds_alternative<ClassCreation>(op) ||
           std::holds_alternative<BufferedObjectCreation>(op) ||
           std::holds_alternative<BufferedArrayCreation>(op);
  }

  void CheckUnobservedPaths() {
    budget_.Array(before_header_, flow_.nodes.size());
    std::vector<ExceptionNodeId> pending;
    Reserve(pending, flow_.nodes.size());
    const auto enter = [&](ExceptionNodeId node) {
      if (node == result_.header || before_header_[node.value] ||
          Depth(node) < depth_)
        return;   // An unwind or departure retired this dynamic generation.
      before_header_[node.value] = true;
      pending.push_back(node);
    };
    for (std::uint32_t i = 0; i < flow_.nodes.size(); ++i)
      for (std::uint8_t e = 0; e < flow_.nodes[i].successor_count; ++e) {
        budget_.Step();
        if (edges_[i][e].begins != EntryKind::kNone)
          enter(flow_.nodes[i].successors[e].target);
      }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      budget_.Step();
      const auto node = pending[i];
      Need(!allocations_[node.value], Error::kActivation, node);
      Need(!Observes(node), Error::kObservation, node);
      const auto& phase = flow_.nodes[node.value];
      for (std::uint8_t e = 0; e < phase.successor_count; ++e) {
        budget_.Step();
        if (!edges_[node.value][e].allowed) continue;
        Need(edges_[node.value][e].begins == EntryKind::kNone,
             Error::kActivation, node);
        enter(phase.successors[e].target);
      }
    }
  }

  void CheckHeaderEntries() {
    const auto header = result_.header;
    Reserve(result_.entries, incoming_[header.value + 1] - incoming_[header.value]);
    std::vector<ExceptionNodeId> pending;
    std::vector<std::uint8_t> checked;
    Reserve(pending, flow_.nodes.size());
    budget_.Array(checked, flow_.nodes.size());
    checked[header.value] = 1;
    pending.push_back(header);
    bool initial = false, restored = false;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      budget_.Step();
      const auto node = pending[i];
      Need(node.value != 0, Error::kActivation, node);
      for (auto at = incoming_[node.value]; at < incoming_[node.value + 1]; ++at) {
        budget_.Step();
        const auto edge = predecessors_[at];
        if (node == header) result_.entries.push_back(edge);
        switch (edges_[edge.source.value][edge.successor].begins) {
          case EntryKind::kInitial: initial = true; break;
          case EntryKind::kRestore: restored = true; break;
          case EntryKind::kNone:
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
    Need(initial && restored, Error::kHeader, header);
  }

  const ExceptionFlow& flow_;
  const EnvironmentRenewal& proof_;
  CarryLoopPlacement result_;
  TreeCheckBudget& budget_;
  std::span<const EnvironmentCarry> carries_;
  std::uint32_t depth_ = 0;
  std::vector<Edges> edges_;
  std::vector<std::size_t> incoming_;
  std::vector<CarryPlacementEdge> predecessors_;
  std::vector<std::uint8_t> allocations_, before_header_;
};
}  // namespace

std::variant<CarryLoopPlacement, CarryPlacementFailure> ProveCarryLoopPlacement(
    const EnvironmentRenewalEvidence& renewal, EnvironmentId family,
    ExceptionNodeId header, SemanticBudget limits) {
  try {
    Need(renewal.flow && renewal.ssa, Error::kInput);
    TreeCheckBudget budget(limits);
    const auto verified = VerifyEnvironmentRenewal(
        *renewal.flow, *renewal.ssa, renewal.proof, budget.Remaining());
    if (const auto* failed = std::get_if<EnvironmentRenewalFailure>(&verified))
      return CarryPlacementFailure{Limit(failed->kind), {}};
    budget.Step(std::get<std::uint64_t>(verified));
    return PlacementBuilder(*renewal.flow, renewal.proof, family, header,
                            budget).Run();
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
    const CarryLoopPlacement& placement, SemanticBudget budget) {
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
  const auto checked = ProveCarryLoopPlacement(*original.environment_renewal,
      placement.family, header.input, budget);
  if (const auto* error = std::get_if<CarryPlacementFailure>(&checked)) return *error;
  const auto& actual = std::get<CarryLoopPlacement>(checked);
  const auto comparisons = actual.first_allocations.size() + actual.restores.size() +
                           actual.entries.size();
  if (comparisons > budget.work - actual.work)
    return CarryPlacementFailure{Error::kWorkLimit, {}};
  if (actual.first_allocations != placement.first_allocations ||
      actual.restores != placement.restores || actual.entries != placement.entries)
    return CarryPlacementFailure{Error::kOwner, {}};
  return actual.work + comparisons;
}
}  // namespace abcd::source
