// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_return_flow.h"

#include <algorithm>
#include <limits>
#include <memory_resource>

#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/detail/idf_scratch.h"
#include "../analysis/capture_flow.h"
#include "generator_delegate_flow.h"
#include "method_timing.h"
#include "register_copy_facts.h"

namespace abcd::source {
namespace {
using namespace analysis;
enum class Role : std::uint8_t { kOutside, kInert, kComplete, kResolve, kReturn };
// A proved suffix ends in the same caller return. The state means which
// original observable events still execute between here and that exit.
enum class Suffix : std::uint8_t { kUnknown, kReturn, kResolve, kComplete };

Role Classify(const abc::BodyInstruction& site, const SemanticInstruction& lifted, std::uint64_t frame) {
  if (LiftGeneratorResolution(site.decoded, frame)) return Role::kResolve;
  if (UpdatesGeneratorState(site.decoded, GeneratorState::kCompleted)) return Role::kComplete;
  if (std::holds_alternative<ReturnOperation>(lifted.operation)) return Role::kReturn;
  if (ObserveCoroutine(site, frame)) return Role::kOutside;
  if (lifted.effects.exceptional == ExceptionalCompletion::kImpossible &&
      lifted.effects.normal == LanguageEffect::kNone && lifted.effects.before_throw == LanguageEffect::kNone)
    return Role::kInert;
  return Role::kOutside;
}

GeneratorOrigin OriginAt(const ExceptionSsa& ssa, std::span<const GeneratorOrigin> origins, ExceptionNodeId before,
    const ScalarSlot& slot) {
  for (const auto& read : ssa.Reads(before)) {
    const auto& actual = ssa.Values()[read.value.value].slot;
    if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) {
      const auto* found = std::get_if<abc::RegisterId>(&actual);
      if (!found || *found != *reg) continue;
    } else if (!std::holds_alternative<Accumulator>(actual)) continue;
    return origins[read.value.value];
  }
  return {};
}

std::optional<CompletedAsyncExit> AnalyzeTerminal(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa, std::span<const GeneratorOrigin> origins,
    std::span<const Role> roles, std::span<Suffix> suffixes, std::size_t begin, std::size_t last,
    std::pmr::memory_resource& memory) {
  using enum GeneratorOriginKind;
  const auto& end = std::get<ReturnOperation>(flow.instructions[last].operation);
  if (!std::holds_alternative<Accumulator>(end.value)) return {};
  const auto returned = OriginAt(ssa, origins, OriginalNode(flow, last, ExceptionPhase::kBefore), Accumulator{});
  if (returned.kind != kResolution || returned.resolution.value < begin || returned.resolution.value >= last) return {};
  const auto resolve = returned.resolution.value;
  const auto operands = LiftGeneratorResolution(body.instructions[resolve].decoded, frame.registers);
  if (!operands) return {};
  const auto own = [&](std::size_t i, ScalarSlot slot, GeneratorOriginKind kind) {
    return OriginAt(ssa, origins, OriginalNode(flow, i, ExceptionPhase::kBefore), slot).kind == kind;
  };
  if (!own(resolve, operands->state, kGenerator) || !own(resolve, operands->payload, kUndefined) ||
      !own(resolve, operands->done, kTrue)) return {};

  // Propagate from the caller return on the borrowed original normal edges.
  // An unresolved successor, conflicting path, or cycle supplies no suffix.
  // The reverse index covers only this disjoint candidate interval and dies
  // with the traversal. No second exception graph or SSA solve is needed.
  constexpr auto absent = std::numeric_limits<std::uint32_t>::max();
  struct Incoming { std::uint32_t site, next; };
  struct Pending { std::uint32_t head = absent; std::uint8_t exits = 0; Suffix joined = Suffix::kUnknown; };
  const auto count = last - begin + 1;
  std::pmr::vector<Pending> pending(count, &memory);
  std::pmr::vector<Incoming> incoming(&memory);
  for (auto i = begin; i < last; ++i) {
    MethodTiming::Poll();
    const auto& commit = flow.nodes[OriginalNode(flow, i, ExceptionPhase::kCommit).value];
    for (const auto edge : std::span(commit.successors).first(commit.successor_count)) {
      const auto target = flow.nodes[edge.target.value].instruction.value;
      auto& item = pending[i - begin];
      ++item.exits;
      if (edge.kind == ExceptionArcKind::kException || target < begin || target > last) continue;
      if (incoming.size() == absent) throw std::bad_alloc{};
      auto& destination = pending[target - begin];
      incoming.push_back({static_cast<std::uint32_t>(i), destination.head});
      destination.head = static_cast<std::uint32_t>(incoming.size() - 1);
    }
  }
  std::pmr::vector<std::uint32_t> ready({static_cast<std::uint32_t>(last)}, &memory);
  suffixes[last] = Suffix::kReturn;
  for (std::size_t head = 0; head < ready.size(); ++head) {
    MethodTiming::Poll();
    const auto target = ready[head];
    const auto proved = suffixes[target];
    for (auto link = pending[target - begin].head; link != absent; link = incoming[link].next) {
      MethodTiming::Poll();
      const auto site = incoming[link].site;
      auto& pred = pending[site - begin];
      if (!pred.exits) continue;
      if (pred.joined != Suffix::kUnknown && pred.joined != proved) {
        pred.exits = 0;
        continue;
      }
      pred.joined = proved;
      if (--pred.exits) continue;
      auto suffix = Suffix::kUnknown;
      switch (roles[site]) {
        case Role::kInert: suffix = proved; break;
        case Role::kResolve:
          if (site == resolve && proved == Suffix::kReturn) suffix = Suffix::kResolve;
          break;
        case Role::kComplete:
          if (proved == Suffix::kResolve && own(site, Accumulator{}, kGenerator)) suffix = Suffix::kComplete;
          break;
        case Role::kOutside: case Role::kReturn: break;
      }
      if (suffix == Suffix::kUnknown) continue;
      suffixes[site] = suffix;
      ready.push_back(site);
    }
  }
  // The catch and source-coordinate consumers currently erase an interval.
  // Pick the contiguous suffix of proved positions; the edge seal below
  // separately rejects an execution leaving or entering its interior.
  auto first = last;
  while (first > begin && suffixes[first - 1] != Suffix::kUnknown) {
    MethodTiming::Poll();
    --first;
  }
  if (suffixes[first] != Suffix::kComplete) return {};
  return CompletedAsyncExit{{static_cast<std::uint32_t>(first)}, {static_cast<std::uint32_t>(last)}};
}
}  // namespace

