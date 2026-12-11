// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "value_phi.h"

#include <algorithm>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>
#include <tuple>

#include "idf_scratch.h"
#include "value_edits.h"
#include "value_phi_equations.h"

namespace abcd::analysis {
namespace {
using Error = ValueSimplifyError;
class PhiQuota {
 public:
  explicit PhiQuota(SemanticBudget budget) : initial_(budget), remaining_(budget) {}
  void Work(std::size_t count = 1) {
    if (count > remaining_.work) throw Error::kWorkLimit;
    remaining_.work -= count;
  }
  template <typename T> void Reserve(std::vector<T>& items, std::size_t count) {
    if (count > std::numeric_limits<std::uint32_t>::max() ||
        count > remaining_.bytes / sizeof(T)) throw Error::kResourceLimit;
    remaining_.bytes -= count * sizeof(T);
    items.reserve(count);
    const auto extra = items.capacity() - count;
    if (extra > remaining_.bytes / sizeof(T)) throw Error::kResourceLimit;
    remaining_.bytes -= extra * sizeof(T);
  }
  std::uint64_t RemainingWork() const { return remaining_.work; }
  std::size_t RemainingBytes() const { return remaining_.bytes; }
  std::size_t UsedBytes() const { return initial_.bytes - remaining_.bytes; }
 private:
  SemanticBudget initial_, remaining_;
};
struct IdentityNode {
  std::optional<std::uint32_t> index;
  std::uint32_t low = 0;
  bool active = false;
  std::optional<ValueId> component;  // Root value gives a stable component ID.
};
struct IdentityFrame {
  ValueId value;
  std::optional<UseId> next;
};

enum class IdentityDomain : std::uint8_t { kPhis, kCopiesAndPhis };
class ValueIdentityIndex {
 public:
  ValueIdentityIndex(const ValueProgram& graph, PhiQuota& quota, IdentityDomain domain)
      : graph_(graph), domain_(domain), quota_(quota) {}
  ValueIdentities Run(ValueIdentityMode mode = ValueIdentityMode::kComponents) {
    const auto sized = [&](auto& items, std::size_t size) {
      quota_.Reserve(items, size);
      quota_.Work(size);
      items.resize(size);
    };
    const auto count = graph_.values.size();
    if (graph_.uses.size() > std::numeric_limits<std::uint32_t>::max()) throw Error::kResourceLimit;
    sized(canonical_, count);
    IndexEquations(/*seed_roots=*/true);
    // Without any copy or phi equation, each value is already canonical.
    // Allocate edge links and Tarjan scratch only for an actual identity solve.
    if (equations_.empty()) return {std::move(canonical_), 0, quota_.UsedBytes(), 0};
    sized(nodes_, count);
    sized(head_, count);
    sized(next_, graph_.uses.size());
    quota_.Reserve(frames_, count);
    quota_.Reserve(active_, count);
    quota_.Reserve(members_, count);
    for (std::size_t i = 0; i < graph_.uses.size(); ++i) {
      quota_.Work();
      const auto owner = EquationOwner(graph_.uses[i]);
      if (!owner) continue;
      next_[i] = head_[owner->value];
      head_[owner->value] = UseId{static_cast<std::uint32_t>(i)};
    }
    // Iterative Tarjan over actual phi/copy equations and their input identities.
    // SCCs finish in dependency order: no repeated global phi-input rescans.
    // See docs/design/algorithms.md; each vertex/edge is visited O(1) times.
    for (std::size_t i = 0; i < count; ++i) {
      quota_.Work();
      const ValueId value{static_cast<std::uint32_t>(i)};
      if (!IsEquation(value) || nodes_[i].index) continue;
      Discover(value);
      while (!frames_.empty()) {
        quota_.Work();
        auto& frame = frames_.back();
        const auto current = frame.value;
        auto& node = nodes_[current.value];
        if (frame.next) {
          const auto use = *frame.next;
          frame.next = next_[use.value];
          const auto* input = std::get_if<ValueId>(&graph_.uses[use.value].operand);
          if (!input) continue;
          const auto target = *input;
          if (!IsEquation(target)) continue;
          const auto& dependency = nodes_[target.value];
          if (!dependency.index) Discover(target);
          else if (dependency.active) node.low = std::min(node.low, *dependency.index);
          continue;
        }
        frames_.pop_back();
        if (node.low == *node.index) Collapse(current);
        if (!frames_.empty()) {
          auto& parent = nodes_[frames_.back().value.value];
          parent.low = std::min(parent.low, node.low);
        }
      }
    }
    const auto refinement_bytes = mode == ValueIdentityMode::kTrivialEquations && mixed_
        ? RefineTrivialEquations(canonical_) : 0;
    return {std::move(canonical_), stats_.collapsed_values, quota_.UsedBytes() + refinement_bytes, 0};
  }

