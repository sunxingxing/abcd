// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <unordered_set>

#include "abcd/native/recover.h"

namespace abcd::native {
using artifact::Stage;
CallIndex::CallIndex(std::span<const artifact::Function> functions,
                     AddressModel model, Target target, Solver solve)
    : functions_(functions), model_(model), target_(target), solve_(solve) {
  addresses_.reserve(functions.size());
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const auto& address = functions[i].start;
    if (auto* section = std::get_if<artifact::SectionOffset>(&address)) {
      if (section->section)
        addresses_.push_back({{section->section, section->offset}, i});
    } else if (model_ != AddressModel::kSections)
      addresses_.push_back(
          {{0, std::get<artifact::VirtualAddress>(address).value}, i});
  }
  if (addresses_.empty()) return;
  auto less = [](const auto& a, const auto& b) {
    return a.location < b.location;
  };
  if (!std::is_sorted(addresses_.begin(), addresses_.end(), less))
    std::sort(addresses_.begin(), addresses_.end(), less);
  std::uint64_t end = 0;
  for (std::size_t i = 0; i < addresses_.size(); ++i) {
    auto& entry = addresses_[i];
    const auto size = functions[entry.index].code.size();
    const auto [domain, start] = entry.location;
    if (i && addresses_[i - 1].location.first != domain) end = 0;
    if (start < end || (i && addresses_[i - 1].location == entry.location)) {
      entry.ambiguous = true;
      addresses_[i - 1].ambiguous = true;
    }
    if (size > UINT64_MAX - start) {
      entry.ambiguous = true;
      end = UINT64_MAX;
    } else
      end = std::max(end, start + size);
  }
  summaries_ = std::make_unique<std::atomic<Summary>[]>(functions.size());
}

std::optional<Failure> CallIndex::Resolve(std::size_t index, Flow& flow) const {
  const auto& fixups = functions_[index].calls;
  for (const auto& fixup : fixups) {
    const auto site = fixup.offset / 4;
    if (fixup.offset % 4 || site >= flow.graph.size() ||
        !flow.graph[site].operation ||
        flow.graph[site].operation->op !=
            (fixup.tail ? Op::kTailCall : Op::kCall))
      return Failure{static_cast<std::size_t>(fixup.offset),
                     "invalid_call_fixup", Stage::kControl};
  }
  if (flow.calls.empty()) return {};
  const auto& address = functions_[index].start;
  const auto* section = std::get_if<artifact::SectionOffset>(&address);
  const auto domain = section ? section->section : 0u;
  const auto start = section
                         ? section->offset
                         : std::get<artifact::VirtualAddress>(address).value;
  const auto find = [&](Location key) -> const AddressEntry* {
    auto pos = std::lower_bound(addresses_.begin(), addresses_.end(), key,
                                [](const auto& item, const auto& value) {
                                  return item.location < value;
                                });
    if (pos == addresses_.end() || pos->location != key || pos->ambiguous)
      return nullptr;
    return &*pos;
  };
  auto* caller = find({domain, start});
  if (!caller || caller->index != index)
    return Failure{flow.calls.front() * 4, "unverified_call_address",
                   Stage::kControl};
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    const auto at = i * 4;
    const auto pc = start + at;  // Entire function checked by the index.
    const auto fixup = std::lower_bound(
        fixups.begin(), fixups.end(), at,
        [](const auto& item, auto offset) { return item.offset < offset; });
    const AddressEntry* callee = nullptr;
    if (fixup != fixups.end() && fixup->offset == at) {
      if (!section) return Failure{at, "invalid_call_fixup", Stage::kControl};
      callee = find({fixup->target.section, fixup->target.offset});
      op.relocated_call = true;
    } else {
      const auto delta = op.displacement;
      const auto magnitude =
          delta < 0 ? 0 - std::uint64_t(delta) : std::uint64_t(delta);
      if (delta < 0 ? magnitude > pc : magnitude > UINT64_MAX - pc)
        return Failure{at, "call_address_overflow", Stage::kControl};
      callee = find({domain, delta < 0 ? pc - magnitude : pc + magnitude});
    }
    if (!callee || !functions_[callee->index].refusal.empty())
      return Failure{
          at,
          op.op == Op::kTailCall ? "external_target" : "unresolved_call_target",
          Stage::kControl};
    point.target = callee->index;
    if (functions_[callee->index].preemptible)
      return Failure{at, "preemptible_call_target", Stage::kControl};
    op.symbolic_pc = section != nullptr || model_ == AddressModel::kRebased;
    op.value = op.symbolic_pc ? index : pc + 4;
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
    CodeBase base;
    if (auto* section = std::get_if<artifact::SectionOffset>(&fn.start)) {
      if (section->section && fn.code.size() <= UINT64_MAX - section->offset)
        base = FunctionBase{id};
    } else if (model_ == AddressModel::kFixed)
      base = std::get<artifact::VirtualAddress>(fn.start);
    else if (model_ == AddressModel::kRebased)
      base = FunctionBase{id};
    if (auto failure =
            DecodeFlow(fn.code, target_.decode, frame.flow, base, fn.calls))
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
