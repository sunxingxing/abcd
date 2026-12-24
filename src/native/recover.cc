// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

namespace abcd::native {
bool Branch(Op op) {
  return op == Op::kBranch || op == Op::kZero || op == Op::kNonzero ||
         op == Op::kBitClear || op == Op::kBitSet || op == Op::kConditional;
}

Decoded DecodeWord(artifact::Bytes code, std::size_t at, Decoder decode) {
  if (at > code.size() || code.size() - at < 4)
    return Failure{at, "instruction_extent", artifact::Stage::kControl};
  std::uint32_t word = 0;
  for (unsigned j = 0; j < 4; ++j)
    word |= std::uint32_t{code[at + j]} << (8 * j);
  return decode(word, at);
}

std::optional<Failure> DecodeFlow(artifact::Bytes code, Decoder decode,
                                  Flow& flow, CodeBase base) {
  if (code.empty() || code.size() % 4)
    return Failure{0, "instruction_extent", artifact::Stage::kControl};
  auto& graph = flow.graph;
  graph.resize(code.size() / 4);
  auto mark = [&](std::size_t i) {
    if (i && !graph[i].leader) graph[i].leader = flow.leaders++;
  };
  std::vector<std::size_t> work{0};
  bool has_return = false;
  while (!work.empty()) {
    const auto i = work.back();
    work.pop_back();
    auto& point = graph[i];
    if (point.operation) continue;
    const auto at = i * 4;
    const auto decoded = DecodeWord(code, at, decode);
    if (auto* failure = std::get_if<Failure>(&decoded)) return *failure;
    auto& o = point.operation.emplace(std::get<Operation>(decoded));
    if (o.op == Op::kRelativeAddress || o.op == Op::kRelativeLoad) {
      if (o.distance >= 64)
        return Failure{at, "invalid_pc_address", artifact::Stage::kControl};
      if (auto* address = std::get_if<artifact::VirtualAddress>(&base)) {
        if (at > UINT64_MAX - address->value)
          return Failure{at, "invalid_pc_address", artifact::Stage::kControl};
        const auto mask = UINT64_MAX << o.distance;
        o.value = ((address->value + at) & mask) +
                  static_cast<std::uint64_t>(o.displacement);
        if (o.op == Op::kRelativeAddress) o.op = Op::kConstant;
        o.distance = 0;
        o.displacement = 0;
      } else if (auto* function = std::get_if<FunctionBase>(&base)) {
        o.symbolic_pc = true;
        o.value = function->index;
      } else {
        return Failure{at, "unverified_pc_address", artifact::Stage::kControl};
      }
      if (o.op == Op::kRelativeLoad) o.op = Op::kLoad;
    }
    ++flow.instructions;
    if (o.memory.stack && o.memory.Indexed() && o.right < 32)
      flow.stack_indices |= std::uint32_t{1} << o.right;
    if (o.op == Op::kCall) flow.calls.push_back(i);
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

      mark(point.target);
      work.push_back(point.target);
      if (o.op == Op::kBranch) continue;
    }
    if (i + 1 == graph.size())
      return Failure{at, "fallthrough_outside", artifact::Stage::kControl};
    if (Branch(o.op)) mark(i + 1);
    work.push_back(i + 1);
  }
  if (!has_return)
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  return {};
}
}  // namespace abcd::native
