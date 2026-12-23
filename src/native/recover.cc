// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "abcd/native/operation.h"

namespace abcd::native {
bool Branch(Op op) {
  return op == Op::kBranch || op == Op::kZero || op == Op::kNonzero ||
         op == Op::kBitClear || op == Op::kBitSet || op == Op::kConditional;
}

Result Recover(artifact::Bytes code, const Target& target) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  if (code.empty() || code.size() % 4)
    return Failure{0, "instruction_extent", artifact::Stage::kControl};
  std::vector<Point> graph(code.size() / 4);
  std::vector<std::size_t> work{0};
  std::size_t count = 0;
  bool has_return = false;
  while (!work.empty()) {
    auto i = work.back();
    work.pop_back();
    auto& point = graph[i];
    if (point.operation) continue;
    const auto at = i * 4;
    std::uint32_t word = 0;
    for (unsigned j = 0; j < 4; ++j)
      word |= std::uint32_t{code[at + j]} << (8 * j);
    const auto decoded = target.decode(word, at);
    if (auto* failure = std::get_if<Failure>(&decoded)) return *failure;
    auto& o = point.operation.emplace(std::get<Operation>(decoded));
    if (auto reason = target.validate(o, target.roles); !reason.empty())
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
      work.push_back(point.target);
      if (o.op == Op::kBranch) continue;
    }
    if (i + 1 == graph.size())
      return Failure{at, "fallthrough_outside", artifact::Stage::kControl};
    work.push_back(i + 1);
  }
  if (!has_return)
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  return target.render(graph, count);
}
}  // namespace abcd::native