std::vector<CompletedAsyncExit> ProveBareAsyncReturnFlows(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa, std::size_t creation,
    std::span<const std::uint8_t> selected, std::size_t bytes) {
  analysis::detail::IdfScratch memory(bytes);
  const auto origins = ProveGeneratorOrigins(body, frame, flow, ssa, creation, memory.Available());
  memory.Retain(origins.capacity() * sizeof(GeneratorOrigin));
  const auto size = selected.size();
  std::pmr::vector<Role> roles(size, &memory);
  std::pmr::vector<Suffix> suffixes(size, &memory);
  std::pmr::vector<CompletedAsyncExit> candidates(&memory);
  std::size_t begin = 0;
  bool has_resolution = false;
  for (std::size_t i = 0; i < size; ++i) {
    MethodTiming::Poll();
    const auto role = roles[i] = selected[i] ? Classify(body.instructions[i], flow.instructions[i], frame.registers) : Role::kOutside;
    if (role == Role::kResolve) has_resolution = true;
    if (role != Role::kOutside && role != Role::kReturn) continue;
    if (role == Role::kReturn && has_resolution) {
      if (const auto candidate = AnalyzeTerminal(body, frame, flow, ssa, origins, roles, suffixes, begin, i, memory))
        candidates.push_back(*candidate);
    }
    begin = i + 1;
    has_resolution = false;
  }
  if (candidates.empty()) return {};
  const auto owner = [&](InstructionId site) -> std::optional<std::size_t> {
    const auto found = std::ranges::lower_bound(candidates, site, {}, &CompletedAsyncExit::last);
    if (found == candidates.end() || found->first > site) return {};
    return static_cast<std::size_t>(found - candidates.begin());
  };
  // Keep source prefixes that lead to independently entered terminal code.
  // A cut is accepted only if every arrival sees the full settlement and the
  // remaining interval has exactly that entry. The original catch stays live.
  std::pmr::vector<InstructionId> entries(&memory);
  for (const auto exit : candidates) entries.push_back(exit.first);
  for (const auto& node : flow.nodes) {
    MethodTiming::Poll();
    if (!node.successor_count) continue;
    const auto source = owner(node.instruction);
    for (const auto edge : std::span(node.successors).first(node.successor_count)) {
      const auto& target = flow.nodes[edge.target.value];
      const auto destination = owner(target.instruction);
      if (destination && destination != source) entries[*destination] = std::max(entries[*destination], target.instruction);
    }
  }
  for (std::size_t i = 0; i < candidates.size(); ++i) candidates[i].first = entries[i];
  std::pmr::vector<std::uint8_t> invalid(candidates.size(), 0, &memory);
  for (std::size_t i = 0; i < candidates.size(); ++i)
    invalid[i] = suffixes[candidates[i].first.value] != Suffix::kComplete;
  for (const auto& node : flow.nodes) {
    MethodTiming::Poll();
    if (!node.successor_count) continue;
    const auto source = owner(node.instruction);
    for (const auto edge : std::span(node.successors).first(node.successor_count)) {
      const auto& target = flow.nodes[edge.target.value];
      const auto destination = owner(target.instruction);
      if (source == destination) continue;
      // Only the proved terminal settlement's resource-only exceptional
      // transfer is erased. All original interior entries must stay sealed.
      if (source && edge.kind != ExceptionArcKind::kException) invalid[*source] = 1;
      if (destination && (target.instruction != candidates[*destination].first ||
          edge.kind == ExceptionArcKind::kException)) invalid[*destination] = 1;
    }
  }
  std::vector<CompletedAsyncExit> result;
  if (candidates.size() > memory.Available() / sizeof(CompletedAsyncExit)) throw std::bad_alloc{};
  result.reserve(candidates.size());
  for (std::size_t i = 0; i < candidates.size(); ++i)
    if (!invalid[i]) result.push_back(candidates[i]);
  return result;
}
}  // namespace abcd::source
