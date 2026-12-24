// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include "abcd/native/control_layout.h"
namespace abcd::native {
// Decode reachable words once. Only joins and block entries need snapshots.
template <class Graph>
struct FlowStorage {
  Graph graph;
  std::vector<std::size_t> calls;
  std::uint32_t stack_indices = 0;
  bool has_register_targets = false;
  bool has_register_jumps = false;
  bool has_exit = false;
  std::size_t leaders = 1;
  std::size_t instructions = 0;
};
using Flow = FlowStorage<std::vector<Point>>;

// Only materialize proven values for the actual indexed stack reads.
// Instruction positions, not register numbers, distinguish repeated uses.
struct StackIndexFacts {
  struct Read {
    std::size_t instruction;
    std::uint64_t value;
  };
  std::vector<Read> reads;
  std::optional<std::uint64_t> At(std::size_t instruction) const;
};
StackIndexFacts ProveStackIndices(const Flow& flow, const RegisterRoles& roles);
struct FunctionBase {
  std::size_t index;
};
using CodeBase =
    std::variant<std::monostate, artifact::VirtualAddress, FunctionBase>;
std::optional<Failure> DecodeFlow(
    artifact::Bytes code, Decoder decode, Flow& flow, CodeBase base = {},
    std::span<const artifact::DirectCallFixup> fixups = {},
    std::span<const artifact::DataRange> embedded_data = {});

namespace detail {
template <class Graph>
std::optional<Failure> ProveRegisterTargets(FlowStorage<Graph>& flow,
                                            std::uint64_t start,
                                            const CodeBase& base,
                                            artifact::Bytes code,
                                            const Target& target);

// Extend only the newly reachable portion. Existing instruction slots never
// move. Record splits so the original fallthrough is not lost at a new join.
template <class Graph>
std::optional<Failure> ExtendFlow(artifact::Bytes code, Decoder decode,
                                  FlowStorage<Graph>& flow,
                                  const CodeBase& base, std::size_t first,
                                  std::vector<std::size_t>* splits);

// One block worklist for all forward proofs. A state's join must only
// withdraw facts and a failed transfer must remain invalid after withdrawal.
template <bool Growing = false, class State, class Join, class Transfer,
          class Graph>
std::optional<Failure> Propagate(const FlowStorage<Graph>& flow, State initial,
                                 Join join, Transfer transfer,
                                 artifact::Stage stage,
                                 std::vector<std::size_t>* splits = nullptr) {
  struct Entry {
    std::optional<State> state;
    bool queued = false;
  };
  std::vector<Entry> entries(flow.leaders);
  std::vector<std::size_t> pending{0};
  entries[0] = {std::move(initial), true};
  auto enqueue = [&](std::size_t index,
                     const State& state) -> std::optional<Failure> {
    auto& dest = entries[flow.graph[index].leader];
    if (dest.state) {
      const auto change = join(*dest.state, state);
      if (!change.failure.empty())
        return Failure{flow.graph[index].Word(index) * 4, change.failure,
                       stage};
      if (!change.changed) return {};
    } else
      dest.state = state;
    if (!dest.queued) {
      pending.push_back(index);
      dest.queued = true;
    }
    return {};
  };
  while (!pending.empty()) {
    auto i = pending.back();
    pending.pop_back();
    auto& entry = entries[flow.graph[i].leader];
    entry.queued = false;
    auto state = *entry.state;
    for (;; ++i) {
      const auto& point = flow.graph[i];
      const auto& operation = *point.operation;
      if (auto reason = transfer(i, operation, state); !reason.empty())
        return Failure{point.Word(i) * 4, reason, stage};
      if constexpr (Growing) {
        if (entries.size() < flow.leaders) {
          const auto old = entries.size();
          entries.resize(flow.leaders);
          for (auto split : *splits) {
            // Multiple splits in one extension share the original predecessor.
            auto head = split;
            do {
              --head;
            } while (head && (!flow.graph[head].leader ||
                              flow.graph[head].leader >= old));
            auto& predecessor = entries[flow.graph[head].leader];
            if (predecessor.state && !predecessor.queued) {
              pending.push_back(head);
              predecessor.queued = true;
            }
          }
          splits->clear();
        }
      }
      if (operation.op == Op::kReturn || operation.op == Op::kTailCall) break;
      if (Branch(operation.op)) {
        if (auto failure = enqueue(point.target, state)) return *failure;
        if (operation.op == Op::kBranch) break;
      }
      if (flow.graph[i + 1].leader) {
        if (auto failure = enqueue(i + 1, state)) return *failure;
        break;
      }
    }
  }
  return {};
}
template <class Policy>
Result Solve(const Flow& flow, const Target& target, bool& private_writes) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  const auto indices = flow.stack_indices
                           ? ProveStackIndices(flow, target.roles)
                           : StackIndexFacts{};
  auto transfer = [&](std::size_t i, const Operation& op,
                      typename Policy::State& state) {
    const auto index =
        op.memory.stack && op.memory.Indexed() ? indices.At(i) : std::nullopt;
    return Policy::Transfer(op, target.roles, state, &private_writes,
                            target.data_order, index);
  };
  if (auto failure = Propagate(flow, Policy::Entry(), Policy::Join, transfer,
                               artifact::Stage::kCallingConvention))
    return *failure;
  const auto layout = PlanControl(flow.graph);
  return target.render(
      {flow.graph, layout, flow.instructions, target.data_order});
}
}  // namespace detail

template <class Policy>
Result Recover(artifact::Bytes code, const Target& target) {
  Flow flow;
  if (auto failure = DecodeFlow(code, target.decode, flow)) return *failure;
  if (flow.has_register_jumps)
    return Failure{0, "unproven_register_target", artifact::Stage::kControl};
  if (!flow.calls.empty())
    return Failure{flow.calls.front() * 4, "unresolved_call",
                   artifact::Stage::kControl};
  bool private_writes = true;
  return detail::Solve<Policy>(flow, target, private_writes);
}

// Owned by a single backend with a fixed image, decoder and calling convention.
enum class AddressModel { kSections, kFixed, kRebased };
// Recover only closed, disjoint instruction ranges rooted in a known entry.
std::vector<artifact::Function> DiscoverFunctions(
    std::span<const artifact::CodeWindow> windows, std::uint64_t entry,
    const Target& target, AddressModel model);

class CallIndex {
 public:
  using Solver = Result (*)(const Flow&, const Target&, bool&);
  CallIndex(std::span<const artifact::Function> functions, AddressModel model,
            Target target, Solver solve);
  Result Recover(std::size_t index) const;

 private:
  // Domain zero denotes linked virtual addresses. Section IDs are nonzero.
  using Location = std::pair<std::uint32_t, std::uint64_t>;
  struct AddressEntry {
    Location location;
    std::size_t index;
    bool ambiguous = false;
  };
  enum class Summary : unsigned char { kUnknown, kPrivate, kUnproven };
  std::span<const artifact::Function> functions_;
  AddressModel model_;
  Target target_;
  Solver solve_;
  std::vector<AddressEntry> addresses_;
  std::unique_ptr<std::atomic<Summary>[]> summaries_;
  std::optional<Failure> Resolve(std::size_t index, Flow& flow) const;
};
}  // namespace abcd::native
