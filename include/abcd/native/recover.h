// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <vector>

#include "abcd/native/operation.h"
namespace abcd::native {
// Exact validation only: a successful join must leave the transfer unchanged.
// Seed the entry before scheduling, including for backedges to instruction
// zero.
template <class Policy>
Result Recover(artifact::Bytes code, const Target& target) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  if (code.empty() || code.size() % 4)
    return Failure{0, "instruction_extent", artifact::Stage::kControl};
  std::vector<Point> graph(code.size() / 4);
  std::vector<std::size_t> work{0};
  using State = typename Policy::State;
  std::vector<std::optional<State>> entries(graph.size());
  entries[0] = Policy::Entry();
  auto enqueue = [&](std::size_t index, const State& state) {
    auto& incoming = entries[index];
    if (incoming) return Policy::Join(*incoming, state);
    incoming = state;
    work.push_back(index);
    return std::string_view{};
  };
  std::size_t count = 0;
  bool has_return = false;
  while (!work.empty()) {
    auto i = work.back();
    work.pop_back();
    auto& point = graph[i];
    auto state = *entries[i];
    const auto at = i * 4;
    const auto decoded = DecodeWord(code, at, target.decode);
    if (auto* failure = std::get_if<Failure>(&decoded)) return *failure;
    auto& o = point.operation.emplace(std::get<Operation>(decoded));
    if (auto reason = Policy::Transfer(o, target.roles, state); !reason.empty())
      return Failure{at, reason, artifact::Stage::kCallingConvention};
    ++count;
    if (o.op == Op::kReturn) {
      has_return = true;
      continue;
    }
    if (Branch(o.op)) {
      if (o.displacement % 4)
        return Failure{at, "misaligned_target", artifact::Stage::kControl};
      const auto delta = o.displacement / 4;
      if ((delta < 0 && static_cast<std::uint64_t>(-delta) > i) ||
          (delta >= 0 && static_cast<std::uint64_t>(delta) >= graph.size() - i))
        return Failure{at, "external_target", artifact::Stage::kControl};
      point.target = delta < 0 ? i - static_cast<std::size_t>(-delta)
                               : i + static_cast<std::size_t>(delta);
      graph[point.target].label = true;
      if (auto reason = enqueue(point.target, state); !reason.empty())
        return Failure{point.target * 4, reason,
                       artifact::Stage::kCallingConvention};
      if (o.op == Op::kBranch) continue;
    }
    if (i + 1 == graph.size())
      return Failure{at, "fallthrough_outside", artifact::Stage::kControl};
    if (auto reason = enqueue(i + 1, state); !reason.empty())
      return Failure{(i + 1) * 4, reason, artifact::Stage::kCallingConvention};
  }
  if (!has_return)
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  return target.render(graph, count, target.data_order);
}
}  // namespace abcd::native
