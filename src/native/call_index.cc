// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <unordered_set>

#include "abcd/native/recover.h"

namespace abcd::native {
using artifact::Stage;
CallIndex::CallIndex(std::span<const artifact::Function> functions, bool fixed,
                     Target target, Solver solve)
    : functions_(functions), target_(target), solve_(solve) {
  if (!fixed) return;
  addresses_.reserve(functions.size());
  for (std::size_t i = 0; i < functions.size(); ++i) {
    if (auto* va = std::get_if<artifact::VirtualAddress>(&functions[i].start))
      addresses_.push_back({va->value, i});
  }
  auto less = [](const auto& a, const auto& b) { return a.start < b.start; };
  if (!std::is_sorted(addresses_.begin(), addresses_.end(), less))
    std::sort(addresses_.begin(), addresses_.end(), less);
  std::uint64_t end = 0;
  for (std::size_t i = 0; i < addresses_.size(); ++i) {
    auto& entry = addresses_[i];
    const auto size = functions[entry.index].code.size();
    if (entry.start < end || (i && addresses_[i - 1].start == entry.start)) {
      entry.ambiguous = true;
      addresses_[i - 1].ambiguous = true;
    }
    if (size > UINT64_MAX - entry.start) {
      entry.ambiguous = true;
      end = UINT64_MAX;
    } else
      end = std::max(end, entry.start + size);
  }
  summaries_ = std::make_unique<std::atomic<Summary>[]>(functions.size());
}

std::optional<Failure> CallIndex::Resolve(std::size_t index, Flow& flow) const {
  if (flow.calls.empty()) return {};
  const auto find = [&](std::uint64_t va) -> const AddressEntry* {
    auto pos = std::lower_bound(
        addresses_.begin(), addresses_.end(), va,
        [](const auto& item, auto value) { return item.start < value; });
    if (pos == addresses_.end() || pos->start != va || pos->ambiguous)
      return nullptr;
    return &*pos;
  };
  auto base = std::get_if<artifact::VirtualAddress>(&functions_[index].start);
  if (!base || !find(base->value))
    return Failure{flow.calls.front() * 4, "unverified_call_address",
                   Stage::kControl};
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    const auto at = i * 4;
    const auto pc = base->value + at;  // Entire function checked by the index.
    const auto delta = op.displacement;
    const auto magnitude =
        delta < 0 ? 0 - std::uint64_t(delta) : std::uint64_t(delta);
    if (delta < 0 ? magnitude > pc : magnitude > UINT64_MAX - pc)
      return Failure{at, "call_address_overflow", Stage::kControl};
    auto callee = find(delta < 0 ? pc - magnitude : pc + magnitude);
    if (!callee || !functions_[callee->index].refusal.empty())
      return Failure{at, "unresolved_call_target", Stage::kControl};
    point.target = callee->index;
    op.value = pc + 4;
  }
  return {};
}

Result CallIndex::Recover(std::size_t index) const {
  if (index >= functions_.size())
    return Failure{0, "invalid_function", Stage::kRange};
  struct Frame {
    std::size_t id;
    Flow flow{};
    std::size_t cursor = 0;
  };
  // Leaf functions never allocate a traversal stack.
  Frame root{index};
  std::vector<Frame> frames;
  std::unordered_set<std::size_t> active;
  auto enter = [&](Frame& frame) -> std::optional<Failure> {
    const auto id = frame.id;
    auto& fn = functions_[id];
    if (!fn.refusal.empty()) return Failure{0, fn.refusal, Stage::kRange};
    std::optional<artifact::VirtualAddress> base;
    if (!addresses_.empty()) {
      if (auto* va = std::get_if<artifact::VirtualAddress>(&fn.start))
        base = *va;
    }
    if (auto failure = DecodeFlow(fn.code, target_.decode, frame.flow, base))
      return failure;
    if (auto failure = Resolve(id, frame.flow)) return failure;
    if (!frame.flow.calls.empty()) active.insert(id);
    return {};
  };
  auto publish = [&](std::size_t id, Summary result) {
    if (summaries_) summaries_[id].store(result, std::memory_order_relaxed);
  };
  auto reject = [&]() -> Result {
    // Every frame depends on this failed proof. Report at the root call site
    // regardless of whether the callee was solved here or by another reader.
    for (auto& frame : frames) publish(frame.id, Summary::kUnproven);
    publish(root.id, Summary::kUnproven);
    return Failure{root.flow.calls[root.cursor - 1] * 4, "unproven_callee",
                   Stage::kControl};
  };
  if (auto failure = enter(root)) {
    publish(index, Summary::kUnproven);
    return *failure;
  }
  for (;;) {
    auto& frame = frames.empty() ? root : frames.back();
    if (frame.cursor < frame.flow.calls.size()) {
      const auto site = frame.flow.calls[frame.cursor++];
      auto id = frame.flow.graph[site].target;
      // A summary is one self-contained fact. Never wait for an in-progress
      // dependency in another reader (including mutually recursive roots).
      const auto summary = summaries_[id].load(std::memory_order_relaxed);
      if (summary == Summary::kPrivate) continue;
      if (summary == Summary::kUnproven || active.contains(id)) return reject();
      frames.push_back(Frame{id});
      if (enter(frames.back())) return reject();
      continue;
    }
    bool private_writes = true;
    auto result = solve_(frame.flow, target_, private_writes);
    const bool proven =
        private_writes && std::holds_alternative<Source>(result);
    publish(frame.id, proven ? Summary::kPrivate : Summary::kUnproven);
    if (frames.empty()) return result;
    if (!proven) return reject();
    active.erase(frame.id);
    frames.pop_back();
  }
}
}  // namespace abcd::native