  ValueIdentities Refine(std::span<const ValueId> components) {
    const auto count = graph_.values.size();
    if (components.size() != count) throw Error::kInvalidGraph;
    if (graph_.uses.size() > std::numeric_limits<std::uint32_t>::max()) throw Error::kResourceLimit;
    quota_.Reserve(canonical_, count);
    quota_.Work(count);
    for (const auto id : components) {
      if (id.value >= count || components[id.value] != id) throw Error::kInvalidGraph;
      canonical_.push_back(id);
    }
    const auto bytes = RefineEquations(canonical_);
    return {std::move(canonical_), stats_.collapsed_values, quota_.UsedBytes() + bytes, 0};
  }

  std::size_t RefineEquations(std::span<ValueId> canonical) {
    IndexEquations(/*seed_roots=*/false);
    return equations_.empty() ? 0 : RefineTrivialEquations(canonical);
  }

 private:
  void IndexEquations(bool seed_roots) {
    const auto count = graph_.values.size();
    const auto equation = [&](std::size_t value) {
      if (equations_.empty()) {
        quota_.Reserve(equations_, count);
        quota_.Work(count);
        equations_.resize(count);
      }
      equations_[value] = 1;
    };
    for (std::size_t i = 0; i < count; ++i) {
      quota_.Work();
      if (seed_roots) canonical_[i] = ValueId{static_cast<std::uint32_t>(i)};
      const auto& value = graph_.values[i];
      if (value.life != ValueLife::kLive) continue;
      if (std::holds_alternative<PhiDefinition>(value.origin)) {
        equation(i);
        continue;
      }
      if (domain_ == IdentityDomain::kPhis) continue;
      const auto* origin = std::get_if<OpResult>(&value.origin);
      if (!origin) continue;
      const auto& op = graph_.ops[origin->op.value];
      const bool spread = std::holds_alternative<ValueCopyProperties>(op.operation);
      if (op.life != ValueLife::kLive ||
          !(spread || (std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op))) ||
          op.result != ValueId{static_cast<std::uint32_t>(i)} || op.use_count != (spread ? 2U : 1U))
        continue;
      const auto& use = graph_.uses[op.first_use.value];
      const auto* source = std::get_if<ValueId>(&use.operand);
      if (!source || use.role != (spread ? OperandRole::kBase : OperandRole::kInput) ||
          use.purpose != ReadPurpose::kOperand)
        continue;
      // CopyDataProperties returns its target only on normal Commit. This is
      // a value equation, never a pure-operation/elision certificate. Do not
      // replace an independently refined result with a broader base domain.
      if (spread && graph_.values[source->value].domain.Join(value.domain) != value.domain)
        continue;
      equation(i);
    }
  }
  std::optional<ValueId> EquationOwner(const OperandUse& use) const {
    if (use.life != ValueLife::kLive || equations_.empty()) return {};
    if (const auto* phi = std::get_if<ValueId>(&use.owner))
      return IsEquation(*phi) ? std::optional{*phi} : std::nullopt;
    const auto& op = graph_.ops[std::get<OpId>(use.owner).value];
    if (!op.result || !IsEquation(*op.result) ||
        (std::holds_alternative<ValueCopyProperties>(op.operation) && use.role != OperandRole::kBase)) return {};
    return op.result;
  }
  bool IsEquation(ValueId value) const { return equations_[value.value] != 0; }
  void Discover(ValueId value) {
    auto& node = nodes_[value.value];
    node.index = next_index_++;
    node.low = *node.index;
    node.active = true;
    active_.push_back(value);
    frames_.push_back({value, head_[value.value]});
  }
  void Collapse(ValueId root) {
    members_.clear();
    do {
      quota_.Work();
      const auto value = active_.back();
      active_.pop_back();
      nodes_[value.value].active = false;
      nodes_[value.value].component = root;
      members_.push_back(value);
    } while (members_.back() != root);
    std::optional<ValueId> external;
    bool unique = true;
    for (const auto member : members_) {
      quota_.Work();
      for (auto use = head_[member.value]; use; use = next_[use->value]) {
        quota_.Work();
        const auto* operand = std::get_if<ValueId>(&graph_.uses[use->value].operand);
        if (!operand) { unique = false; continue; }
        const auto input = *operand;
        if (nodes_[input.value].component == root) continue;
        const auto value = canonical_[input.value];
        if (external && *external != value) unique = false;
        else external = value;
      }
    }
    if (!unique || !external) {
      mixed_ |= members_.size() > 1;
      return;
    }
    const auto domain = graph_.values[external->value].domain;
    if (domain.IsEmpty()) return;
    for (const auto member : members_) {
      quota_.Work();
      const auto admitted = graph_.values[member.value].domain;
      if (domain.Join(admitted) != admitted) return;
    }
    for (const auto member : members_) {
      quota_.Work();
      canonical_[member.value] = *external;
      ++stats_.collapsed_values;
    }
  }
  std::size_t RefineTrivialEquations(std::span<ValueId> canonical) {
    // Unanimous phi inputs (Braun et al., CC 2013, section 2.2) can survive
    // the SCC pass when other members have multiple independent anchors.
    // Index distinct operand classes by consumer. Merge small-to-large so an
    // incidence moves at most O(log V) times, even inside one large cycle.
    detail::IdfScratch scratch(quota_.RemainingBytes());
    struct Class {
      ValueId parent, identity;
      std::uint32_t size = 0;
    };
    struct Equation {
      // XOR gives the remaining dependency in O(1) when count reaches one.
      std::uint32_t count = 0, input_xor = 0;
      bool all_value_inputs = true;
    };
    struct Input {
      ValueId dependency, owner;
      auto operator<=>(const Input&) const = default;
    };
    const auto compare = [&](const Input& a, const Input& b) { quota_.Work(); return a < b; };
    std::pmr::set<Input, decltype(compare)> inputs(compare, &scratch);
    const auto count = canonical.size();
    quota_.Work(count);
    std::pmr::vector<Class> classes(count, {}, &scratch);
    std::pmr::vector<Equation> equations(count, {}, &scratch);
    std::pmr::vector<ValueId> ready(&scratch);
    for (std::uint32_t i = 0; i < count; ++i) {
      quota_.Work();
      classes[i].parent = canonical[i];
      classes[i].identity = ValueId{i};
      ++classes[canonical[i].value].size;
    }
    const auto root = [&](ValueId id) {
      quota_.Work();
      while (classes[id.value].parent != id) {
        quota_.Work();
        auto& parent = classes[id.value].parent;
        parent = classes[parent.value].parent;
        id = parent;
      }
      return id;
    };
    const auto add = [&](ValueId owner, ValueId input) {
      auto& eq = equations[owner.value];
      ++eq.count;
      eq.input_xor ^= input.value;
    };
    const auto drop = [&](ValueId owner, ValueId input) {
      auto& eq = equations[owner.value];
      --eq.count;
      eq.input_xor ^= input.value;
    };
    const auto enqueue = [&](ValueId owner) {
      const auto& eq = equations[owner.value];
      if (eq.count == 1 && eq.all_value_inputs) ready.push_back(owner);
    };
    const auto index_input = [&](ValueId owner, const OperandUse& use) {
      const auto* operand = std::get_if<ValueId>(&use.operand);
      if (!operand) {
        equations[owner.value].all_value_inputs = false;
        return;
      }
      const auto input = canonical[operand->value];
      if (input != owner && inputs.insert({input, owner}).second) add(owner, input);
    };
    if (head_.empty()) {
      // Borrowed components carry no per-use lists. Index their remaining
      // equations directly from existing use owners instead of rebuilding SCCs.
      for (const auto& use : graph_.uses) {
        quota_.Work();
        const auto owner = EquationOwner(use);
        if (owner && canonical[owner->value] == *owner) index_input(*owner, use);
      }
      for (std::uint32_t i = 0; i < count; ++i) {
        quota_.Work(); enqueue(ValueId{i});
      }
    } else {
      // During the original solve the owner lists are already available.
      for (std::uint32_t i = 0; i < count; ++i) {
        quota_.Work();
        const ValueId owner{i};
        if (canonical[i] != owner || !IsEquation(owner)) continue;
        for (auto use = head_[i]; use; use = next_[use->value]) {
          quota_.Work(); index_input(owner, graph_.uses[use->value]);
        }
        enqueue(owner);
      }
    }
    for (std::size_t i = 0; i < ready.size(); ++i) {
      quota_.Work();
      const auto owner = ready[i];
      auto from = root(owner);
      const auto& eq = equations[owner.value];
      if (classes[from.value].identity != owner || eq.count != 1) continue;
      auto to = root(ValueId{eq.input_xor});
      if (from == to) continue;
      const auto identity = classes[to.value].identity;
      const auto domain = graph_.values[identity.value].domain;
      const auto admitted = graph_.values[owner.value].domain;
      if (domain.IsEmpty() || domain.Join(admitted) != admitted) continue;
      if (classes[from.value].size > classes[to.value].size) std::swap(from, to);
      classes[from.value].parent = to;
      classes[to.value].identity = identity;
      classes[to.value].size += classes[from.value].size;
      // The representative's own equation can now reference itself through
      // the merged class. Self edges give no independent anchor.
      if (inputs.erase({to, identity})) { drop(identity, to); enqueue(identity); }
      for (auto at = inputs.lower_bound({from, ValueId{0}});
           at != inputs.end() && at->dependency == from;) {
        quota_.Work();
        auto node = inputs.extract(at++);
        const auto user = node.value().owner;
        if (classes[root(user).value].identity != user) continue;
        const auto previous = equations[user.value].count;
        drop(user, from);
        node.value().dependency = to;
        if (user != identity && inputs.insert(std::move(node)).inserted) add(user, to);
        if (previous != equations[user.value].count) enqueue(user);
      }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto identity = classes[root(ValueId{i}).value].identity;
      if (canonical[i] == ValueId{i} && identity != ValueId{i}) ++stats_.collapsed_values;
      canonical[i] = identity;
    }
    return scratch.Peak();
  }
  const ValueProgram& graph_;
  IdentityDomain domain_;
  std::vector<std::uint8_t> equations_;
  PhiQuota& quota_;
  PhiSimplifyStats stats_;
  bool mixed_ = false;
  std::uint32_t next_index_ = 0;
  std::vector<IdentityNode> nodes_;
  std::vector<ValueId> canonical_;
  std::vector<std::optional<UseId>> head_, next_;
  std::vector<IdentityFrame> frames_;
  std::vector<ValueId> active_, members_;
};
// Phis in one block observe the same incoming edge and activation. Sort by
// the complete equation after trivial aliases, including the edge identities.
// Equal-count rows cost O(inputs log(phis + 1)); no per-block pairwise search.
std::size_t CoalescePhiEquations(const ValueProgram& graph, std::span<ValueId> representatives,
    PhiQuota& quota, std::span<std::uint8_t> joined = {}) {
  bool shared_block = false;
  {
    PhiQuota screening({quota.RemainingBytes(), quota.RemainingWork()});
    std::vector<std::uint8_t> seen;
    for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
      screening.Work();
      const auto& value = graph.values[i];
      const auto* phi = std::get_if<PhiDefinition>(&value.origin);
      if (!phi || value.life != ValueLife::kLive || representatives[i] != ValueId{i}) continue;
      if (seen.empty()) {
        screening.Reserve(seen, graph.blocks.size());
        screening.Work(graph.blocks.size()); seen.resize(graph.blocks.size());
      }
      if (seen[phi->block.value]) { shared_block = true; break; }
      seen[phi->block.value] = 1;
    }
    quota.Work(quota.RemainingWork() - screening.RemainingWork());
  }
  if (!shared_block) return 0;
  auto indexed = IndexPhiEquationInputs(graph, {quota.RemainingBytes(), quota.RemainingWork()});
  if (const auto* error = std::get_if<Error>(&indexed)) throw *error;
  const auto& equations = std::get<PhiEquationInputs>(indexed);
  quota.Work(equations.work);
  if (equations.inputs.empty()) return 0;
  std::vector<ValueId> phis;
  // Admission includes the live index while the sorted row table is owned.
  if (equations.allocated_bytes > quota.RemainingBytes()) throw Error::kResourceLimit;
  PhiQuota sorting({quota.RemainingBytes() - equations.allocated_bytes, quota.RemainingWork()});
  sorting.Reserve(phis, equations.ranges.size());
  for (std::uint32_t i = 0; i < equations.ranges.size(); ++i) {
    sorting.Work();
    if (equations.ranges[i].count && representatives[i] == ValueId{i}) phis.push_back({i});
  }
  const auto compare = [&](ValueId a, ValueId b) {
    sorting.Work();
    const auto left = equations.ranges[a.value], right = equations.ranges[b.value];
    const auto a_group = std::pair{std::get<PhiDefinition>(graph.values[a.value].origin).block, left.count};
    const auto b_group = std::pair{std::get<PhiDefinition>(graph.values[b.value].origin).block, right.count};
    if (a_group != b_group) return a_group <=> b_group;
    for (std::size_t i = 0; i < left.count; ++i) {
      sorting.Work();
      const auto& x = equations.inputs[left.first + i];
      const auto& y = equations.inputs[right.first + i];
      if (x.edge != y.edge) return x.edge <=> y.edge;
      const auto x_value = PhiOperandKey(graph.uses[x.use.value].operand, representatives);
      const auto y_value = PhiOperandKey(graph.uses[y.use.value].operand, representatives);
      if (x_value != y_value) return x_value <=> y_value;
    }
    return std::strong_ordering::equal;
  };
  std::sort(phis.begin(), phis.end(), [&](ValueId a, ValueId b) {
    const auto order = compare(a, b);
    return order == 0 ? a < b : order < 0;
  });
  std::vector<std::pair<ValueId, ValueId>> substitutions;
  sorting.Reserve(substitutions, phis.size());
  for (std::size_t i = 0; i < phis.size();) {
    const auto leader = phis[i++];
    const auto domain = graph.values[leader.value].domain;
    while (i < phis.size() && compare(leader, phis[i]) == 0) {
      const auto phi = phis[i++];
      const auto target = graph.values[phi.value].domain;
      if (!domain.IsEmpty() && domain.Join(target) == target) substitutions.push_back({phi, leader});
    }
  }
  // Do not change the representative operands while comparing signatures.
  for (const auto& [phi, leader] : substitutions) {
    sorting.Work();
    representatives[phi.value] = leader;
    if (!joined.empty()) joined[leader.value] = 1;
  }
  for (auto& value : representatives) { sorting.Work(); value = representatives[value.value]; }
  quota.Work(quota.RemainingWork() - sorting.RemainingWork());
  return substitutions.size();
}
}  // namespace

