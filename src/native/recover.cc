// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

#include <algorithm>
#include <map>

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

std::vector<artifact::Function> DiscoverFunctions(artifact::Bytes code,
                                                  std::uint64_t base,
                                                  std::uint64_t entry,
                                                  Decoder decode) {
  if (entry < base || entry % 4 || base % 4 ||
      code.size() > UINT64_MAX - base || entry - base >= code.size())
    return {};
  const auto root = static_cast<std::size_t>(entry - base);
  std::map<std::size_t, std::size_t> extents{{root, 0}};
  std::vector<std::size_t> seeds{root}, work;
  // One owner per reachable instruction. A call into the interior, shared
  // suffix or second entry invalidates the tentative partition as a whole.
  std::map<std::size_t, std::size_t> owners;
  while (!seeds.empty()) {
    const auto start = seeds.back();
    seeds.pop_back();
    work.push_back(start);
    std::size_t end = start, count = 0;
    bool returns = false;
    while (!work.empty()) {
      const auto at = work.back();
      work.pop_back();
      if (at < start || (at != start && extents.contains(at))) return {};
      const auto [it, fresh] = owners.emplace(at, start);
      if (!fresh) {
        if (it->second != start) return {};
        continue;
      }
      const auto instruction = DecodeWord(code, at, decode);
      const auto* op = std::get_if<Operation>(&instruction);
      if (!op || op->register_target) return {};
      end = std::max(end, at + 4);
      ++count;
      if (op->op == Op::kReturn) {
        returns = true;
        continue;
      }
      if (Branch(op->op) || op->op == Op::kCall) {
        const auto d = op->displacement;
        const auto magnitude = d < 0 ? 0 - std::uint64_t(d) : std::uint64_t(d);
        if (d % 4 || (d < 0 ? magnitude > at : magnitude >= code.size() - at))
          return {};
        const auto target =
            static_cast<std::size_t>(d < 0 ? at - magnitude : at + magnitude);
        if (op->op == Op::kCall) {
          if (extents.emplace(target, 0).second) seeds.push_back(target);
        } else {
          work.push_back(target);
          if (op->op == Op::kBranch) continue;
        }
      }
      work.push_back(at + 4);
    }
    if (!returns || end - start != count * 4) return {};
    extents[start] = end - start;
  }
  std::vector<artifact::Function> functions;
  functions.reserve(extents.size());
  for (const auto& [at, size] : extents) {
    const auto evidence = at == root ? artifact::Evidence::kEntry
                                     : artifact::Evidence::kDirectCall;
    functions.push_back({artifact::VirtualAddress{base + at},
                         evidence,
                         {},
                         code.subspan(at, size),
                         {}});
  }
  return functions;
}

std::optional<Failure> DecodeFlow(
    artifact::Bytes code, Decoder decode, Flow& flow, CodeBase base,
    std::span<const artifact::DirectCallFixup> fixups,
    std::span<const artifact::DataRange> embedded_data) {
  if (code.empty() || code.size() % 4)
    return Failure{0, "instruction_extent", artifact::Stage::kControl};
  auto& graph = flow.graph;
  graph.resize(code.size() / 4);
  // Mark even partial overlaps before any discovery. Late register targets
  // extend this same graph and must obey exactly the same boundaries.
  std::uint64_t previous_end = 0;
  for (const auto& range : embedded_data) {
    if (range.begin < previous_end || range.begin >= range.end ||
        range.end > code.size())
      return Failure{0, "invalid_data_range", artifact::Stage::kControl};
    previous_end = range.end;
    for (std::size_t i = range.begin / 4; i <= (range.end - 1) / 4; ++i)
      graph[i].overlaps_data = true;
  }
  // An unresolved branch immediate can point back to itself. Establish its
  // transfer kind before following any placeholder displacement.
  for (const auto& fixup : fixups) {
    if (fixup.offset % 4 || fixup.offset >= code.size() ||
        graph[fixup.offset / 4].overlaps_data)
      return Failure{0, "invalid_call_fixup", artifact::Stage::kControl};
    graph[fixup.offset / 4].fixup =
        fixup.tail ? Point::Fixup::kTail : Point::Fixup::kCall;
  }
  if (auto failure = detail::ExtendFlow(code, decode, flow, base, 0, nullptr))
    return failure;
  if (!flow.has_exit && !flow.has_register_jumps)
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  return {};
}

std::optional<Failure> detail::ExtendFlow(artifact::Bytes code, Decoder decode,
                                          Flow& flow, const CodeBase& base,
                                          std::size_t first,
                                          std::vector<std::size_t>* splits) {
  auto& graph = flow.graph;
  auto mark = [&](std::size_t i) {
    if (!i || graph[i].leader) return;
    if (splits && graph[i].operation) splits->push_back(i);
    graph[i].leader = flow.leaders++;
  };
  mark(first);
  if (graph[first].operation) return {};
  std::vector<std::size_t> work{first};
  while (!work.empty()) {
    const auto i = work.back();
    work.pop_back();
    auto& point = graph[i];
    if (point.operation) continue;
    const auto at = i * 4;
    if (point.overlaps_data)
      return Failure{at, "control_enters_data", artifact::Stage::kControl};
    const auto decoded = DecodeWord(code, at, decode);
    if (auto* failure = std::get_if<Failure>(&decoded)) return *failure;
    auto& o = point.operation.emplace(std::get<Operation>(decoded));
    if ((point.fixup == Point::Fixup::kTail &&
         (o.op != Op::kBranch || o.register_target)) ||
        (point.fixup == Point::Fixup::kCall &&
         (o.op != Op::kCall || o.register_target)))
      return Failure{at, "invalid_call_fixup", artifact::Stage::kControl};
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
    if (o.op == Op::kBranch && o.register_target) {
      if (std::holds_alternative<std::monostate>(base))
        return Failure{at, "unproven_register_target",
                       artifact::Stage::kControl};
      flow.has_register_targets = flow.has_register_jumps = true;
      continue;  // Never follow the placeholder displacement or fall through.
    }
    if (o.op == Op::kCall) {
      flow.calls.push_back(i);
      flow.has_register_targets |= o.register_target;
    }
    if (o.op == Op::kReturn) {
      flow.has_exit = true;
      continue;
    }
    if (Branch(o.op)) {
      if (o.displacement % 4)
        return Failure{at, "misaligned_target", artifact::Stage::kControl};
      const auto delta = o.displacement / 4;
      const auto magnitude =
          delta < 0 ? 0 - std::uint64_t(delta) : std::uint64_t(delta);
      if (point.fixup == Point::Fixup::kTail ||
          (delta < 0 ? magnitude > i : magnitude >= graph.size() - i)) {
        if (o.op != Op::kBranch || std::holds_alternative<std::monostate>(base))
          return Failure{at, "external_target", artifact::Stage::kControl};
        o.op = Op::kTailCall;
        flow.calls.push_back(i);
        flow.has_exit = true;
        continue;
      }
      point.target = delta < 0 ? i - static_cast<std::size_t>(-delta)
                               : i + static_cast<std::size_t>(delta);

      mark(point.target);
      work.push_back(point.target);
      if (o.op == Op::kBranch) continue;
    }
    if (i + 1 == graph.size())
      return Failure{at, "fallthrough_outside", artifact::Stage::kControl};
    if (Branch(o.op)) mark(i + 1);
    work.push_back(i + 1);
  }
  return {};
}
}  // namespace abcd::native
