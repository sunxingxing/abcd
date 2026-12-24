// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include "abcd/native/operation.h"
namespace abcd::native {
// Decode reachable words once. Only joins and block entries need snapshots.
struct Flow {
  std::vector<Point> graph;
  std::vector<std::size_t> calls;
  std::uint32_t stack_indices = 0;
  std::size_t leaders = 1;
  std::size_t instructions = 0;
};
struct FunctionBase {
  std::size_t index;
};
using CodeBase =
    std::variant<std::monostate, artifact::VirtualAddress, FunctionBase>;
std::optional<Failure> DecodeFlow(
    artifact::Bytes code, Decoder decode, Flow& flow, CodeBase base = {},
    std::span<const artifact::DirectCallFixup> fixups = {});

namespace detail {
template <class Policy>
Result Solve(const Flow& flow, const Target& target, bool& private_writes) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  using State = typename Policy::State;
  struct Entry {
    std::optional<State> state;
    bool queued = false;
  };
  std::vector<Entry> entries(flow.leaders);
  std::vector<std::size_t> pending{0};
  entries[0] = {Policy::Entry(flow.stack_indices), true};
  auto enqueue = [&](std::size_t index,
                     const State& state) -> std::optional<Failure> {
    auto& dest = entries[flow.graph[index].leader];
    if (dest.state) {
      const auto change = Policy::Join(*dest.state, state);
      if (!change.failure.empty())
        return Failure{index * 4, change.failure,
                       artifact::Stage::kCallingConvention};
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
      if (auto reason =
              Policy::Transfer(operation, target.roles, state, &private_writes);
          !reason.empty())
        return Failure{i * 4, reason, artifact::Stage::kCallingConvention};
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
  return target.render(flow.graph, flow.instructions, target.data_order);
}
}  // namespace detail

template <class Policy>
Result Recover(artifact::Bytes code, const Target& target) {
  Flow flow;
  if (auto failure = DecodeFlow(code, target.decode, flow)) return *failure;
  if (!flow.calls.empty())
    return Failure{flow.calls.front() * 4, "unresolved_call",
                   artifact::Stage::kControl};
  bool private_writes = true;
  return detail::Solve<Policy>(flow, target, private_writes);
}

// Owned by a single backend with a fixed image, decoder and calling convention.
enum class AddressModel { kSections, kFixed, kRebased };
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