std::pair<std::size_t, std::uint64_t> PhiOperandKey(const ValueOperand& operand,
    std::span<const ValueId> representatives) {
  const auto bits = std::visit([&](const auto& value) -> std::uint64_t {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, ValueId>) return representatives[value.value].value;
    else if constexpr (std::is_same_v<T, SpecialValue>) return static_cast<std::uint64_t>(value);
    else return static_cast<std::uint64_t>(value.value);
  }, operand);
  return {operand.index(), bits};
}

std::variant<PhiEquationInputs, ValueSimplifyError> IndexPhiEquationInputs(
    const ValueProgram& graph, SemanticBudget budget) {
  try {
    PhiQuota quota(budget);
    PhiEquationInputs result;
    std::size_t count = 0;
    const auto is_input = [](const auto& use) {
      return use.life == ValueLife::kLive && std::holds_alternative<ValueId>(use.owner);
    };
    for (const auto& use : graph.uses) { quota.Work(); count += is_input(use); }
    if (count) {
      quota.Reserve(result.inputs, count);
      quota.Reserve(result.ranges, graph.values.size());
      quota.Work(graph.values.size()); result.ranges.resize(graph.values.size());
      for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
        quota.Work(); const auto& use = graph.uses[i];
        if (!is_input(use)) continue;
        if (!use.incoming) throw Error::kInvalidGraph;
        const auto* edge = std::get_if<EdgeId>(&*use.incoming);
        result.inputs.push_back({std::get<ValueId>(use.owner), edge ? std::optional{*edge} : std::nullopt, {i}});
      }
      std::sort(result.inputs.begin(), result.inputs.end(), [&](const auto& a, const auto& b) {
        quota.Work(); return std::pair{a.phi, a.edge} < std::pair{b.phi, b.edge};
      });
      for (std::size_t i = 0; i < result.inputs.size(); ++i) {
        quota.Work(); auto& range = result.ranges[result.inputs[i].phi.value];
        if (!range.count) range.first = i;
        ++range.count;
      }
    }
    result.work = budget.work - quota.RemainingWork();
    result.allocated_bytes = quota.UsedBytes();
    return result;
  } catch (Error error) { return error; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<ValueIdentities, ValueSimplifyError> AnalyzeValueIdentities(
    const ValueProgram& graph, SemanticBudget budget, ValueIdentityMode mode) {
  try {
    PhiQuota quota{budget};
    auto result = ValueIdentityIndex(graph, quota, IdentityDomain::kCopiesAndPhis).Run(mode);
    result.work = budget.work - quota.RemainingWork();
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<ValueIdentities, ValueSimplifyError> RefineValueIdentities(
    const ValueProgram& graph, std::span<const ValueId> components, SemanticBudget budget) {
  try {
    PhiQuota quota{budget};
    auto result = ValueIdentityIndex(graph, quota, IdentityDomain::kCopiesAndPhis).Refine(components);
    result.work = budget.work - quota.RemainingWork();
    return result;
  } catch (Error error) { return error; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::uint64_t, ValueSimplifyError> CoalesceValuePhis(
    const ValueProgram& graph, std::span<ValueId> identities, std::span<std::uint8_t> joined,
    SemanticBudget budget) {
  try {
    if (identities.size() != graph.values.size() || joined.size() != identities.size()) return Error::kInvalidGraph;
    PhiQuota quota(budget);
    if (CoalescePhiEquations(graph, identities, quota, joined)) {
      // Equal parallel phis can make downstream equations unanimous. Close
      // those equations against the same flat map, without solving SCCs again.
      ValueIdentityIndex(graph, quota, IdentityDomain::kCopiesAndPhis).RefineEquations(identities);
    }
    return budget.work - quota.RemainingWork();
  } catch (Error error) { return error; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<PhiSimplifyStats, ValueSimplifyError> SimplifyPhis(
    ValueProgram& candidate, SemanticBudget budget,
    std::span<ValueId> representatives) {
  try {
    PhiQuota quota{budget};
    if (!representatives.empty() && representatives.size() != candidate.values.size())
      throw Error::kInvalidGraph;
    auto identities = ValueIdentityIndex(candidate, quota, IdentityDomain::kPhis).Run();
    PhiSimplifyStats result; result.collapsed_values = identities.collapsed_values;
    result.collapsed_values += CoalescePhiEquations(candidate, identities.canonical, quota);
    for (std::size_t i = 0; i < candidate.uses.size(); ++i) {
      quota.Work(); const auto& use = candidate.uses[i];
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (use.life != ValueLife::kLive || !value || identities.canonical[value->value] == *value) continue;
      if (ReplaceUse(candidate, UseId{static_cast<std::uint32_t>(i)}, identities.canonical[value->value]))
        throw Error::kInvalidGraph;
      ++result.replaced_uses;
    }
    for (auto& value : representatives) {
      quota.Work(); if (value.value >= identities.canonical.size()) throw Error::kInvalidGraph;
      value = identities.canonical[value.value];
    }
    result.work = budget.work - quota.RemainingWork();
    return result;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis
