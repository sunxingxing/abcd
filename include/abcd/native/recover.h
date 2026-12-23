// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <vector>

#include "abcd/native/operation.h"
namespace abcd::native {
// Decode reachable words once. Only joins and block entries need snapshots.
struct Flow {
  std::vector<Point> graph;
  std::size_t leaders = 1;
  std::size_t instructions = 0;
};
std::optional<Failure> DecodeFlow(artifact::Bytes code, Decoder decode,
                                  Flow& flow);

template <class Policy>
Result Recover(artifact::Bytes code, const Target& target) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  Flow flow;
  if (auto failure = DecodeFlow(code, target.decode, flow)) return *failure;
  using State = typename Policy::State;
  struct Entry {
    std::optional<State> state;
    bool queued = false;
  };
  std::vector<Entry> entries(flow.leaders);
  std::vector<std::size_t> pending{0};
  entries[0] = {Policy::Entry(), true};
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
      if (auto reason = Policy::Transfer(operation, target.roles, state);
          !reason.empty())
        return Failure{i * 4, reason, artifact::Stage::kCallingConvention};
      if (operation.op == Op::kReturn) break;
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
}  // namespace abcd::native
